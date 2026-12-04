#include <linux/init.h>
#include <linux/module.h>
#include <linux/version.h>

#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/gpio.h>
#include <linux/io.h>
#include <linux/jiffies.h>
#include <linux/mod_devicetable.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_gpio.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/spinlock_types.h>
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
 * 配套设备树插件路径：25_gpio_subsystem_rgb_led/imx6ull-mmc-npi-gpio-subsys-button-overlay.dts
 */

#define DEV_NAME "gpio_led_button_pdev"
#define DEV_CNT (3)

static dev_t devno;

static struct class  *gpio_led_class;
static struct device *gpio_led_device;

struct led_resource {
    struct gpio_desc *led_gpio;
    struct gpio_desc *button_gpio;
};

enum led_ctr {
    LED_KEEP_OFF = 0,
    LED_KEEP_ON,
};

struct gpio_led_chrdev {
    struct cdev         dev;
    struct led_resource led_res[DEV_CNT]; /* 测试只是用了一个按键 */

    spinlock_t        spinlock;
    struct timer_list timer;
    enum led_ctr      state;
    int               last_button_state; /* 逻辑状态 */
    unsigned long     timer_interval; /* jiffies */
};

static struct gpio_led_chrdev g_led_cdev; /* 用一个 /dev/gpio_led_button_pdev 字符设备控制三个 LED 灯 */

int gpio_led_button_pdrv_open(struct inode *inode, struct file *filp)
{
    struct gpio_led_chrdev *led_cdev = container_of(inode->i_cdev, struct gpio_led_chrdev, dev);

    filp->private_data = led_cdev;

    return 0;
}

int gpio_led_button_pdrv_release(struct inode *inode, struct file *filp)
{
    // struct gpio_led_chrdev *led_cdev = filp->private_data;

    return 0;
}

ssize_t gpio_led_button_pdrv_read(struct file *filp, char __user *buf, size_t count, loff_t *ppos)
{
    // struct gpio_led_chrdev *led_cdev = filp->private_data;

    return count;
}

ssize_t gpio_led_button_pdrv_write(struct file *filp, const char __user *buf, size_t count, loff_t *ppos)
{
    struct gpio_led_chrdev *led_cdev = filp->private_data;
    struct led_resource    *led_res;
    char                    input[32] = { 0 };
    unsigned long           flags, cmd, interval = jiffies_to_msecs(led_cdev->timer_interval);
    int                     i;
    ssize_t                 write_count;

    write_count = min(count, sizeof(input) - 1);

    if (copy_from_user(input, buf, write_count)) {
        printk(KERN_ERR "gpio_led_button_pdrv: copy_from_user failed\n");
        return -EFAULT;
    }

    if (sscanf(input, "%lu", &cmd) < 1) {
        printk(KERN_ERR "gpio_led_button_pdrv: sscanf failed\n");
        return -EINVAL;
    }

    spin_lock_irqsave(&led_cdev->spinlock, flags);

    switch (cmd) {
    case LED_KEEP_OFF:
        for (i = 0; i < DEV_CNT; i++) {
            led_res = &led_cdev->led_res[i];
            gpiod_set_value(led_res->led_gpio, 0);
        }
        led_cdev->state = LED_KEEP_OFF;
        /* 也可以在这里调用 del_timer_sync 删除定时器（但不能多次删除、添加定时器后方可删除） */
        break;
    case LED_KEEP_ON:
        for (i = 0; i < DEV_CNT; i++) {
            led_res = &led_cdev->led_res[i];
            gpiod_set_value(led_res->led_gpio, 1);
        }
        led_cdev->state = LED_KEEP_ON;
        /* 也可以在这里调用 del_timer_sync 删除定时器（但不能多次删除、添加定时器后方可删除） */
        break;
    default:
        printk(KERN_ERR "gpio_led_button_pdrv: read a invalid command word %lu\n", cmd);
        spin_unlock_irqrestore(&led_cdev->spinlock, flags);
        return -EINVAL;
    }

    printk(KERN_DEBUG "gpio_led_button_pdrv: read a command word %lu, timer interval=%lums\n", cmd, interval);

    spin_unlock_irqrestore(&led_cdev->spinlock, flags);

    *ppos += write_count;

    return write_count;
}

