/*
 * main.c -- the bare scullv char module using vmalloc
 *
 * 该模块一次分配内存 16 页。分配以大块的形式完成，以获得比 scullp 更好的性能，并显示其他分配技术需要很长时间才能实现的功能。
 * 使用 __get_free_pages 分配多个页面很容易失败，即使成功，速度也可能很慢。
 * 正如我们之前所看到的，vmalloc 在分配多个页面时比其他函数更快，但在检索单个页面时稍慢一些，因为页表构建的开销。
 *
 * 执行 cp scullv.ko /dev/scullv 后：
 * Device 0: qset 500, order 4, sz 423888
    item at ffff9f0408d96400, qset at ffff9f046eb34000
        0:ffffaa4fc1d25000
        1:ffffaa4fc1d36000
        2:ffffaa4fc1d47000
        3:ffffaa4fc1d58000
        4:ffffaa4fc1d69000
        5:ffffaa4fc1d7a000
        6:ffffaa4fc1d8b000 // order 4, 423888 / 64KB = 6.4
 */

#include <linux/aio.h>
#include <linux/errno.h> /* error codes */
#include <linux/fcntl.h> /* O_ACCMODE */
#include <linux/fs.h> /* everything... */
#include <linux/init.h>
#include <linux/kernel.h> /* printk() */
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/slab.h> /* kmalloc() */
#include <linux/types.h> /* size_t */
#include <linux/uaccess.h>
#include <linux/vmalloc.h>

#include "access_ok_version.h"
#include "proc_ops_version.h"
#include "scull-async.h"
#include "scullv.h" /* local definitions */

int scullv_major = SCULLV_MAJOR;
int scullv_devs = SCULLV_DEVS; /* number of bare scullv devices */
int scullv_qset = SCULLV_QSET;
int scullv_order = SCULLV_ORDER;

module_param(scullv_major, int, 0);
module_param(scullv_devs, int, 0);
module_param(scullv_qset, int, 0);
module_param(scullv_order, int, 0);
MODULE_AUTHOR("Alessandro Rubini");
MODULE_LICENSE("Dual BSD/GPL");

struct scullv_dev *scullv_devices; /* allocated in scullv_init */

int  scullv_trim(struct scullv_dev *dev);
void scullv_cleanup(void);

#ifdef SCULLV_USE_PROC /* don't waste space if unused */
/*
 * The proc filesystem: function to read and entry
 */

/* FIXME: Do we need this here??  It be ugly  */
int scullv_read_procmem(struct seq_file *m, void *v)
{
    int                i, j, order, qset;
    int                limit = m->size - 80; /* Don't print more than this */
    struct scullv_dev *d;

    for (i = 0; i < scullv_devs; i++) {
        d = &scullv_devices[i];
        if (mutex_lock_interruptible(&d->mutex))
            return -ERESTARTSYS;
        qset = d->qset; /* retrieve the features of each device */
        order = d->order;
        seq_printf(m, "\nDevice %i: qset %i, order %i, sz %li\n",
            i, qset, order, (long)(d->size));
        for (; d; d = d->next) { /* scan the list */
            seq_printf(m, "  item at %px, qset at %px\n", d, d->data);
            if (m->count > limit)
                goto out;
            if (d->data && !d->next) /* dump only the last item - save space */
                for (j = 0; j < qset; j++) {
                    if (d->data[j])
                        seq_printf(m, "    % 4i:%px\n", j, d->data[j]);
                    if (m->count > limit)
                        goto out;
                }
        }
    out:
        mutex_unlock(&scullv_devices[i].mutex);
        if (m->count > limit)
            break;
    }
    return 0;
}

static int scullv_proc_open(struct inode *inode, struct file *file)
{
    return single_open(file, scullv_read_procmem, NULL);
}

static struct file_operations scullv_proc_ops = {
    .owner = THIS_MODULE,
    .open = scullv_proc_open,
    .read = seq_read,
    .llseek = seq_lseek,
    .release = single_release
};

#endif /* SCULLV_USE_PROC */

