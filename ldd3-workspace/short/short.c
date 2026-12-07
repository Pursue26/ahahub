/*
 * short.c -- Simple Hardware Operations and Raw Tests
 * short.c -- also a brief example of interrupt handling ("short int")
 *
 * All it does is read and write a few 8-bit ports, starting from the one you select at load time.
 * By default, it uses the port range assigned to the parallel interface of the PC.
 * Each device node (with a unique minor number) accesses a different port.
 * The short driver doesn’t do anything useful; it just isolates for external use
 * as a single instruction acting on a port.
 *
 * As far as short is concerned, /dev/short0 writes to and reads from the 8-bit port located at
 * the I/O address base (0x378 unless changed at load time). /dev/short1 writes to
 * the 8-bit port located at base + 1, and so on up to base + 7.
 *
 * To demonstrate the use of all the I/O instructions, there are three variations of
 * each short device: /dev/short0 performs the loop just shown, /dev/short0p uses outb_p and inb_p
 * in place of the “fast” functions, and /dev/short0s uses the string instructions.
 * There are eight such devices, from short0 to short7. Although the PC parallel interface has
 * only three ports, you may need more of them if using a different I/O device to run your tests.
 *
 * The short can be used to access I/O memory as well. To this aim, you must tell it to use
 * I/O memory at load time; also, you need to change the base address to make it point to your I/O region.
 *
 * For example, this is how we used short to light the debug LEDs on a MIPS development board:
 *      mips.root# insmod short use_mem=1 base=0xb7ffffc0
 *      mips.root# echo -n 7 > /dev/short0
 */

/*
 * FIXME: this driver is not safe with concurrent readers or
 * writers.
 */

#include <linux/init.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/version.h>

#include <linux/cdev.h>
#include <linux/delay.h> /* udelay */
#include <linux/errno.h> /* error codes */
#include <linux/fs.h> /* everything... */
#include <linux/interrupt.h>
#include <linux/ioport.h>
#include <linux/kdev_t.h>
#include <linux/kernel.h> /* printk() */
#include <linux/mm.h>
#include <linux/poll.h>
#include <linux/sched.h>
#include <linux/sched/signal.h>
#include <linux/slab.h>
#include <linux/wait.h>
#include <linux/workqueue.h>

#include <asm/io.h>

#define SHORT_NR_PORTS (8) /* 默认端口数量 */

struct short_dev {
    struct cdev cdev;
};

struct short_dev short_device;

/*
 * 所有参数都没有 "short_" 前缀，以便在指定参数的模块载入时减少输入
 */

static int major = 0; /*默认动态分配*/
module_param(major, int, 0);

static int use_mem = 0; /* 默认是 I/O-mapped */
module_param(use_mem, int, 0);

/* default is the first printer port on PC's. "short_base" is there too
   because it's what we want to use in the code */
static unsigned long base = 0x378;
unsigned long        short_base = 0;
module_param(base, ulong, 0);

static int wq = 0; /* 选择载入时是否使用 workqueue */
module_param(wq, int, 0);

static int tasklet = 0; /* 选择载入时是否使用 tasklet */
module_param(tasklet, int, 0);

unsigned long          short_buffer = 0;
volatile unsigned long short_head;
volatile unsigned long short_tail;
DECLARE_WAIT_QUEUE_HEAD(short_queue);

/* Set up our tasklet if we're doing that. */
#if (LINUX_VERSION_CODE < KERNEL_VERSION(5, 4, 0))
void short_do_tasklet(unsigned long);
DECLARE_TASKLET(short_tasklet, short_do_tasklet, 0);
#else
void short_do_tasklet(struct tasklet_struct *);
DECLARE_TASKLET(short_tasklet, short_do_tasklet);
#endif

int short_open(struct inode *inode, struct file *filp)
{
    if (iminor(inode) & 0x80)
        filp->f_op = NULL; /* TODO */

    return 0;
}

int short_release(struct inode *inode, struct file *filp)
{
    return 0;
}

/* first, the port-oriented device 面向端口的设备 */

enum short_modes {
    SHORT_DEFAULT = 0, // I/O port 的 inb 多次读取
    SHORT_PAUSE, // I/O port 的 inb_p 多次读取，每次 I/O 操作后有一个小延迟
    SHORT_STRING, // I/O port 的 insb 连续读取
    SHORT_MEMORY // I/O memory 的 ioread8 多次读取
};