struct file_operations gpio_led_chrdev_fops = {
    .owner = THIS_MODULE,
    .open = gpio_led_button_pdrv_open,
    .release = gpio_led_button_pdrv_release,
    .read = gpio_led_button_pdrv_read,
    .write = gpio_led_button_pdrv_write,
};

/*
 * 总线对设备树和驱动匹配成功后，调用 probe 函数——完成硬件的初始化工作
 */
int gpio_led_button_pdrv_probe(struct platform_device *pdev)
{
    struct gpio_led_chrdev *led_cdev = &g_led_cdev;
    struct led_resource    *led_res;
    int                     ret, i;

    printk(KERN_INFO "gpio_led_button_pdrv: device and driver match success\n");

    /********** 第一步：提取平台设备提供的硬件资源 **********/
    if (!pdev->dev.of_node) {
        printk(KERN_ERR "gpio_led_button_pdrv: get device tree node failed\n");
        return -ENOENT;
    }

    for (i = 0; i < DEV_CNT; i++) {
        led_res = &led_cdev->led_res[i];

        /* 获取 LED 的 GPIO 描述符，并设置为输出模式、并将其设置为逻辑 0（无效状态） */
        led_res->led_gpio = devm_gpiod_get_index(&pdev->dev, "led" /* led-gpios prefix */, i, GPIOD_OUT_LOW);
        if (IS_ERR(led_res->led_gpio)) {
            printk(KERN_ERR "gpio_led_button_pdrv: get led-gpios %d gpio desc failed\n", i);
            return PTR_ERR(led_res->led_gpio);
        }
    }

    /* 获取 BUTTON 的 GPIO 描述符，并设置为输入模式。因为实际只有一个按键，所以这里没有循环 */
    led_res = &led_cdev->led_res[0];
    led_res->button_gpio = devm_gpiod_get_index(&pdev->dev, "button" /* button-gpios prefix */, 0, GPIOD_IN);
    if (IS_ERR(led_res->button_gpio)) {
        printk(KERN_ERR "gpio_led_button_pdrv: get button-gpios gpio desc failed\n");
        return PTR_ERR(led_res->button_gpio);
    }

    /********** 第二步：注册字符设备，用一个字符设备控制三个 LED 灯 **********/
    ret = alloc_chrdev_region(&devno, 0, 1, DEV_NAME);
    if (ret != 0) {
        printk(KERN_ERR "gpio_led_button_pdrv: alloc_chrdev_region failed, ret=%d\n", ret);
        goto err_alloc_cdev;
    }

    cdev_init(&led_cdev->dev, &gpio_led_chrdev_fops);
    led_cdev->dev.owner = THIS_MODULE;
    ret = cdev_add(&led_cdev->dev, devno, 1);
    if (ret != 0) {
        printk(KERN_ERR "gpio_led_button_pdrv: cdev_add failed, ret=%d\n", ret);
        goto err_cdev_add;
    }

    /********** 第三步：创建字符类和设备 **********/

    gpio_led_class = class_create(THIS_MODULE, DEV_NAME);
    if (!gpio_led_class) {
        printk(KERN_ERR "gpio_led_button_pdrv: class_create failed\n");
        ret = -ENOMEM;
        goto err_cls_create;
    }

    gpio_led_device = device_create(gpio_led_class, NULL, devno, NULL, DEV_NAME);
    if (!gpio_led_device) {
        printk(KERN_ERR "gpio_led_button_pdrv: device_create failed\n");
        ret = -ENOMEM;
        goto err_dev_create;
    }

    /* 设置平台驱动的私有数据 */
    platform_set_drvdata(pdev, led_cdev);

    led_res = &led_cdev->led_res[0];
    led_cdev->last_button_state = gpiod_get_value(led_res->button_gpio);

    printk(KERN_INFO "gpio_led_button_pdrv: last_button_state = %d\n", led_cdev->last_button_state);

    /* 启动定时器 */
    if (led_cdev->timer_interval > 0)
        mod_timer(&led_cdev->timer, jiffies + led_cdev->timer_interval);

    printk(KERN_INFO "gpio_led_button_pdrv: drv probe success\n");

    return 0;

err_dev_create:
    class_destroy(gpio_led_class);

err_cls_create:
    cdev_del(&led_cdev->dev);

err_cdev_add:
    unregister_chrdev_region(devno, 1);

err_alloc_cdev:

    return ret;
}

