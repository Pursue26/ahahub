/*
 * 操作命令：
 *      cat /sys/bus/xbus/xbus_test
 *      sudo sh -c "echo 123321 > /sys/bus/xbus/xbus_test"
 */

#include <linux/init.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/version.h>

#include <linux/device.h>
#include <linux/slab.h>
#include <linux/sysfs.h>

#define XBUS_BUFFER_SIZE (1024)

static char *xbus_name = "xbus";
static char *xbus_buffer = NULL;

/*
 * 总线中用于匹配设备和驱动的回调函数。没有这个函数，设备与驱动便不可以进行匹配。
 */
static int xbus_match(struct device *dev, struct device_driver *drv)
{
    if (0 != strncmp(dev_name(dev), drv->name, strlen(drv->name))) {
        printk(KERN_WARNING "device (%s) and driver (%s) mismatch\n", dev_name(dev), drv->name);
        return 0;
    }

    printk(KERN_INFO "device (%s) and driver (%s) match\n", dev_name(dev), drv->name);

    return 1;
}

#if (LINUX_VERSION_CODE < KERNEL_VERSION(6, 4, 0))
ssize_t xbus_test_show(struct bus_type *bus, char *buf)
#else
ssize_t xbus_test_show(const struct bus_type *bus, char *buf)
#endif
{
    return sprintf(buf, "%s: %s\n", xbus_name, xbus_buffer); /* 返回打印的字节数 */
}

#if (LINUX_VERSION_CODE < KERNEL_VERSION(6, 4, 0))
ssize_t xbus_test_store(struct bus_type *bus, const char *buf, size_t count)
#else
ssize_t xbus_test_store(const struct bus_type *bus, const char *buf, size_t count)
#endif
{
    size_t write_count = count < XBUS_BUFFER_SIZE ? count : XBUS_BUFFER_SIZE - 1;

    memcpy(xbus_buffer, buf, write_count);
    xbus_buffer[write_count] = '\0';

    return count; /* 假装全部写入了 */
}

/*
 * 定义一个 struct bus_attribute 前缀为 bus_attr_ 的变量 bus_attr_xbus_test
 * 可通过 cat 命令获取 /sys 目录下的文件时，最终会执行 show 回调函数，
 * 通过 echo 命令向 /sys 目录下的文件写入时，最终会执行 store 回调函数
 */
#if (LINUX_VERSION_CODE < KERNEL_VERSION(5, 1, 0))
static BUS_ATTR(xbus_test, S_IRUSR | S_IWUSR, xbus_test_show, xbus_test_store);
#else
static BUS_ATTR_RW(xbus_test);
#endif

struct bus_type xbus = {
    .name = "xbus",
    .match = xbus_match,
};
EXPORT_SYMBOL(xbus); // 暴漏出该总线，供其它模块使用

static int __init xbus_init(void)
{
    int ret;

    xbus_buffer = kzalloc(XBUS_BUFFER_SIZE, GFP_KERNEL);
    if (!xbus_buffer) {
        printk(KERN_ERR "xbus: kzalloc failed\n");
        return -ENOMEM;
    }
    memset(xbus_buffer, 0, XBUS_BUFFER_SIZE);

    ret = bus_register(&xbus);
    if (ret != 0) {
        printk(KERN_ERR "xbus: register bus failed\n");
        kfree(xbus_buffer);
        return ret;
    }

    ret = bus_create_file(&xbus, &bus_attr_xbus_test);
    if (ret != 0) {
        printk(KERN_ERR "xbus: bus create file failed\n");
        bus_unregister(&xbus);
        kfree(xbus_buffer);
        return ret;
    }

    printk(KERN_INFO "xbus: init done\n");

    return 0;
}

static void __exit xbus_exit(void)
{
    kfree(xbus_buffer);

    bus_remove_file(&xbus, &bus_attr_xbus_test);
    bus_unregister(&xbus);

    printk(KERN_INFO "xbus: exit done\n");
}

module_init(xbus_init);
module_exit(xbus_exit);

MODULE_AUTHOR("Learner Aha");
MODULE_LICENSE("Dual BSD/GPL");
