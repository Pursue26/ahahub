/*
 * pipe.c -- a pipe-like's fifo driver for scull
 *
 * 在驱动程序中，当数据到达时，阻塞在读取调用中的进程会被唤醒；通常，硬件会发出中断来发出此类事件的信号，
 * 并且驱动程序会唤醒等待进程，它作为处理中断的一部分。
 *
 * scullpipe 驱动程序的工作方式不同，因此它可以在不需要任何特定硬件或中断处理程序的情况下运行。
 * 我们选择使用另一个进程来生成数据并唤醒读取进程；类似地，读取进程用于唤醒正在等待缓冲区空间变得可用的写入进程。
 *
 * 阻塞方式的测试方法：
 *      首先运行命令，例如 cat /dev/scullpipe。然后，如果在另一个窗口中将文件复制到 /dev/scullpipe，
 *      您应该会看到该文件的内容出现在第一个窗口中。
 * 非阻塞方式的测试方法：
 *
 * TODO:
 *      With real FIFOs, for example, the reader sees an end-of-file when all the writers close the file,
 *      whereas in scullpipe the reader never sees end-of-file.
 *
 *      Implementing end-of-file in the same way as FIFOs do would mean checking dev-> nwriters,
 *      both in read and in poll, and reporting end-of-file (as just described) if no process
 *      has the device opened for writing. Unfortunately, though, with this implementation,
 *      if a reader opened the scullpipe device before the writer, it would see endof-file
 *      without having a chance to wait for data. The best way to fix this problem would be
 *      to implement blocking within open like real FIFOs do; this task is left as an exercise for the reader.
 *
 */

#include <linux/cdev.h>
#include <linux/errno.h> /* error codes */
#include <linux/fcntl.h>
#include <linux/fs.h> /* everything... */
#include <linux/kernel.h> /* printk(), min() */
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/poll.h>
#include <linux/proc_fs.h>
#include <linux/sched.h>
#include <linux/sched/signal.h>
#include <linux/seq_file.h>
#include <linux/slab.h> /* kmalloc() */
#include <linux/types.h> /* size_t */
#include <linux/uaccess.h>
#include <linux/wait.h>

#include "proc_ops_version.h"
#include "scull.h"

struct scull_pipe {
    wait_queue_head_t     inq, outq; /* read and write wait queues */
    char                 *buffer, *end; /* begin of buf, end of buf（end 指向 buf 外） */
    int                   buffersize; /* used in pointer arithmetic */
    char                 *rp, *wp; /* where to read, where to write */
    int                   nreaders, nwriters; /* number of openings for r/w */
    struct fasync_struct *async_queue; /* asynchronous readers */
    struct mutex          lock; /* mutual exclusion mutex */
    struct cdev           cdev; /* char device structure */
};

/* parameters */
dev_t scull_p_devno; /* Our first device number */
int   scull_p_nr_devs = SCULL_P_NR_DEVS; /* number of pipe devices */
int   scull_p_buffer = SCULL_P_BUFFER; /* buffer size */

module_param(scull_p_nr_devs, int, 0); /* FIXME check perms */
module_param(scull_p_buffer, int, 0);

static struct scull_pipe *scull_p_devices = NULL;

static int scull_p_fasync(int fd, struct file *filp, int mode);

/* ============================================================================ */

/* How much space is free? */
static int spacefree(struct scull_pipe *dev)
{
    if (!dev->buffersize)
        return 0;
    if (dev->rp == dev->wp)
        return dev->buffersize - 1; // 不把 buffer 写满，至少留一个空位
    return ((dev->rp + dev->buffersize - dev->wp) % dev->buffersize) - 1;
}

/* Wait for space for writing; caller must hold device mutex.  On
 * error the mutex will be released before returning. */
