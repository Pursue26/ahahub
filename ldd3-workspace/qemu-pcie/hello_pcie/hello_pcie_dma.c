/*
 * hello_pcie.c - QEMU EDU PCI Device Driver
 *
 * Tested with: QEMU 4.2.1, Ubuntu 20.04.6, Kernel 5.4.0
 *              read/write register by devmem2 tools, but shall modify the source code from ulong to uint32_t
 *
 * Test Command:
 *      $ sudo echo "64" > /dev/hello_pci_cdev # 写入 64 字节随机数据到 EDU 设备（Host RAM -> EDU 的 DMA 传输）
 *      $ sudo cat /dev/hello_pci_cdev # 从 EDU 设备内存中读取对应字节的数据，如果读取的数据与随机写入的数据相同，说明 DMA 双向传输正常
 *      $ sudo dmesg # 查看消息
 */

#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>

#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/dma-mapping.h>
#include <linux/pci.h>
#include <linux/random.h>
#include <linux/spinlock.h>
#include <linux/wait.h>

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

    uint32_t          irq_status;
    int               dma_length; // 测试使用，记录write写入的长度，方便read时读取相应长度
    atomic_t          running; // 写者发出DMA请求，将它置1，触发中断后，中断处理函数内会将它从1变为0
    wait_queue_head_t r_wait; // 读者等待被中断唤醒
    spinlock_t        lock;

    dev_t          devno;
    struct cdev    chrdev;
    struct class  *class;
    struct device *device;
};

static struct hello_pci_adapter hello_adapter;

static inline void print_buffer(void *buffer, int length)
{
    for (int i = 0; i < length; i += sizeof(u32)) {
        if (i > 0 && i % 16 == 0) {
            printk(KERN_DEBUG "\n");
        }
        printk(KERN_DEBUG "%08X ", *(u32 *)((char *)buffer + i));
    }
    printk(KERN_DEBUG "\n");
}

static int pci_chrdev_open(struct inode *inode, struct file *filp)
{
    struct hello_pci_adapter *adapter = container_of(inode->i_cdev, struct hello_pci_adapter, chrdev);

    filp->private_data = adapter;

    init_waitqueue_head(&adapter->r_wait);

    dev_info(&adapter->pcidev->dev, "open a char dev with devno=(%d, %d)\n",
        MAJOR(adapter->devno), MINOR(adapter->devno));

    return 0;
}

static int pci_chrdev_release(struct inode *inode, struct file *filp)
{
    struct hello_pci_adapter *adapter = filp->private_data;

    dev_info(&adapter->pcidev->dev, "release a char dev with devno=(%d, %d)\n",
        MAJOR(adapter->devno), MINOR(adapter->devno));

    return 0;
}

