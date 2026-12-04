#include <linux/init.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/version.h>

#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/mod_devicetable.h>
#include <linux/platform_device.h>
#include <linux/sysfs.h>
#include <linux/uaccess.h>

#define DEV_NAME "led_pdev"
#define DEV_CNT (3)
#define DEV_MAJOR (243)

static struct class *led_pdrv_class = NULL;

struct led_chrdev {
    struct cdev dev;

    /* ioremap映射的IO内存对应的虚拟地址 */
    unsigned int __iomem *va_dr;
    unsigned int __iomem *va_gdir;
    unsigned int __iomem *va_iomuxc_mux;
    unsigned int __iomem *va_ccm_ccgrx;
    unsigned int __iomem *va_iomux_pad;

    unsigned int led_pin; /* LED引脚 */
    unsigned int clock_offset; /* 时钟偏移地址，相对于CCM_CCGRx */
};

static int led_chrdev_open(struct inode *inode, struct file *filp)
{
    struct led_chrdev    *led_cdev = container_of(inode->i_cdev, struct led_chrdev, dev);
    volatile unsigned int val;

    filp->private_data = led_cdev;

    /* 使能GPIO时钟：先去使能、再使能 */
    val = ioread32(led_cdev->va_ccm_ccgrx);
    val &= ~(0x3 << led_cdev->clock_offset);
    val |= (0x3 << led_cdev->clock_offset);
    iowrite32(val, led_cdev->va_ccm_ccgrx);
    wmb();

    /* Select mux mode: ALT5 mux port: GPIO1_IO04 of instance: gpio1 */
    iowrite32(0x5, led_cdev->va_iomuxc_mux);
    wmb();

    /* 设置引脚属性: 这里设置了驱动强度、速率为低速50MHz、使能开漏、使能22K电阻的上拉、使能滞后 */
    iowrite32(0x1F838, led_cdev->va_iomux_pad); /* 0001 1111 1000 0011 1000 */
    wmb();

    /* 将对应引脚设置为输出模式，不改变其它引脚 */
    val = ioread32(led_cdev->va_gdir);
    rmb();
    val &= ~(0x1 << led_cdev->led_pin);
    val |= (0x1 << led_cdev->led_pin);
    iowrite32(val, led_cdev->va_gdir);
    wmb();

    /* 将对应引脚初始化为高电平，即灯灭 */
    val = ioread32(led_cdev->va_dr);
    rmb();
    val |= (0x1 << led_cdev->led_pin);
    iowrite32(val, led_cdev->va_dr);
    wmb();

    printk(KERN_INFO "led_pdrv: open chrdev dev major=%d, minor=%d",
        MAJOR(led_cdev->dev.dev), MINOR(led_cdev->dev.dev));

    return 0;
}

int led_chrdev_release(struct inode *inode, struct file *filp)
{
    // struct led_chrdev *led_cdev = container_of(inode->i_cdev, struct led_chrdev, dev);

    return 0;
}

ssize_t led_chrdev_read(struct file *filp, char __user *buf, size_t count, loff_t *ppos)
{
    // struct led_chrdev *led_cdev = filp->private_data;

    return count;
}

ssize_t led_chrdev_write(struct file *filp, const char __user *buf, size_t count, loff_t *ppos)
{
    struct led_chrdev *led_cdev = filp->private_data;
    unsigned long      val, cmd;
    int                ret;

    ret = kstrtoul_from_user(buf, count, 10, &cmd); /* get_user */
    if (ret < 0) {
        printk(KERN_ERR "led_pdrv: kstrtoul_from_user failed, ret = %d\n", ret);
        return ret;
    }

    printk(KERN_DEBUG "led_pdrv: read a command word %lu\n", cmd);

    /* 根据用户的命令将灯点亮或熄灭 */
    val = ioread32(led_cdev->va_dr);
    rmb();
    if (cmd == 0)
        val &= ~(0x1 << led_cdev->led_pin);
    else
        val |= (0x1 << led_cdev->led_pin);

    iowrite32(val, led_cdev->va_dr);
    wmb();

    *ppos += count;

    return count;
}

static struct file_operations led_chrdev_fops = {
    .owner = THIS_MODULE,
    .open = led_chrdev_open,
    .release = led_chrdev_release,
    .read = led_chrdev_read,
    .write = led_chrdev_write,
};

/*
 * 总线对设备和驱动匹配成功后，调用probe函数——完成硬件的初始化工作
 */
