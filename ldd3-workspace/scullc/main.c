/*
 * main.c -- the bare scullc char module using memory caches to alloc data blocks rather than kmalloc.
 * a scull based on the slab caches: scullc
 *
 * 从 scull 升级到 scullc 的主要带来的是速度略有提高和更好的内存使用。
 * 由于 quanta 是从大小正确的 memory fragments pool 中分配的，因此它们在内存中的放置尽可能密集，
 * 这与 scull quanta 相反，后者会带来不可预测的内存碎片。
 */

#include <linux/aio.h>
#include <linux/errno.h> /* error codes */
#include <linux/fcntl.h> /* O_ACCMODE */
#include <linux/fs.h> /* everything... */
#include <linux/init.h>
#include <linux/kernel.h> /* printk() */
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/mutex.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/slab.h> /* kmalloc() */
#include <linux/types.h> /* size_t */
#include <linux/uaccess.h>
#include <linux/uio.h> /* struct iovec */
#include <linux/version.h>

#include "access_ok_version.h"
#include "proc_ops_version.h"
#include "scull-async.h"
#include "scullc.h" /* local definitions */

int scullc_major = SCULLC_MAJOR;
int scullc_devs = SCULLC_DEVS; /* number of bare scullc devices */
int scullc_qset = SCULLC_QSET;
int scullc_quantum = SCULLC_QUANTUM;

module_param(scullc_major, int, 0);
module_param(scullc_devs, int, 0);
module_param(scullc_qset, int, 0);
module_param(scullc_quantum, int, 0);
MODULE_AUTHOR("Alessandro Rubini");
MODULE_LICENSE("Dual BSD/GPL");

struct scullc_dev *scullc_devices; /* allocated in scullc_init */

int  scullc_trim(struct scullc_dev *dev);
void scullc_cleanup(void);

/* declare one cache pointer: use it for all devices */
struct kmem_cache *scullc_cache;

#ifdef SCULLC_USE_PROC /* don't waste space if unused */
/*
 * The proc filesystem: function to read and entry
 */

/* FIXME: Do we need this here??  It be ugly  */
int scullc_read_procmem(struct seq_file *m, void *v)
{
    int                i, j, quantum, qset;
    int                limit = m->size - 80; /* Don't print more than this */
    struct scullc_dev *d;

    for (i = 0; i < scullc_devs; i++) {
        d = &scullc_devices[i];
        if (mutex_lock_interruptible(&d->lock))
            return -ERESTARTSYS;
        qset = d->qset; /* retrieve the features of each device */
        quantum = d->quantum;
        seq_printf(m, "\nDevice %i: qset %i, quantum %i, sz %li\n",
            i, qset, quantum, (long)(d->size));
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
        mutex_unlock(&scullc_devices[i].lock);
        if (m->count > limit)
            break;
    }
    return 0;
}

static int scullc_proc_open(struct inode *inode, struct file *file)
{
    return single_open(file, scullc_read_procmem, NULL);
}

static struct file_operations scullc_proc_ops = {
    .owner = THIS_MODULE,
    .open = scullc_proc_open,
    .read = seq_read,
    .llseek = seq_lseek,
    .release = single_release
};

#endif /* SCULLC_USE_PROC */

/*
 * Open and close
 */

int scullc_open(struct inode *inode, struct file *filp)
{
    struct scullc_dev *dev; /* device information */

    /*  Find the device */
    dev = container_of(inode->i_cdev, struct scullc_dev, cdev);

    /* now trim to 0 the length of the device if open was write-only */
    if ((filp->f_flags & O_ACCMODE) == O_WRONLY) {
        if (mutex_lock_interruptible(&dev->lock))
            return -ERESTARTSYS;
        scullc_trim(dev); /* ignore errors */
        mutex_unlock(&dev->lock);
    }

    /* and use filp->private_data to point to the device data */
    filp->private_data = dev;

    PDEBUG("open a char device: major=%d, minor=%d", MAJOR(dev->cdev.dev), MINOR(dev->cdev.dev));

    return 0; /* success */
}

