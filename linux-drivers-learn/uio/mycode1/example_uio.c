#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>

#include <linux/mod_devicetable.h>
#include <linux/pci.h>
#include <linux/slab.h>
#include <linux/uio_driver.h>

/* 1. 定义设备私有数据结构（可选，这里用于存放模拟的"硬件"资源） */
struct example_uio_dev {
    struct uio_info info;
    void __iomem   *hw_regs; // 模拟的设备寄存器虚拟地址
    int             irq; // 中断号
};

/* 2. 内核中断处理函数（可选但推荐）
 * 这个函数在内核中断上下文中被调用，处理非常紧急或必须在内核完成的任务。
 * 对于大多数UIO用例，我们可以只在这里简单标记中断发生，然后唤醒用户空间。
 */
static irqreturn_t example_handler(int irq, struct uio_info *dev_info)
{
    /* 通常这里可以：
        a) 读取硬件中断状态寄存器并确认。
        b) 进行一些必须在中断上下文中完成的紧急处理。
        c) 对于UIO，最重要的是调用 uio_event_notify() 通知用户空间。
     */
    struct example_uio_dev *dev = container_of(dev_info, struct example_uio_dev, info);

    // 假设我们有一个状态寄存器，读取并清除中断标志
    // ioread32(dev->hw_regs + INTR_STATUS_REG);

    /* 通知用户空间有中断发生 */
    uio_event_notify(dev_info);

    /* 返回IRQ_HANDLED表示中断已处理 */
    return IRQ_HANDLED;
}

/* 3. 探测函数：当设备匹配时被调用 */
static int example_uio_probe(struct pci_dev *pdev, const struct pci_device_id *id)
{
    struct device          *dev = &pdev->dev;
    struct example_uio_dev *priv;
    int                     ret;

    /* 分配我们的私有数据结构 */
    priv = devm_kzalloc(dev, sizeof(*priv), GFP_KERNEL);
    if (!priv)
        return -ENOMEM;

    /* 使能PCI设备 */
    ret = pcim_enable_device(pdev);
    if (ret) {
        dev_err(dev, "Failed to enable PCI device\n");
        return ret;
    }

    /* 申请PCI BAR区域 */
    ret = pci_request_region(pdev, 0, "example-uio");
    if (ret) {
        dev_err(dev, "Failed to request PCI region bar 0\n");
        return ret;
    }

    /* 设置 uio_info 结构体 —— 这是核心！ */
    priv->info.name = "example-uio-device";
    priv->info.version = "1.0";
    priv->info.irq = pdev->irq; // 使用PCI设备的中断号
    priv->info.handler = example_handler; // 关联我们的内核中断处理例程
    priv->info.release = NULL; // 设备释放时的回调，可为NULL

    /* 设置内存映射区域：这是用户空间能mmap到的"硬件"内存 */
    priv->info.mem[0].name = "device_registers";
    priv->info.mem[0].addr = pci_resource_start(pdev, 0); // BAR0物理起始地址
    priv->info.mem[0].size = pci_resource_len(pdev, 0); // BAR0区域大小
    priv->info.mem[0].memtype = UIO_MEM_PHYS; // 类型为物理内存

    dev_info(&pdev->dev, "pci resource start=0x%llx, len=0x%llx, size=0x%llx, flags=0x%lx\n",
        pci_resource_start(pdev, 0), pci_resource_len(pdev, 0),
        resource_size(&pdev->resource[0]), pci_resource_flags(pdev, 0));

    /* 在驱动中映射到内核虚拟地址，便于内部访问 */
    priv->hw_regs = pcim_iomap(pdev, 0, 0);
    if (!priv->hw_regs) {
        dev_err(dev, "Failed to iomap PCI BAR0\n");
        return -ENOMEM;
    }

    /* 4. 注册UIO设备！ */
    ret = uio_register_device(dev, &priv->info);
    if (ret) {
        dev_err(dev, "Unable to register UIO device\n");
        return ret;
    }

    /* 将私有数据关联到PCI设备 */
    pci_set_drvdata(pdev, priv);
    dev_info(dev, "Example UIO device successfully registered\n");
    return 0;
}

/* 5. 移除函数 */
static void example_uio_remove(struct pci_dev *pdev)
{
    struct example_uio_dev *priv = pci_get_drvdata(pdev);
    uio_unregister_device(&priv->info);
    dev_info(&pdev->dev, "Example UIO device has been uninstalled\n");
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
