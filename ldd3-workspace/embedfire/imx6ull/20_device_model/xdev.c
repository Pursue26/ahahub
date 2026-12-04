/*
aha@Ubuntu-18:~$ tree /sys/bus/xbus/
/sys/bus/xbus/
├── devices
│   └── xdev -> ../../../devices/xdev
├── drivers
├── drivers_autoprobe
├── drivers_probe
├── uevent
└── xbus_test

3 directories, 4 files
aha@Ubuntu-18:~$ ll /sys/bus/xbus/devices/xdev
lrwxrwxrwx 1 root root 0 6月  11 19:35 /sys/bus/xbus/devices/xdev -> ../../../devices/xdev/
aha@Ubuntu-18:~$ tree /sys/devices/xdev/ -L 1
/sys/devices/xdev/
├── power
├── subsystem -> ../../bus/xbus
├── uevent
└── xdev_id

2 directories, 2 files
aha@Ubuntu-18:~$ sudo cat /sys/bus/xbus/devices/xdev/xdev_id
id=0
aha@Ubuntu-18:~$ sudo sh -c "echo 20 > /sys/bus/xbus/devices/xdev/xdev_id"
aha@Ubuntu-18:~$ sudo cat /sys/bus/xbus/devices/xdev/xdev_id
id=20
aha@Ubuntu-18:~$
 */

#include <linux/init.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/version.h>

#include <linux/device.h>
#include <linux/slab.h>
#include <linux/sysfs.h>

extern struct bus_type xbus; /* 来自文件embedfire/06_device_model/xbus.c */

unsigned long id = 0;

void xdev_release(struct device *dev)
{
    printk(KERN_INFO "%s:%s called\n", __FILE__, __func__);
}

static struct device xdev = {
    .init_name = "xdev",
    .bus = &xbus, // 挂在到 xbus 总线上
    .release = xdev_release, // 编写 release 函数，防止卸载模块时会报错
};

ssize_t xdev_id_show(struct device *dev, struct device_attribute *attr, char *buf)
{
    return sprintf(buf, "id=%lu\n", id); /* 返回打印的字节数 */
}

ssize_t xdev_id_store(struct device *dev, struct device_attribute *attr, const char *buf, size_t count)
{
    int res = kstrtoul(buf, 10, &id);

    if (res < 0) {
        printk(KERN_ERR "kstrtoul failed, res=%d\n", res);
        return res;
    }

    return count; /* 假装全部写入了 */
}

/*
 * 定义一个 struct device_attribute 前缀为 dev_attr_ 的变量 dev_attr_xdev_id
 * 可通过 cat 命令获取 /sys 目录下的文件时，最终会执行 show 回调函数，
 * 通过 echo 命令向 /sys 目录下的文件写入时，最终会执行 store 回调函数
 */
static DEVICE_ATTR(xdev_id, S_IRUSR | S_IWUSR, xdev_id_show, xdev_id_store);

static int __init xdev_init(void)
{
    int ret;

    ret = device_register(&xdev);
    if (ret != 0) {
        printk(KERN_ERR "xdev: register device failed\n");
        return ret;
    }

    ret = device_create_file(&xdev, &dev_attr_xdev_id);
    if (ret != 0) {
        printk(KERN_ERR "xdev: device create file failed\n");
        device_unregister(&xdev);
        return ret;
    }

    printk(KERN_INFO "xdev: init done\n");

    return 0;
}

static void __exit xdev_exit(void)
{
    device_remove_file(&xdev, &dev_attr_xdev_id);
    device_unregister(&xdev);

    printk(KERN_INFO "xdev: exit done\n");
}

module_init(xdev_init);
module_exit(xdev_exit);

MODULE_AUTHOR("Learner Aha");
MODULE_LICENSE("Dual BSD/GPL");
