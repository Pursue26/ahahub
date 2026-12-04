#include <linux/cdev.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/kdev_t.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/uaccess.h>

#include "access_ok_version.h"
#include "proc_ops_version.h"
#include "scull.h"

int scull_major = SCULL_MAJOR;
int scull_minor = 0;
int scull_nr_devs = SCULL_NR_DEVS;
int scull_quantum = SCULL_QUANTUM;
int scull_qset = SCULL_QSET;

module_param(scull_major, int, 0444);
module_param(scull_minor, int, 0444);
module_param(scull_quantum, int, 0444);
module_param(scull_qset, int, 0444);

struct scull_dev *scull_devices = NULL;

/*
 * The function @scull_trim is in charge of freeing the whole data area and is invoked by
 * @scull_open when the file is opened for writing.
 * It simply walks through the list and frees any quantum and quantum set it finds.
 *
 * 函数 @scull_trim 负责释放整个数据区域，并在文件打开写入时由 @scull_open 调用。
 * 它只是遍历列表并释放它找到的任何量子和量子集。
 */
int scull_trim(struct scull_dev *dev)
{
    struct scull_qset *next, *dptr;
    int                qset = dev->qset;

    for (dptr = dev->data; dptr; dptr = next) {
        if (dptr->data) {
            // 先释放数组元素
            for (int i = 0; i < qset; i++) {
                kfree(dptr->data[i]);
                dptr->data[i] = NULL;
            }
            // 然后释放指针数组
            kfree(dptr->data);
            dptr->data = NULL;
        }
        next = dptr->next;
        kfree(dptr);
    }

    dev->size = 0;
    dev->quantum = scull_quantum;
    dev->qset = scull_qset;
    dev->data = NULL;

    return 0;
}

struct scull_qset *scull_follow(struct scull_dev *dev, int n)
{
    struct scull_qset *qs = dev->data;

    if (!qs) {
        qs = dev->data = kmalloc(sizeof(struct scull_qset), GFP_KERNEL);
        if (qs == NULL)
            return NULL;
        memset(qs, 0, sizeof(struct scull_qset));
    }

    while (n--) {
        if (!qs->next) {
            qs->next = kmalloc(sizeof(struct scull_qset), GFP_KERNEL);
            if (qs->next == NULL)
                return NULL;
            memset(qs->next, 0, sizeof(struct scull_qset));
        }

        qs = qs->next;
    }

    return qs;
};

int scull_open(struct inode *inode, struct file *filp)
{
    struct scull_dev *dev = container_of(inode->i_cdev, struct scull_dev, cdev);
    filp->private_data = dev;

    /*
     * 如果是以只写的方式打开的，需要将设备的长度截断为0。
     * 这类似于打开常规文件进行写入并将其截断为零长度的方式。如果打开设备进行读取，则该操作不会执行任何操作。
     */
    if ((filp->f_flags & O_ACCMODE) == O_WRONLY) {
        scull_trim(dev);
    }

    PDEBUG("open a char device: major=%d, minor=%d", MAJOR(dev->cdev.dev), MINOR(dev->cdev.dev));

    return 0;
}

/*
 * Each invocation of @scull_read deals only with a single data quantum,
 * without implementing a loop to gather all the data; this makes the code shorter and easier to read.
 * If the reading program really wants more data, it reiterates the call.
 */
