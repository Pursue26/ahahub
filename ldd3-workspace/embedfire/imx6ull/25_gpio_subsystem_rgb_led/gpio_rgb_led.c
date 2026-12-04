#include <linux/init.h>
#include <linux/module.h>
#include <linux/version.h>

#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/gpio.h>
#include <linux/io.h>
#include <linux/mod_devicetable.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_gpio.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/uaccess.h>

/*
 * 本次实验代码所配合使用的引脚：
 *   1. Mini板的CN4排针的Pin4：实际对应6ULL的Pin83 - GPIO1_IO04
 *   2. Mini板的CN3排针的Pin33：实际对应6ULL的Pin49 - GPIO4_IO20
 *   3. Mini板的CN3排针的Pin32：实际对应6ULL的Pin50 - GPIO4_IO19
 * 序号1~3中的三个引脚对应Mini开发板上的《用户LED模块》，分别是红、绿、蓝灯（实际可能都是蓝灯）；
 * 因此，本次实验可以不用单独飞线。但也可以同时飞线，了解引出的排针对应芯片的哪些引脚。
 *
 * 控制RGB灯的操作步骤（使用pinctrl子系统和GPIO子系统）：
 *   1. 使能GPIO时钟
 *   2. 设置引脚复用为GPIO
 *   3. 设置引脚属性（上下拉、速率、驱动能力）
 *   4. 控制GPIO引脚输出高低电平，从而控制灯的亮灭（低电平有效）
 * 
 * 配套设备树路径：25_gpio_subsystem_rgb_led/imx6ull-mmc-npi-gpio-subsystem.dts
 */

#define DEV_NAME "gpio_led_pdev"
#define DEV_CNT (3)

static dev_t devno;

static struct class  *gpio_led_class;
static struct device *gpio_led_device;

struct led_resource {
    unsigned int gpio_num;
};

struct gpio_led_chrdev {
    struct cdev         dev;
    struct led_resource led_res[DEV_CNT];
};

static struct gpio_led_chrdev g_led_cdev; /* 用一个 /dev/gpio_led_pdev 字符设备控制三个 LED 灯 */

int gpio_led_pdrv_open(struct inode *inode, struct file *filp)
{
    struct gpio_led_chrdev *led_cdev = container_of(inode->i_cdev, struct gpio_led_chrdev, dev);

    filp->private_data = led_cdev;

    return 0;
}

int gpio_led_pdrv_release(struct inode *inode, struct file *filp)
{
    // struct gpio_led_chrdev *led_cdev = filp->private_data;

    return 0;
}

ssize_t gpio_led_pdrv_read(struct file *filp, char __user *buf, size_t count, loff_t *ppos)
{
    // struct gpio_led_chrdev *led_cdev = filp->private_data;

    return count;
}

ssize_t gpio_led_pdrv_write(struct file *filp, const char __user *buf, size_t count, loff_t *ppos)
{
    struct gpio_led_chrdev *led_cdev = filp->private_data;
    struct led_resource    *led_res;
    unsigned long           cmd;
    int                     ret, i;

    ret = kstrtoul_from_user(buf, count, 10, &cmd);
    if (ret < 0) {
        printk(KERN_ERR "gpio_led_pdrv: kstrtoul_from_user failed, ret = %d\n", ret);
        return ret;
    }

    cmd &= 0x7; /* 只取低三位，分别控制三个 LED 的亮灭，亮时对应位为 1 */

    printk(KERN_DEBUG "gpio_led_pdrv: read a command word %lu\n", cmd);

    for (i = 0; i < DEV_CNT; i++) {
        led_res = &led_cdev->led_res[i];

        /* 根据用户的命令将灯点亮或熄灭 */
        if ((cmd & (0x1 << i)))
            gpio_direction_output(led_res->gpio_num, 0);
        else
            gpio_direction_output(led_res->gpio_num, 1);
    }

    *ppos += count;

    return count;
}

struct file_operations gpio_led_chrdev_fops = {
    .owner = THIS_MODULE,
    .open = gpio_led_pdrv_open,
    .release = gpio_led_pdrv_release,
    .read = gpio_led_pdrv_read,
    .write = gpio_led_pdrv_write,
};

/*
 * 总线对设备树和驱动匹配成功后，调用 probe 函数——完成硬件的初始化工作
 */