int gpio_led_button_pdrv_remove(struct platform_device *pdev)
{
    struct gpio_led_chrdev *led_cdev = platform_get_drvdata(pdev);
    int                     ret;

    ret = del_timer_sync(&led_cdev->timer);
    if (!ret) {
        printk(KERN_ERR "gpio_led_button_pdrv: del_timer_sync failed, ret=%d\n", ret);
    }

    device_destroy(gpio_led_class, devno);
    class_destroy(gpio_led_class);
    cdev_del(&led_cdev->dev);
    unregister_chrdev_region(devno, 1);

    printk(KERN_INFO "gpio_led_button_pdrv: drv remove success\n");

    return 0;
}

static struct of_device_id gpio_led_of_match[] = {
    { .compatible = "fire,rgb-led-button" }, /* 要与设备树节点提供的一样 */
    { } /* 必须有哨兵，原因见总线的platform_match函数中的of_driver_match_device函数内的__of_match_node函数 */
};

static struct platform_driver gpio_led_button_pdrv = {
    .driver = {
        .name = "gpio_led_button_pdrv",
        .owner = THIS_MODULE,
        .of_match_table = gpio_led_of_match, /* 指定平台驱动匹配的设备树节点 */
    },
    .probe = gpio_led_button_pdrv_probe, /* 先执行init函数，再执行prob函数 */
    .remove = gpio_led_button_pdrv_remove,
};

void gpio_led_timer_cb(struct timer_list *t)
{
    struct gpio_led_chrdev *led_cdev = from_timer(led_cdev, t, timer);
    struct led_resource    *led_res;
    unsigned long           flags;
    int                     i, cur_button_state;

    spin_lock_irqsave(&led_cdev->spinlock, flags);

    led_res = &led_cdev->led_res[0];
    cur_button_state = gpiod_get_value(led_res->button_gpio);

    /*
     * 要按住至少一个定时器周期，才能进入翻转 LED 电平逻辑内，
     * 松手后会在下一次定时器到期时，再次检查到按键变化、再次翻转 LED 电平
     */
    if (cur_button_state != led_cdev->last_button_state) {
        printk(KERN_INFO "gpio_led_button_pdrv: button state = %d/%d\n",
            cur_button_state, led_cdev->last_button_state);

        for (i = 0; i < DEV_CNT; i++) {
            led_res = &led_cdev->led_res[i];
            gpiod_set_value(led_res->led_gpio, !gpiod_get_value(led_res->led_gpio));
        }

        led_cdev->last_button_state = cur_button_state;
    }

    /*
     * 进入回调前，定时器是激活状态；进入回调后，定时器已经是非激活状态！
     * 如果在回调中调用 mod_timer 重启定时器，会返回 0（因为定时器未激活）
     */
    mod_timer(&led_cdev->timer, jiffies + led_cdev->timer_interval);

    spin_unlock_irqrestore(&led_cdev->spinlock, flags);
}

static int __init gpio_led_button_pdrv_init(void)
{
    struct gpio_led_chrdev *led_cdev = &g_led_cdev;
    int                     ret;

    printk(KERN_INFO "gpio_led_button_pdrv: init start\n");

    memset(led_cdev->led_res, 0, sizeof(struct led_resource) * DEV_CNT);
    spin_lock_init(&led_cdev->spinlock);
    led_cdev->state = LED_KEEP_OFF; /* 安装驱动后默认灯灭 */
    led_cdev->timer_interval = HZ; /* msecs_to_jiffies(1000) */
    timer_setup(&led_cdev->timer, gpio_led_timer_cb, 0);

    printk(KERN_INFO "gpio_led_button_pdrv: state %d, timer interval %u jiffies, 1s=%lu jiffies\n",
        led_cdev->state, HZ, msecs_to_jiffies(1000));

    ret = platform_driver_register(&gpio_led_button_pdrv);
    if (ret != 0) {
        printk(KERN_ERR "gpio_led_button_pdrv: platform_driver_register failed\n");
        return ret;
    }

    printk(KERN_INFO "gpio_led_button_pdrv: init done\n");

    return 0;
}

static void __exit gpio_led_button_pdrv_exit(void)
{
    platform_driver_unregister(&gpio_led_button_pdrv);

    printk(KERN_INFO "gpio_led_button_pdrv: exit done\n");
}

module_init(gpio_led_button_pdrv_init);
module_exit(gpio_led_button_pdrv_exit);

MODULE_AUTHOR("Learner Aha");
MODULE_LICENSE("Dual BSD/GPL");
