#include <linux/init.h>
#include <linux/module.h>
#include <linux/version.h>

#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/io.h>
#include <linux/jiffies.h>
#include <linux/mod_devicetable.h>
#include <linux/of.h>
#include <linux/of_address.h>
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
 * 序号1~3中的三个引脚对应Mini开发板上的《用户LED模块》，分别是红、绿、蓝灯（实际可能都是蓝灯）；
 * 因此，本次实验可以不用单独飞线。但也可以同时飞线，了解引出的排针对应芯片的哪些引脚。
 *
 * 控制RGB灯的操作步骤：
 *   1. 使能GPIO时钟
 *      本实验使用GPIO1和GPIO4，根据手册需要配置（配置时先去使能再使能）：
 *          CCM_CCGR(1)的bit26-27
 *          CCM_CCGR(3)的bit12-13
 *   2. 设置引脚复用为GPIO
 *      本实验使用GPIO1和GPIO4，复用为普通GPIO口即可。根据手册需要配置：
 *          IOMUXC_SW_MUX_CTL_PAD_GPIO1_IO(4)
 *          IOMUXC_SW_MUX_CTL_PAD_CSI_HSYNC
 *          IOMUXC_SW_MUX_CTL_PAD_CSI_VSYNC
 *   3. 设置引脚属性（上下拉、速率、驱动能力）
 *      本实验使用GPIO1和GPIO4，作为输出口使用。根据手册需要配置：
 *          IOMUXC_SW_PAD_CTL_PAD_GPIO1_IO(4)
 *          IOMUXC_SW_PAD_CTL_PAD_CSI_HSYNC
 *          IOMUXC_SW_PAD_CTL_PAD_CSI_VSYNC
 *   4. 控制GPIO引脚输出高低电平，从而控制灯的亮灭（低电平有效）
 */

#define DEV_NAME "dts_led_pdev"
#define DEV_CNT (3)

static dev_t devno;

static struct class  *dts_led_class;
static struct device *dts_led_device;

struct led_resource {
    struct device_node *device_node;

    /* ioremap映射的IO内存对应的虚拟地址 */
    unsigned int __iomem *va_ccm_ccgrx;
    unsigned int __iomem *va_iomuxc_mux;
    unsigned int __iomem *va_iomux_pad;
    unsigned int __iomem *va_dr;
    unsigned int __iomem *va_gdir;

    unsigned int led_pin; /* LED引脚 */
    unsigned int clock_offset; /* 时钟偏移地址，相对于CCM_CCGRx */
};

enum led_ctr {
    LED_KEEP_OFF = 0,
    LED_KEEP_ON,
    LED_KEEP_SWICTH,
    LED_MOD_TIMER_INTERVAL,
};

struct dts_led_chrdev {
    struct cdev         dev;
    struct led_resource led_res[DEV_CNT];

    spinlock_t        spinlock;
    struct timer_list timer;
    enum led_ctr      state;
    unsigned long     timer_interval; /* jiffies */
};

static struct dts_led_chrdev g_led_cdev; /* 用一个 /dev/dts_led_pdev 字符设备控制三个 LED 灯 */

int dts_led_pdrv_open(struct inode *inode, struct file *filp)
{
    struct dts_led_chrdev *led_cdev = container_of(inode->i_cdev, struct dts_led_chrdev, dev);

    filp->private_data = led_cdev;

    return 0;
}

int dts_led_pdrv_release(struct inode *inode, struct file *filp)
{
    // struct dts_led_chrdev *led_cdev = filp->private_data;

    return 0;
}

ssize_t dts_led_pdrv_read(struct file *filp, char __user *buf, size_t count, loff_t *ppos)
{
    // struct dts_led_chrdev *led_cdev = filp->private_data;

    return count;
}