ssize_t do_short_read(struct inode *inode, struct file *filp, char __user *buf,
    size_t count, loff_t *f_pos)
{
    int            retval = count;
    int            minor = iminor(inode);
    unsigned long  port = short_base + (minor & 0x0f); /* used for I/O port */
    void          *address = (void *)short_base + (minor & 0x0f); /* used for I/O memory */
    int            mode = (minor & 0x70) >> 4;
    unsigned char *kbuf, *ptr;

    kbuf = kmalloc(count, GFP_KERNEL);
    if (!kbuf) {
        printk(KERN_ERR "kmalloc failed\n");
        return -ENOMEM;
    }
    ptr = kbuf;

    if (use_mem)
        mode = SHORT_MEMORY;

    switch (mode) {
    case SHORT_DEFAULT:
        while (count--) {
            *(ptr++) = inb(port);
            rmb();
        }
        break;

    case SHORT_PAUSE:
        while (count--) {
            *(ptr++) = inb_p(port);
            rmb();
        }
        break;

    case SHORT_STRING:
        /* 从 I/O port 连续读取 count 个 8-bit 数据到 ptr 开始的缓冲区 */
        insb(port, ptr, count);
        rmb();
        break;

    case SHORT_MEMORY:
        while (count--) {
            *(ptr++) = ioread8(address);
            rmb();
        }
        break;

    default: /* no more modes defined by now */
        retval = -EINVAL;
        break;
    }

    if (retval > 0 && copy_to_user(buf, kbuf, retval)) {
        printk(KERN_ERR "failed to copy_to_user\n");
        return -EFAULT;
    }

    kfree(kbuf);

    return retval;
}

/*
 * Version-specific methods for the fops structure.  FIXME don't need anymore.
 */
ssize_t short_read(struct file *filp, char __user *buf, size_t count, loff_t *f_pos)
{
    return do_short_read(file_dentry(filp)->d_inode, filp, buf, count, f_pos);
}

ssize_t do_short_write(struct inode *inode, struct file *filp, const char __user *buf,
    size_t count, loff_t *f_pos)
{
    int            retval = count;
    int            minor = iminor(inode);
    unsigned long  port = short_base + (minor & 0x0f); /* used for I/O port */
    void          *address = (void *)short_base + (minor & 0x0f); /* used for I/O memory */
    int            mode = (minor & 0x70) >> 4;
    unsigned char *kbuf, *ptr;

    kbuf = kmalloc(count, GFP_KERNEL);
    if (!kbuf) {
        printk(KERN_ERR "kmalloc failed\n");
        return -ENOMEM;
    }
    ptr = kbuf;

    /* 先把用户数据写到内核缓冲区，再将内核缓冲区写入 I/O 端口 */
    if (copy_from_user(kbuf, buf, count)) {
        printk(KERN_ERR "failed to copy_from_user\n");
        return -EFAULT;
    }

    if (use_mem)
        mode = SHORT_MEMORY;

    switch (mode) {
    case SHORT_DEFAULT:
        while (count--) {
            outb(*(ptr++), port);
            wmb();
        }
        break;

    case SHORT_PAUSE:
        while (count--) {
            outb_p(*(ptr++), port);
            wmb();
        }
        break;

    case SHORT_STRING:
        /* 从 I/O port 连续写入 count 个 8-bit 数据到 ptr 开始的缓冲区 */
        outsb(port, ptr, count);
        wmb();
        break;

    case SHORT_MEMORY:
        while (count--) {
            iowrite8(*(ptr++), address);
            wmb();
        }
        break;

    default: /* no more modes defined by now */
        retval = -EINVAL;
        break;
    }

    kfree(kbuf);

    return retval;
}

/*
 * You can run the following command to light your LEDs:
 *      echo -n "any string" > /dev/short0 # 没有 -n 会自动增加\r\n
 */
ssize_t short_write(struct file *filp, const char __user *buf, size_t count,
    loff_t *f_pos)
{
    return do_short_write(file_dentry(filp)->d_inode, filp, buf, count, f_pos);
}

unsigned int short_poll(struct file *filp, poll_table *wait)
{
    return POLLIN | POLLRDNORM | POLLOUT | POLLWRNORM;
}

static struct file_operations short_ops = {
    .owner = THIS_MODULE,
    .read = short_read,
    .write = short_write,
    .poll = short_poll,
    .open = short_open,
    .release = short_release,
};