ssize_t scull_read(struct file *filp, char __user *buf, size_t count, loff_t *f_ops)
{
    struct scull_dev  *dev = filp->private_data;
    struct scull_qset *dptr; /* the first listitem */
    int                quantum = dev->quantum, qset = dev->qset;
    int                itemsize = quantum * qset; /* how many bytes in the listitem */
    int                item, s_pos, q_pos, rest;
    ssize_t            retval = 0;

    /*
     * 使用 mutex_lock_interruptible 需要额外注意，
     * 如果操作被中断，函数将返回非零值，并且调用者不会持有信号量。
     * 正确使用 mutex_lock_interruptible 需要始终检查返回值并做出相应响应：撤销可能已进行的任何用户可见的更改
     */
    if (mutex_lock_interruptible(&dev->lock)) /* 非0表示被信号中断 */
        return -ERESTARTSYS; /* 看到此返回代码后，内核的较高层将从头开始重新调用或将错误返回给用户 */

    if (*f_ops >= dev->size)
        goto out;

    if (*f_ops + count > dev->size)
        count = dev->size - *f_ops;

    /* find listitem, qset index, and offset in the quantum */
    item = (long)*f_ops / itemsize; // 第几个listitem - listitem
    rest = (long)*f_ops % itemsize; // 在这个listitem的第几个字节 - 中间变量
    s_pos = rest / quantum; // 这个字节所属的量子块 - qset index
    q_pos = rest % quantum; // 在这个量子块的第几个字节 - offset in the qyantum

    /* follow the list up to the right position */
    dptr = scull_follow(dev, item);

    if (dptr == NULL || dptr->data == NULL || dptr->data[s_pos] == NULL)
        goto out;

    /* read only up to the end of this quantum */
    if (count > quantum - q_pos)
        count = quantum - q_pos;

    if (copy_to_user(buf, dptr->data[s_pos] + q_pos, count)) { // 返回值为未复制的字节数（即全部复制时返回0）
        retval = -EFAULT;
        goto out;
    }

    *f_ops += count;
    retval = count;

out:
    mutex_unlock(&dev->lock);
    // if (printk_ratelimit())
    PDEBUG("read %zd bytes from char device (major=%d, minor=%d)",
        retval, MAJOR(dev->cdev.dev), MINOR(dev->cdev.dev));
    return retval;
}

/*
 * The @scull_write code deals with a single quantum at a time, as the read method does.
 */
ssize_t scull_write(struct file *filp, const char __user *buf, size_t count, loff_t *f_ops)
{
    struct scull_dev  *dev = filp->private_data;
    struct scull_qset *dptr; /* the first listitem */
    int                quantum = dev->quantum, qset = dev->qset;
    int                itemsize = quantum * qset; /* how many bytes in the listitem */
    int                item, s_pos, q_pos, rest;
    ssize_t            retval = -ENOMEM; /* value used in "goto out" statements */

    if (mutex_lock_interruptible(&dev->lock))
        return -ERESTARTSYS;

    /* find listitem, qset index, and offset in the quantum */
    item = (long)*f_ops / itemsize; // 第几个listitem - listitem
    rest = (long)*f_ops % itemsize; // 在这个listitem的第几个字节 - 中间变量
    s_pos = rest / quantum; // 这个字节所属的量子块 - qset index
    q_pos = rest % quantum; // 在这个量子块的第几个字节 - offset in the qyantum

    /* follow the list up to the right position */
    dptr = scull_follow(dev, item);

    if (dptr == NULL)
        goto out;

    if (dptr->data == NULL) {
        dptr->data = kmalloc(qset * sizeof(char *), GFP_KERNEL);
        if (dptr->data == NULL)
            goto out;
        memset(dptr->data, 0, qset * sizeof(char *));
    }

    if (dptr->data[s_pos] == NULL) {
        dptr->data[s_pos] = kmalloc(quantum, GFP_KERNEL);
        if (dptr->data[s_pos] == NULL)
            goto out;
    }

    /* write only up to the end of this quantum */
    if (count > quantum - q_pos)
        count = quantum - q_pos;

    if (copy_from_user(dptr->data[s_pos] + q_pos, buf, count)) {
        retval = -EFAULT;
        goto out;
    }

    *f_ops += count; // 从这里可以看出，f_ops的值可以无限的增长
    retval = count;

    /* update the saved data size */
    if (dev->size < *f_ops)
        dev->size = *f_ops; // 从这里可以看出，scull设备的存储空间没有上限

out:
    mutex_unlock(&dev->lock);
    // if (printk_ratelimit())
    PDEBUG("write %zd bytes to char device (major=%d, minor=%d)",
        retval, MAJOR(dev->cdev.dev), MINOR(dev->cdev.dev));
    return retval;
}

int scull_release(struct inode *inode, struct file *filp)
{
    struct scull_dev *dev = container_of(inode->i_cdev, struct scull_dev, cdev);

    PDEBUG("release a char device (major=%d, minor=%d)", MAJOR(dev->cdev.dev), MINOR(dev->cdev.dev));

    return 0;
}