ssize_t dts_led_pdrv_write(struct file *filp, const char __user *buf, size_t count, loff_t *ppos)
{
    struct dts_led_chrdev *led_cdev = filp->private_data;
    struct led_resource   *led_res;
    char                   input[32] = { 0 };
    unsigned long          flags, cmd, interval = jiffies_to_msecs(led_cdev->timer_interval);
    uint32_t               reg_val;
    int                    ret, i;
    ssize_t                write_count;

    write_count = min(count, sizeof(input) - 1);

    if (copy_from_user(input, buf, write_count)) {
        printk(KERN_ERR "dts_led_pdrv: copy_from_user failed\n");
        return -EFAULT;
    }

    if (sscanf(input, "%lu", &cmd) < 1) {
        printk(KERN_ERR "dts_led_pdrv: sscanf failed\n");
        return -EINVAL;
    }

    spin_lock_irqsave(&led_cdev->spinlock, flags);

    switch (cmd) {
    case LED_KEEP_OFF:
        for (i = 0; i < DEV_CNT; i++) {
            led_res = &led_cdev->led_res[i];

            reg_val = readl(led_res->va_dr);
            rmb();

            reg_val |= (0x1 << led_res->led_pin);

            writel(reg_val, led_res->va_dr);
            wmb();
        }
        led_cdev->state = LED_KEEP_OFF;
        /* 也可以在这里调用 del_timer_sync 删除定时器（但不能多次删除、添加定时器后方可删除） */
        break;
    case LED_KEEP_ON:
        for (i = 0; i < DEV_CNT; i++) {
            led_res = &led_cdev->led_res[i];

            reg_val = readl(led_res->va_dr);
            rmb();

            reg_val &= ~(0x1 << led_res->led_pin);

            writel(reg_val, led_res->va_dr);
            wmb();
        }
        led_cdev->state = LED_KEEP_ON;
        /* 也可以在这里调用 del_timer_sync 删除定时器（但不能多次删除、添加定时器后方可删除） */
        break;
    case LED_KEEP_SWICTH:
        ret = mod_timer(&led_cdev->timer, jiffies + led_cdev->timer_interval);
        led_cdev->state = LED_KEEP_SWICTH;
        printk(KERN_DEBUG "dts_led_pdrv: mod_timer called, timer state is %s\n", ret ? "active" : "inactive");
        break;
    case LED_MOD_TIMER_INTERVAL:
        if (sscanf(input, "%lu %lu", &cmd, &interval) == 2 && interval > 0) {
            led_cdev->timer_interval = msecs_to_jiffies(interval);
            ret = mod_timer(&led_cdev->timer, jiffies + led_cdev->timer_interval);
            led_cdev->state = LED_KEEP_SWICTH; /* 行为定义：改变状态为闪烁 */
            printk(KERN_DEBUG "dts_led_pdrv: mod_timer called, timer state is %s\n", ret ? "active" : "inactive");
        } else {
            printk(KERN_ERR "dts_led_pdrv: invalid interval value\n");
        }
        break;
    default:
        printk(KERN_ERR "dts_led_pdrv: read a invalid command word %lu\n", cmd);
        spin_unlock_irqrestore(&led_cdev->spinlock, flags);
        return -EINVAL;
    }

    printk(KERN_DEBUG "dts_led_pdrv: read a command word %lu, timer interval=%lums\n", cmd, interval);

    spin_unlock_irqrestore(&led_cdev->spinlock, flags);

    *ppos += write_count;

    return write_count;
}

struct file_operations dts_led_chrdev_fops = {
    .owner = THIS_MODULE,
    .open = dts_led_pdrv_open,
    .release = dts_led_pdrv_release,
    .read = dts_led_pdrv_read,
    .write = dts_led_pdrv_write,
};

/*
 * 总线对设备树和驱动匹配成功后，调用 probe 函数——完成硬件的初始化工作
 * 目前该代码在 insmod rmmod insmod，即卸载后第二次安装时有如下报错：
 * OF: ERROR: Bad of_node_put() on /rgb_led
 */
