#include <linux/init.h>
#include <linux/module.h>
#include <linux/version.h>

#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/gpio.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/mod_devicetable.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_device.h>
#include <linux/of_gpio.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/timer.h>
#include <linux/uaccess.h>

/*
 * 本次实验代码所配合使用的引脚：
 *   1. Mini板的CN4排针的Pin4：实际对应6ULL的Pin83 - GPIO1_IO04
 *   2. Mini板的CN3排针的Pin33：实际对应6ULL的Pin49 - GPIO4_IO20
 *   3. Mini板的CN3排针的Pin32：实际对应6ULL的Pin50 - GPIO4_IO19
 *   4. Mini板的CN4排针的Pin18：实际对应6ULL的Pin62 - SNVS_TAMPER1(可复用为 GPIO5_IO01)
 * 序号1~3中的三个引脚对应Mini开发板上的《用户LED模块》，分别是红、绿、蓝灯（实际可能都是蓝灯）；
 * 因此，本次实验可以不用单独飞线。但也可以同时飞线，了解引出的排针对应芯片的哪些引脚。
 *
 * 控制RGB灯的操作步骤（使用pinctrl子系统和GPIO子系统）：
 *   1. 使能GPIO时钟
 *   2. 设置引脚复用为GPIO
 *   3. 设置引脚属性（上下拉、速率、驱动能力）
 *   4. 控制GPIO引脚输出高低电平，从而控制灯的亮灭（低电平有效）
 *
 * 配套设备树插件路径：28_button_interrupt/imx6ull-mmc-npi-interrput-timer-overlay.dts
 */

#define DEV_NAME "interrupt_button_pdev"
#define DEV_CNT (3)
#define DEV_BOTTON_DEBOUNCE_TIME (20) // ms

static dev_t devno;

static struct class  *myclass;
static struct device *mydevice;

struct mydev_resource {
    struct gpio_desc *led_gpio;
    struct gpio_desc *button_gpio;
};

struct my_chrdev {
    struct cdev           dev;
    struct mydev_resource dev_res[DEV_CNT];
    int                   irq;
    struct timer_list     debounce_timer;
    spinlock_t            spinlock;
};

static struct my_chrdev g_cdev; /* 用一个 /dev/interrupt_button_pdev 字符设备控制三个 LED 灯 */

static struct of_device_id mydev_of_match[] = {
    { .compatible = "fire,button_interrupt" }, /* 要与设备树节点提供的一样 */
    { } /* 必须有哨兵，原因见总线的platform_match函数中的of_driver_match_device函数内的__of_match_node函数 */
};

int mypdrv_open(struct inode *inode, struct file *filp)
{
    struct my_chrdev *mydev = container_of(inode->i_cdev, struct my_chrdev, dev);

    filp->private_data = mydev;

    return 0;
}

int mypdrv_release(struct inode *inode, struct file *filp)
{
    // struct my_chrdev *mydev = filp->private_data;

    return 0;
}

ssize_t mypdrv_read(struct file *filp, char __user *buf, size_t count, loff_t *ppos)
{
    // struct my_chrdev *mydev = filp->private_data;

    return count;
}

ssize_t mypdrv_write(struct file *filp, const char __user *buf, size_t count, loff_t *ppos)
{
    return count;
}

struct file_operations mydev_fops = {
    .owner = THIS_MODULE,
    .open = mypdrv_open,
    .release = mypdrv_release,
    .read = mypdrv_read,
    .write = mypdrv_write,
};

irqreturn_t button_irq_handler(int irq, void *dev_id)
{
    struct my_chrdev *mydev = dev_id;
    static uint32_t   total = 0;

    mod_timer(&mydev->debounce_timer, msecs_to_jiffies(DEV_BOTTON_DEBOUNCE_TIME));

    /* 中断里最好不要加打印，耗时、可能会睡眠 */
    printk(KERN_INFO "triggered an interrupt with irq=%d, total = %d\n", irq, ++total);

    return IRQ_HANDLED;
}

void mypdrv_timer_cb(struct timer_list *t)
{
    struct my_chrdev      *mydev = from_timer(mydev, t, debounce_timer);
    struct mydev_resource *dev_res;
    unsigned long          flags;
    static uint32_t        total = 0;
    int                    i;

    spin_lock_irqsave(&mydev->spinlock, flags);

    if (0 == gpiod_get_value(mydev->dev_res[0].button_gpio)) {
        for (i = 0; i < DEV_CNT; i++) {
            dev_res = &mydev->dev_res[i];
            gpiod_set_value(dev_res->led_gpio, !gpiod_get_value(dev_res->led_gpio));
        }
        printk(KERN_INFO "toggle the level using a timer, total = %d\n", ++total);
    }

    spin_unlock_irqrestore(&mydev->spinlock, flags);
}

/*
 * 总线对设备树和驱动匹配成功后，调用 probe 函数——完成硬件的初始化工作
 */
