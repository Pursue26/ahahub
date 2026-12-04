/*
 * hello_pcie.c - QEMU EDU PCI Device Driver
 *
 * Tested with: QEMU 4.2.1, Ubuntu 20.04.6, Kernel 5.4.0
 *              read/write register by devmem2 tools, but shall modify the source code from ulong to uint32_t
 * Test Command:
 *      $ ../devmem2 0xfea00008 w 8 # 计算 8 的阶乘，然后通过 dmesg 可以看到触发了中断，并完成了计算
 *      $ ../devmem2 0xfea00008     # 读取阶乘计算后的结果
 *
 * QEMU 虚拟机的内核启动日志：
 *  [    0.613210] PCI host bridge to bus 0000:00
    [    0.613350] pci_bus 0000:00: root bus resource [io  0x0000-0x0cf7 window]
    [    0.613378] pci_bus 0000:00: root bus resource [io  0x0d00-0xffff window]
    [    0.613402] pci_bus 0000:00: root bus resource [mem 0x000a0000-0x000bffff window]
    [    0.613426] pci_bus 0000:00: root bus resource [mem 0x80000000-0xfebfffff window]
    [    0.613450] pci_bus 0000:00: root bus resource [mem 0x100000000-0x17fffffff window]
    [    0.613586] pci_bus 0000:00: root bus resource [bus 00-ff]
    [    0.616753] pci 0000:00:00.0: [8086:1237] type 00 class 0x060000
    [    0.620660] pci 0000:00:01.0: [8086:7000] type 00 class 0x060100
    [    0.621294] pci 0000:00:01.1: [8086:7010] type 00 class 0x010180
    [    0.624551] pci 0000:00:01.1: reg 0x20: [io  0xc020-0xc02f]
    [    0.624551] pci 0000:00:01.1: legacy IDE quirk: reg 0x10: [io  0x01f0-0x01f7]
    [    0.624605] pci 0000:00:01.1: legacy IDE quirk: reg 0x14: [io  0x03f6]
    [    0.624654] pci 0000:00:01.1: legacy IDE quirk: reg 0x18: [io  0x0170-0x0177]
    [    0.624680] pci 0000:00:01.1: legacy IDE quirk: reg 0x1c: [io  0x0376]
    [    0.625321] pci 0000:00:01.3: [8086:7113] type 00 class 0x068000
    [    0.625573] pci 0000:00:01.3: quirk: [io  0x0600-0x063f] claimed by PIIX4 ACPI
    [    0.625696] pci 0000:00:01.3: quirk: [io  0x0700-0x070f] claimed by PIIX4 SMB
    [    0.629887] pci 0000:00:02.0: [1234:1111] type 00 class 0x030000
    [    0.630728] pci 0000:00:02.0: reg 0x10: [mem 0xfd000000-0xfdffffff pref]
    [    0.632551] pci 0000:00:02.0: reg 0x18: [mem 0xfeb90000-0xfeb90fff]
    [    0.636551] pci 0000:00:02.0: reg 0x30: [mem 0xfeb80000-0xfeb8ffff pref]
    [    0.640682] pci 0000:00:03.0: [1af4:1000] type 00 class 0x020000
    [    0.642284] pci 0000:00:03.0: reg 0x10: [io  0xc000-0xc01f]
    [    0.643781] pci 0000:00:03.0: reg 0x14: [mem 0xfeb91000-0xfeb91fff]
    [    0.644625] pci 0000:00:03.0: reg 0x20: [mem 0xfe000000-0xfe003fff 64bit pref]
    [    0.647019] pci 0000:00:03.0: reg 0x30: [mem 0xfeb00000-0xfeb7ffff pref]
    [    0.653014] pci 0000:00:04.0: [1234:11e8] type 00 class 0x00ff00 # 这里
    [    0.653621] pci 0000:00:04.0: reg 0x10: [mem 0xfea00000-0xfeafffff] # 这里
    [    0.661528] ACPI: PCI Interrupt Link [LNKA] (IRQs 5 *10 11)
    [    0.662462] ACPI: PCI Interrupt Link [LNKB] (IRQs 5 *10 11)
    [    0.662992] ACPI: PCI Interrupt Link [LNKC] (IRQs 5 10 *11)
    [    0.663534] ACPI: PCI Interrupt Link [LNKD] (IRQs 5 10 *11)
    [    0.663738] ACPI: PCI Interrupt Link [LNKS] (IRQs *9) # 这里
 */

#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>

#include <linux/pci.h>

#include "../edu.h"

/* PCI device ID table */
static struct pci_device_id ids[] = {
    { PCI_DEVICE(EDU_PCI_VENDOR_ID, EDU_PCI_DEVICE_ID) },
    { 0 }
};