int dts_led_pdrv_probe(struct platform_device *pdev)
{
    struct dts_led_chrdev *led_cdev = &g_led_cdev;
    struct led_resource   *led_res;
    struct device_node    *rgb_led_device_node;
    const char            *device_node_names[] = { "rgb_led_red", "rgb_led_green", "rgb_led_blue" };
    uint32_t               value;
    int                    ret, i;
    volatile uint32_t      reg_val;

    printk(KERN_INFO "dts_led_pdrv: device and driver match success\n");

    /********** 第一步：提取平台设备提供的硬件资源 **********/
    rgb_led_device_node = pdev->dev.of_node;

    for (i = 0; i < DEV_CNT; i++) {
        led_res = &led_cdev->led_res[i];

        led_res->device_node = of_find_node_by_name(rgb_led_device_node, device_node_names[i]);
        if (!led_res->device_node) {
            printk(KERN_ERR "dts_led_pdrv: get %s device node failed\n", device_node_names[i]);
            ret = -ENOENT;
            goto err_find_node;
        }

        ret = of_property_read_u32(led_res->device_node, "led_pin", &value);
        if (ret != 0) {
            printk(KERN_ERR "dts_led_pdrv: get led_pin property failed\n");
            goto err_find_node;
        }
        led_res->led_pin = value;

        ret = of_property_read_u32(led_res->device_node, "clock_offset", &value);
        if (ret != 0) {
            printk(KERN_ERR "dts_led_pdrv: get clock_offset property failed\n");
            goto err_find_node;
        }
        led_res->clock_offset = value;

        /*
         * 将设备树中的硬件资源拿过来，并映射（索引对应着不同的寄存器地址，要与设备树中保持一致）
         * 因为有些资源（如 CCM_CCGRX 寄存器）已经被其他设备树节点使用，就不能再使用 devm_of_iomap 接口，
         * 因为它会检查资源是否已经被其他设备树占用——占用则会报错；而 of_iomap 可以使用，因为它不检查占用
         * 可以通过 /proc/iomem 文件查看某一个寄存器是否已经被占用。
         */
        led_res->va_ccm_ccgrx = of_iomap(led_res->device_node, 0);
        led_res->va_iomuxc_mux = of_iomap(led_res->device_node, 1);
        led_res->va_iomux_pad = of_iomap(led_res->device_node, 2);
        led_res->va_dr = of_iomap(led_res->device_node, 3);
        led_res->va_gdir = of_iomap(led_res->device_node, 4);

        if (!led_res->va_ccm_ccgrx || !led_res->va_iomuxc_mux || !led_res->va_iomux_pad || !led_res->va_dr || !led_res->va_gdir) {
            printk(KERN_ERR "dts_led_pdrv: of_iomap failed\n");
            ret = -ENOMEM;
            goto err_iomap;
        }
#if 0
        led_res->va_dr = devm_of_iomap(&pdev->dev, led_res->device_node, 3, NULL);
        if (IS_ERR(led_res->va_dr)) {
            printk(KERN_ERR "dts_led_pdrv: devm_of_iomap va_dr failed, ret = %ld\n",
                PTR_ERR(led_res->va_dr));
            ret = PTR_ERR(led_res->va_dr);
            goto err_iomap;
        }

        led_res->va_gdir = devm_of_iomap(&pdev->dev, led_res->device_node, 4, NULL);
        if (IS_ERR(led_res->va_gdir)) {
            printk(KERN_ERR "dts_led_pdrv: devm_of_iomap va_gdir failed, ret = %ld\n",
                PTR_ERR(led_res->va_gdir));
            ret = PTR_ERR(led_res->va_gdir);
            goto err_iomap;
        }
#endif
    }

    /********** 第二步：硬件初始化 **********/
    for (i = 0; i < DEV_CNT; i++) {
        led_res = &led_cdev->led_res[i];

        /* 使能GPIO时钟：先去使能、再使能 */
        reg_val = readl(led_res->va_ccm_ccgrx);
        reg_val &= ~(0x3 << led_res->clock_offset);
        reg_val |= (0x3 << led_res->clock_offset);
        writel(reg_val, led_res->va_ccm_ccgrx);
        wmb();

        /* Select mux mode: ALT5 mux port: gpio */
        writel(0x5, led_res->va_iomuxc_mux);
        wmb();

        /* 设置引脚属性: 这里设置了驱动强度、速率为低速50MHz、使能开漏、使能22K电阻的上拉、使能滞后 */
        writel(0x1F838, led_res->va_iomux_pad); /* 0001 1111 1000 0011 1000 */
        wmb();

        /* 将对应引脚设置为输出模式，不改变其它引脚 */
        reg_val = readl(led_res->va_gdir);
        rmb();
        reg_val &= ~(0x1 << led_res->led_pin);
        reg_val |= (0x1 << led_res->led_pin);
        writel(reg_val, led_res->va_gdir);
        wmb();

        /* 将对应引脚初始化为高电平，即灯灭 */
        reg_val = readl(led_res->va_dr);
        rmb();
        reg_val |= (0x1 << led_res->led_pin);
        writel(reg_val, led_res->va_dr);
        wmb();
    }

    /********** 第三步：注册字符设备，用一个字符设备控制三个 LED 灯 **********/
    ret = alloc_chrdev_region(&devno, 0, 1, DEV_NAME);
    if (ret != 0) {
        printk(KERN_ERR "dts_led_pdrv: alloc_chrdev_region failed, ret=%d\n", ret);
        goto err_alloc_cdev;
    }

    cdev_init(&led_cdev->dev, &dts_led_chrdev_fops);
    led_cdev->dev.owner = THIS_MODULE;
    ret = cdev_add(&led_cdev->dev, devno, 1);
    if (ret != 0) {
        printk(KERN_ERR "dts_led_pdrv: cdev_add failed, ret=%d\n", ret);
        goto err_cdev_add;
    }

    /********** 第四步：创建字符类和设备 **********/

    dts_led_class = class_create(THIS_MODULE, DEV_NAME);
    if (!dts_led_class) {
        printk(KERN_ERR "dts_led_pdrv: class_create failed\n");
        ret = -ENOMEM;
        goto err_cls_create;
    }

    dts_led_device = device_create(dts_led_class, NULL, devno, NULL, DEV_NAME);
    if (!dts_led_device) {
        printk(KERN_ERR "dts_led_pdrv: device_create failed\n");
        ret = -ENOMEM;
        goto err_dev_create;
    }

    /* 设置平台驱动的私有数据 */
    platform_set_drvdata(pdev, led_cdev);

    /* 检查初始化中是否配置的默认闪烁 */
    if (led_cdev->state == LED_KEEP_SWICTH && led_cdev->timer_interval > 0)
        mod_timer(&led_cdev->timer, jiffies + led_cdev->timer_interval);

    printk(KERN_INFO "dts_led_pdrv: drv probe success\n");

    return 0;

err_dev_create:
    class_destroy(dts_led_class);

err_cls_create:
    cdev_del(&led_cdev->dev);

err_cdev_add:
    unregister_chrdev_region(devno, 1);

err_alloc_cdev:

err_iomap:
    for (i = 0; i < DEV_CNT; i++) {
        led_res = &led_cdev->led_res[i];

        if (led_res->va_ccm_ccgrx) {
            iounmap(led_res->va_ccm_ccgrx);
            led_res->va_ccm_ccgrx = NULL;
        }
        if (led_res->va_iomuxc_mux) {
            iounmap(led_res->va_iomuxc_mux);
            led_res->va_iomuxc_mux = NULL;
        }
        if (led_res->va_iomux_pad) {
            iounmap(led_res->va_iomux_pad);
            led_res->va_iomux_pad = NULL;
        }
        if (led_res->va_dr) {
            iounmap(led_res->va_dr);
            led_res->va_dr = NULL;
        }
        if (led_res->va_gdir) {
            iounmap(led_res->va_gdir);
            led_res->va_gdir = NULL;
        }
    }

err_find_node:
    /* 释放已获取的设备节点 */
    for (i = 0; i < DEV_CNT; i++) {
        led_res = &led_cdev->led_res[i];
        if (led_res->device_node) {
            of_node_put(led_res->device_node);
            led_res->device_node = NULL;
        }
    }

    return ret;
}