static int scull_getwritespace(struct scull_pipe *dev, struct file *filp)
{
    while (spacefree(dev) == 0) { /* full */
        mutex_unlock(&dev->lock);

        if (filp->f_flags & O_NONBLOCK)
            return -EAGAIN;

        PDEBUG("\"%s\" writing: going to sleep\n", current->comm);

#if 1 // 这段代码与 wait_event_interruptible 源码很相似，目的是学习“进程是如何睡眠的？”
        /*
         * 1. 定义一个等待队列项（其中 .private = current），相当于把当前进程“封装”成一个可挂载到等待队列上的节点
         * 2. 将 wait 添加到 dev->outq 等待队列中，并将 current 进程状态设为可中断睡眠（浅睡眠）状态。
         *    此时进程尚未真正让出 CPU，只是准备好了。
         * 3.1 再次确认缓冲区是否有空间，若还是满的，则调用 schedule 主动让出 CPU（当前进程进入睡眠，直到被唤醒）。
         * 3.2 从 schedule 返回时，会将 wait 从等待队列中移除，恢复进程状态（通常设为运行态 TASK_RUNNING）。
         * 4. 如果由于不需要休眠（if条件为假，如上面的锁释放后，读者进程拿到锁并清空了缓冲区）而跳过了对 schedule 的调用，则进程状态将不正确。
         *    这需要将进程从等待队列中移除，否则可能会被多次唤醒。
         *
         * 值得关注的情况A：如果没有3.1，那么该进程可能永远不会被唤醒了！
         *      因为，“读者进程清空了缓冲区并唤醒了写者”，这一唤醒可能发生在代码1和2之间（2之前），
         *      唤醒写者了，写者本该去写入新数据；但是，它去准备去睡眠，睡眠后，没有数据让读者读取并唤醒，那写者将一直睡下去。
         *
         * 值得关注的情况B：如果在代码3.1之后、3.2之前，读者进程清空了缓冲区并唤醒了写者。此时代码会调用 schedule 睡眠，会出问题吗？
         *      不会。读者进程唤醒写者时，会将写者的进程状态改为 TASK_RUNNING 状态，schedule 执行中
         *      发现状态已经是 TASK_RUNNING，会立即返回而不真正睡眠。
         */
        DEFINE_WAIT(wait); // 1
        prepare_to_wait(&dev->outq, &wait, TASK_INTERRUPTIBLE); // 2, prepare_to_wait_exclusive 设置独占标志，将进程加入队列末尾（进行独占等待）
        if (spacefree(dev) == 0) // 3.1
            schedule(); // 3.2
        finish_wait(&dev->outq, &wait); // 4

        /* 有待处理的信号 */
        if (signal_pending(current))
            return -ERESTARTSYS; /* signal: tell the fs layer to handle it */
#else
        if (wait_event_interruptible(dev->outq, (spacefree(dev)))) {
            return -ERESTARTSYS; /* signal: tell the fs layer to handle it */
        }
#endif
        if (mutex_lock_interruptible(&dev->lock))
            return -ERESTARTSYS;

        /* 唤醒后会再次检查，如果条件为真，则会退出循环 */
    }

    return 0;
}

/* ============================================================================ */

/* FIXME this should use seq_file */
#ifdef SCULL_DEBUG

static int scull_read_p_mem(struct seq_file *s, void *v)
{
    int                i;
    struct scull_pipe *p;

#define LIMIT (PAGE_SIZE - 200) /* don't print any more after this size */
    seq_printf(s, "Default buffersize is %i\n", scull_p_buffer);
    for (i = 0; i < scull_p_nr_devs && s->count <= LIMIT; i++) {
        p = &scull_p_devices[i];

        if (mutex_lock_interruptible(&p->lock))
            return -ERESTARTSYS;

        /*
         * 从 Linux 内核 4.x 开始，%p 默认不再直接输出真实物理/虚拟地址，而是输出一个哈希值（防止内核地址泄露）。
         * 要打印真实地址，需要用 %px
         */

        seq_printf(s, "\nDevice %i: %px\n", i, p);
        seq_printf(s, "   Queues: inq %px    outq %px\n", &p->inq, &p->outq);
        seq_printf(s, "   Buffer: %px to %px (%i bytes)\n", p->buffer, p->end, p->buffersize);
        seq_printf(s, "   rp %px    wp %px    spacefree %d\n", p->rp, p->wp, spacefree(p));
        seq_printf(s, "   readers %i    writers %i\n", p->nreaders, p->nwriters);

        mutex_unlock(&p->lock);
    }

    return 0;
}