/*
 * 如果设备操作中缺少 llseek 方法，则内核中的默认实现 default_llseek，通过修改 filp->f_pos（文件中的当前读/写位置）来执行查找。
 *
 * 请注意，为了使 lseek 系统调用正常工作，read 和 write 方法必须通过使用和更新它（filp->f_pos）。
 *      使用它，如 item = (long)*f_ops / itemsize;
 *      更新它，如 *f_ops += count;
 */
loff_t scull_llseek(struct file *filp, loff_t off /* 有符号数 */, int whence)
{
    struct scull_dev *dev = filp->private_data;
    loff_t            newpos;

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
    default:
        return -EINVAL;
    }
    if (newpos < 0)
        return -EINVAL;

    filp->f_pos = newpos;

    return newpos;
}

long scull_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
    int err = 0, tmp;
    int retval = 0;

    /* 仅解码适配该驱动的命令字，否则返回 ENOTTY (inappropriate ioctl) */
    if (_IOC_TYPE(cmd) != SCULL_IOC_MAGIC || _IOC_NR(cmd) > SCULL_IOC_MAXNR)
        return -ENOTTY;

    if (_IOC_DIR(cmd) & _IOC_READ)
        /* 如果是用户应用视角 _IOC_READ，则是内核视角的 VERIFY_WRITE */
        err = !access_ok_wrapper(VERIFY_WRITE, (void __user *)arg, _IOC_SIZE(cmd));
    else if (_IOC_DIR(cmd) & _IOC_WRITE)
        /* 如果是用户应用视角 _IOC_WRITE，则是内核视角的 VERIFY_READ */
        err = !access_ok_wrapper(VERIFY_READ, (void __user *)arg, _IOC_SIZE(cmd));
    if (err)
        return -EFAULT;

    /* 示例命令：仅传输设备的可配置参数 */
    switch (cmd) {
    case SCULL_IOCRESET:
        scull_quantum = SCULL_QUANTUM;
        scull_qset = SCULL_QSET;
        break;

    case SCULL_IOCSQUANTUM: // Set：通过指针参数方式，配置设备驱动中的变量
        if (!capable(CAP_SYS_ADMIN))
            return -EPERM;
        retval = __get_user(scull_quantum, (int __user *)arg); // 不检查用户地址arg、复制一个int长度的数据到变量中
        break;

    case SCULL_IOCSQSET:
        if (!capable(CAP_SYS_ADMIN))
            return -EPERM;
        retval = __get_user(scull_qset, (int __user *)arg);
        break;

    case SCULL_IOCTQUANTUM: // Tell：通过显式值方式，配置设备驱动中的变量
        scull_quantum = arg;
        break;

    case SCULL_IOCTQSET:
        scull_qset = arg;
        break;

    case SCULL_IOCGQUANTUM: // Get：通过指针参数方式，将设备驱动中的变量告诉用户应用
        retval = __put_user(scull_quantum, (int __user *)arg);
        break;

    case SCULL_IOCGQSET:
        retval = __put_user(scull_qset, (int __user *)arg);
        break;

    case SCULL_IOCQQUANTUM: // Query：通过返回值告诉用户应用
        return scull_quantum;

    case SCULL_IOCQQSET:
        return scull_qset;

    case SCULL_IOCXQUANTUM: // eXchange：通过指针参数方式，配置新值并返回旧值
        if (!capable(CAP_SYS_ADMIN))
            return -EPERM;
        tmp = scull_quantum;
        retval = __get_user(scull_quantum, (int __user *)arg);
        if (retval == 0)
            retval = __put_user(tmp, (int __user *)arg);
        break;

    case SCULL_IOCXQSET:
        if (!capable(CAP_SYS_ADMIN))
            return -EPERM;
        tmp = scull_qset;
        retval = __get_user(scull_qset, (int __user *)arg);
        if (retval == 0)
            retval = __put_user(tmp, (int __user *)arg);
        break;

    case SCULL_IOCHQUANTUM: // sHift：通过显式值方式，配置新值并返回旧值
        if (!capable(CAP_SYS_ADMIN))
            return -EPERM;
        tmp = scull_quantum;
        scull_quantum = arg;
        return tmp;

    case SCULL_IOCHQSET:
        if (!capable(CAP_SYS_ADMIN))
            return -EPERM;
        tmp = scull_qset;
        scull_qset = arg;
        return tmp;

    case SCULL_P_IOCTSIZE:
        scull_p_buffer = arg;
        break;

    case SCULL_P_IOCQSIZE:
        return scull_p_buffer;

    default:
        return -ENOTTY;
    }

    return retval;
}

