/*
aha@Ubuntu-18:~$ sudo insmod xbus.ko
aha@Ubuntu-18:~$ sudo insmod xdev.ko
aha@Ubuntu-18:~$ sudo insmod xdrv.ko // 安装驱动模块的时候，检测到了匹配、调用了 probe 回调。当然也可以先安装 xdrv.ko 再安装 xdev.ko
aha@Ubuntu-18:~$ dmesg
[56970.189354] xbus: init done
[56975.516670] xdev: init done
[56979.673197] device (xdev) and driver (xdev) match // 来自 xbus_match 回调的打印
[56979.673238] xdrv.c:xdrv_probe called
[56979.673327] xdrv: init
aha@Ubuntu-18:~$

aha@Ubuntu-18:~$ tree /sys/bus/xbus/
/sys/bus/xbus/
├── devices
│   └── xdev -> ../../../devices/xdev
├── drivers
│   └── xdev
│       ├── bind
│       ├── uevent
│       ├── unbind
│       ├── xdev -> ../../../../devices/xdev
│       └── xdrv_drvname
├── drivers_autoprobe
├── drivers_probe
├── uevent
└── xbus_test

5 directories, 8 files
zkwang@Ubuntu-18:~$ cat /sys/bus/xbus/drivers/xdev/xdrv_drvname
drvname=xdrv
zkwang@Ubuntu-18:~$

 */

#include <linux/init.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/version.h>

#include <linux/device.h>
#include <linux/slab.h>
#include <linux/sysfs.h>

extern struct bus_type xbus; /* 来自文件embedfire/06_device_model/xbus.c */

char *drvname = "xdrv";

int xdrv_probe(struct device *dev)
{
    printk(KERN_INFO "%s:%s called\n", __FILE__, __func__);

    return 0;
}

int xdrv_remove(struct device *dev)
{
    printk(KERN_INFO "%s:%s called\n", __FILE__, __func__);

    return 0;
}

static struct device_driver xdrv = {
    .name = "xdev", // 驱动的 .name 成员名称要和设备的 .init_name 成员名称保持一致，否则无法成功匹配
    .bus = &xbus, // 挂在到 xbus 总线上
    .probe = xdrv_probe, // 当驱动和设备匹配成功之后，便会执行驱动的 probe 函数
    .remove = xdrv_remove,
};

/* show 和 stroe 回调函数的前缀要和设备属性变量名称 xdrv_drvname 一样，内核便可自动感知 */
ssize_t xdrv_drvname_show(struct device_driver *drv, char *buf)
{
    return sprintf(buf, "drvname=%s\n", drvname); /* 返回打印的字节数 */
}

ssize_t xdrv_drvname_store(struct device *dev, struct device_attribute *attr, const char *buf, size_t count)
{
    return count; /* 假装全部写入了 */
}

static DRIVER_ATTR_RO(xdrv_drvname);

static int __init xdrv_init(void)
{
    int ret;

    ret = driver_register(&xdrv);
    if (ret != 0) {
        printk(KERN_ERR "xdrv: register driver failed\n");
        return ret;
    }

    ret = driver_create_file(&xdrv, &driver_attr_xdrv_drvname);
    if (ret != 0) {
        printk(KERN_ERR "xdrv: driver create file failed\n");
        driver_unregister(&xdrv);
        return ret;
    }

    printk(KERN_INFO "xdrv: init done\n");

    return 0;
}

static void __exit xdrv_exit(void)
{
    driver_remove_file(&xdrv, &driver_attr_xdrv_drvname);
    driver_unregister(&xdrv);

    printk(KERN_INFO "xdrv: exit done\n");
}

module_init(xdrv_init);
module_exit(xdrv_exit);

MODULE_AUTHOR("Learner Aha");
MODULE_LICENSE("Dual BSD/GPL");