static ssize_t pci_chrdev_write(struct file *filp, const char __user *buf, size_t count, loff_t *ppos)
{
    struct hello_pci_adapter *adapter = filp->private_data;
    char                      databuf[16];
    int                       ret = 0;
    int                       dma_length;
    void                     *rambuf_cpu_addr;
    dma_addr_t                rambuf_dma_addr;

    if (count >= sizeof(databuf)) {
        dev_err(&adapter->pcidev->dev, "input too long, max %zu bytes\n", sizeof(databuf) - 1);
        return -EINVAL;
    }

    ret = copy_from_user(databuf, buf, count);
    if (ret) {
        dev_err(&adapter->pcidev->dev, "failed to copy_from_user, ret=%d\n", ret);
        return -EFAULT;
    }
    databuf[count] = '\0';
    if (databuf[count - 1] == '\n' || databuf[count - 1] == '\r') // 去除可能的换行符
        databuf[count - 1] = '\0';

    // %i 会自动识别 0x、0X、0 前缀，甚至十进制数字
    if (sscanf(databuf, "%i", &dma_length) != 1) {
        dev_err(&adapter->pcidev->dev, "failed to parse databuf (%s)\n", databuf);
        return -EINVAL;
    }

    if (dma_length < 0 || dma_length > EDU_BUFFER_SIZE) {
        dev_err(&adapter->pcidev->dev, "dma length (%d) must be within the range [0, %d]\n", dma_length, EDU_BUFFER_SIZE);
        return -EINVAL;
    }

    // 分配DMA一致性内存，作为DMA传输的主机内存
    rambuf_cpu_addr = dma_alloc_coherent(&adapter->pcidev->dev, ALIGN(dma_length, PAGE_SIZE), &rambuf_dma_addr, GFP_KERNEL);
    if (!rambuf_cpu_addr) {
        dev_err(&adapter->pcidev->dev, "failed to alloc dma coherent memory\n");
        return -ENOMEM;
    }
    dev_info(&adapter->pcidev->dev, "rambuf_cpu_addr=0x%px, rambuf_dma_addr=0x%llx\n", rambuf_cpu_addr, (u64)rambuf_dma_addr);

    get_random_bytes(rambuf_cpu_addr, dma_length);

    dev_info(&adapter->pcidev->dev, "DMA tarnsfer from host RAM to QEMU EDU memory, DMA length %d\n", dma_length);

    // 置位标志后开始DMA传输，然后等待中断处理函数复位标志
    atomic_set(&adapter->running, 1);

    // DMA传输：从RAM到EDU设备内存
    spin_lock(&adapter->lock);
    ret = edu_dma_transfer(adapter->bar0_addr, (u64)rambuf_dma_addr, EDU_BUFFER_BASE, dma_length, EDU_DMA_DIR_TO_EDU, 1);
    spin_unlock(&adapter->lock);
    if (ret) {
        dev_err(&adapter->pcidev->dev, "failed to dma transfer, ret=%d\n", ret);
        goto out;
    }

    // 等待中断发生（DMA传输完成）将条件从1置为0
    wait_event_interruptible(adapter->r_wait, atomic_read(&adapter->running) == 0);
    if (adapter->irq_status & EDU_IRQ_DMA_COMPLETE) {
        dev_info(&adapter->pcidev->dev, "[RAM -> EDU] DMA transfer complete, RAM Buffer:\n");
        print_buffer(rambuf_cpu_addr, dma_length);
    }

    adapter->dma_length = dma_length;
    adapter->irq_status &= ~EDU_IRQ_DMA_COMPLETE;

    *ppos += count;

out:
    dma_free_coherent(&adapter->pcidev->dev, ALIGN(dma_length, PAGE_SIZE), rambuf_cpu_addr, rambuf_dma_addr);
    return ret ? ret : count; /* 返回实际写入的字节 */
}

static ssize_t pci_chrdev_read(struct file *filp, char __user *buf, size_t count, loff_t *ppos)
{
    struct hello_pci_adapter *adapter = filp->private_data;
    int                       ret = 0;
    int                       dma_length;
    void                     *rambuf_cpu_addr;
    dma_addr_t                rambuf_dma_addr;

    /* 写一次第一次，同时预防使用cat命令的多次读取（因为cat会读取整个文件，直到EOF、返回0才结束） */
    if (adapter->dma_length == 0) {
        dev_info(&adapter->pcidev->dev, "please exec write command before read\n");
        return 0;
    }

    // 等待中断发生（DMA传输完成）将条件从1置为0，或者没有中断
    wait_event_interruptible(adapter->r_wait, atomic_read(&adapter->running) == 0);

    dma_length = adapter->dma_length;

    // 分配DMA一致性内存，作为DMA传输的主机内存
    rambuf_cpu_addr = dma_alloc_coherent(&adapter->pcidev->dev, ALIGN(dma_length, PAGE_SIZE), &rambuf_dma_addr, GFP_KERNEL);
    if (!rambuf_cpu_addr) {
        dev_err(&adapter->pcidev->dev, "failed to alloc dma coherent memory\n");
        return -ENOMEM;
    }
    dev_info(&adapter->pcidev->dev, "rambuf_cpu_addr=0x%px, rambuf_dma_addr=0x%llx\n", rambuf_cpu_addr, (u64)rambuf_dma_addr);

    dev_info(&adapter->pcidev->dev, "DMA tarnsfer from QEMU EDU memory to host RAM, DMA length %d\n", dma_length);

    // 置位标志后开始DMA传输，然后等待中断处理函数复位标志
    atomic_set(&adapter->running, 1);

    // DMA传输：从EDU设备内存到RAM
    spin_lock(&adapter->lock);
    ret = edu_dma_transfer(adapter->bar0_addr, EDU_BUFFER_BASE, (u64)rambuf_dma_addr, dma_length, EDU_DMA_DIR_FROM_EDU, 1);
    spin_unlock(&adapter->lock);
    if (ret) {
        dev_err(&adapter->pcidev->dev, "failed to dma transfer\n");
        goto out;
    }

    wait_event_interruptible(adapter->r_wait, atomic_read(&adapter->running) == 0);
    if (adapter->irq_status & EDU_IRQ_DMA_COMPLETE) {
        dev_info(&adapter->pcidev->dev, "[EDU -> RAM] DMA transfer complete, DMA Buffer:\n");
        print_buffer(rambuf_cpu_addr, dma_length);
    }

    adapter->dma_length = 0;
    adapter->irq_status &= ~EDU_IRQ_DMA_COMPLETE;

    *ppos += count;

out:
    dma_free_coherent(&adapter->pcidev->dev, ALIGN(dma_length, PAGE_SIZE), rambuf_cpu_addr, rambuf_dma_addr);
    return ret ? ret : count; /* 不返回零，cat 命令继续读取，但好在函数入口加了检查 */
}