static int scullpipe_proc_open(struct inode *inode, struct file *file)
{
    return single_open(file, scull_read_p_mem, NULL);
}

static struct file_operations scullpipe_proc_ops = {
    .owner = THIS_MODULE,
    .open = scullpipe_proc_open, /* open 是我们必须自己实现的唯一文件操作 */
    .read = seq_read,
    .llseek = seq_lseek,
    .release = single_release
};

#endif /* SCULL_DEBUG */

/* ============================================================================ */

static int scull_p_open(struct inode *inode, struct file *filp)
{
    struct scull_pipe *dev = container_of(inode->i_cdev, struct scull_pipe, cdev);
    filp->private_data = dev;

    if (mutex_lock_interruptible(&dev->lock)) /* 非0表示被信号中断 */
        return -ERESTARTSYS;

    /* allocate the buffer */
    if (!dev->buffer) {
        dev->buffer = kmalloc(scull_p_buffer, GFP_KERNEL);
        if (!dev->buffer) {
            mutex_unlock(&dev->lock);
            return -ENOMEM;
        }

        /* 初始化设备结构体的另一部分成员 */
        dev->buffersize = scull_p_buffer;
        dev->end = dev->buffer + dev->buffersize;
        dev->rp = dev->wp = dev->buffer; /* rd and wr from the beginning */
    }

    /* use f_mode, not f_flags: it's cleaner (fs/open.c tells why) */
    if (filp->f_mode & FMODE_READ)
        dev->nreaders++;
    if (filp->f_mode & FMODE_WRITE)
        dev->nwriters++;

    mutex_unlock(&dev->lock);

    PDEBUG("\"%s\" call open\n", current->comm);

#if 0
/*
 * This is used by subsystems that don't want seekable file descriptors.
 * https://elixir.bootlin.com/linux/v5.4/source/fs/open.c#L1239
 */
int nonseekable_open(struct inode *inode, struct file *filp)
{
	filp->f_mode &= ~(FMODE_LSEEK | FMODE_PREAD | FMODE_PWRITE);
	return 0;
}
#endif

    return nonseekable_open(inode, filp); /* 通知内核我的设备不支持 llseek。LDD3 Page 172 */
}

static int scull_p_release(struct inode *inode, struct file *filp)
{
    struct scull_pipe *dev = filp->private_data;

    /* remove this filp from the asynchronously notified filp's */
    scull_p_fasync(-1, filp, 0);

    mutex_lock(&dev->lock);

    if (filp->f_mode & FMODE_READ)
        dev->nreaders--;
    if (filp->f_mode & FMODE_WRITE)
        dev->nwriters--;
    if (dev->nreaders + dev->nwriters == 0) {
        kfree(dev->buffer);
        dev->buffersize = 0;
        dev->buffer = dev->end = NULL;
        dev->rp = dev->wp = NULL; // 重置它们，以使得 cat /proc/scullpipe 显示更合理
    }

    mutex_unlock(&dev->lock);

    PDEBUG("\"%s\" call release (close)\n", current->comm);

    return 0;
}

/*
 * 支持阻塞读取和非阻塞读取，当没有可读数据时：
 *   非阻塞模式：直接返回 -EAGAIN
 *   阻塞模式：将当前进程“封装”成等待队列项、并设置为 TASK_INTERRUPTIBLE 状态，
 *            加入 inq 队列中，并让出 CPU，等待被唤醒（通过 wake_up_interruptible(&dev->inq) 完成）
 */