int led_pdrv_probe(struct platform_device *pdev)
{
    struct led_chrdev **led_cdev;
    unsigned int       *led_hwinfo;

    struct resource *mem_dr[DEV_CNT];
    struct resource *mem_gdir[DEV_CNT];
    struct resource *mem_iomuxc_mux[DEV_CNT];
    struct resource *mem_ccm_ccgrx[DEV_CNT];
    struct resource *mem_iomuxc_pad[DEV_CNT];

    dev_t cur_devno;
    int   ret, i;

    /********** 第一步：提取平台设备提供的硬件资源 **********/

    led_cdev = devm_kzalloc(&pdev->dev, sizeof(struct led_chrdev *) * DEV_CNT, GFP_KERNEL); /* devm_开始的函数，申请失败和模块退出时可以由内核自动清理，无需手动清理 */
    if (!led_cdev) {
        printk(KERN_ERR "led_pdrv: devm_kzalloc failed\n");
        return -ENOMEM;
    }

    for (i = 0; i < DEV_CNT; i++) {
        led_cdev[i] = devm_kzalloc(&pdev->dev, sizeof(struct led_chrdev), GFP_KERNEL);
        if (!led_cdev[i]) {
            printk(KERN_ERR "led_pdrv: devm_kzalloc failed\n");
            return -ENOMEM;
        }
    }

    led_hwinfo = devm_kzalloc(&pdev->dev, sizeof(unsigned int) * 2 * DEV_CNT, GFP_KERNEL);
    if (!led_hwinfo) {
        printk(KERN_ERR "led_pdrv: devm_kzalloc failed\n");
        return -ENOMEM;
    }

    /* 将设备中的私有数据拿过来 */
    led_hwinfo = dev_get_platdata(&pdev->dev);
    for (i = 0; i < DEV_CNT; i++) {
        led_cdev[i]->led_pin = led_hwinfo[0 + 2 * i];
        led_cdev[i]->clock_offset = led_hwinfo[1 + 2 * i];
    }

    /* 将设备中的硬件资源拿过来 */
    for (i = 0; i < DEV_CNT; i++) {
        mem_dr[i] = platform_get_resource(pdev, IORESOURCE_MEM, 0 + 5 * i);
        mem_gdir[i] = platform_get_resource(pdev, IORESOURCE_MEM, 1 + 5 * i);
        mem_iomuxc_mux[i] = platform_get_resource(pdev, IORESOURCE_MEM, 2 + 5 * i);
        mem_ccm_ccgrx[i] = platform_get_resource(pdev, IORESOURCE_MEM, 3 + 5 * i);
        mem_iomuxc_pad[i] = platform_get_resource(pdev, IORESOURCE_MEM, 4 + 5 * i);

        if (!mem_dr[i] || !mem_gdir[i] || !mem_iomuxc_mux[i] || !mem_ccm_ccgrx[i] || !mem_iomuxc_pad[i]) {
            printk(KERN_ERR "led_pdrv: platform_get_resource failed, i = %d\n", i);
            return -ENOENT;
        }

        led_cdev[i]->va_dr = devm_ioremap(&pdev->dev, mem_dr[i]->start, resource_size(mem_dr[i]));
        led_cdev[i]->va_gdir = devm_ioremap(&pdev->dev, mem_gdir[i]->start, resource_size(mem_gdir[i]));
        led_cdev[i]->va_iomuxc_mux = devm_ioremap(&pdev->dev, mem_iomuxc_mux[i]->start, resource_size(mem_iomuxc_mux[i]));
        led_cdev[i]->va_ccm_ccgrx = devm_ioremap(&pdev->dev, mem_ccm_ccgrx[i]->start, resource_size(mem_ccm_ccgrx[i]));
        led_cdev[i]->va_iomux_pad = devm_ioremap(&pdev->dev, mem_iomuxc_pad[i]->start, resource_size(mem_iomuxc_pad[i]));

        if (!led_cdev[i]->va_dr || !led_cdev[i]->va_gdir || !led_cdev[i]->va_iomuxc_mux || !led_cdev[i]->va_ccm_ccgrx || !led_cdev[i]->va_iomux_pad) {
            printk(KERN_ERR "led_pdrv: devm_ioremap failed, i = %d\n", i);
            return -ENOMEM;
        }
    }

    /********** 第二步：注册字符设备 **********/

    cur_devno = MKDEV(DEV_MAJOR, pdev->id);

    ret = register_chrdev_region(cur_devno, DEV_CNT, "led_cdev");
    if (ret != 0) {
        printk(KERN_ERR "led_pdrv: register_chrdev_region failed, ret=%d\n", ret);
        return ret;
    }

    for (i = 0; i < DEV_CNT; i++) {
        cdev_init(&led_cdev[i]->dev, &led_chrdev_fops);
        led_cdev[i]->dev.owner = THIS_MODULE;
        ret = cdev_add(&led_cdev[i]->dev, cur_devno + i, 1);

        if (ret != 0) {
            printk(KERN_ERR "led_pdrv: cdev_add failed, ret=%d\n", ret);
            goto err_cdev_add;
        }
    }

    for (i = 0; i < DEV_CNT; i++) {
        if (!device_create(led_pdrv_class, NULL, cur_devno + i, NULL, DEV_NAME "%d", pdev->id + i)) {
            printk(KERN_ERR "led_pdrv: device_create failed\n");
            ret = -ENOMEM;
            goto err_dev_create;
        }
    }

    /* 设置平台驱动的私有数据 */
    platform_set_drvdata(pdev, led_cdev);

    printk(KERN_INFO "led_pdrv: drv probe success\n");

    return 0;

err_dev_create:
    while (--i >= 0) {
        device_destroy(led_pdrv_class, cur_devno + i);
    }
    i = DEV_CNT; /* 更新它 */

err_cdev_add:
    while (--i >= 0) {
        cdev_del(&led_cdev[i]->dev);
    }
    unregister_chrdev_region(cur_devno, DEV_CNT);

    return ret;
}