int scullc_release(struct inode *inode, struct file *filp)
{
    struct scullc_dev *dev = container_of(inode->i_cdev, struct scullc_dev, cdev);

    PDEBUG("release a char device (major=%d, minor=%d)", MAJOR(dev->cdev.dev), MINOR(dev->cdev.dev));

    return 0;
}

/*
 * Follow the list
 */
struct scullc_dev *scullc_follow(struct scullc_dev *dev, int n)
{
    while (n--) {
        if (!dev->next) {
            dev->next = kmalloc(sizeof(struct scullc_dev), GFP_KERNEL);
            memset(dev->next, 0, sizeof(struct scullc_dev));
        }
        dev = dev->next;
        continue;
    }
    return dev;
}

/*
 * Data management: read and write
 */

ssize_t scullc_read(struct file *filp, char __user *buf, size_t count,
    loff_t *f_pos)
{
    struct scullc_dev *dev = filp->private_data; /* the first listitem */
    struct scullc_dev *dptr;
    int                quantum = dev->quantum;
    int                qset = dev->qset;
    int                itemsize = quantum * qset; /* how many bytes in the listitem */
    int                item, s_pos, q_pos, rest;
    ssize_t            retval = 0;

    if (mutex_lock_interruptible(&dev->lock))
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
    dptr = scullc_follow(dev, item);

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
    mutex_unlock(&dev->lock);

    *f_pos += count;

    // if (printk_ratelimit())
    PDEBUG("read %zd bytes from char device (major=%d, minor=%d)",
        count, MAJOR(dev->cdev.dev), MINOR(dev->cdev.dev));

    return count;

nothing:
    mutex_unlock(&dev->lock);
    return retval;
}

ssize_t scullc_write(struct file *filp, const char __user *buf, size_t count,
    loff_t *f_pos)
{
    struct scullc_dev *dev = filp->private_data;
    struct scullc_dev *dptr;
    int                quantum = dev->quantum;
    int                qset = dev->qset;
    int                itemsize = quantum * qset;
    int                item, s_pos, q_pos, rest;
    ssize_t            retval = -ENOMEM; /* our most likely error */

    if (mutex_lock_interruptible(&dev->lock))
        return -ERESTARTSYS;

    /* find listitem, qset index and offset in the quantum */
    item = ((long)*f_pos) / itemsize;
    rest = ((long)*f_pos) % itemsize;
    s_pos = rest / quantum;
    q_pos = rest % quantum;

    /* follow the list up to the right position */
    dptr = scullc_follow(dev, item);
    if (!dptr->data) {
        dptr->data = kmalloc(qset * sizeof(void *), GFP_KERNEL);
        if (!dptr->data)
            goto nomem;
        memset(dptr->data, 0, qset * sizeof(char *));
    }

    /*
     * Allocate a quantum using the memory cache
     * 从 kmem_cache_create 创建的后备缓存中获取一个特定大小的对象块
     */
    if (!dptr->data[s_pos]) {
        dptr->data[s_pos] = kmem_cache_alloc(scullc_cache, GFP_KERNEL);
        if (!dptr->data[s_pos])
            goto nomem;
        memset(dptr->data[s_pos], 0, scullc_quantum);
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
    mutex_unlock(&dev->lock);

    // if (printk_ratelimit())
    PDEBUG("write %zd bytes to char device (major=%d, minor=%d)",
        count, MAJOR(dev->cdev.dev), MINOR(dev->cdev.dev));

    return count;

nomem:
    mutex_unlock(&dev->lock);
    return retval;
}

/*
 * The ioctl() implementation
 */

long scullc_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{

    int err = 0, ret = 0, tmp;

    /* don't even decode wrong cmds: better returning  ENOTTY than EFAULT */
    if (_IOC_TYPE(cmd) != SCULLC_IOC_MAGIC)
        return -ENOTTY;
    if (_IOC_NR(cmd) > SCULLC_IOC_MAXNR)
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

    case SCULLC_IOCRESET:
        scullc_qset = SCULLC_QSET;
        scullc_quantum = SCULLC_QUANTUM;
        break;

    case SCULLC_IOCSQUANTUM: /* Set: arg points to the value */
        ret = __get_user(scullc_quantum, (int __user *)arg);
        break;

    case SCULLC_IOCTQUANTUM: /* Tell: arg is the value */
        scullc_quantum = arg;
        break;

    case SCULLC_IOCGQUANTUM: /* Get: arg is pointer to result */
        ret = __put_user(scullc_quantum, (int __user *)arg);
        break;

    case SCULLC_IOCQQUANTUM: /* Query: return it (it's positive) */
        return scullc_quantum;

    case SCULLC_IOCXQUANTUM: /* eXchange: use arg as pointer */
        tmp = scullc_quantum;
        ret = __get_user(scullc_quantum, (int __user *)arg);
        if (ret == 0)
            ret = __put_user(tmp, (int __user *)arg);
        break;

    case SCULLC_IOCHQUANTUM: /* sHift: like Tell + Query */
        tmp = scullc_quantum;
        scullc_quantum = arg;
        return tmp;

    case SCULLC_IOCSQSET:
        ret = __get_user(scullc_qset, (int __user *)arg);
        break;

    case SCULLC_IOCTQSET:
        scullc_qset = arg;
        break;

    case SCULLC_IOCGQSET:
        ret = __put_user(scullc_qset, (int __user *)arg);
        break;

    case SCULLC_IOCQQSET:
        return scullc_qset;

    case SCULLC_IOCXQSET:
        tmp = scullc_qset;
        ret = __get_user(scullc_qset, (int __user *)arg);
        if (ret == 0)
            ret = __put_user(tmp, (int __user *)arg);
        break;

    case SCULLC_IOCHQSET:
        tmp = scullc_qset;
        scullc_qset = arg;
        return tmp;

    default: /* redundant, as cmd was checked against MAXNR */
        return -ENOTTY;
    }

    return ret;
}