static struct file_operations scull_ops = {
    .owner = THIS_MODULE,

    /* LDD3第3章讲解的接口 */
    .open = scull_open,
    .release = scull_release,
    .read = scull_read,
    .write = scull_write,

    /* LDD3第6章讲解的接口 */
    .llseek = scull_llseek, /* LDD3 Page 172 */
    .unlocked_ioctl = scull_ioctl,

    /* LDD3介绍的接口，但也说驱动一般不实现它们 */
    .read_iter = NULL,
    .write_iter = NULL,
};

#ifdef SCULL_DEBUG /* use proc only if debugging */

/*
 * The proc filesystem: function to read and entry
 */
int scull_read_procmem(struct seq_file *s, void *v)
{
    int i, j;
    int limit = s->size - 80; /* do not print more than this */

    for (i = 0; i < scull_nr_devs && s->count <= limit; i++) {
        struct scull_dev  *d = &scull_devices[i];
        struct scull_qset *qs = d->data;

        if (mutex_lock_interruptible(&d->lock))
            return -ERESTARTSYS;

        seq_printf(s, "\nDevice %i: qset %i, q %i, sz %li\n",
            i, d->qset, d->quantum, d->size);

        /* 扫描量子集链表：获取每一个集合地址、数据地址 */
        for (; qs && s->count <= limit; qs = qs->next) {
            seq_printf(s, "  item at %px, qset at %px\n", qs, qs->data);

            /* 仅dump最后一个集合：获取每个量子块地址 */
            if (qs->data && !qs->next)
#if 0
                /*
                 * 当时写成 i < d->qset 时遭遇的 oops：
                 * BUG: unable to handle page fault for address: ffff9922c0000000
                 * RIP: 0010:scull_read_procmem+0x5e/0x159 [scull]
                 * RIP: 0010:函数名+偏移/总大小 [模块名]"的格式，其中RIP给出的是崩溃时刻的指令地址，
                 *      CS寄存器的低2位数值（如0010表示特权级2，即内核模式；0011表示特权级3，即用户模式）
                 *      表明了CPU当时运行的特权级别
                 */
#endif
                for (j = 0; j < d->qset; j++)
                    if (qs->data[j])
                        seq_printf(s, "    %4i: %8p\n", j, qs->data[j]);
        }

        mutex_unlock(&d->lock);
    }

    return 0;
}

/*
 * Here are our sequence iteration methods.  Our "position" is
 * simply the device number.
 *
 * 由于 seq_file 实现通常会逐步执行一系列有趣的项目，因此该位置通常被解释为指向序列中下一个项目的光标。
 * scull 驱动程序将每个设备解释为序列中的一项，因此传入的 pos 只是 scull_devices 数组的索引。
 *
 * 返回值（如果非 NULL）是可由迭代器实现使用的私有值。
 */
static void *scull_seq_start(struct seq_file *sfile, loff_t *pos)
{
    if (*pos >= scull_nr_devs)
        return NULL; /* no more to read */
    return scull_devices + *pos; /* scull_devices[*pos] */
}

/*
 * 这里，v 是从上一次调用 start 或 next 返回的迭代器，pos 是文件中的当前位置。
 * @scull_seq_next 应该增加 pos 指向的值；根据迭代器的工作方式，您可能（尽管可能不会）希望将 pos 增加超过 1。
 */
static void *scull_seq_next(struct seq_file *s, void *v, loff_t *pos)
{
    (*pos)++;
    if (*pos >= scull_nr_devs)
        return NULL;
    return scull_devices + *pos;
}

/*
 * 当内核完成迭代器后，它会调用 stop 进行清理
 */
