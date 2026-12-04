#include <linux/init.h>
#include <linux/module.h>
#include <linux/moduleparam.h>

#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/of.h>
#include <linux/slab.h>
#include <linux/sysfs.h>
#include <linux/uaccess.h>
#include <linux/version.h>

/*
 * 本次实验只在 open 回调中获取设备树节点属性信息并打印，不做其它硬件操作。
 * 打开设备时 dmesg 打印如下：
    [ 4473.284346] get_dts_info: dt name: led_test
    [ 4473.290039] get_dts_info: dt child name: rgb_led_red
    [ 4473.296847] get_dts_info: dt name: rgb_led_red
    [ 4473.301841] get_dts_info: dt parent name: led_test
    [ 4473.308548] get_dts_info: dt property size: 18
    [ 4473.314921] get_dts_info: dt property name: compatible
    [ 4473.319392] get_dts_info: dt property length: 18
    [ 4473.326626] get_dts_info: dt property value: fire,rgb_led_red
    [ 4473.331277] get_dts_info: dt property reg: <0x209C0000 0x00000020>
 */

#define DEV_NAME "get_dts_info"

struct led_chrdev {
    struct cdev dev; /* 继承它的特性 */
};

static dev_t             devno;
static struct class     *led_chrdev_class = NULL;
static struct led_chrdev led_cdev;

struct device_node *led_device_node;
struct device_node *rgb_led_red_device_node;
struct property    *rgb_led_red_property;

int          size;
unsigned int out_values[18];

static int led_chrdev_open(struct inode *inode, struct file *filp)
{
    struct led_chrdev *led_cdev = container_of(inode->i_cdev, struct led_chrdev, dev);
    int                ret;

    filp->private_data = led_cdev;

    led_device_node = of_find_node_by_path("/led_test");
    if (!led_device_node) {
        printk(KERN_ERR "%s: find node by path '/led_test' failed\n", DEV_NAME);
        return -1;
    }

    printk(KERN_INFO "%s: dt name: %s", DEV_NAME, led_device_node->name);
    printk(KERN_INFO "%s: dt child name: %s", DEV_NAME, led_device_node->child->name);

    rgb_led_red_device_node = of_get_next_child(led_device_node, NULL);
    if (!rgb_led_red_device_node) {
        printk(KERN_ERR "%s: get rgb_led_red_device_node failed\n", DEV_NAME);
        return -1;
    }

    printk(KERN_INFO "%s: dt name: %s", DEV_NAME, rgb_led_red_device_node->name);
    printk(KERN_INFO "%s: dt parent name: %s", DEV_NAME, rgb_led_red_device_node->parent->name);

    rgb_led_red_property = of_find_property(rgb_led_red_device_node, "compatible", &size);
    if (!rgb_led_red_property) {
        printk(KERN_ERR "%s: get rgb_led_red_property failed\n", DEV_NAME);
        return -1;
    }

    printk(KERN_INFO "%s: dt property size: %d", DEV_NAME, size);
    printk(KERN_INFO "%s: dt property name: %s", DEV_NAME, rgb_led_red_property->name);
    printk(KERN_INFO "%s: dt property length: %d", DEV_NAME, rgb_led_red_property->length);
    printk(KERN_INFO "%s: dt property value: %s", DEV_NAME, (char *)rgb_led_red_property->value);

    ret = of_property_read_u32_array(rgb_led_red_device_node, "reg", out_values, 2);
    if (ret < 0) {
        printk(KERN_ERR "%s: get rgb_led_red_property's reg failed\n", DEV_NAME);
        return ret;
    }

    printk(KERN_INFO "%s: dt property reg: <0x%08X 0x%08X>", DEV_NAME, out_values[0], out_values[1]);

    printk(KERN_INFO "%s: open chrdev dev major=%d, minor=%d",
        DEV_NAME, MAJOR(led_cdev->dev.dev), MINOR(led_cdev->dev.dev));

    return 0;
}

int led_chrdev_release(struct inode *inode, struct file *filp)
{
    // struct led_chrdev *led_cdev = filp->private_data;

    return 0;
}

ssize_t led_chrdev_read(struct file *filp, char __user *buf, size_t count, loff_t *ppos)
{
    // struct led_chrdev *led_cdev = filp->private_data;

    return count;
}

ssize_t led_chrdev_write(struct file *filp, const char __user *buf, size_t count, loff_t *ppos)
{
    // struct led_chrdev *led_cdev = filp->private_data;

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
    int ret;

    ret = alloc_chrdev_region(&devno, 0, 1, DEV_NAME);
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

    cdev_init(&led_cdev.dev, &led_chrdev_fops);
    led_cdev.dev.owner = THIS_MODULE;

    cdev_add(&led_cdev.dev, devno, 1); /* TODO: 错误检查 */

    if (!device_create(led_chrdev_class, NULL, devno, NULL, DEV_NAME "%d", 0)) {
        printk(KERN_ERR "%s: device_create failed\n", DEV_NAME);
        ret = -ENOMEM;
        goto err_dev_create;
    }

    printk(KERN_INFO "%s: init chrdev success, dev major=%d, minor=%d, count=%d",
        DEV_NAME, MAJOR(devno), MINOR(devno), 1);

    return 0;

err_dev_create:
    cdev_del(&led_cdev.dev);
    class_destroy(led_chrdev_class);

err_class_create:
    unregister_chrdev_region(devno, 1);

    return ret;
}

static void __exit chardev_exit(void)
{
    cdev_del(&led_cdev.dev);
    device_destroy(led_chrdev_class, devno);
    class_destroy(led_chrdev_class);
    unregister_chrdev_region(devno, 1);
}

module_init(chardev_init);
module_exit(chardev_exit);

MODULE_AUTHOR("Learner Aha");
MODULE_LICENSE("Dual BSD/GPL");