static void short_setup_cdev(struct short_dev *dev, int index)
{
    int err, devno = MKDEV(major, index);

    cdev_init(&dev->cdev, &short_ops);
    dev->cdev.owner = THIS_MODULE;

    err = cdev_add(&dev->cdev, devno, 1);
    /* 最好优雅的处理失败 */
    if (err)
        printk(KERN_ERR "short: error %d adding short%d", err, index);
}

/*
 * The following two functions are equivalent to the previous one,
 * but split in top and bottom half. First, a few needed variables
 */

static struct work_struct short_work;

#if (LINUX_VERSION_CODE < KERNEL_VERSION(5, 4, 0))
void short_do_tasklet(unsigned long unused)
#else
void short_do_tasklet(struct tasklet_struct *unused)
#endif
{
}

/* Finally, init and cleanup */

static int __init short_init(void)
{
    unsigned long short_phys_base;
    dev_t         dev;
    int           result;

    /*
     * first, sort out the base/short_base ambiguity: we'd better
     * use short_base in the code, for clarity, but allow setting
     * just "base" at load time. Same for "irq".
     */
    short_base = base;

    /* 获取我们需要的资源 */
    if (!use_mem) {
        if (!request_region(short_base, SHORT_NR_PORTS, "short")) {
            printk(KERN_ERR "short: can't get I/O port address 0x%lx\n", short_base);
            return -ENODEV;
        }
    } else {
        short_phys_base = short_base; // 保存原始物理地址

        /* 分配后使用I/O内存区域 */
        if (!request_mem_region(short_phys_base, SHORT_NR_PORTS, "short")) {
            printk(KERN_ERR "short: can't get I/O mem address 0x%lx\n", short_phys_base);
            return -ENODEV;
        }

        /*
         * You must call request_mem_region() before ioremap() to claim the region.
         * 如果没有request_mem_region时：
         *      另一个驱动可能已经映射了同一段物理地址，你会完全不知情，导致两个驱动互相干扰。
         *      例如，两个驱动都认为自己独占short_phys_base，驱动A写数据，驱动B的控制寄存器被意外修改
         *      结果，硬件行为异常、甚至系统崩溃
         *
         * request_mem_region 会在内核的I/O内存注册表（/proc/iomem）中记录
         */

        /* also, ioremap it: 在访问I/O内存之前，需要建立映射（不能直接使用解引用指针的方式访问） */
        short_base = (unsigned long)ioremap(short_phys_base, SHORT_NR_PORTS);
        if (!short_base) {
            printk(KERN_ERR "short: can't remap I/O mem address 0x%lx\n", short_phys_base);
            release_mem_region(short_phys_base, SHORT_NR_PORTS);
            return -ENOMEM;
        }
    }

    /* 这里，注册我们的字符设备 - 此后不应该再发生故障 */
    if (major) {
        dev = MKDEV(major, 0);
        result = register_chrdev_region(dev, SHORT_NR_PORTS, "short");
    } else {
        result = alloc_chrdev_region(&dev, 0, SHORT_NR_PORTS, "short");
        major = MAJOR(dev);
    }

    if (result < 0) {
        printk(KERN_ERR "short: can't get major number\n");

        if (!use_mem) {
            release_region(short_base, SHORT_NR_PORTS);
        } else {
            iounmap((void __iomem *)short_base); // 先unmap
            release_mem_region(short_phys_base, SHORT_NR_PORTS); // 再释放资源
        }

        return result;
    }

    short_setup_cdev(&short_device, 0);

    /* 获取一块物理页面，并初始化头尾指针地址 */
    short_buffer = __get_free_pages(GFP_KERNEL, 0); /* never fails */ /* FIXME */
    short_head = short_tail = short_buffer;

    /*
     * fill the workqueue structure, used for the bottom half handler.
     * The case is there to prevent warnings about the type of the (unused) argument.
     */
    INIT_WORK(&short_work, (void (*)(struct work_struct *))short_do_tasklet);

    return 0;
}

static void __exit short_cleanup(void)
{
    cdev_del(&short_device.cdev);
    unregister_chrdev_region(MKDEV(major, 0), SHORT_NR_PORTS);

    if (!use_mem) {
        release_region(short_base, SHORT_NR_PORTS);
    } else {
        iounmap((void __iomem *)short_base); // 先unmap
        release_mem_region(base, SHORT_NR_PORTS); // 再释放资源
    }

    if (short_buffer)
        free_page(short_buffer);
}