int gpio_led_pdrv_probe(struct platform_device *pdev)
{
    struct gpio_led_chrdev *led_cdev = &g_led_cdev;
    struct led_resource    *led_res;
    struct device_node     *rgb_led_device_node;
    const char             *device_node_names[] = { "red-gpios", "green-gpios", "blue-gpios" };
    int                     ret, i, j;

    printk(KERN_INFO "gpio_led_pdrv: device and driver match success\n");

    /********** 第一步：提取平台设备提供的硬件资源并初始化 **********/
    rgb_led_device_node = pdev->dev.of_node;

    for (i = 0; i < DEV_CNT; i++) {
        led_res = &led_cdev->led_res[i];

        led_res->gpio_num = of_get_named_gpio(rgb_led_device_node, device_node_names[i], 0);
        if (led_res->gpio_num < 0) {
            printk(KERN_ERR "gpio_led_pdrv: get the gpio number of %s failed\n", device_node_names[i]);
            ret = -ENOENT;
            goto err_get_gpio;
        }

        printk(KERN_INFO "gpio_led_pdrv: the gpio number of %s is %u\n", device_node_names[i], led_res->gpio_num);
    }

    /********** 第二步：硬件初始化 **********/
    for (i = 0; i < DEV_CNT; i++) {
        led_res = &led_cdev->led_res[i];

        ret = gpio_request(led_res->gpio_num, device_node_names[i]);
        if (ret < 0) {
            printk(KERN_ERR "gpio_led_pdrv: request gpio %u for %s failed\n", led_res->gpio_num, device_node_names[i]);
            goto err_request_gpio;
        }

        /* 将 GPIO 引脚设置为输出模式，并初始化为有效电平（这里是高电平） */
        gpio_direction_output(led_res->gpio_num, 1);

        printk(KERN_INFO "gpio_led_pdrv: the gpio number of %s is %u\n", device_node_names[i], led_res->gpio_num);
    }

    /********** 第三步：注册字符设备，用一个字符设备控制三个 LED 灯 **********/
    ret = alloc_chrdev_region(&devno, 0, 1, DEV_NAME);
    if (ret != 0) {
        printk(KERN_ERR "gpio_led_pdrv: alloc_chrdev_region failed, ret=%d\n", ret);
        goto err_alloc_cdev;
    }

    cdev_init(&led_cdev->dev, &gpio_led_chrdev_fops);
    led_cdev->dev.owner = THIS_MODULE;
    ret = cdev_add(&led_cdev->dev, devno, 1);
    if (ret != 0) {
        printk(KERN_ERR "gpio_led_pdrv: cdev_add failed, ret=%d\n", ret);
        goto err_cdev_add;
    }

    /********** 第四步：创建字符类和设备 **********/

    gpio_led_class = class_create(THIS_MODULE, DEV_NAME);
    if (!gpio_led_class) {
        printk(KERN_ERR "gpio_led_pdrv: class_create failed\n");
        ret = -ENOMEM;
        goto err_cls_create;
    }

    gpio_led_device = device_create(gpio_led_class, NULL, devno, NULL, DEV_NAME);
    if (!gpio_led_device) {
        printk(KERN_ERR "gpio_led_pdrv: device_create failed\n");
        ret = -ENOMEM;
        goto err_dev_create;
    }

    /* 设置平台驱动的私有数据 */
    platform_set_drvdata(pdev, led_cdev);

    printk(KERN_INFO "gpio_led_pdrv: drv probe success\n");

    return 0;

err_dev_create:
    class_destroy(gpio_led_class);

err_cls_create:
    cdev_del(&led_cdev->dev);

err_cdev_add:
    unregister_chrdev_region(devno, 1);

err_alloc_cdev:

err_request_gpio:
    for (j = 0; j < i; i++) {
        led_res = &led_cdev->led_res[i];
        gpio_free(led_res->gpio_num);
    }

err_get_gpio:

    return ret;
}

int gpio_led_pdrv_remove(struct platform_device *pdev)
{
    struct gpio_led_chrdev *led_cdev = platform_get_drvdata(pdev);

    device_destroy(gpio_led_class, devno);
    class_destroy(gpio_led_class);
    cdev_del(&led_cdev->dev);
    unregister_chrdev_region(devno, 1);

    printk(KERN_INFO "gpio_led_pdrv: drv remove success\n");

    return 0;
}

static struct of_device_id gpio_led_of_match[] = {
    { .compatible = "fire,rgb-led" }, /* 要与设备树节点提供的一样 */
    { } /* 必须有哨兵，原因见总线的platform_match函数中的of_driver_match_device函数内的__of_match_node函数 */
};

static struct platform_driver gpio_led_pdrv = {
    .driver = {
        .name = "gpio_led_pdrv",
        .owner = THIS_MODULE,
        .of_match_table = gpio_led_of_match, /* 指定平台驱动匹配的设备树节点 */
    },
    .probe = gpio_led_pdrv_probe, /* 先执行init函数，再执行prob函数 */
    .remove = gpio_led_pdrv_remove,
};

static int __init gpio_led_pdrv_init(void)
{
    struct gpio_led_chrdev *led_cdev = &g_led_cdev;
    int                     ret;

    printk(KERN_INFO "gpio_led_pdrv: init start\n");

    memset(led_cdev->led_res, 0, sizeof(struct led_resource) * DEV_CNT);

    ret = platform_driver_register(&gpio_led_pdrv);
    if (ret != 0) {
        printk(KERN_ERR "gpio_led_pdrv: platform_driver_register failed\n");
        return ret;
    }

    printk(KERN_INFO "gpio_led_pdrv: init done\n");

    return 0;
}

static void __exit gpio_led_pdrv_exit(void)
{
    platform_driver_unregister(&gpio_led_pdrv);

    printk(KERN_INFO "gpio_led_pdrv: exit done\n");
}

module_init(gpio_led_pdrv_init);
module_exit(gpio_led_pdrv_exit);

MODULE_AUTHOR("Learner Aha");
MODULE_LICENSE("Dual BSD/GPL");