// 宏定义展开为：extern typeof(ids) __mod_pci__ids_device_table __attribute__((unused, alias(__stringify(ids))))
// 核心目的：实现驱动的自动加载和热插拔支持
MODULE_DEVICE_TABLE(pci, ids);

struct hello_pci_adapter {
    struct pci_dev *pcidev;
    void __iomem   *bar0_addr;
    resource_size_t start, len, size;
    unsigned long   flags;
};

static struct hello_pci_adapter hello_adapter;

irqreturn_t hello_pci_irq_handler(int irq, void *data)
{
    struct hello_pci_adapter *adapter = (struct hello_pci_adapter *)data;
    uint32_t                  irq_status, result;

    /* get irq status */
    irq_status = edu_read32(adapter->bar0_addr, EDU_IRQ_STATUS);

    if (!irq_status)
        return IRQ_NONE;

    /* clear irq status, write 1 to clear */
    edu_write32(adapter->bar0_addr, EDU_IRQ_ACK, irq_status);

    dev_info(&adapter->pcidev->dev, "receive a irq, irq status=0x%08x\n", irq_status);

    /* do somethings: Handle each interrupt type */
    if (irq_status & EDU_IRQ_FACT_COMPLETE) {
        result = edu_read32(adapter->bar0_addr, EDU_FACTORIAL);
        dev_info(&adapter->pcidev->dev,
            "factorial complete, result=0x%08x (%u)\n", result, result);
    }

    if (irq_status & EDU_IRQ_DMA_COMPLETE) {
        dev_info(&adapter->pcidev->dev, "DMA transfer complete\n");
    }

    return IRQ_HANDLED;
}

static int hello_pci_probe(struct pci_dev *pcidev, const struct pci_device_id *pcidevid)
{
    struct hello_pci_adapter *adapter = &hello_adapter;
    uint32_t                  ident;
    uint8_t                   major, minor;
    int                       ret;

    dev_info(&pcidev->dev, "Probing EDU device\n");

    memset(adapter, 0, sizeof(*adapter));

    /*
     * Enable PCI device (both I/O and memory space)
     * 原理是：把 PCI 配置空间的 Command 寄存器的 bit0&bit1 置位
     * 参考：https://zhuanlan.zhihu.com/p/662317817
     */
    ret = pci_enable_device(pcidev); // for pci_enable_device_mem(), only enable memory space
    if (ret) {
        dev_err(&pcidev->dev, "Failed to enable pci device, ret=%d\n", ret);
        return ret;
    }

    /* 设置主总线为 DMA 模式 */
    pci_set_master(pcidev);

    /* lspci -vvv -s 00:04.0 */
    adapter->start = pci_resource_start(pcidev, EDU_PCI_BAR0);
    adapter->len = pci_resource_len(pcidev, EDU_PCI_BAR0);
    adapter->size = resource_size(&pcidev->resource[EDU_PCI_BAR0]);
    adapter->flags = pci_resource_flags(pcidev, EDU_PCI_BAR0);

    dev_info(&pcidev->dev, "pci resource start=0x%llx, len=0x%llx, size=0x%llx, flags=0x%lx\n",
        adapter->start, adapter->len, adapter->size, adapter->flags);

    /*
     * 请求 PCIe 设备的 I/O and memory 资源（们）并占用。
     *      pci_request_region() 指定 BarX，请求该区域的资源；
     *      pci_request_regions() 无需指定 BarX，请求所有区域（Bar0 ~ Bar5）的资源。
     */
    ret = pci_request_region(pcidev, EDU_PCI_BAR0, "hello_pcie");
    if (ret) {
        dev_err(&pcidev->dev, "Failed to request region, ret=%d\n", ret);
        goto err_disable_device;
    }

    /*
     * 映射 PCIe 设备的 IO 空间到内核地址空间，对于 IORESOURCE_MEM 类型资源：
     *      pci_iomap() 就是调用的 ioremap()
     *      pci_ioreamp_bar() 也是调用的 ioremap()
     */
    adapter->bar0_addr = pci_iomap(pcidev, EDU_PCI_BAR0, adapter->len);
    if (!adapter->bar0_addr) {
        dev_err(&pcidev->dev, "Failed to iomap bar0\n");
        ret = -ENOMEM;
        goto err_release_region;
    }

    dev_info(&pcidev->dev, "MMIO mapped at %p, len=0x%llx\n", adapter->bar0_addr, adapter->len);

    /*
     * 对于 DMA 传输，需要分配两段 DMA 内存，分别作为主机侧的源地址和目的地址，
     * 分别用于 HOST_RAM->PCI_DEVICE 和 PCI_DEVICE->HOST_RAM 方向。
     * 可以使用这些 API：
     *      dma_alloc_coherent(..., GFP_KERNEL);
     *      pci_alloc_consistent(); // 其实调用的就是 dma_alloc_coherent(..., GFP_ATOMIC);
     */

    /*
     * register interrupt, Linux IRQ number (pcidev->irq) 是怎么来的？可以看看内核启动日志
     *
     * MSI 和 MSI-X 是 PCI 设备相比传统基于引脚的中断（Pin-based Interrupts）更高级的中断机制。
     * 其核心思想是：中断不再是一个物理的电信号，而是一种特殊的内存写入操作。
     *      相关内容见：hello_pcie_msix.c
     */
    ret = request_irq(pcidev->irq, hello_pci_irq_handler, IRQF_SHARED, "hello_pci", adapter);
    if (ret) {
        dev_err(&pcidev->dev, "Failed to request IRQ %d, ret=%d\n", pcidev->irq, ret);
        goto err_iounmap;
    }

    dev_info(&pcidev->dev, "IRQ %d requested\n", pcidev->irq); // IRQ 10 requested

    // 保存PCI设备和驱动数据
    adapter->pcidev = pcidev;
    pci_set_drvdata(pcidev, adapter);

    /****************************************************************/

    /* Enable interrupt on factorial completion and DMA transfer */
    edu_write32(adapter->bar0_addr, EDU_STATUS, EDU_STATUS_IRQ_FACT | EDU_STATUS_IRQ_DMA); // 函数退出前启用中断

    /* Verify device by reading identification register */
    ident = edu_get_ident(adapter->bar0_addr, &major, &minor);
    dev_info(&pcidev->dev, "EDU Device ID: 0x%08x (version %u.%u)\n", ident, major, minor);

    dev_info(&pcidev->dev, "EDU Device %s\n", edu_check_liveness(adapter->bar0_addr, 0xed) ? "liveness" : "lifelessness");

    /* Test: compute factorial to generate interrupt */
    // dev_info(&pcidev->dev, "Computing 10! to test interrupt...\n");
    // edu_write32(adapter->bar0_addr, EDU_FACTORIAL, 10);

    return 0;

err_iounmap:
    pci_iounmap(pcidev, adapter->bar0_addr);
err_release_region:
    pci_release_region(pcidev, EDU_PCI_BAR0);
err_disable_device:
    pci_disable_device(pcidev);
    return ret;
}