int dts_led_pdrv_remove(struct platform_device *pdev)
{
    struct dts_led_chrdev *led_cdev = platform_get_drvdata(pdev);
    struct led_resource   *led_res;
    int                    ret, i;

    ret = del_timer_sync(&led_cdev->timer);
    if (!ret) {
        printk(KERN_ERR "dts_led_pdrv: del_timer_sync failed, ret=%d\n", ret);
    }

    device_destroy(dts_led_class, devno);
    class_destroy(dts_led_class);
    cdev_del(&led_cdev->dev);
    unregister_chrdev_region(devno, 1);

    for (i = 0; i < DEV_CNT; i++) {
        led_res = &led_cdev->led_res[i];
        if (led_res->va_ccm_ccgrx) {
            iounmap(led_res->va_ccm_ccgrx);
            led_res->va_ccm_ccgrx = NULL;
        }
        if (led_res->va_iomuxc_mux) {
            iounmap(led_res->va_iomuxc_mux);
            led_res->va_iomuxc_mux = NULL;
        }
        if (led_res->va_iomux_pad) {
            iounmap(led_res->va_iomux_pad);
            led_res->va_iomux_pad = NULL;
        }
        if (led_res->va_dr) {
            iounmap(led_res->va_dr);
            led_res->va_dr = NULL;
        }
        if (led_res->va_gdir) {
            iounmap(led_res->va_gdir);
            led_res->va_gdir = NULL;
        }
    }

    for (i = 0; i < DEV_CNT; i++) {
        led_res = &led_cdev->led_res[i];
        of_node_put(led_res->device_node);
        led_res->device_node = NULL;
    }

    printk(KERN_INFO "dts_led_pdrv: drv remove success\n");

    return 0;
}

