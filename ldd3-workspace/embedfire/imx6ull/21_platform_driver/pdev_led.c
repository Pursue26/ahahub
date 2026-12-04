#include <linux/init.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/version.h>

#include <linux/device.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/sysfs.h>

/*****************************硬件资源部分*****************************/

/* 时钟控制寄存器：开启GPIO时钟 */
#define CCM_CCGR1 (0x020C406C)
#define CCM_CCGR3 (0x020C4074)

/* GPIO方向设置寄存器：输入或输出 */
#define GPIO1_GDIR (0x0209C004)
#define GPIO4_GDIR (0x020A8004)

/* GPIO数据寄存器 */
#define GPIO1_DR (0x0209C000)
#define GPIO4_DR (0x020A8000)

/* GPIOx_y引脚复用功能选择寄存器 */
#define IOMUXC_SW_MUX_CTL_PAD_GPIO1_IO04 (0x020E006C)
#define IOMUXC_SW_MUX_CTL_PAD_GPIO4_IO019 (0x020E01DC)
#define IOMUXC_SW_MUX_CTL_PAD_GPIO4_IO020 (0x020E01E0)

/* 引脚焊盘（Pin Pad）属性：配置GPIOx_y引脚的电气属性 */
#define IOMUXC_SW_PAD_CTL_PAD_GPIO1_IO04 (0x020E02F8)
#define IOMUXC_SW_PAD_CTL_PAD_GPIO4_IO019 (0x020E0468)
#define IOMUXC_SW_PAD_CTL_PAD_GPIO4_IO020 (0x020E046C)

/* red led's resource */
static struct resource rled_resource[] = {
    [0] = DEFINE_RES_MEM(GPIO1_DR, 4),
    [1] = DEFINE_RES_MEM(GPIO1_GDIR, 4),
    [2] = DEFINE_RES_MEM(IOMUXC_SW_MUX_CTL_PAD_GPIO1_IO04, 4),
    [3] = DEFINE_RES_MEM(CCM_CCGR1, 4),
    [4] = DEFINE_RES_MEM(IOMUXC_SW_PAD_CTL_PAD_GPIO1_IO04, 4),
};

/* 记录寄存器的偏移量数组，赋值给device的platform_data成员 */
unsigned int rled_hwinfo[] = { 4, 26 };

/*****************************平台设备部分*****************************/

static void led_release(struct device *dev)
{
    printk(KERN_INFO "pdev release\n");
}

/* red led's platform device */
static struct platform_device rled_pdev = {
    .name = "led_pdev",
    .id = 0,
    .num_resources = ARRAY_SIZE(rled_resource),
    .resource = rled_resource,
    .dev = {
        .release = led_release,
        .platform_data = rled_hwinfo, /* 平台设备的私有数据 */
    },
};

static int __init led_pdev_init(void)
{
    int ret;

    ret = platform_device_register(&rled_pdev);
    if (ret != 0) {
        printk(KERN_ERR "led_pdev: register platform device failed\n");
        return ret;
    }

    printk(KERN_INFO "led_pdev: init done\n");

    return 0;
}

static void __exit led_pdev_exit(void)
{
    platform_device_unregister(&rled_pdev);

    printk(KERN_INFO "led_pdev: exit done\n");
}

module_init(led_pdev_init);
module_exit(led_pdev_exit);

MODULE_AUTHOR("Learner Aha");
MODULE_LICENSE("Dual BSD/GPL");