static struct file_operations pci_cdev_fops = {
    .owner = THIS_MODULE,
    .open = pci_chrdev_open,
    .release = pci_chrdev_release,
    .write = pci_chrdev_write,
    .read = pci_chrdev_read,
};

static irqreturn_t hello_pci_irq_handler(int irq, void *data)
{
    struct hello_pci_adapter *adapter = (struct hello_pci_adapter *)data;
    uint32_t                  irq_status;

    /* get irq status */
    irq_status = edu_read32(adapter->bar0_addr, EDU_IRQ_STATUS);

    if (!irq_status)
        return IRQ_NONE;

    /* clear irq status, write 1 to clear */
    edu_write32(adapter->bar0_addr, EDU_IRQ_ACK, irq_status);

    dev_info(&adapter->pcidev->dev, "receive a irq, irq status=0x%08x\n", irq_status);

    /* do somethings: wake up a waiting reader */
    adapter->irq_status = irq_status;
    atomic_set(&adapter->running, 0);
    wake_up_interruptible(&adapter->r_wait);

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

    /* Enable PCI device (both I/O and memory space) */
    ret = pci_enable_device(pcidev); // for pci_enable_device_mem(), only enable memory space
    if (ret) {
        dev_err(&pcidev->dev, "Failed to enable pci device, ret=%d\n", ret);
        return ret;
    }

    /* 设置主总线为 DMA 模式 */
    pci_set_master(pcidev);

    /*
     * 通过设置 DMA 掩码来改变地址长度。
     *
     * the EDU device supports only 28 bits (256 MiB) by default.
     *
     * 一般地，当设备支持 64 位地址总线时，使用 64 位掩码；否则，当设备
     * 支持 32 位地址总线时，就使用 32 位掩码。
     *
     * pci_set_dma_mask(pcidev, ..) 就是调用的 dma_set_mask(&pcidev->dev, ..)
     * pci_set_consistent_dma_mask(pcidev, ..) 就是调用的 dma_set_coherent_mask(&pcidev->dev, ..)
     *
     * pci_set_consistent_dma_mask() 会将掩码赋值给 pcidev->dev.coherent_dma_mask，
     * 当调用 dma_alloc_coherent() 申请 DMA 内存时，会检查 DMA 掩码，从而根据对应的掩码来分配内存。
     * 
     * 这两个 API 可以用一个 API 直接完成：dma_set_mask_and_coherent()
     */
    ret = pci_set_dma_mask(pcidev, DMA_BIT_MASK(28));
    if (!ret)
        ret = pci_set_consistent_dma_mask(pcidev, DMA_BIT_MASK(28));
    if (ret) {
        dev_err(&pcidev->dev, "Failed to set DMA mask with 28 bits, ret=%d\n", ret);
        goto err_disable_device;
    }
    dev_info(&pcidev->dev, "Using a 28 bits DMA mask\n");

    /* lspci -vvv -s 00:04.0 */
    adapter->start = pci_resource_start(pcidev, EDU_PCI_BAR0);
    adapter->len = pci_resource_len(pcidev, EDU_PCI_BAR0);
    adapter->size = resource_size(&pcidev->resource[EDU_PCI_BAR0]);
    adapter->flags = pci_resource_flags(pcidev, EDU_PCI_BAR0);

    dev_info(&pcidev->dev, "pci resource start=0x%llx, len=0x%llx, size=0x%llx, flags=0x%lx\n",
        adapter->start, adapter->len, adapter->size, adapter->flags);

    ret = pci_request_region(pcidev, EDU_PCI_BAR0, "hello_pcie");
    if (ret) {
        dev_err(&pcidev->dev, "Failed to request region, ret=%d\n", ret);
        goto err_disable_device;
    }

    adapter->bar0_addr = pci_iomap(pcidev, EDU_PCI_BAR0, adapter->len);
    if (!adapter->bar0_addr) {
        dev_err(&pcidev->dev, "Failed to iomap bar0\n");
        ret = -ENOMEM;
        goto err_release_region;
    }

    dev_info(&pcidev->dev, "MMIO mapped at %p, len=0x%llx\n", adapter->bar0_addr, adapter->len);

    ret = request_irq(pcidev->irq, hello_pci_irq_handler, IRQF_SHARED, "hello_pci", adapter);
    if (ret) {
        dev_err(&pcidev->dev, "Failed to request IRQ %d, ret=%d\n", pcidev->irq, ret);
        goto err_iounmap;
    }

    dev_info(&pcidev->dev, "IRQ %d requested\n", pcidev->irq);

    // 保存PCI设备和驱动数据
    adapter->pcidev = pcidev;
    pci_set_drvdata(pcidev, adapter);

    adapter->irq_status = 0;
    adapter->dma_length = 0;
    atomic_set(&adapter->running, 0);
    spin_lock_init(&adapter->lock);

    /****************************************************************/

    ret = alloc_chrdev_region(&adapter->devno, 0, 1, "hello_pci_cdev");
    if (ret) {
        dev_err(&pcidev->dev, "Failed to alloc a PCI char dev, ret=%d\n", ret);
        goto err_free_irq;
    }

    adapter->chrdev.owner = THIS_MODULE;
    cdev_init(&adapter->chrdev, &pci_cdev_fops);

    ret = cdev_add(&adapter->chrdev, adapter->devno, 1);
    if (ret) {
        dev_err(&pcidev->dev, "Failed to add a PCI char dev, ret=%d\n", ret);
        goto err_unregister_cdev;
    }

    adapter->class = class_create(THIS_MODULE, "hello_pci_cdev_class");
    if (IS_ERR(adapter->class)) {
        ret = PTR_ERR(adapter->class);
        dev_err(&pcidev->dev, "Failed to create a class for char dev, ret=%d\n", ret);
        goto err_del_cdev;
    }

    adapter->device = device_create(adapter->class, NULL, adapter->devno, NULL, "hello_pci_cdev");
    if (IS_ERR(adapter->device)) {
        ret = PTR_ERR(adapter->device);
        dev_err(&pcidev->dev, "Failed to create a device for char dev, ret=%d\n", ret);
        goto err_destroy_class;
    }

    /****************************************************************/

    /* Enable interrupt for DMA transfer */
    edu_write32(adapter->bar0_addr, EDU_STATUS, EDU_STATUS_IRQ_DMA); // 函数退出前启用中断

    /* Verify device by reading identification register */
    ident = edu_get_ident(adapter->bar0_addr, &major, &minor);
    dev_info(&pcidev->dev, "EDU Device ID: 0x%08x (version %u.%u)\n", ident, major, minor);

    dev_info(&pcidev->dev, "EDU Device %s\n", edu_check_liveness(adapter->bar0_addr, 0xed) ? "liveness" : "lifelessness");

    return 0;

err_destroy_class:
    class_destroy(adapter->class);
err_del_cdev:
    cdev_del(&adapter->chrdev);
err_unregister_cdev:
    unregister_chrdev_region(adapter->devno, 1);
err_free_irq:
    free_irq(pcidev->irq, adapter);
err_iounmap:
    pci_iounmap(pcidev, adapter->bar0_addr);
err_release_region:
    pci_release_region(pcidev, EDU_PCI_BAR0);
err_disable_device:
    pci_disable_device(pcidev);
    dev_err(&pcidev->dev, "errcode %d\n", ret);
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
    .name = "hello_pcie",
    .id_table = ids,
    .probe = hello_pci_probe,
    .remove = hello_pci_remove,
};

#if 1
static int __init hello_pci_init(void)
{
    return pci_register_driver(&hello_pci_driver);
}

static void __exit hello_pci_exit(void)
{
    struct hello_pci_adapter *adapter = &hello_adapter;

    if (adapter->pcidev) {
        cdev_del(&adapter->chrdev);
        unregister_chrdev_region(adapter->devno, 1);
        device_destroy(adapter->class, adapter->devno);
        class_destroy(adapter->class);
    }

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
