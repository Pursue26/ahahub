#include <linux/init.h>
#include <linux/module.h>
#include <linux/moduleparam.h>

#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/slab.h>
#include <linux/sysfs.h>
#include <linux/uaccess.h>
#include <linux/version.h>

#include "imx6ull_reg.h"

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

#define DEV_NAME "led_chrdev"
#define DEV_CNT (3)

struct led_chrdev {
    struct cdev dev; /* 继承它的特性 */

    /* IO内存的物理地址 */
    unsigned long pa_dr; /* 对应GPIOx_DR寄存器 */
    unsigned long pa_gdir; /* 对应GPIOx_GDIR寄存器 */
    unsigned long pa_iomuxc_mux; /* 对应IOMUXC_SW_MUX_CTL_PAD_...寄存器 */
    unsigned long pa_ccm_ccgrx; /* 对应CCM_CCGR(x)寄存器 */
    unsigned long pa_iomux_pad; /* 对应IOMUXC_SW_PAD_CTL_PAD_...寄存器 */

    /* ioremap映射的IO内存对应的虚拟地址 */
    unsigned int __iomem *va_dr;
    unsigned int __iomem *va_gdir;
    unsigned int __iomem *va_iomuxc_mux;
    unsigned int __iomem *va_ccm_ccgrx;
    unsigned int __iomem *va_iomux_pad;

    unsigned int led_pin; /* LED引脚 */
    unsigned int clock_offset; /* 时钟偏移地址，相对于CCM_CCGRx */
};

static dev_t         devno;
static struct class *led_chrdev_class = NULL;

static struct led_chrdev led_cdev[] = {
    /* Pin83 - GPIO1_IO04 */
    {
        .pa_dr = GPIO1_DR,
        .pa_gdir = GPIO1_GDIR,
        .pa_iomuxc_mux = IOMUXC_SW_MUX_CTL_PAD_GPIO1_IO(4),
        .pa_ccm_ccgrx = CCM_CCGR(1),
        .pa_iomux_pad = IOMUXC_SW_PAD_CTL_PAD_GPIO1_IO(4),
        .led_pin = 4, /* 该GPIO的引脚4（从0开始）*/
        .clock_offset = 26 /* CCM_CCGR(1)的bit26-27控制着GPIO1的时钟 */ },
    /* Pin49 - GPIO4_IO20 */
    {
        .pa_dr = GPIO4_DR,
        .pa_gdir = GPIO4_GDIR,
        .pa_iomuxc_mux = IOMUXC_SW_MUX_CTL_PAD_CSI_HSYNC,
        .pa_ccm_ccgrx = CCM_CCGR(3),
        .pa_iomux_pad = IOMUXC_SW_PAD_CTL_PAD_CSI_HSYNC,
        .led_pin = 20, /* 该GPIO的引脚20（从0开始）*/
        .clock_offset = 12 /* CCM_CCGR(3)的bit12-13控制着GPIO4的时钟 */ },
    /* Pin50 - GPIO4_IO19 */
    {
        .pa_dr = GPIO4_DR,
        .pa_gdir = GPIO4_GDIR,
        .pa_iomuxc_mux = IOMUXC_SW_MUX_CTL_PAD_CSI_VSYNC,
        .pa_ccm_ccgrx = CCM_CCGR(3),
        .pa_iomux_pad = IOMUXC_SW_PAD_CTL_PAD_CSI_VSYNC,
        .led_pin = 19, /* 该GPIO的引脚19（从0开始）*/
        .clock_offset = 12 /* CCM_CCGR(3)的bit12-13控制着GPIO4的时钟 */ },
};