static ssize_t scull_p_read(struct file *filp, char __user *buf, size_t count, loff_t *f_pos)
{
    struct scull_pipe *dev = filp->private_data;

    if (mutex_lock_interruptible(&dev->lock))
        return -ERESTARTSYS;

    /* 当没有可读数据时 */
    while (dev->rp == dev->wp) {
        mutex_unlock(&dev->lock);

        if (filp->f_flags & O_NONBLOCK)
            return -EAGAIN;

        PDEBUG("\"%s\" reading: going to sleep\n", current->comm);

        /*
         * The function will return -ERESTARTSYS if it was interrupted by a
         * signal and 0 if @condition evaluated to true.
         */
        if (wait_event_interruptible(dev->inq, (dev->rp != dev->wp))) {
            /*
             * (LDD3 Page 154) To this end, the driver returns -ERESTARTSYS to the caller;
             * this value is used internally by the virtual filesystem (VFS) layer,
             * which either restarts the system call or returns -EINTR to user space.
             */
            return -ERESTARTSYS; /* signal: tell the fs layer to handle it */
        }

        /* otherwise loop, but first reacquire the lock */
        if (mutex_lock_interruptible(&dev->lock))
            return -ERESTARTSYS;

        /*
         * 唤醒后需要再次检查，如果条件为真，则会退出循环。
         * 因为其他人也可能一直在等待数据，他们可能先比你拿到锁并抢先获得数据。
         */
    }

    /* ok, data is there, return something */
    if (dev->wp > dev->rp)
        count = min(count, (size_t)(dev->wp - dev->rp));
    else /* the write pointer has wrapped, return data up to dev->end */
        count = min(count, (size_t)(dev->end - dev->rp));

    /* 虽然可能会睡眠，但是睡眠时持有着 mutex 不会发生死锁，因为内核会唤醒我们 */
    if (copy_to_user(buf, dev->rp, count)) {
        mutex_unlock(&dev->lock);
        return -EFAULT;
    }

    /* 更新指针 */
    dev->rp += count;
    if (dev->rp == dev->wp) // 读到最后时，若写者也指向最后，则重新指向开始位置
        dev->rp = dev->wp = dev->buffer;
    if (dev->rp == dev->end) {
        dev->rp = dev->buffer; /* wrapped */
    }

    mutex_unlock(&dev->lock);

    /*
     * finally, awake any writers and return
     * 读取后有额外空间可以给写者写入了
     */
    wake_up_interruptible(&dev->outq);

    if (dev->async_queue)
        kill_fasync(&dev->async_queue, SIGIO, POLL_OUT); /* 异步写 */

    PDEBUG("\"%s\" did read %li bytes\n", current->comm, (long)count);

    return count;
}

/*
 * 支持阻塞读取和非阻塞写入，当没有空间可写入数据时：
 *   非阻塞模式：直接返回 -EAGAIN
 *   阻塞模式：将当前进程“封装”成等待队列项、并设置为 TASK_INTERRUPTIBLE 状态，
 *            加入 inq 队列中，并让出 CPU，等待被唤醒（通过 wake_up_interruptible(&dev->outq) 完成）
 *   How a process sleeps?  看 LDD3 Page 155
 */