int mypdrv_probe(struct platform_device *pdev)
{
    struct my_chrdev          *mydev = &g_cdev;
    struct mydev_resource     *dev_res;
    int                        ret, i;
    const struct of_device_id *match;

    dev_info(&pdev->dev, "device and driver match success\n");

    /* Tell if a struct device matches an of_device_id list */
    match = of_match_device(mydev_of_match, &pdev->dev);
    if (!match) {
        dev_err(&pdev->dev, "No matching device found\n");
        return -EINVAL;
    }

    /* 根据 compatible 字段判断匹配的是哪个设备树节点，并做相应处理 */
    if (strcmp(match->compatible, "fire,button_interrupt") != 0) {
        dev_err(&pdev->dev, "No matching compatible\n");
        return -EINVAL;
    }

    /********** 第一步：提取平台设备提供的硬件资源 **********/
    for (i = 0; i < DEV_CNT; i++) {
        dev_res = &mydev->dev_res[i];

        /* 获取 LED 的 GPIO 描述符，并设置为输出模式、并将其设置为逻辑 0（无效状态） */
        dev_res->led_gpio = devm_gpiod_get_index(&pdev->dev, "led" /* led-gpios prefix */, i, GPIOD_OUT_LOW);
        if (IS_ERR(dev_res->led_gpio)) {
            dev_err(&pdev->dev, "get led-gpios %d gpio desc failed\n", i);
            return PTR_ERR(dev_res->led_gpio);
        }
    }

    /* 获取按键的 GPIO 描述符，并设置为输入模式。因为实际只有一个按键，所以这里没有循环 */
    dev_res = &mydev->dev_res[0];
    dev_res->button_gpio = devm_gpiod_get_index(&pdev->dev, "button" /* button-gpios prefix */, 0, GPIOD_IN);
    if (IS_ERR(dev_res->button_gpio)) {
        dev_err(&pdev->dev, "get button-gpios gpio desc failed\n");
        return PTR_ERR(dev_res->button_gpio);
    }

    /********** 第二步：注册字符设备，用一个字符设备控制三个 LED 灯 **********/
    ret = alloc_chrdev_region(&devno, 0, 1, DEV_NAME);
    if (ret != 0) {
        dev_err(&pdev->dev, "alloc_chrdev_region failed, ret=%d\n", ret);
        return ret;
    }

    cdev_init(&mydev->dev, &mydev_fops);
    mydev->dev.owner = THIS_MODULE;
    ret = cdev_add(&mydev->dev, devno, 1);
    if (ret != 0) {
        dev_err(&pdev->dev, "cdev_add failed, ret=%d\n", ret);
        goto err_cdev_add;
    }

    /********** 第三步：创建字符类和设备 **********/
    myclass = class_create(THIS_MODULE, DEV_NAME);
    if (!myclass) {
        dev_err(&pdev->dev, "class_create failed\n");
        ret = -ENOMEM;
        goto err_cls_create;
    }

    mydevice = device_create(myclass, NULL, devno, NULL, DEV_NAME);
    if (!mydevice) {
        dev_err(&pdev->dev, "device_create failed\n");
        ret = -ENOMEM;
        goto err_dev_create;
    }

    /* 第四步：获取 GPIO 对应的 Linux 全局中断号并请求中断 */
    mydev->irq = gpiod_to_irq(dev_res->button_gpio);
    if (mydev->irq < 0) {
        ret = mydev->irq;
        dev_err(&pdev->dev, "gpiod_to_irq failed, ret=%d\n", ret);
        return ret;
    }

    ret = devm_request_irq(&pdev->dev, mydev->irq, button_irq_handler, IRQF_TRIGGER_FALLING, "button_irq", mydev);
    if (ret < 0) {
        dev_err(&pdev->dev, "failed to request irq %d, ret=%d\n", mydev->irq, ret);
        return ret;
    }

    /* 设置平台驱动的私有数据 */
    platform_set_drvdata(pdev, mydev);

    dev_info(&pdev->dev, "drv probe success\n");

    return 0;

err_dev_create:
    class_destroy(myclass);

err_cls_create:
    cdev_del(&mydev->dev);

err_cdev_add:
    unregister_chrdev_region(devno, 1);

    return ret;
}

int mypdrv_remove(struct platform_device *pdev)
{
    struct my_chrdev *mydev = platform_get_drvdata(pdev);

    device_destroy(myclass, devno);
    class_destroy(myclass);
    cdev_del(&mydev->dev);
    unregister_chrdev_region(devno, 1);

    dev_info(&pdev->dev, "drv remove success\n");

    return 0;
}

static struct platform_driver mypdrv = {
    .driver = {
        .name = "interrupt_button",
        .owner = THIS_MODULE,
        .of_match_table = mydev_of_match, /* 指定平台驱动匹配的设备树节点 */
    },
    .probe = mypdrv_probe, /* 先执行init函数，再执行prob函数 */
    .remove = mypdrv_remove,
};

static int __init mypdrv_init(void)
{
    struct my_chrdev *mydev = &g_cdev;
    int               ret;

    printk(KERN_INFO "init start\n");

    memset(mydev->dev_res, 0, sizeof(struct mydev_resource) * DEV_CNT);
    spin_lock_init(&mydev->spinlock);
    timer_setup(&mydev->debounce_timer, mypdrv_timer_cb, 0);

    ret = platform_driver_register(&mypdrv);
    if (ret != 0) {
        printk(KERN_ERR "platform_driver_register failed\n");
        return ret;
    }

    printk(KERN_INFO "init done\n");

    return 0;
}

static void __exit mypdrv_exit(void)
{
    platform_driver_unregister(&mypdrv);

    printk(KERN_INFO "exit done\n");
}

module_init(mypdrv_init);
module_exit(mypdrv_exit);

MODULE_AUTHOR("Learner Aha");
MODULE_LICENSE("Dual BSD/GPL");
