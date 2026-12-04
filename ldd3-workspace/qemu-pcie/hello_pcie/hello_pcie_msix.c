/*
 * hello_pcie.c - QEMU EDU PCI Device Driver
 *
 * Tested with: QEMU 4.2.1, Ubuntu 20.04.6, Kernel 5.4.0
 *              read/write register by devmem2 tools, but shall modify the source code from ulong to uint32_t
 * Test Command:
 *      $ ../devmem2 0xfea00008 w 8 # 计算 8 的阶乘，然后通过 dmesg 可以看到触发了中断，并完成了计算
 *      $ ../devmem2 0xfea00008     # 读取阶乘计算后的结果
 */

#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>

#include <linux/pci.h>

#include "../edu.h"

#define REQUST_IRQ_COUNT (1) // EDU 设备仅支持 MSI：MSI: Enable+ Count=1/1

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

    char *irq_names[REQUST_IRQ_COUNT];
    int   num_vecs;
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
    int                       ret, nvec, i;
    int                       irq_nums[REQUST_IRQ_COUNT];
    irq_handler_t             irq_cb[REQUST_IRQ_COUNT] = { hello_pci_irq_handler };

    dev_info(&pcidev->dev, "Probing EDU device\n");

    memset(adapter, 0, sizeof(*adapter));

    for (i = 0; i < REQUST_IRQ_COUNT; i++) {
        adapter->irq_names[i] = kzalloc(32 * sizeof(char), GFP_KERNEL);
        if (!adapter->irq_names[i]) {
            dev_err(&pcidev->dev, "Failed to alloc irq name\n");
            return -1;
        }
    }

    /*
     * Enable PCI device (both I/O and memory space)
     * 原理是：把 PCI 配置空间的 Command 寄存器的 bit0&bit1 置位
     * 参考：https://zhuanlan.zhihu.com/p/662317817
     */
    ret = pci_enable_device(pcidev); // for pci_enable_device_mem(), only enable memory space
    if (ret) {
        dev_err(&pcidev->dev, "Failed to enable pci device, ret=%d\n", ret);
        goto free_irqnames;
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
     *
     * 工作原理：当设备需要发起中断时，它会向一个特殊的内存地址执行一次写入操作。这个特殊的写入操作
     * 会被 CPU 的中断控制器识别，并转换成一个中断信号传递给 CPU。可以将这个过程理解为设备通过“写信”
     * （写入内存）而不是“敲门”（触发引脚）来通知 CPU。
     *
     * 传统基于引脚的中断 vs. MSI/MSI-X：
     * 1）避免中断共享：传统基于引脚的中断常被多个设备共享，导致中断发生时，内核需要逐一调用所有
     *      共享该中断的设备驱动处理程序，造成性能损耗。而 MSI/MSI-X 中断是独占的，不存在共享问题。
     * 2）保证数据一致性：在传统模式下，设备可能在数据尚未完全写入内存时就触发中断。为确保数据已就绪，
     *      驱动必须读取设备寄存器，这会增加开销。而 MSI/MSI-X 的“写入”操作严格遵守 PCI 事务排序规则，
     *      中断写入不会越过数据写入。因此，当中断产生时，可以确保所有数据已安全抵达内存。
     * 3）支持更多中断源：传统 PCI 设备每个功能（Function）通常只支持一个中断，导致驱动必须查询设备
     *      以确定具体事件，效率低下。MSI/MSI-X 允许设备支持多个中断，每个中断可分配给不同用途，
     *      从而简化并加速中断处理。
     *
     * MSI vs. MSI-X：
     * 1）中断数量：MSI 最多 32 个（且必须是 2 的幂次方），MSI-X 支持 1~2048 个。
     * 2）配置灵活性：MSI 所有中断配置（如地址、数据）基本相同，不能独立配置；MSI-X 每个中断可以独立配置。
     * 3）一个设备可能同时支持 MSI 和 MSI-X，但一次只能启用其中一种模式。
     *
     * 在 Linux 中使用 MSI/MSI-X：
     *      现代 Linux 内核推荐使用 pci_alloc_irq_vectors() 函数。该函数会自动选择最优的中断方式，
     *      优先尝试 MSI-X，然后是 MSI，最后回退到传统中断。如果希望只尝试 MSI-X，可以设置标志位为 PCI_IRQ_MSIX。
     *      其它的标志位有：PCI_IRQ_MSI | PCI_IRQ_LEGACY
     *
     * 驱动使用流程：
     *      1. 【非必须，且是针对MSIX的】调用 nvec = pci_msix_vec_count() 获取 MSI-X table 条目数量（也即设备能发送的 MSI-X 向量数量）。
     *      2. 调用 ret = pci_alloc_irq_vectors() 为设备分配 [min_vecs, max_vecs] 个中断向量，系统会尽可能多的申请。
     *      3. 可以通过 irq_num = pci_irq_vector() 获取 ret 个中断向量的中断号。
     *      4. 使用返回的 Linux IRQ number，通过 request_irq() 等函数注册中断处理程序。
     *      5. 在驱动移除或卸载时，调用 free_irq() 和 pci_free_irq_vectors() 释放资源。
     */

    // lspci -vvv -s 00:04.0 | grep Capabilities，EDU 设备仅支持 MSI：MSI: Enable+ Count=1/1
    // nvec = pci_msix_vec_count(pcidev);
    // if (nvec < 0) {
    //     dev_err(&pcidev->dev, "Failed to get MSI-X vector table entries, ret=%d\n", nvec);
    //     goto err_iounmap;
    // }
    // dev_info(&pcidev->dev, "get MSI/MSI-X vector table entries=%d\n", nvec);

    nvec = pci_alloc_irq_vectors(pcidev, REQUST_IRQ_COUNT, REQUST_IRQ_COUNT, PCI_IRQ_MSIX | PCI_IRQ_MSI);
    if (nvec < 0) {
        dev_err(&pcidev->dev, "Failed to alloc irq vectors, ret=%d\n", nvec);
        goto err_iounmap;
    }

    for (i = 0; i < nvec; i++) {
        irq_nums[i] = pci_irq_vector(pcidev, i);
        if (irq_nums[i] < 0)
            goto err_free_vectors;
        dev_info(&pcidev->dev, "%d-th IRQ number=%d\n", i, irq_nums[i]); // 0-th IRQ number=27
    }

    for (i = 0; i < nvec; i++) {
        snprintf(adapter->irq_names[i], 32, "hello_pci_%d", i);
        /*
         * 注册中断处理函数，MSI/MSI-X 不需要 IRQF_SHARED
         * 不同向量也可共用同一个处理函数，通过 data 字段区分处理逻辑
         */
        ret = request_irq(irq_nums[i], irq_cb[i], 0, adapter->irq_names[i], adapter);
        if (ret) {
            dev_err(&pcidev->dev, "Failed to request IRQ %d, ret=%d\n", irq_nums[i], ret);
            goto err_free_irq;
        }
        dev_info(&pcidev->dev, "MSI/MSI-X IRQ %d requested\n", irq_nums[i]);
    }
    i = 0; // 重置它，应对后续有 goto 异常

    // 保存PCI设备和驱动数据
    adapter->pcidev = pcidev;
    adapter->num_vecs = nvec;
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

err_free_irq:
    while (--i >= 0)
        free_irq(irq_nums[i], adapter);
err_free_vectors:
    pci_free_irq_vectors(pcidev);
err_iounmap:
    pci_iounmap(pcidev, adapter->bar0_addr);
err_release_region:
    pci_release_region(pcidev, EDU_PCI_BAR0);
err_disable_device:
    pci_disable_device(pcidev);
free_irqnames:
    for (i = 0; i < REQUST_IRQ_COUNT; i++) {
        if (adapter->irq_names[i])
            kfree(adapter->irq_names[i]);
    }
    return ret;
}