static struct of_device_id dts_led_of_match[] = {
    { .compatible = "fire,rgb-led" }, /* 要与设备树节点提供的一样 */
    { } /* 必须有哨兵，原因见总线的platform_match函数中的of_driver_match_device函数内的__of_match_node函数 */
};

static struct platform_driver dts_led_pdrv = {
    .driver = {
        .name = "dts_led_pdrv",
        .owner = THIS_MODULE,
        .of_match_table = dts_led_of_match, /* 指定平台驱动匹配的设备树节点 */
    },
    .probe = dts_led_pdrv_probe, /* 先执行init函数，再执行prob函数 */
    .remove = dts_led_pdrv_remove,
};

void dts_led_timer_cb(struct timer_list *t)
{
    struct dts_led_chrdev *led_cdev = from_timer(led_cdev, t, timer);
    struct led_resource   *led_res;
    unsigned long          flags;
    uint32_t               reg_val;
    int                    i;

    spin_lock_irqsave(&led_cdev->spinlock, flags);

    /* 翻转 LED 电平 */
    if (led_cdev->state == LED_KEEP_SWICTH) {
        for (i = 0; i < DEV_CNT; i++) {
            led_res = &led_cdev->led_res[i];
            reg_val = readl(led_res->va_dr);
            rmb();
            reg_val ^= (0x1 << led_res->led_pin);
            writel(reg_val, led_res->va_dr);
            wmb();
        }
    }

    /*
     * 进入回调前，定时器是激活状态；进入回调后，定时器已经是非激活状态！
     * 如果在回调中调用 mod_timer 重启定时器，会返回 0（因为定时器未激活）
     */
    mod_timer(&led_cdev->timer, jiffies + led_cdev->timer_interval);

    spin_unlock_irqrestore(&led_cdev->spinlock, flags);
}

static int __init dts_led_pdrv_init(void)
{
    struct dts_led_chrdev *led_cdev = &g_led_cdev;
    int                    ret;

    printk(KERN_INFO "dts_led_pdrv: init start\n");

    memset(led_cdev->led_res, 0, sizeof(struct led_resource) * DEV_CNT);
    spin_lock_init(&led_cdev->spinlock);
    led_cdev->state = LED_KEEP_OFF; /* 安装驱动后默认灯灭 */
    led_cdev->timer_interval = HZ; /* msecs_to_jiffies(1000) */
    timer_setup(&led_cdev->timer, dts_led_timer_cb, 0);

    printk(KERN_INFO "dts_led_pdrv: state %d, timer interval %u jiffies, 1s=%lu jiffies\n",
        led_cdev->state, HZ, msecs_to_jiffies(1000));

    ret = platform_driver_register(&dts_led_pdrv);
    if (ret != 0) {
        printk(KERN_ERR "dts_led_pdrv: platform_driver_register failed\n");
        return ret;
    }

    printk(KERN_INFO "dts_led_pdrv: init done\n");

    return 0;
}

static void __exit dts_led_pdrv_exit(void)
{
    platform_driver_unregister(&dts_led_pdrv);

    printk(KERN_INFO "dts_led_pdrv: exit done\n");
}

module_init(dts_led_pdrv_init);
module_exit(dts_led_pdrv_exit);

MODULE_AUTHOR("Learner Aha");
MODULE_LICENSE("Dual BSD/GPL");