/*
 * Open and close
 */

int scullv_open(struct inode *inode, struct file *filp)
{
    struct scullv_dev *dev; /* device information */

    /*  Find the device */
    dev = container_of(inode->i_cdev, struct scullv_dev, cdev);

    /* now trim to 0 the length of the device if open was write-only */
    if ((filp->f_flags & O_ACCMODE) == O_WRONLY) {
        if (mutex_lock_interruptible(&dev->mutex))
            return -ERESTARTSYS;
        scullv_trim(dev); /* ignore errors */
        mutex_unlock(&dev->mutex);
    }

    /* and use filp->private_data to point to the device data */
    filp->private_data = dev;

    PDEBUG("open a char device: major=%d, minor=%d", MAJOR(dev->cdev.dev), MINOR(dev->cdev.dev));

    return 0; /* success */
}

int scullv_release(struct inode *inode, struct file *filp)
{
    struct scullv_dev *dev = container_of(inode->i_cdev, struct scullv_dev, cdev);

    PDEBUG("release a char device (major=%d, minor=%d)", MAJOR(dev->cdev.dev), MINOR(dev->cdev.dev));

    return 0;
}

/*
 * Follow the list
 */
struct scullv_dev *scullv_follow(struct scullv_dev *dev, int n)
{
    while (n--) {
        if (!dev->next) {
            dev->next = kmalloc(sizeof(struct scullv_dev), GFP_KERNEL);
            memset(dev->next, 0, sizeof(struct scullv_dev));
        }
        dev = dev->next;
        continue;
    }
    return dev;
}

/*
 * Data management: read and write
 */

ssize_t scullv_read(struct file *filp, char __user *buf, size_t count,
    loff_t *f_pos)
{
    struct scullv_dev *dev = filp->private_data; /* the first listitem */
    struct scullv_dev *dptr;
    int                quantum = PAGE_SIZE << dev->order;
    int                qset = dev->qset;
    int                itemsize = quantum * qset; /* how many bytes in the listitem */
    int                item, s_pos, q_pos, rest;
    ssize_t            retval = 0;

    if (mutex_lock_interruptible(&dev->mutex))
        return -ERESTARTSYS;
    if (*f_pos > dev->size)
        goto nothing;
    if (*f_pos + count > dev->size)
        count = dev->size - *f_pos;
    /* find listitem, qset index, and offset in the quantum */
    item = ((long)*f_pos) / itemsize;
    rest = ((long)*f_pos) % itemsize;
    s_pos = rest / quantum;
    q_pos = rest % quantum;

    /* follow the list up to the right position (defined elsewhere) */
    dptr = scullv_follow(dev, item);

    if (!dptr->data)
        goto nothing; /* don't fill holes */
    if (!dptr->data[s_pos])
        goto nothing;
    if (count > quantum - q_pos)
        count = quantum - q_pos; /* read only up to the end of this quantum */

    if (copy_to_user(buf, dptr->data[s_pos] + q_pos, count)) {
        retval = -EFAULT;
        goto nothing;
    }
    mutex_unlock(&dev->mutex);

    *f_pos += count;

    // if (printk_ratelimit())
    PDEBUG("read %zd bytes from char device (major=%d, minor=%d)",
        count, MAJOR(dev->cdev.dev), MINOR(dev->cdev.dev));

    return count;

nothing:
    mutex_unlock(&dev->mutex);
    return retval;
}

