#include <linux/init.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/version.h>

#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/sysfs.h>

/*
 * 定义平台设备 ID 表，用于平台总线的匹配
 * 平台设备 ID 表是平台总线的 .match 回调函数，用于平台设备与驱动匹配的第三优先级匹配规则
 */
static struct platform_device_id led_pdev_ids[] = {
    { .name = "led_pdev" }, // 名称要与平台设备 @rled_pdev 提供的名称一样
    { }, // 必须有，哨兵
};

/* 让驱动程序公开其平台设备 ID 表，供内核匹配使用 */
MODULE_DEVICE_TABLE(platform, led_pdev_ids);

struct led_chrdev {
    unsigned int led_pin;
    unsigned int clk_regshift;

    unsigned int __iomem *va_dr;
    unsigned int __iomem *va_gdir;
    unsigned int __iomem *va_iomuxc_mux;
    unsigned int __iomem *va_ccm_ccgr;
    unsigned int __iomem *va_iomuxc_pad;

    struct cdev led_cdev;
};

module_init(led_pdrv_init);
module_exit(led_pdrv_exit);

MODULE_AUTHOR("Learner Aha");
MODULE_LICENSE("Dual BSD/GPL");