static void hello_pci_remove(struct pci_dev *pcidev)
{
    struct hello_pci_adapter *adapter = pci_get_drvdata(pcidev);
    uint32_t                  irq_status;
    int                       i;

    dev_info(&pcidev->dev, "Removing EDU device\n");

    if (!adapter)
        return;

    /* Disable interrupts by software */
    irq_status = edu_read32(adapter->bar0_addr, EDU_IRQ_STATUS);
    irq_status &= ~(EDU_STATUS_IRQ_FACT | EDU_STATUS_IRQ_DMA);
    edu_write32(adapter->bar0_addr, EDU_STATUS, irq_status);

    for (i = 0; i < adapter->num_vecs; i++)
        free_irq(pci_irq_vector(pcidev, i), adapter);
    
    pci_free_irq_vectors(pcidev);

    pci_iounmap(pcidev, adapter->bar0_addr);
    adapter->bar0_addr = NULL;
    adapter->len = 0;

    pci_release_region(pcidev, EDU_PCI_BAR0);

    pci_disable_device(pcidev);

    for (i = 0; i < REQUST_IRQ_COUNT; i++) {
        if (adapter->irq_names[i])
            kfree(adapter->irq_names[i]);
    }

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

MODULE_AUTHOR("Learner Aha");
MODULE_LICENSE("Dual BSD/GPL");
