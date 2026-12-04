#ifndef __IMX6ULL_REG
#define __IMX6ULL_REG

/* Clock Control Module (CCM) */
#define CCM_BASE (0x020C4000)

/* IOMUX Controller (IOMUXC) */
#define IOMUXC_BASE (0x020E0000)

/* GPIO Module */
#define GPIO1_BASE (0x0209C000)
#define GPIO2_BASE (0x020A0000)
#define GPIO3_BASE (0x020A4000)
#define GPIO4_BASE (0x020A8000)
#define GPIO5_BASE (0x020AC000)

/* Secure Non-Volatile Storage (SNVS) */
#define IOMUXC_SNVS_BASE (0x02290000)

/****************************************************************************/

/* CCM Clock Gating Register x, x in [0, 6] */
#define CCM_CCGR(x) (CCM_BASE + 0x68 + ((x) << 2))

/* SW MUX Control Register GPIO1, IO pin x in [0, 9] */
#define IOMUXC_SW_MUX_CTL_PAD_GPIO1_IO(x) (IOMUXC_BASE + 0x5C + ((x) << 2))
#define IOMUXC_SW_MUX_CTL_PAD_CSI_HSYNC (IOMUXC_BASE + 0x1E0) /* GPIO4_IO20 */
#define IOMUXC_SW_MUX_CTL_PAD_CSI_VSYNC (IOMUXC_BASE + 0x1DC) /* GPIO4_IO19 */

/* SW PAD Control Register GPIOx, IO pin x in [0, 9] */
#define IOMUXC_SW_PAD_CTL_PAD_GPIO1_IO(x) (IOMUXC_BASE + 0x2E8 + ((x) << 2))
#define IOMUXC_SW_PAD_CTL_PAD_CSI_HSYNC (IOMUXC_BASE + 0x46C) /* GPIO4_IO20 */
#define IOMUXC_SW_PAD_CTL_PAD_CSI_VSYNC (IOMUXC_BASE + 0x468) /* GPIO4_IO19 */

/* GPIO1 寄存器地址 */
#define GPIO1_DR (GPIO1_BASE + 0x00) /* Data register */
#define GPIO1_GDIR (GPIO1_BASE + 0x04) /* Direction register */
#define GPIO1_PSR (GPIO1_BASE + 0x08) /* Pad status register */
#define GPIO1_ICR1 (GPIO1_BASE + 0x0C) /* Interrupt configuration register 1 */
#define GPIO1_ICR2 (GPIO1_BASE + 0x10) /* Interrupt configuration register 2 */
#define GPIO1_IMR (GPIO1_BASE + 0x14) /* Interrupt mask register */
#define GPIO1_ISR (GPIO1_BASE + 0x18) /* Interrupt status register */
#define GPIO1_EDGE_SEL (GPIO1_BASE + 0x1C) /* Edge select register */

/* GPIO2 寄存器地址 */
#define GPIO2_DR (GPIO2_BASE + 0x00) /* Data register */
#define GPIO2_GDIR (GPIO2_BASE + 0x04) /* Direction register */
#define GPIO2_PSR (GPIO2_BASE + 0x08) /* Pad status register */
#define GPIO2_ICR1 (GPIO2_BASE + 0x0C) /* Interrupt configuration register 1 */
#define GPIO2_ICR2 (GPIO2_BASE + 0x10) /* Interrupt configuration register 2 */
#define GPIO2_IMR (GPIO2_BASE + 0x14) /* Interrupt mask register */
#define GPIO2_ISR (GPIO2_BASE + 0x18) /* Interrupt status register */
#define GPIO2_EDGE_SEL (GPIO2_BASE + 0x1C) /* Edge select register */

/* GPIO3 寄存器地址 */
#define GPIO3_DR (GPIO3_BASE + 0x00) /* Data register */
#define GPIO3_GDIR (GPIO3_BASE + 0x04) /* Direction register */
#define GPIO3_PSR (GPIO3_BASE + 0x08) /* Pad status register */
#define GPIO3_ICR1 (GPIO3_BASE + 0x0C) /* Interrupt configuration register 1 */
#define GPIO3_ICR2 (GPIO3_BASE + 0x10) /* Interrupt configuration register 2 */
#define GPIO3_IMR (GPIO3_BASE + 0x14) /* Interrupt mask register */
#define GPIO3_ISR (GPIO3_BASE + 0x18) /* Interrupt status register */
#define GPIO3_EDGE_SEL (GPIO3_BASE + 0x1C) /* Edge select register */

/* GPIO4 寄存器地址 */
#define GPIO4_DR (GPIO4_BASE + 0x00) /* Data register */
#define GPIO4_GDIR (GPIO4_BASE + 0x04) /* Direction register */
#define GPIO4_PSR (GPIO4_BASE + 0x08) /* Pad status register */
#define GPIO4_ICR1 (GPIO4_BASE + 0x0C) /* Interrupt configuration register 1 */
#define GPIO4_ICR2 (GPIO4_BASE + 0x10) /* Interrupt configuration register 2 */
#define GPIO4_IMR (GPIO4_BASE + 0x14) /* Interrupt mask register */
#define GPIO4_ISR (GPIO4_BASE + 0x18) /* Interrupt status register */
#define GPIO4_EDGE_SEL (GPIO4_BASE + 0x1C) /* Edge select register */

/* GPIO5 寄存器地址 */
#define GPIO5_DR (GPIO5_BASE + 0x00) /* Data register */
#define GPIO5_GDIR (GPIO5_BASE + 0x04) /* Direction register */
#define GPIO5_PSR (GPIO5_BASE + 0x08) /* Pad status register */
#define GPIO5_ICR1 (GPIO5_BASE + 0x0C) /* Interrupt configuration register 1 */
#define GPIO5_ICR2 (GPIO5_BASE + 0x10) /* Interrupt configuration register 2 */
#define GPIO5_IMR (GPIO5_BASE + 0x14) /* Interrupt mask register */
#define GPIO5_ISR (GPIO5_BASE + 0x18) /* Interrupt status register */
#define GPIO5_EDGE_SEL (GPIO5_BASE + 0x1C) /* Edge select register */

/* SNVS_SW MUX Control Register */
#define IOMUXC_SNVS_SW_MUX_CTL_PAD_SNVS_TAMPER1 (IOMUXC_SNVS_BASE + 0x0C) /* 复用功能五：GPIO5_IO01 */

/* SNVS_SW PAD Control Register */
#define IOMUXC_SNVS_SW_PAD_CTL_PAD_SNVS_TAMPER1 (IOMUXC_SNVS_BASE + 0x50) /* 复用功能五：GPIO5_IO01 */

#endif /* __IMX6ULL_REG */