static int led_chrdev_open(struct inode *inode, struct file *filp)
{
    struct led_chrdev    *led_cdev = container_of(inode->i_cdev, struct led_chrdev, dev);
    volatile unsigned int val;

    filp->private_data = led_cdev;

    /*
     * You must call request_mem_region() before ioremap() to claim the region.
     * 如果没有request_mem_region时：
     *      另一个驱动可能已经映射了同一段物理地址，你会完全不知情，导致两个驱动互相干扰。
     *      例如，两个驱动都认为自己独占led_cdev->pa_dr，驱动A写数据，驱动B的控制寄存器被意外修改
     *      结果，硬件行为异常、甚至系统崩溃
     *
     * request_mem_region 会在内核的I/O内存注册表（/proc/iomem）中记录
     */

    led_cdev->va_dr = ioremap(led_cdev->pa_dr, 4);
    led_cdev->va_gdir = ioremap(led_cdev->pa_gdir, 4);
    led_cdev->va_iomuxc_mux = ioremap(led_cdev->pa_iomuxc_mux, 4);
    led_cdev->va_ccm_ccgrx = ioremap(led_cdev->pa_ccm_ccgrx, 4);
    led_cdev->va_iomux_pad = ioremap(led_cdev->pa_iomux_pad, 4);

    /* assert all ioremap success */
    if (!led_cdev->va_dr || !led_cdev->va_gdir || !led_cdev->va_iomuxc_mux || !led_cdev->va_ccm_ccgrx || !led_cdev->va_iomux_pad) {
        printk(KERN_ERR "%s: ioremap failed\n", DEV_NAME);
        goto err_ioremap;
    }

    /* 使能GPIO时钟：先去使能、再使能 */
    val = ioread32(led_cdev->va_ccm_ccgrx);
    val &= ~(0x3 << led_cdev->clock_offset);
    val |= (0x3 << led_cdev->clock_offset);
    iowrite32(val, led_cdev->va_ccm_ccgrx);
    wmb();

    /* Select mux mode: ALT5 mux port: gpio */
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

    printk(KERN_INFO "%s: open chrdev dev major=%d, minor=%d",
        DEV_NAME, MAJOR(led_cdev->dev.dev), MINOR(led_cdev->dev.dev));

    return 0;

err_ioremap:
    if (led_cdev->va_dr) {
        iounmap(led_cdev->va_dr);
        led_cdev->va_dr = NULL;
    }
    if (led_cdev->va_gdir) {
        iounmap(led_cdev->va_gdir);
        led_cdev->va_gdir = NULL;
    }
    if (led_cdev->va_iomuxc_mux) {
        iounmap(led_cdev->va_iomuxc_mux);
        led_cdev->va_iomuxc_mux = NULL;
    }
    if (led_cdev->va_ccm_ccgrx) {
        iounmap(led_cdev->va_ccm_ccgrx);
        led_cdev->va_ccm_ccgrx = NULL;
    }
    if (led_cdev->va_iomux_pad) {
        iounmap(led_cdev->va_iomux_pad);
        led_cdev->va_iomux_pad = NULL;
    }

    return -1;
}

int led_chrdev_release(struct inode *inode, struct file *filp)
{
    struct led_chrdev *led_cdev = filp->private_data;

    iounmap(led_cdev->va_dr);
    iounmap(led_cdev->va_gdir);
    iounmap(led_cdev->va_iomuxc_mux);
    iounmap(led_cdev->va_ccm_ccgrx);
    iounmap(led_cdev->va_iomux_pad);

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
        printk(KERN_ERR "%s: kstrtoul_from_user failed, ret = %d\n", DEV_NAME, ret);
        return ret;
    }

    printk(KERN_DEBUG "%s: read a command word %lu\n", DEV_NAME, cmd);

    val = ioread32(led_cdev->va_dr);
    rmb();

    /* 根据用户的命令将灯点亮或熄灭 */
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

static int __init chardev_init(void)
{
    int   i, ret;
    dev_t cur_devno;

    ret = alloc_chrdev_region(&devno, 0, DEV_CNT, DEV_NAME);
    if (ret != 0) {
        printk(KERN_ERR "%s: alloc_chrdev_region failed\n", DEV_NAME);
        return -ENOMEM;
    }

    led_chrdev_class = class_create(THIS_MODULE, "led_chrdev");
    if (!led_chrdev_class) {
        printk(KERN_ERR "%s: class_create failed\n", DEV_NAME);
        ret = -ENOMEM;
        goto err_class_create;
    }

    for (i = 0; i < DEV_CNT; i++) {
        cdev_init(&led_cdev[i].dev, &led_chrdev_fops);
        led_cdev[i].dev.owner = THIS_MODULE;

        cur_devno = MKDEV(MAJOR(devno), MINOR(devno) + i);

        cdev_add(&led_cdev[i].dev, cur_devno, 1); /* TODO: 错误检查 */

        if (!device_create(led_chrdev_class, NULL, cur_devno, NULL, DEV_NAME "%d", i)) {
            printk(KERN_ERR "%s: device_create failed\n", DEV_NAME);
            ret = -ENOMEM;
            goto err_dev_create;
        }
    }

    printk(KERN_INFO "%s: init chrdev success, dev major=%d, minor=%d, count=%d",
        DEV_NAME, MAJOR(devno), MINOR(devno), DEV_CNT);

    return 0;

err_dev_create:
    while (--i >= 0) {
        cur_devno = MKDEV(MAJOR(devno), MINOR(devno) + i);
        device_destroy(led_chrdev_class, cur_devno);
        cdev_del(&led_cdev[i].dev);
    }
    class_destroy(led_chrdev_class);

err_class_create:
    unregister_chrdev_region(devno, DEV_CNT);

    return ret;
}

static void __exit chardev_exit(void)
{
    int   i;
    dev_t cur_devno;

    for (i = 0; i < DEV_CNT; i++) {
        cur_devno = MKDEV(MAJOR(devno), MINOR(devno) + i);
        cdev_del(&led_cdev[i].dev);
        device_destroy(led_chrdev_class, cur_devno);
    }

    class_destroy(led_chrdev_class);
    unregister_chrdev_region(devno, DEV_CNT);

    printk(KERN_INFO "%s: exit chrdev success, dev major=%d, minor=%d, count=%d",
        DEV_NAME, MAJOR(devno), MINOR(devno), DEV_CNT);
}

module_init(chardev_init);
module_exit(chardev_exit);

MODULE_AUTHOR("Learner Aha");
MODULE_LICENSE("Dual BSD/GPL");