static ssize_t scull_p_write(struct file *filp, const char __user *buf, size_t count, loff_t *f_pos)
{
    struct scull_pipe *dev = filp->private_data;
    int                res;

    if (mutex_lock_interruptible(&dev->lock))
        return -ERESTARTSYS;

    /* Make sure there's space to write */
    res = scull_getwritespace(dev, filp);
    if (res)
        return res; /* scull_getwritespace called mutex_lock_interruptible(&dev->mutex) */

    /* ok, space is there, accept something */
    count = min(count, (size_t)spacefree(dev));

    if (dev->wp >= dev->rp)
        count = min(count, (size_t)(dev->end - dev->wp)); /* to end-of-buf */
    else /* the write pointer has wrapped, fill up to rp-1 */
        count = min(count, (size_t)(dev->rp - dev->wp - 1));

    PDEBUG("Going to accept %li bytes to wp %px from user buf %px\n", (long)count, dev->wp, buf);

    if (copy_from_user(dev->wp, buf, count)) {
        mutex_unlock(&dev->lock);
        return -EFAULT;
    }

    /* 更新指针 */
    dev->wp += count;
    if (dev->wp == dev->end && dev->rp != dev->buffer) // 写者先写满，读者还没读时，不能更新wp到开始位置
        dev->wp = dev->buffer; /* wrapped */

    mutex_unlock(&dev->lock);

    /* finally, awake any reader */
    wake_up_interruptible(&dev->inq); /* blocked in read() and select() */

    /*
     * and signal asynchronous readers
     *
     * 如果某些应用程序需要确保数据已写入到物理设备（而非内存缓冲区），则无论 O_NONBLOCK 是否设置，
     * 都必须实现 fsync 方法。对 fsync 的调用应该仅在设备完全刷新（即输出缓冲区为空）时返回，即使这需要一些时间。
     *
     * 设备被正确写入之后，它变得可读，此时驱动应向所有注册了异步通知的进程释放 SIGIO 信号，
     * 以便应用程序捕获，应用程序收到 SIGIO 后，可以在信号处理函数中执行 read() 操作
     */
    if (dev->async_queue)
        kill_fasync(&dev->async_queue, SIGIO, POLL_IN); /* 异步读 */

    PDEBUG("\"%s\" did write %li bytes\n", current->comm, (long)count);

    return count;
}

/*
 * 看 globalfifo_poll 接口了解其工作原理，路径：ldd-baohua/chrdev/6-globalfifo-async/globalfifo.c
 */
static unsigned int scull_p_poll(struct file *filp, poll_table *wait)
{
    struct scull_pipe *dev = filp->private_data;
    unsigned int       mask = 0;

    /*
     * The buffer is circular; it is considered full
     * if "wp" is right behind "rp" and empty if the
     * two are equal.
     */
    mutex_lock(&dev->lock);

    /*
     * 执行上层 VFS/select/epoll 的 @wait 里的回调函数，把它的等待队列项挂载到驱动的等待队列头中，
     * 等待上层读者读取后 wake_up 在 dev->outq 挂载的等待队列项，或
     * 等待上层写者写入后 wake_up 在 dev->inq 挂载的等待队列项
     */
    poll_wait(filp, &dev->inq, wait);
    poll_wait(filp, &dev->outq, wait);
    if (dev->rp != dev->wp)
        mask |= POLLIN | POLLRDNORM; // 可读
    if (spacefree(dev))
        mask |= POLLOUT | POLLWRNORM; // 可写

    mutex_unlock(&dev->lock);

    return mask;
}

/*
 * 看 globalfifo_fasync 接口了解其工作原理，路径：ldd-baohua/chrdev/6-globalfifo-async/globalfifo.c
 * 看 LDD3 Page 169 了解其工作原理
 *
 * 用户程序使能当前进程中指定 fd 的异步通知：
 *      fcntl(fd, F_SETOWN, getpid());
 *      flags = fcntl(fd, F_GETFL);
 *      fcntl(fd, F_SETFL, flags | FASYNC);
 *      signal(SIGIO, sigio_handler);
 */
static int scull_p_fasync(int fd, struct file *filp, int mode)
{
    struct scull_pipe *dev = filp->private_data;

    return fasync_helper(fd, filp, mode, &dev->async_queue); // 从最后一个参数是二级指针，也能猜测它是在函数内分配和释放的资源
}

/*
 * The file operations for the pipe device
 * (some are overlayed with bare scull)
 */
struct file_operations scull_pipe_fops = {
    .owner = THIS_MODULE,
    .llseek = no_llseek, // 内核函数，直接返回 -ESPIPE。LDD3 Page 173
    .read = scull_p_read,
    .write = scull_p_write,
    .poll = scull_p_poll,
    .unlocked_ioctl = scull_ioctl,
    .open = scull_p_open,
    .release = scull_p_release,
    .fasync = scull_p_fasync,
};