module_init(short_init);
module_exit(short_cleanup);

MODULE_AUTHOR("Learner Aha");
MODULE_LICENSE("Dual BSD/GPL");

/*
I/O port:
    <linux/ioport.h>
    <asm/io.h>
    <sys/io.h> // 用户空间操作I/O端口的库。gcc -O选项；root权限ioperm、iopl获取I/O端口操作的权限；无这些函数则可以使用/dev/port设备文件访问I/O端口

分配I/O端口前，应该先注册你期望的I/O端口，以确保你自己对这些端口的独占访问。
    // 安全、原子地注册一组端口，起始于first，name是驱动的名字
    struct resource *request_region(unsigned long first, unsigned long n, const char *name);
    void release_region(unsigned long start, unsigned long n); // 模块卸载时，归还一组端口给系统

操作I/O端口：需要严格区分8/16/32bit端口，不能混用——必须调用不同的函数来访问不同大小的端口。
仅支持内存映射I/O的计算机体系结构，通过将端口地址重新映射到内存地址来注册假端口I/O，并且内核向驱动程序隐藏详细信息以简化可移植性。
    unsigned inb(unsigned port); // 读8-bit端口，参数和返回值类型取决于架构，可能是ulong或ushort
    void outb(unsgined char byte, unsigned port); // 向端口写入一个字节
    unsigned inw(unsigned port); // 读16-bit端口
    void outw(unsigned short word, unsigned port);
    unsigned inl(unsigned port); // 读32-bit端口
    void outl(unsigned longword, unsigned port); // longword可能是ulong或uint
    即时在64-bit架构上，也没有64-bit端口。

    // 字符串I/O操作函数族
    insb(unsigned port, void *buf, unsigned long cnt);   // 读字节 (8-bit) 到 8-bit 端口
    insw(unsigned port, void *buf, unsigned long cnt);   // 读字 (16-bit) 到 16-bit 端口
    insl(unsigned port, void *buf, unsigned long cnt);   // 读双字 (32-bit) 到 32-bit 端口

    outsb(unsigned port, void *buf, unsigned long cnt);  // 写字节 (8-bit) 到 8-bit 端口
    outsw(unsigned port, void *buf, unsigned long cnt);  // 写字 (16-bit) 到 16-bit 端口
    outsl(unsigned port, void *buf, unsigned long cnt);  // 写双字 (32-bit) 到 32-bit 端口

    【注意】单字/双字I/O函数（如inw, outw）会帮你做字节序转换，而字符串I/O函数（如insw, outsw）不会。

-----------------------------------------------------------------------------------------

I/O memory:
    <linux/ioport.h>
    <asm/io.h>

尽管 I/O 端口在 x86 领域很流行，但与设备通信的主要机制是通过内存映射寄存器和设备内存。
I/O 内存只是一个类似于 RAM 的位置区域，设备通过总线向处理器提供该区域。
I/O 内存可能通过页表访问，也可能不通过页表访问。
    当访问通过页表时，内核必须首先安排物理地址对驱动程序可见，这通常意味着您必须在执行任何 I/O 之前调用 ioremap。
    如果不需要页表，I/O 内存位置看起来非常像 I/O 端口，您可以使用适当的包装函数读取和写入它们。
不鼓励直接使用指向 I/O 内存的指针访问I/O内存。
    用于访问 I/O 内存的包装函数在所有平台上都是安全的，并且只要直接指针解引用可以执行该操作，就会被优化。

分配后使用I/O内存区域（所有I/O内存分配都列在/proc/iomem中）：
    struct resource *request_mem_region(unsigned long start, unsigned long len, char *name);
    void release_mem_region(unsigned ling start, unsigned long len);

在访问I/O内存之前，分配 I/O 内存并不是唯一需要的步骤。您还必须确保内核可以访问此 I/O 内存。获取 I/O 内存不仅仅是
解引用指针的问题；在许多系统上，I/O 内存根本无法通过这种方式直接访问。因此必须使用 ioremap 建立映射。
    void *ioremap(unsigned long phys_addr, unsigned long size);
    void *ioremap_nocache(unsigned long phys_addr, unsigned long size);
    void *iounmap(void *addr);

正式访问I/O内存（ioread 和 iowrite 后记得加 rmb 或 wmb 内存屏障）：
    unsigned int ioread8(void *addr); // 参数 addr 是 ioremap 的返回值（可能有一个整数偏移）
    unsigned int ioread16(void *addr);
    unsigned int ioread32(void *addr);

    void iowrite8(u8 value, void *addr);
    void iowrite16(u16 value, void *addr);
    void iowrite32(u32 value, void *addr);

    void ioread8_rep(void *addr, void *buf, unsigned long count); // rep=repeating, 连续读取 count 个 字节到 buf 中
    void ioread16_rep(void *addr, void *buf, unsigned long count); // 连续读取 count 个 16-bit 到 buf 中
    void ioread32_rep(void *addr, void *buf, unsigned long count);
    void iowrite8_rep(void *addr, const void *buf, unsigned long count);
    void iowrite16_rep(void *addr, const void *buf, unsigned long count);
    void iowrite32_rep(void *addr, const void *buf, unsigned long count);

    void memset_io(void __iomem *addr, u8 value, unsigned int count); // Set a range of I/O memory to a given value.
    void memcpy_fromio(void *buffer, const void __iomem *addr, unsigned int count); // Copy a block of data from I/O memory.
    void memcpy_toio(void __iomem *dest, const void *addr, unsigned int count); // Copy a block of data to I/O memory.

    u8      readb(const volatile void __iomem *addr); // 有效但安全性角度，不建议使用的一组 I/O 内存访问函数
    u16     readw(const volatile void __iomem *addr);
    u32     readl(const volatile void __iomem *addr);
    u64     readq(const volatile void __iomem *addr); // quad-word (8-byte)
    void    writeb(u8 b, volatile void __iomem *addr);
    void    writew(u16 b, volatile void __iomem *addr);
    void    writel(u32 b, volatile void __iomem *addr);
    void    writeq(u64 b, volatile void __iomem *addr);

有些硬件的驱动在一些版本使用 I/O 端口，而其他版本则使用 I/O 内存。两种情况下导出到处理器的寄存器都是相同的，但访问方法不同。
为了让处理此类硬件的驱动程序更轻松，并最小化 I/O 端口和内存访问之间的明显差异，内核提供了一个名为 ioport_map 的函数。
该函数重新映射 count 个 I/O 端口并使它们看起来像 I/O 内存。从那时起，驱动程序可能会在返回的地址上使用 ioread8 等，并忘记它正在使用 I/O 端口。
这些功能使 I/O 端口看起来像内存。但请注意，I/O 端口仍必须使用 request_region 进行分配，然后才能以这种方式重新映射。
    void __iomem *ioport_map(unsigned long port, unsigned int count);
    void ioport_unmap(void __iomem *addr);

-----------------------------------------------------------------------------------------

中断处理 interrupt handler：
    中断是硬件发出的信号，以引起 CPU 的注意。
    在大部分场景，一个驱动需要注册一个处理函数——用于设备的中断，并在合适的时机处理它。
    中断处理会与其它代码并发执行。因此，需要考虑数据结构和硬件资源的竞态处理。
    一个驱动模块应在使用中断前，请求对应的中断通道；同时，在不使用后释放中断通道。
    因为中断线的宝贵和资源有限，大多数场景下，期望模块与其它驱动之间共享中断线。

    <linux/interrput.h>
        typedef enum irqreturn irqreturn_t;
        typedef irqreturn_t (*irqhandler_t)(int, void *);

    // 为给定的中断线添加一个中断处理函数。可通过 /proc/interrupts 查看某个中断的所有者（name 字段）
    // 可以在驱动初始化或设备首次打开时注册中断处理函数。但一般不在初始化阶段，特别是不共享中断线的时；一般在设备打开时，且共享中断线
    int request_irq(unsigned int irq, irq_handler_t handler, unsigned long flags, const char *name, void *dev);
    void *free_irq(unsigned int irq, void *dev); // 返回传入 request_irq 时的 devname 参数

    // 但请注意，在调用 can_request_irq 和 request_irq 之间，事情总是可能发生变化。
    int can_request_irq(unsigned int irq, unsigned long flags); // 某个中断线可用（1）或已被独占分配（0）

    unsigned long probe_irq_on(void); // 开始一个中断自检，返回可用的中断线掩码
    // 硬件设备从中请求（安排）一个中断，然后调用 probe_irq_off
    int probe_irq_off(unsigned long mask); // 传入 probe_irq_on 的返回值，返回中断号，或 0，或负值（发生多个中断）
 */