static void scull_seq_stop(struct seq_file *s, void *v)
{
    /* Actually, there's nothing to do here */
}

/*
 * 在这些 start next stop 调用之间，内核调用 show 方法来实际向用户空间输出一些有趣的内容。
 */
static int scull_seq_show(struct seq_file *s, void *v)
{
    struct scull_dev  *d = (struct scull_dev *)v;
    struct scull_qset *qs = d->data;
    int                i;

    if (mutex_lock_interruptible(&d->lock))
        return -ERESTARTSYS;

    seq_printf(s, "\nDevice %i: qset %i, q %i, sz %li\n",
        (int)(d - scull_devices), d->qset, d->quantum, d->size);

    /* 扫描量子集链表：获取每一个集合地址、数据地址 */
    for (; qs; qs = qs->next) {
        seq_printf(s, "  item at %px, qset at %px\n", qs, qs->data);

        /* 仅dump最后一个集合：获取每个量子块地址 */
        if (qs->data && !qs->next)
            for (i = 0; i < d->qset; i++)
                if (qs->data[i])
                    seq_printf(s, "    %4i: %8p\n", i, qs->data[i]);
    }

    mutex_unlock(&d->lock);

    return 0;
}

static struct seq_operations scull_seq_ops = {
    .start = scull_seq_start,
    .next = scull_seq_next,
    .stop = scull_seq_stop,
    .show = scull_seq_show,
};

static int scull_proc_open(struct inode *inode, struct file *file)
{
    return seq_open(file, &scull_seq_ops);
}

static struct file_operations scullseq_proc_ops = {
    .owner = THIS_MODULE,

    .open = scull_proc_open, /* open 是我们必须自己实现的唯一文件操作 */
    .read = seq_read,
    .llseek = seq_lseek,
    .release = seq_release,
};

int scullmem_proc_open(struct inode *inode, struct file *filp)
{
    /*
     * 调用 single_open() 将文件与单行读取接口绑定。
     *     single_open() 为 seq_file 接口设置一个简单的只读文件，
     *     文件内容通过回调函数生成（一次性输出全部内容，而不是分页）。
     */
    return single_open(filp, scull_read_procmem, NULL);
}

static struct file_operations scullmem_proc_ops = {
    .owner = THIS_MODULE,

    .open = scullmem_proc_open,
    .read = seq_read,
    .llseek = seq_lseek,
    .release = single_release,
};

/*
 * Actually create (and remove) the /proc file(s).
 */
static void scull_create_proc(void)
{
    /*
     * 我们直接在 /proc 下创建一个名为 scullmem 的文件，具有默认的、世界可读的保护。
     * 然而，只要目录本身已经存在，只需将目录名称作为 name 参数的一部分即可将条目放置在 /proc 的子目录中。
     * 如 name = driver/scullmem，则文件在 /proc/driver/scullmem 位置
     */
    proc_create_data("scullmem", 0 /* default mode */,
        NULL /* parent dir */, proc_ops_wrapper(&scullmem_proc_ops, scullmem_pops),
        NULL /* client data */);
    proc_create("scullseq", 0, NULL, proc_ops_wrapper(&scullseq_proc_ops, scullseq_pops));
}

static void scull_remove_proc(void)
{
    /* no problem if it was not registered */
    remove_proc_entry("scullmem", NULL /* parent dir */);
    remove_proc_entry("scullseq", NULL);
}

#endif /* SCULL_DEBUG */

static void scull_setup_cdev(struct scull_dev *dev, int index)
{
    int err, devno = MKDEV(scull_major, scull_minor + index);

    cdev_init(&dev->cdev, &scull_ops);
    dev->cdev.owner = THIS_MODULE;

    err = cdev_add(&dev->cdev, devno, 1);
    /* 最好优雅的处理失败 */
    if (err)
        printk(KERN_ERR "Error %d adding scull%d", err, index);
}

