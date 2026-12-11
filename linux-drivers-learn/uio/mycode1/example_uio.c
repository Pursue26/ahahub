#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>

#include <linux/mod_devicetable.h>
#include <linux/pci.h>
#include <linux/slab.h>
#include <linux/uio_driver.h>

/* 1. 定义设备私有数据结构（可选，这里用于存放模拟的"硬件"资源） */
struct example_uio_adapter {
    struct pci_dev *pcidev;
    struct uio_info info;
    void __iomem   *bar0_addr; // 模拟的设备寄存器虚拟地址
    int             irq; // 中断号
    u32             last_irq_status; // 缓存最近一次中断状态
};

/* 2. 内核中断处理函数（可选但推荐）
 * 这个函数在内核中断上下文中被调用，处理非常紧急或必须在内核完成的任务。
 * 对于大多数UIO用例，我们可以只在这里简单标记中断发生，然后唤醒用户空间。
 */
static irqreturn_t example_handler(int irq, struct uio_info *uinfo)
{
    /* 通常这里可以：
        a) 读取硬件中断状态寄存器并确认。
        b) 进行一些必须在中断上下文中完成的紧急处理。
        c) 对于UIO，最重要的是调用 uio_event_notify() 通知用户空间。
     */
    struct example_uio_adapter *adapter = container_of(uinfo, struct example_uio_adapter, info);
    uint32_t                    irq_status;

    dev_info(&adapter->pcidev->dev, "called, debug prints for testing additional interruptions\n");

    // 假设我们有一个状态寄存器，读取并清除中断标志
    irq_status = ioread32(adapter->bar0_addr + 0x24); // QEMU EDU Interrupt Status Register

    if (!irq_status)
        return IRQ_NONE;

    dev_info(&adapter->pcidev->dev, "receive a irq, irq status=0x%08x\n", irq_status);

#if 1 /* 最好在内核驱动清除中断标志，但也可以在用户态清除中断标志（处理好频繁中断的问题） */
    // 写回以清除中断标志。如果不清除会产生中断风暴，但如果在内核驱动中清除，
    // 用户态驱动会丢失本次中断的状态（即清除前的 irq_status 值）。
    iowrite32(irq_status, adapter->bar0_addr + 0x64);

    // 为了不产生中断风暴，同时用户态驱动能感知到此次中断的中断源，
    // 我们缓存 irq_status 值到 sys 文件系统中，供用户态驱动读取
    adapter->last_irq_status = irq_status;

    /* 使用 uio_event_notify() 通知用户空间有中断发生，唤醒 read 同步等待读者和 poll 异步等待读者。
     * 这个通知在 handler 返回 IRQ_HANDLED 时被 UIO 框架执行了，所以不需要再在这里执行了。
     */
#endif

    /* 返回 IRQ_HANDLED 表示中断已处理，这时 UIO 内核驱动将调用 uio_event_notify() 通知用户空间的读者 */
    return IRQ_HANDLED;
}

static int example_irqcontrol(struct uio_info *uinfo, s32 irq_on)
{
    struct example_uio_adapter *adapter = container_of(uinfo, struct example_uio_adapter, info);

    if (irq_on) {
        /* EDU：写 0x20 的 bit7 = 1 触发中断；使能逻辑上允许后续 raise */
        iowrite32(0x80, adapter->bar0_addr + 0x20);
    } else {
        /* 禁用：先清挂起中断，再确保不再 raise */
        iowrite32(0xFFFFFFFF, adapter->bar0_addr + 0x64); /* 清所有挂起 */
        iowrite32(0x00, adapter->bar0_addr + 0x20); /* 不 raise */
    }

    return 0;
}

static ssize_t last_irq_status_show(struct device *dev, struct device_attribute *attr, char *buf)
{
    struct pci_dev             *pcidev = to_pci_dev(dev);
    struct example_uio_adapter *adapter = pci_get_drvdata(pcidev);

    return sprintf(buf, "0x%08x\n", adapter->last_irq_status);
}
static DEVICE_ATTR_RO(last_irq_status);