/*
 * Set up a cdev entry.
 */
static void scull_p_setup_cdev(struct scull_pipe *dev, int index)
{
    int err, devno = scull_p_devno + index;

    cdev_init(&dev->cdev, &scull_pipe_fops);
    dev->cdev.owner = THIS_MODULE;

    err = cdev_add(&dev->cdev, devno, 1);
    /* 最好优雅的处理失败 */
    if (err)
        printk(KERN_ERR "Error %d adding scullpipe%d", err, index);
}

/*
 * Initialize the pipe devs; return how many we did.
 */
int scull_p_init(dev_t firstdev)
{
    int i, res;

    if (!scull_p_nr_devs) {
        printk(KERN_DEBUG "scullp: nr_devs=%d\n", scull_p_nr_devs);
        return 0;
    }

    res = register_chrdev_region(firstdev, scull_p_nr_devs, "scullp");
    if (res < 0) {
        printk(KERN_ERR "scullp: can't get major %d\n", firstdev);
        return 0;
    }

    scull_p_devno = firstdev;

    /* 分配内存空间 */
    scull_p_devices = kmalloc(scull_p_nr_devs * sizeof(struct scull_pipe), GFP_KERNEL);
    if (scull_p_devices == NULL) {
        unregister_chrdev_region(firstdev, scull_p_nr_devs);
        return 0;
    }
    memset(scull_p_devices, 0, scull_p_nr_devs * sizeof(struct scull_pipe));

    /* 初始化设备结构体的部分成员（另一部分在调用 open 时初始化） */
    for (i = 0; i < scull_p_nr_devs; i++) {
        init_waitqueue_head(&(scull_p_devices[i].inq));
        init_waitqueue_head(&(scull_p_devices[i].outq));
        mutex_init(&scull_p_devices[i].lock);
        scull_p_devices[i].buffersize = 0;

        /*
         * struct fasync_struct 是一个内核内部使用的结构体，不应该由驱动程序手动分配内存。
         * fasync_helper() 函数会自己管理这个结构体的内存分配和释放。
         *      https://elixir.bootlin.com/linux/v5.4/source/fs/fcntl.c#L953
         *      内核分配：struct fasync_struct *new = fasync_alloc();
         */
        scull_p_devices[i].async_queue = NULL; // 正确做法，不要 kzalloc

        scull_p_setup_cdev(scull_p_devices + i, i); // 向内核添加第 i 个 scullpipe 字符设备
    }

#ifdef SCULL_DEBUG /* only when debugging */
    proc_create("scullpipe", 0, NULL, proc_ops_wrapper(&scullpipe_proc_ops, scullpipe_pops));
#endif

    // PDEBUG("init %d char devices: major=%d, buffersize=%d",
    //     scull_p_nr_devs, MAJOR(scull_p_devno), scull_p_buffer);

    return scull_p_nr_devs;
}

/*
 * This is called by cleanup_module or on failure.
 * It is required to never fail, even if nothing was initialized first
 */
void scull_p_cleanup(void)
{
    int i;

#ifdef SCULL_DEBUG
    remove_proc_entry("scullpipe", NULL);
#endif

    if (!scull_p_devices)
        return; /* nothing else to release */

    for (i = 0; i < scull_p_nr_devs; i++) {
        cdev_del(&scull_p_devices[i].cdev);
        kfree(scull_p_devices[i].buffer);
    }
    kfree(scull_p_devices);

    unregister_chrdev_region(scull_p_devno, scull_p_nr_devs);

    scull_p_devices = NULL; /* pedantic */

    // PDEBUG("cleanup %d char devices: major=%d", scull_p_nr_devs, MAJOR(scull_p_devno));
}

MODULE_LICENSE("Dual BSD/GPL");