static void /*__exit*/ scull_cleanup_module(void)
{
    dev_t devno = MKDEV(scull_major, scull_minor);

    /* Get rid of our char dev entries */
    if (scull_devices) {
        for (int i = 0; i < scull_nr_devs; i++) {
            scull_trim(scull_devices + i);
            cdev_del(&scull_devices[i].cdev);
        }
        kfree(scull_devices);
    }

#ifdef SCULL_DEBUG /* only when debugging */
    scull_remove_proc();
#endif

    /* cleanup_module is never called if registering failed */
    unregister_chrdev_region(devno, scull_nr_devs);

    scull_devices = NULL;

    /*
     * and call the cleanup functions for friend devices
     * 1. 移除一个阻塞或非阻塞 I/O 的示例 pipe.c
     * 2. 移除一个
     */
    scull_p_cleanup();
    // scull_access_cleanup();

    PDEBUG("cleanup %d char devices: major=%d, base minor=%d",
        scull_nr_devs + scull_p_nr_devs, scull_major, scull_minor);
}

static int __init scull_init(void)
{
    dev_t dev;
    int   res;

    if (scull_major) {
        dev = MKDEV(scull_major, scull_minor);
        res = register_chrdev_region(dev, scull_nr_devs, "scull");
    } else {
        res = alloc_chrdev_region(&dev, scull_minor, scull_nr_devs, "scull");
        scull_major = MAJOR(dev);
    }

    if (res < 0) {
        printk(KERN_ERR "scull: can't get major %d\n", scull_major);
        return res;
    }

    /*
     * allocate the devices -- we can't have them static, as the number
     * can be specified at load time
     */
    scull_devices = kmalloc(scull_nr_devs * sizeof(struct scull_dev), GFP_KERNEL);
    if (!scull_devices) {
        res = -ENOMEM;
        goto fail; /* Make this more graceful */
    }
    memset(scull_devices, 0, scull_nr_devs * sizeof(struct scull_dev));

    /* Initialize each device. */
    for (int i = 0; i < scull_nr_devs; i++) {
        scull_devices[i].quantum = scull_quantum;
        scull_devices[i].qset = scull_qset;
        mutex_init(&scull_devices[i].lock);
        scull_setup_cdev(&scull_devices[i], i);
    }

    /*
     * At this point call the init function for any friend device
     * 1. 包含一个阻塞或非阻塞 I/O 的示例 pipe.c
     * 2. 包含一个
     */
    dev = MKDEV(scull_major, scull_minor + scull_nr_devs);
    dev += scull_p_init(dev);
    // dev += scull_access_init(dev);

#ifdef SCULL_DEBUG /* only when debugging */
    scull_create_proc();
#endif

    PDEBUG("init %d char devices: major=%d, base minor=%d",
        scull_nr_devs + scull_p_nr_devs, scull_major, scull_minor);

    return 0;

fail:
    scull_cleanup_module();
    return res;
}

module_init(scull_init);
module_exit(scull_cleanup_module);

MODULE_LICENSE("Dual BSD/GPL");