ssize_t scullv_write(struct file *filp, const char __user *buf, size_t count,
    loff_t *f_pos)
{
    struct scullv_dev *dev = filp->private_data;
    struct scullv_dev *dptr;
    int                quantum = PAGE_SIZE << dev->order;
    int                qset = dev->qset;
    int                itemsize = quantum * qset;
    int                item, s_pos, q_pos, rest;
    ssize_t            retval = -ENOMEM; /* our most likely error */

    if (mutex_lock_interruptible(&dev->mutex))
        return -ERESTARTSYS;

    /* find listitem, qset index and offset in the quantum */
    item = ((long)*f_pos) / itemsize;
    rest = ((long)*f_pos) % itemsize;
    s_pos = rest / quantum;
    q_pos = rest % quantum;

    /* follow the list up to the right position */
    dptr = scullv_follow(dev, item);
    if (!dptr->data) {
        dptr->data = kmalloc(qset * sizeof(void *), GFP_KERNEL);
        if (!dptr->data)
            goto nomem;
        memset(dptr->data, 0, qset * sizeof(char *));
    }

    /* Allocate a quantum using virtual addresses */
    if (!dptr->data[s_pos]) {
        dptr->data[s_pos] = (void *)vmalloc(PAGE_SIZE << dptr->order);
        if (!dptr->data[s_pos])
            goto nomem;
        memset(dptr->data[s_pos], 0, PAGE_SIZE << dptr->order);
    }

    if (count > quantum - q_pos)
        count = quantum - q_pos; /* write only up to the end of this quantum */
    if (copy_from_user(dptr->data[s_pos] + q_pos, buf, count)) {
        retval = -EFAULT;
        goto nomem;
    }
    *f_pos += count;

    /* update the size */
    if (dev->size < *f_pos)
        dev->size = *f_pos;
    mutex_unlock(&dev->mutex);

    // if (printk_ratelimit())
    PDEBUG("write %zd bytes to char device (major=%d, minor=%d)",
        count, MAJOR(dev->cdev.dev), MINOR(dev->cdev.dev));

    return count;

nomem:
    mutex_unlock(&dev->mutex);
    return retval;
}

/*
 * The ioctl() implementation
 */

long scullv_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{

    int err = 0, ret = 0, tmp;

    /* don't even decode wrong cmds: better returning  ENOTTY than EFAULT */
    if (_IOC_TYPE(cmd) != SCULLV_IOC_MAGIC)
        return -ENOTTY;
    if (_IOC_NR(cmd) > SCULLV_IOC_MAXNR)
        return -ENOTTY;

    /*
     * the type is a bitmask, and VERIFY_WRITE catches R/W
     * transfers. Note that the type is user-oriented, while
     * verify_area is kernel-oriented, so the concept of "read" and
     * "write" is reversed
     */
    if (_IOC_DIR(cmd) & _IOC_READ)
        err = !access_ok_wrapper(VERIFY_WRITE, (void __user *)arg, _IOC_SIZE(cmd));
    else if (_IOC_DIR(cmd) & _IOC_WRITE)
        err = !access_ok_wrapper(VERIFY_READ, (void __user *)arg, _IOC_SIZE(cmd));
    if (err)
        return -EFAULT;

    switch (cmd) {

    case SCULLV_IOCRESET:
        scullv_qset = SCULLV_QSET;
        scullv_order = SCULLV_ORDER;
        break;

    case SCULLV_IOCSORDER: /* Set: arg points to the value */
        ret = __get_user(scullv_order, (int __user *)arg);
        break;

    case SCULLV_IOCTORDER: /* Tell: arg is the value */
        scullv_order = arg;
        break;

    case SCULLV_IOCGORDER: /* Get: arg is pointer to result */
        ret = __put_user(scullv_order, (int __user *)arg);
        break;

    case SCULLV_IOCQORDER: /* Query: return it (it's positive) */
        return scullv_order;

    case SCULLV_IOCXORDER: /* eXchange: use arg as pointer */
        tmp = scullv_order;
        ret = __get_user(scullv_order, (int __user *)arg);
        if (ret == 0)
            ret = __put_user(tmp, (int __user *)arg);
        break;

    case SCULLV_IOCHORDER: /* sHift: like Tell + Query */
        tmp = scullv_order;
        scullv_order = arg;
        return tmp;

    case SCULLV_IOCSQSET:
        ret = __get_user(scullv_qset, (int __user *)arg);
        break;

    case SCULLV_IOCTQSET:
        scullv_qset = arg;
        break;

    case SCULLV_IOCGQSET:
        ret = __put_user(scullv_qset, (int __user *)arg);
        break;

    case SCULLV_IOCQQSET:
        return scullv_qset;

    case SCULLV_IOCXQSET:
        tmp = scullv_qset;
        ret = __get_user(scullv_qset, (int __user *)arg);
        if (ret == 0)
            ret = __put_user(tmp, (int __user *)arg);
        break;

    case SCULLV_IOCHQSET:
        tmp = scullv_qset;
        scullv_qset = arg;
        return tmp;

    default: /* redundant, as cmd was checked against MAXNR */
        return -ENOTTY;
    }

    return ret;
}