static void hello_pci_remove(struct pci_dev *pcidev)
{
    struct hello_pci_adapter *adapter = pci_get_drvdata(pcidev);
    uint32_t                  irq_status;

    dev_info(&pcidev->dev, "Removing EDU device\n");

    if (!adapter)
        return;

    /* Disable interrupts by software */
    irq_status = edu_read32(adapter->bar0_addr, EDU_IRQ_STATUS);
    irq_status &= ~(EDU_STATUS_IRQ_FACT | EDU_STATUS_IRQ_DMA);
    edu_write32(adapter->bar0_addr, EDU_STATUS, irq_status);

    free_irq(pcidev->irq, adapter);

    pci_iounmap(pcidev, adapter->bar0_addr);
    adapter->bar0_addr = NULL;
    adapter->len = 0;

    pci_release_region(pcidev, EDU_PCI_BAR0);

    pci_disable_device(pcidev);

    dev_info(&pcidev->dev, "Device removed\n");
}

static struct pci_driver hello_pci_driver = {
    .name = "hello_pcie", /* 驱动程序的名称 */
    /*
     * 指向设备驱动程序感兴趣的设备ID的一个列表，包括：
     * 厂商ID、设备ID、子厂商ID、子设备ID、类别、类别掩码、私有数据
     */
    .id_table = ids,
    /*
     * 对于 .id_table 中的每一个项，“匹配该驱动且未被其它驱动使用”的设备，
     * 在执行 pci_register_driver 时，会调用此回调函数；
     * 或者，如果以后插入一个新设备的话，只要满足上述条件也会调用该回调函数
     */
    .probe = hello_pci_probe,
    /*
     * 当驱动卸载或被该驱动管理的设备被卸下的时候，调用此函数
     */
    .remove = hello_pci_remove,
};

#if 1
static int __init hello_pci_init(void)
{
    return pci_register_driver(&hello_pci_driver);
}

static void __exit hello_pci_exit(void)
{
    return pci_unregister_driver(&hello_pci_driver);
}

module_init(hello_pci_init);
module_exit(hello_pci_exit);
#else
// 这是内核的一个宏定义，展开就是上面的init&exit部分
module_pci_driver(hello_pci_driver);
#endif

MODULE_AUTHOR("Learner Aha");
MODULE_LICENSE("Dual BSD/GPL");