/*
Header files:
    <linux/kdev_t.h>
    <linux/proc_fs.h>   /proc

Data structres:
    file_operations     <linux/fs.h>
    file                <linux/fs.h>s
    inode
    cdev                <linux/cdev.h>
    iovec               <linux/uio.h>
    seq_file            <linux/seq_file.h>
    rw_semaphore        <linux/rwsem.h>
    wait_queue_head_t   <linux/wait.h>

Macros and API:
    MAJOR(dev_t dev);
    MINOR(dev_t dev);
    MKDEV(int major, int minor);
    int print_dev_t(char *buffer, dev_t dev);
    char *format_dev_t(char *buffer, dev_t dev);
    container_of(pointer, container_type, container_type);          <linux/kernel.h>

    unsigned int imajor(struct inode *inode); // 从inode地址中获取字符设备的major和minor
    unsigned int iminor(struct inode *inode);
    int register_chrdev_region(dev_t from, unsigned count, const char *name);
    int alloc_chrdev_region(dev_t *dev, unsigned int baseminor, unsigned count, const char *name);
    void unregister_chrdev_region(dev from, unsigned count);
    struct cdev *cdev_alloc(); // 本代码不动态分配，而是将cdev嵌入到scull设备中
    void cdev_init(struct cdev *cdev, struct file_operations *fops);
    int cdev_add(struct cdev *cdev, dev_t num, unsigned int count);
    void cdev_del(struct cdev *cdev);

    void *kamlloc(size_t size, int flags);                          <linux/slab.h>
    void kfree(void *ptr);
    unsigned long copy_to_user(void __user *to, const void *from, unsigned long count);     <linux/uaccess.h>
    unsigned long copy_from_user(void *to, const void __user *from, unsigned long count);

    printk_ratelimit(); /proc/sys/kernel/printk_ratelimit, /proc/sys/kernel/printk_ratelimit_burst

ioctl cmd structres:
    31   30  29               15        7        0
    +----+----+----------------+--------+--------+  DIR：访问模式，应用视角的读/写方向（如写方向：用户向内核写数据）
    | DIR| DIR|      SIZE      |  TYPE  |   NR   |       _IOC_NONE, _IOC_READ, _IOC_WRITE, _IOC_READ | _IOC_WRITE
    | bit| bit|   (14 bits)    |        |        |  SIZE：数据参数的结构体大小，最大16KB-1
    | 1  | 0  |                |        |        |  TYPE：类型（一个幻数）
    +----+----+----------------+--------+--------+  NR：序号（命令编号）
    高2位      接下来的14位      接下来8位   最低8位

    内核中简化后的各字段长度定义：<include/uapi/asm-generic/ioctl.h>
        #define _IOC_NRBITS     8
        #define _IOC_TYPEBITS   8
        #define _IOC_SIZEBITS   14
        #define _IOC_DIRBITS    2

    命令字辅助宏：
        #define _IO(type, nr)               // 无参数命令字
        #define _IOR(type, nr, datatype)    // 从驱动读取数据命令字，其中size=sizeof(datatype)
        #define _IOW(type, nr, datatype)    // 向驱动写入数据命令字
        #define _IOWR(type, nr, datatype)   // 双向数据传输命令字

        #define _IOC_DIR(nr)                // 从32bits数据nr中解码出各个字段
        #define _IOC_TYPE(nr)
        #define _IOC_NR(nr)
        #define _IOC_SIZE(nr)

    ioctl命令的cmd参数错误时的返回值：
        内核中：-EINVAL (Invalid argument)，返回这个错误码来响应无效的ioctl命令仍然很常见
        POSIX标准：-ENOTTY (inappropriate ioctl for device)

    一些内核预定义的命令（驱动定义的命令不要与它相同，否则永远走不到驱动）：
        任何文件（普通文件、设备、FIFO、socket）都支持的命令：
            FIOCLEX (File IOctl CLose on EXec)：设置此标志会导致调用进程执行新程序时关闭文件描述符。
            FIONCLEX (File IOctl Not CLear on EXec)：该命令恢复常见文件行为，撤消上面 FIOCLEX 所做的操作。
            FIOASYNC (File IOctl ASYNChronous)：设置或重置文件的异步通知，一般大家都使用fcntl设置，不使用它。
            FIOQSIZE (File IOctl Query SIZE)：返回文件或目录的大小；但当应用于设备文件时，它会产生 ENOTTY 错误返回。
            FIONBIO (File IOctl Non-Blocking I/O)：修改 filp->f_flags 中的 O_NONBLOCK 标志。一般大家都使用fcntl的F_SETFL设置。

    验证ioctl的第三个参数是否位于进程可能合理访问的内存区域中：
        int access_ok(int type, const void *addr, unsigned long size); <asm/uaccess.h>  // 当 LINUX_VERSION_CODE < KERNEL_VERSION(5,0,0) 时，
        access_ok(addr, size)   // 内核中检查用户空间地址是否有效，有效返回true，否则返回false
        相关接口：
            put_user(x, ptr)    // 将一个简单变量x，写到用户空间的ptr地址中（只能复制简单的数据类型，如char short int）
            __put_user(x, ptr)  // 更少的检查版本，在调用此函数之前，调用者必须使用access_ok()检查指针。

            get_user(x, ptr)    // 从用户空间的ptr地址处获取数据，存储到变量x中（只能复制简单的数据类型，如char short int）
            __get_user(x, ptr)  // 更少的检查版本，在调用此函数之前，调用者必须使用access_ok()检查指针。

            copy_to_user & copy_from_user   // 对于非简单数据类型（如结构体）的拷贝，使用它
 */