/*
 * The "extended" operations
 */

loff_t scullc_llseek(struct file *filp, loff_t off, int whence)
{
    struct scullc_dev *dev = filp->private_data;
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
 * The fops
 */

struct file_operations scullc_fops = {
    .owner = THIS_MODULE,
    .llseek = scullc_llseek,
    .read = scullc_read,
    .write = scullc_write,
    .unlocked_ioctl = scullc_ioctl,
    .open = scullc_open,
    .release = scullc_release,
    .read_iter = scull_read_iter,
    .write_iter = scull_write_iter,
};

int scullc_trim(struct scullc_dev *dev)
{
    struct scullc_dev *next, *dptr;
    int                qset = dev->qset; /* "dev" is not-null */
    int                i;

    if (dev->vmas) /* don't trim: there are active mappings */
        return -EBUSY;

    for (dptr = dev; dptr; dptr = next) { /* all the list items */
        if (dptr->data) {
            for (i = 0; i < qset; i++)
                if (dptr->data[i])
                    kmem_cache_free(scullc_cache, dptr->data[i]);

            kfree(dptr->data);
            dptr->data = NULL;
        }
        next = dptr->next;
        if (dptr != dev)
            kfree(dptr); /* all of them but the first */
    }
    dev->size = 0;
    dev->qset = scullc_qset;
    dev->quantum = scullc_quantum;
    dev->next = NULL;
    return 0;
}

static void scullc_setup_cdev(struct scullc_dev *dev, int index)
{
    int err, devno = MKDEV(scullc_major, index);

    cdev_init(&dev->cdev, &scullc_fops);
    dev->cdev.owner = THIS_MODULE;
    err = cdev_add(&dev->cdev, devno, 1);
    /* Fail gracefully if need be */
    if (err)
        printk(KERN_NOTICE "Error %d adding scull%d", err, index);
}

/*
 * Finally, the module stuff
 */

int scullc_init(void)
{
    int   result, i;
    dev_t dev = MKDEV(scullc_major, 0);

    /*
     * Register your major, and accept a dynamic number.
     */
    if (scullc_major)
        result = register_chrdev_region(dev, scullc_devs, "scullc");
    else {
        result = alloc_chrdev_region(&dev, 0, scullc_devs, "scullc");
        scullc_major = MAJOR(dev);
    }
    if (result < 0)
        return result;

    /*
     * allocate the devices -- we can't have them static, as the number
     * can be specified at load time
     */
    scullc_devices = kmalloc(scullc_devs * sizeof(struct scullc_dev), GFP_KERNEL);
    if (!scullc_devices) {
        result = -ENOMEM;
        goto fail_malloc;
    }
    memset(scullc_devices, 0, scullc_devs * sizeof(struct scullc_dev));
    for (i = 0; i < scullc_devs; i++) {
        scullc_devices[i].quantum = scullc_quantum;
        scullc_devices[i].qset = scullc_qset;
        mutex_init(&scullc_devices[i].lock);
        scullc_setup_cdev(scullc_devices + i, i);
    }

    /* 创建一个指定大小的后背缓存，后续可以从中无限次的分配特定大小的对象块 */
    scullc_cache = kmem_cache_create("scullc", scullc_quantum,
        0, SLAB_HWCACHE_ALIGN, NULL); /* no ctor/dtor */
    if (!scullc_cache) {
        scullc_cleanup();
        return -ENOMEM;
    }

#ifdef SCULLC_USE_PROC /* only when available */
    proc_create("scullcmem", 0, NULL, proc_ops_wrapper(&scullc_proc_ops, scullc_pops));
#endif

    return 0; /* succeed */

fail_malloc:
    unregister_chrdev_region(dev, scullc_devs);
    return result;
}

void scullc_cleanup(void)
{
    int i;

#ifdef SCULLC_USE_PROC
    remove_proc_entry("scullcmem", NULL);
#endif

    for (i = 0; i < scullc_devs; i++) {
        cdev_del(&scullc_devices[i].cdev);
        scullc_trim(scullc_devices + i);
    }
    kfree(scullc_devices);

    if (scullc_cache)
        kmem_cache_destroy(scullc_cache);

    unregister_chrdev_region(MKDEV(scullc_major, 0), scullc_devs);
}

module_init(scullc_init);
module_exit(scullc_cleanup);

/*
kmalloc <linux/slab.h>
    void *kmalloc(size_t size, int flags); // 分配标志 flags 控制着 kmalloc 的行为。

    GFP_KERNEL：
        1. 最终会调用 __get_free_pages，这也是 GFP 前缀的来源。
        2. 意味着分配是代表<在内核空间中运行的>用户进程执行的（由用户进程的系统调用发起）。
        3. 可能会使当前进程 current 睡眠，以等待一个页 page 可用。因此使用该标志分配内存的函数必须是可重入的，并且不能在原子上下文中运行。

    GFP_ATOMIC：
        1. 使用在 interrupt handlers, tasklets, and kernel timers.
        2. 内核通常会尝试保留一些空闲页面以完成原子分配。
        3. 用于从中断处理程序，以及进程上下文之外的其他代码分配内存。从不睡眠。

    内存区域划分：支持DMA的内存、普通内存、高端内存。
        支持DMA的内存：外设可进行DMA访问。在x86上DMA区域在前16MB RAM。
        高端内存：是32位Linux内核为了使用大于896MB物理内存（比如4GB）而引入的一种临时映射机制，
                 因为内核的1GB虚拟地址空间无法同时直接映射所有物理内存。64位系统不需要也不存在高端内存。
        普通内存：

    内核使用特殊的面向页面的分配技术来充分利用系统的 RAM。
    Linux 通过创建一组固定大小的内存对象池（如32KB/64KB）来处理内存分配。
    kmalloc 可以处理的最小分配大小为 32 或 64 字节，具体取决于系统架构使用的页面大小。
    kmalloc 可以分配的内存块的大小有上限。
    如果您需要超过几千字节，则有比 kmalloc 更好的方法来获取内存。使用面向页面技术：get_free_page and friends

struct kmem_cache <linux/slab.h> // slab allocator
    使用后备缓存（lookaside cache）来分配用户特定大小的内存池：kmem_cache_create。

    struct kmem_cache *kmem_cache_create(const char *name, unsigned int size, unsigned int align,
                                         slab_flags_t flags, void (*ctor)(void *));
    void *kmem_cache_alloc(struct kmem_cache *cachep, gfp_t flags);
    void kmem_cache_free(struct kmem_cache *cachep, void *objp);
    void kmem_cache_destroy(struct kmem_cache *cachep);

mempool_t <linux/mempool.h>
    内核中的某些地方不允许内存分配失败。这就可以使用内存池。它也是后备缓存的一种形式。

    mempool_t *mempool_create(int min_mr, mempool_alloc_t *alloc_fn, mempool_free_t *free_fn, void *pool_data);
    typedef void *(mempool_alloc_t)(gfp_t gfp_mask, void *pool_data);   // 一般挂内核的分配器：mempool_alloc_slab
    typedef void (mempool_free_t)(void *element, void *pool_data);     // 一般挂内核的释放器：mempool_free_slab
        void *mempool_alloc_slab(gfp_t gfp_mask, void *pool_data) { // 内核源码
            struct kmem_cache *mem = pool_data;
            return kmem_cache_alloc(mem, gfp_mask); // 从cache中分配一个对象
        }
        void mempool_free_slab(void *element, void *pool_data) { // 内核源码
            struct kmem_cache *mem = pool_data;
            kmem_cache_free(mem, element); // 释放一个对象到cache
        }
    void *mempool_alloc(mempool_t *pool, gfp_t gfp_mask);
    void mempool_free(void *element, mempool_t *pool);
    int mempool_resize(mempool_t *pool, int mew_min_nr); // 不能保证返回时就已经扩充，但新的 mempool_free 调用会回填到内存池。该函数可能会睡眠
    void mempool_destroy(mempool_t *pool); // 必须在销毁内存池之前返还所有已分配的对象，否则会导致内核 oops。

    在 mempool_create 时，内核会调用 mempool_alloc_slab 函数 min_mr 次，预分配出 min_mr 个对象，存放在内存池中。这 min_mr 个对象是“储备粮”，平时不用。
        运行时分配（mempool_alloc）：
            优先尝试正常分配，即调用 mempool_alloc_slab 函数，如果系统内存充足，则成功分配新对象。
            分配失败时，启用后备“储备粮”——从内存池中取出一个预分配的对象返回（前提是，内存池还有剩余储备）。
        运行时释放（mempool_free）：
            “储备粮”充足时真正释放，调用 mempool_free_slab 函数，把内存归还给系统。
            “储备粮”不足时，把这个对象存回内存池、补充储备。

如果模块需要分配大块内存，通常最好使用面向页面的技术。
    unsigned long get_zeroed_page(gfp_t gfp_mask); // 分配一页。返回一个指向新页面（填充零）的指针，即：__get_free_pages(gfp_mask | __GFP_ZERO, 0);
    unsigned long __get_free_page(gfp_t gfp_mask); // 分配一页。返回一个指向新页面的指针，不清除页面
    unsigned long __get_free_pages(gfp_t gfp_mask, unsigned int order); // 分配2^order页。该内存区域可能有几个（物理上连续的）页长，但不会将该区域归零。order最大为10或11（即1K、2K pages）
    int get_order(unsigned long size); // Determine the allocation order of a memory size
    void free_page(unsigned long addr);
    void free_pages(unsigned long addr, unsigned int order); // 分配了多少order，必须释放多少；否则内存映射会损坏，系统会遭遇麻烦。

    struct page <linux/mm_types.h>
    struct page *alloc_pages_node(int nid, gfp_t gfp_mask, unsigned int order); // 分配 pages，当nid==NUMA_NO_NODE时，优先选择当前CPU最近的节点
    alloc_pages(gfp_mask, order); // 即 alloc_pages_node(numa_node_id(), gfp_mask, order)
    alloc_page(gfp_mask); // 即 alloc_pages(gfp_mask, 0)
    void __free_pages(struct page *page, unsigned int order);
    __free_page(page); // __free_pages((page), 0)
 */