int led_pdrv_remove(struct platform_device *pdev)
{
    struct led_chrdev **led_cdev = platform_get_drvdata(pdev);
    dev_t               cur_devno = MKDEV(DEV_MAJOR, pdev->id);
    int                 i;

    for (i = 0; i < DEV_CNT; i++) {
        cdev_del(&led_cdev[i]->dev);
        device_destroy(led_pdrv_class, cur_devno + i);
    }
    unregister_chrdev_region(cur_devno, DEV_CNT);

    return 0;
}

/*
 * 定义平台设备ID表，说明驱动支持哪些设备。
 * 它是平台总线的.match回调函数用于平台设备与驱动匹配的第三优先级匹配规则
 */
static struct platform_device_id led_pdev_ids[] = {
    { .name = "led_pdev" }, /* 名称要与平台设备@led_pdev提供的名称一样 */
    {} /* 必须有哨兵，原因见总线的platform_match函数中的platform_match_id函数 */
};

/* 让驱动程序公开其平台设备ID表，供内核匹配使用 */
MODULE_DEVICE_TABLE(platform, led_pdev_ids);

static struct platform_driver led_pdrv = {
    .driver = {
        .name = "led_pdrv",
    },
    .id_table = led_pdev_ids,
    .probe = led_pdrv_probe, /* 先执行init函数，再执行prob函数 */
    .remove = led_pdrv_remove,
};

static int __init led_pdrv_init(void)
{
    int ret;

    printk(KERN_INFO "led_pdrv: init start\n");

    led_pdrv_class = class_create(THIS_MODULE, "led_chrdev");
    if (!led_pdrv_class) {
        printk(KERN_ERR "led_pdrv: class_create failed\n");
        return -ENOMEM;
    }

    /*
     * platform_driver_register是一个同步函数，在平台驱动注册过程中，会对所有平台设备进行匹配。
     * 如果设备匹配成功，它会在返回前完成probe函数的执行。
     *
     * 所以，在可以匹配时，看到的打印顺序是：
     *      [ 1083.871026] led_pdrv: init start
     *      [ 1083.887554] led_pdrv: drv probe success
     *      [ 1083.904106] led_pdrv: init done
     */
    ret = platform_driver_register(&led_pdrv);
    if (ret != 0) {
        printk(KERN_ERR "led_pdrv: platform_driver_register failed\n");
        goto err_pdrv_register;
    }

    printk(KERN_INFO "led_pdrv: init done\n");

    return 0;

err_pdrv_register:
    class_destroy(led_pdrv_class);

    return ret;
}

static void __exit led_pdrv_exit(void)
{
    platform_driver_unregister(&led_pdrv);
    class_destroy(led_pdrv_class);

    printk(KERN_INFO "led_pdrv: exit done\n");
}

module_init(led_pdrv_init);
module_exit(led_pdrv_exit);

MODULE_AUTHOR("Learner Aha");
MODULE_LICENSE("Dual BSD/GPL");