/*
 * The "extended" operations
 */

loff_t scullv_llseek(struct file *filp, loff_t off, int whence)
{
    struct scullv_dev *dev = filp->private_data;
    long               newpos;

    switch (whence) {
    case 0: /* SEEK_SET */
        newpos = off;
        break;

    case 1: /* SEEK_CUR */
        newpos = filp->f_pos + off;
        break;

    case 2: /* SEEK_END */
        newpos = dev->size + off;
        break;

    default: /* can't happen */
        return -EINVAL;
    }
    if (newpos < 0)
        return -EINVAL;
    filp->f_pos = newpos;
    return newpos;
}

/*
 * Mmap *is* available, but confined in a different file
 */
// extern int scullv_mmap(struct file *filp, struct vm_area_struct *vma);

/*
 * The fops
 */

struct file_operations scullv_fops = {
    .owner = THIS_MODULE,
    .llseek = scullv_llseek,
    .read = scullv_read,
    .write = scullv_write,
    .unlocked_ioctl = scullv_ioctl,
    // .mmap = scullv_mmap,
    .open = scullv_open,
    .release = scullv_release,
    .read_iter = scull_read_iter,
    .write_iter = scull_write_iter,
};

int scullv_trim(struct scullv_dev *dev)
{
    struct scullv_dev *next, *dptr;
    int                qset = dev->qset; /* "dev" is not-null */
    int                i;

    if (dev->vmas) /* don't trim: there are active mappings */
        return -EBUSY;

    for (dptr = dev; dptr; dptr = next) { /* all the list items */
        if (dptr->data) {
            /* Release the quantum-set */
            for (i = 0; i < qset; i++)
                if (dptr->data[i])
                    vfree(dptr->data[i]);

            kfree(dptr->data);
            dptr->data = NULL;
        }
        next = dptr->next;
        if (dptr != dev)
            kfree(dptr); /* all of them but the first */
    }

    dev->size = 0;
    dev->qset = scullv_qset;
    dev->order = scullv_order;
    dev->next = NULL;

    return 0;
}

static void scullv_setup_cdev(struct scullv_dev *dev, int index)
{
    int err, devno = MKDEV(scullv_major, index);

    cdev_init(&dev->cdev, &scullv_fops);
    dev->cdev.owner = THIS_MODULE;
    err = cdev_add(&dev->cdev, devno, 1);
    /* Fail gracefully if need be */
    if (err)
        printk(KERN_NOTICE "Error %d adding scull%d", err, index);
}

/*
 * Finally, the module stuff
 */

int scullv_init(void)
{
    int   result, i;
    dev_t dev = MKDEV(scullv_major, 0);

    /*
     * Register your major, and accept a dynamic number.
     */
    if (scullv_major)
        result = register_chrdev_region(dev, scullv_devs, "scullv");
    else {
        result = alloc_chrdev_region(&dev, 0, scullv_devs, "scullv");
        scullv_major = MAJOR(dev);
    }
    if (result < 0)
        return result;

    /*
     * allocate the devices -- we can't have them static, as the number
     * can be specified at load time
     */
    scullv_devices = kmalloc(scullv_devs * sizeof(struct scullv_dev), GFP_KERNEL);
    if (!scullv_devices) {
        result = -ENOMEM;
        goto fail_malloc;
    }
    memset(scullv_devices, 0, scullv_devs * sizeof(struct scullv_dev));
    for (i = 0; i < scullv_devs; i++) {
        scullv_devices[i].order = scullv_order;
        scullv_devices[i].qset = scullv_qset;
        mutex_init(&scullv_devices[i].mutex);
        scullv_setup_cdev(scullv_devices + i, i);
    }

#ifdef SCULLV_USE_PROC /* only when available */
    proc_create("scullvmem", 0, NULL, proc_ops_wrapper(&scullv_proc_ops, scullv_pops));
#endif
    return 0; /* succeed */

fail_malloc:
    unregister_chrdev_region(dev, scullv_devs);
    return result;
}