/* 3. 探测函数：当设备匹配时被调用 */
static int example_uio_probe(struct pci_dev *pcidev, const struct pci_device_id *id)
{
    struct example_uio_adapter *adapter;
    int                         ret;

    /* 分配我们的私有数据结构 */
    adapter = kzalloc(sizeof(*adapter), GFP_KERNEL);
    if (!adapter)
        return -ENOMEM;

    /* 使能PCI设备 */
    ret = pci_enable_device(pcidev);
    if (ret) {
        dev_err(&pcidev->dev, "Failed to enable PCI device\n");
        return ret;
    }

    /* 设置主总线为 DMA 模式 */
    pci_set_master(pcidev);

    /* 申请PCI BAR区域 */
    ret = pci_request_region(pcidev, 0, "example-uio");
    if (ret) {
        dev_err(&pcidev->dev, "Failed to request PCI region bar 0\n");
        return ret;
    }

    adapter->pcidev = pcidev;
    adapter->irq = pcidev->irq;

    /* 设置 uio_info 结构体 —— 这是核心！ */
    adapter->info.name = "example-uio-device";
    adapter->info.version = "1.0";
    adapter->info.irq = pcidev->irq; // 使用PCI设备的中断号
    adapter->info.handler = example_handler; // 关联我们的内核中断处理例程
    adapter->info.irqcontrol = example_irqcontrol;
    adapter->info.release = NULL; // 设备释放时的回调，可为NULL

    /* 设置内存映射区域：这是用户空间能mmap到的"硬件"内存 */
    adapter->info.mem[0].name = "device_registers";
    adapter->info.mem[0].addr = pci_resource_start(pcidev, 0); // BAR0物理起始地址
    adapter->info.mem[0].size = pci_resource_len(pcidev, 0); // BAR0区域大小
    adapter->info.mem[0].memtype = UIO_MEM_PHYS; // 类型为物理内存
    adapter->info.mem[0].offs = 0;

    dev_info(&pcidev->dev, "pci resource start=0x%llx, len=0x%llx, size=0x%llx, flags=0x%lx, irq=%d\n",
        pci_resource_start(pcidev, 0), pci_resource_len(pcidev, 0),
        resource_size(&pcidev->resource[0]), pci_resource_flags(pcidev, 0), pcidev->irq);

    /* 在驱动中映射到内核虚拟地址，便于内部访问 */
    adapter->bar0_addr = pci_iomap(pcidev, 0, pci_resource_len(pcidev, 0));
    if (!adapter->bar0_addr) {
        dev_err(&pcidev->dev, "Failed to iomap PCI BAR0\n");
        return -ENOMEM;
    }

    /* 4. 注册UIO设备！ */
    ret = uio_register_device(&pcidev->dev, &adapter->info);
    if (ret) {
        dev_err(&pcidev->dev, "Unable to register UIO device\n");
        return ret;
    }

    dev_info(&pcidev->dev, "Example UIO device successfully registered\n");

    /* 将私有数据关联到PCI设备 */
    pci_set_drvdata(pcidev, adapter);

    ret = device_create_file(&pcidev->dev, &dev_attr_last_irq_status);
    if (ret) {
        dev_err(&pcidev->dev, "Failed to create sysfs attribute\n");
        return ret;
    }

    /* Enable interrupt on factorial completion */
    iowrite32(0x80, adapter->bar0_addr + 0x20); // probe 函数退出前启用中断

    dev_info(&pcidev->dev, "Probe done\n");

    return 0;
}

/* 5. 移除函数 */
static void example_uio_remove(struct pci_dev *pcidev)
{
    struct example_uio_adapter *adapter = pci_get_drvdata(pcidev);

    /* Disable interrupts by software */
    iowrite32(0, adapter->bar0_addr + 0x20);

    device_remove_file(&pcidev->dev, &dev_attr_last_irq_status);
    uio_unregister_device(&adapter->info);

    pci_iounmap(pcidev, adapter->bar0_addr);
    adapter->bar0_addr = NULL;
    pci_release_region(pcidev, 0);
    pci_disable_device(pcidev);

    kfree(adapter);

    dev_info(&pcidev->dev, "Example UIO device has been uninstalled\n");
}

/* 6. 定义PCI设备ID表 */
static const struct pci_device_id ids[] = {
    { PCI_DEVICE(0x1234, 0x11e8) }, // 我们使用QEMU的EDU设备
    { /* sentinel */ }
};
MODULE_DEVICE_TABLE(pci, ids);

/* 7. PCI驱动结构体 */
static struct pci_driver example_uio_driver = {
    .probe = example_uio_probe,
    .remove = example_uio_remove,
    .name = "example-uio",
    .id_table = ids,
};

module_pci_driver(example_uio_driver);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Aha");
MODULE_DESCRIPTION("A Minimal Example UIO Kernel Driver");
