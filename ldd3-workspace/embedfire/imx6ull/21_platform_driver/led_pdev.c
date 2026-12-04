#include <linux/init.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/version.h>

#include <linux/device.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/sysfs.h>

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

/*****************************硬件资源部分*****************************/

/* 这里初始化三个LED设备的资源 */
static struct resource led_resource[] = {
    /* LED1: Pin83 - GPIO1_IO04 */
    [0] = DEFINE_RES_MEM(GPIO1_DR, 4), /* 数据寄存器 */
    [1] = DEFINE_RES_MEM(GPIO1_GDIR, 4), /* 输入输出方向寄存器 */
    [2] = DEFINE_RES_MEM(IOMUXC_SW_MUX_CTL_PAD_GPIO1_IO(4), 4), /* 端口复用控制寄存器 */
    [3] = DEFINE_RES_MEM(CCM_CCGR(1), 4), /* 时钟控制寄存器 */
    [4] = DEFINE_RES_MEM(IOMUXC_SW_PAD_CTL_PAD_GPIO1_IO(4), 4), /* 端口属性寄存器 */

    /* LED2: Pin49 - GPIO4_IO20 */
    [5] = DEFINE_RES_MEM(GPIO4_DR, 4), /* 数据寄存器 */
    [6] = DEFINE_RES_MEM(GPIO4_GDIR, 4), /* 输入输出方向寄存器 */
    [7] = DEFINE_RES_MEM(IOMUXC_SW_MUX_CTL_PAD_CSI_HSYNC, 4), /* 端口复用控制寄存器 */
    [8] = DEFINE_RES_MEM(CCM_CCGR(3), 4), /* 时钟控制寄存器 */
    [9] = DEFINE_RES_MEM(IOMUXC_SW_PAD_CTL_PAD_CSI_HSYNC, 4), /* 端口属性寄存器 */

    /* LED3: Pin50 - GPIO4_IO19 */
    [10] = DEFINE_RES_MEM(GPIO4_DR, 4), /* 数据寄存器 */
    [11] = DEFINE_RES_MEM(GPIO4_GDIR, 4), /* 输入输出方向寄存器 */
    [12] = DEFINE_RES_MEM(IOMUXC_SW_MUX_CTL_PAD_CSI_VSYNC, 4), /* 端口复用控制寄存器 */
    [13] = DEFINE_RES_MEM(CCM_CCGR(3), 4), /* 时钟控制寄存器 */
    [14] = DEFINE_RES_MEM(IOMUXC_SW_PAD_CTL_PAD_CSI_VSYNC, 4), /* 端口属性寄存器 */
};

/* 记录寄存器的偏移量数组，赋值给device的platform_data成员 */
unsigned int led_hwinfo[] = {
    /* LED1: Pin83 - GPIO1_IO04 */
    4, /* 该GPIO的引脚4（从0开始）*/
    26, /* CCM_CCGR(1)的bit26-27控制着GPIO1的时钟 */

    /* LED2: Pin49 - GPIO4_IO20 */
    20,
    12,

    /* LED3: Pin50 - GPIO4_IO19 */
    19,
    12
};

/*****************************平台设备部分*****************************/

static void led_release(struct device *dev)
{
    printk(KERN_INFO "led_pdev: pdev release\n");
}

static struct platform_device led_pdev = {
    .name = "led_pdev", /* 驱动的name字段要与这里保持一致，以便总线匹配它俩 */
    .id = 0,
    .num_resources = ARRAY_SIZE(led_resource),
    .resource = led_resource,
    .dev = {
        .release = led_release,
        .platform_data = led_hwinfo, /* 平台设备的私有数据 */
    },
};

static int __init led_pdev_init(void)
{
    int ret;

    ret = platform_device_register(&led_pdev);
    if (ret != 0) {
        printk(KERN_ERR "led_pdev: register platform device failed\n");
        return ret;
    }

    printk(KERN_INFO "led_pdev: init done\n");

    return 0;
}

static void __exit led_pdev_exit(void)
{
    platform_device_unregister(&led_pdev);

    printk(KERN_INFO "led_pdev: exit done\n");
}

module_init(led_pdev_init);
module_exit(led_pdev_exit);

MODULE_AUTHOR("Learner Aha");
MODULE_LICENSE("Dual BSD/GPL");