void scullv_cleanup(void)
{
    int i;

#ifdef SCULLV_USE_PROC
    remove_proc_entry("scullvmem", NULL);
#endif

    for (i = 0; i < scullv_devs; i++) {
        cdev_del(&scullv_devices[i].cdev);
        scullv_trim(scullv_devices + i);
    }
    kfree(scullv_devices);
    unregister_chrdev_region(MKDEV(scullv_major, 0), scullv_devs);
}

module_init(scullv_init);
module_exit(scullv_cleanup);

/*
在大多数情况下不鼓励使用 vmalloc。从 vmalloc 获得的内存使用效率稍低，并且在某些体系结构上，为 vmalloc 预留的地址空间量相对较小。

<linux/vmalloc.h>
    // 分配虚拟的连续内存。Allocate enough pages to cover @size from the page level allocator
    // and map them into contiguous kernel virtual space.
    void *vmalloc(unsigned long size);
    void vfree(void *addr);
    void *ioremap(unsigned long offset, unsigned long size);
    void iounmap(void *addr);

kmalloc 和 __get_free_pages 使用的（虚拟）地址范围具有到物理内存的一对一映射，可能通过常量 PAGE_OFFSET 值进行移位；
这些函数不需要修改该地址范围的页表。
另一方面，vmalloc 和 ioremap 使用的地址范围是完全合成的，每次分配都会通过适当【设置页表来构建（虚拟）内存区域】。
通过比较分配函数返回的指针可以看出这种差异。在某些平台（例如 x86）上，vmalloc 返回的地址刚好超出 kmalloc 使用的地址。
而在其它平台（例如x86_64），可用于 vmalloc 的地址范围为 VMALLOC_START 到 VMALLOC_END。<asm/pgtable.h>

vmalloc 分配的地址不能在微处理器外部使用，因为它们仅在处理器的 MMU 之上才有意义。
例如，当驱动程序需要真实的物理地址（例如 DMA 地址，由外设硬件用来驱动系统总线）时，您不能轻易使用 vmalloc。
调用 vmalloc 的正确时机是：您正在为仅存在于软件中的大型顺序缓冲区（a large sequential buffer）分配内存。

需要注意的是，vmalloc 比 __get_free_pages 具有更多的开销，因为它必须检索内存并构建页表。
因此，调用 vmalloc 只分配一页是没有意义的。

与 vmalloc 一样，ioremap 构建新的页表；然而，与 vmalloc 不同的是，它实际上并不分配任何内存。
ioremap 的返回值是一个特殊的虚拟地址，可以用来访问指定的物理地址范围；获得的虚拟地址最终通过调用 iounmap 释放。

ioremap 对于将 PCI 缓冲区的（物理）地址映射到（虚拟）内核空间最有用。例如，可用于访问PCI视频设备的帧缓冲区；
此类缓冲区通常映射到高物理地址，超出内核在启动时构建页表的地址范围。
为了可移植性，您不应该直接访问 ioremap 返回的地址，就好像它们是指向内存的指针一样。相反，您应该始终使用 readb 相关的 I/O 函数。

ioremap 和 vmalloc 都是 page-oriented 的（它们通过修改页表工作）。vmalloc 分配时 size 向上对齐到页边界；
ioremap 映射时向下舍入地返回地址，并返回第一个重新映射页的偏移量来模拟未对齐的映射。

vmalloc 的一个小缺点是它不能在原子上下文中使用，因为它在内部使用 kmalloc(GFP_KERNEL) 来获取页表的存储空间，因此可能会休眠。
*/
