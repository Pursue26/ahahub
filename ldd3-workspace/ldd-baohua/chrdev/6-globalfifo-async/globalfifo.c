#include <linux/cdev.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/poll.h>
#include <linux/sched/signal.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/wait.h>

#define MYDEV_MIN(a, b) ((a) < (b) ? (a) : (b))
#define MYDEV_MAX(a, b) ((a) > (b) ? (a) : (b))

#define GLOBALFIFO_DEVNAME "globalfifo"
#define GLOBALFIFO_SIZE (0x1000)
#define GLOBALFIFO_DEVICE_NUM (10)

#define GLOBAL_MAGIC (0xff)
#define GLOBALFIFO_CLEAR _IO(GLOBAL_MAGIC, 0)

static int globalfifo_major = 231;
static int globalfifo_minor = 0;

/*
 * 库定义宏S_IRUGO = Stat + Inode + Read + User_Group_Other = 0444
 * 一般直接用八进制表示更方便
 */
module_param(globalfifo_major, int, 0444);

struct globalfifo_dev {
    struct cdev           cdev; // 字符设备对象
    unsigned int          current_len;
    unsigned char         mem[GLOBALFIFO_SIZE];
    struct mutex          lock;
    wait_queue_head_t     r_wait;
    wait_queue_head_t     w_wait;
    struct fasync_struct *async_queue; // 异步通知
};

struct globalfifo_dev *globalfifo_devp = NULL;

static int globalfifo_open(struct inode *inode, struct file *filp)
{
    struct globalfifo_dev *dev = container_of(inode->i_cdev, struct globalfifo_dev, cdev);
    filp->private_data = dev;

    pr_info("open chardev <%d, %d>\n", MAJOR(dev->cdev.dev), MINOR(dev->cdev.dev));

    return 0;
}

static loff_t globalfifo_llseek(struct file *filp, loff_t offset, int orig)
{
    return -ESPIPE; // 非法操作（FIFO设备一般为流式访问，每次读取新数据）
}

static ssize_t globalfifo_read(struct file *filp, char __user *buf, size_t size, loff_t *ppos)
{
    struct globalfifo_dev *dev = filp->private_data;
    size_t                 count = size;
    ssize_t                ret;
    int                    print = 1;
    DECLARE_WAITQUEUE(wait, current);

    if (count == 0) {
        return 0;
    }

    mutex_lock(&dev->lock);
    add_wait_queue(&dev->r_wait, &wait); // 该步不会使进程睡眠

    while (dev->current_len == 0) {
        if (filp->f_flags & O_NONBLOCK) {
            ret = -EAGAIN;
            goto out;
        }

        if (print) {
            print = 0;
            pr_info("fifo empty, wait...\n");
        }

        __set_current_state(TASK_INTERRUPTIBLE); // 该步只是标记为浅睡眠状态
        mutex_unlock(&dev->lock);

        schedule(); // 该步会使该进程睡眠，调度其他进程
        if (signal_pending(current)) { // 被唤醒后先检查是否有信号等待处理
            ret = -ERESTARTSYS;
            goto out2;
        }

        // 再次尝试获取锁，并检查是否真的有数据可读，
        // 以防止在同时唤醒多个读者时，数据被其它读者抢先读走
        mutex_lock(&dev->lock);
    }

    count = MYDEV_MIN(count, dev->current_len);

    if (copy_to_user(buf, dev->mem, count)) {
        ret = -EFAULT;
        goto out;
    }

    memcpy(dev->mem, dev->mem + count, dev->current_len - count);
    dev->current_len -= count;
    ret = count;

    pr_info("read %zu bytes at chardev <%d, %d>, current_len: %u\n",
        count, MAJOR(dev->cdev.dev), MINOR(dev->cdev.dev), dev->current_len);

    // 唤醒在该写等待队列头下挂接的所有等待写者们
    wake_up_interruptible(&dev->w_wait);

    // 设备被正确读取之后，它变得可写，此时驱动应向所有注册了异步通知的进程释放 SIGIO 信号，
    // 以便应用程序捕获，应用程序收到 SIGIO 后，可以在信号处理函数中执行 write() 操作
    if (dev->async_queue) {
        /*
         * kill_fasync() 工作原理：
         * ============================================================================
         * 1. 遍历 dev->async_queue 链表中的所有 fasync_struct 节点
         * 2. 对每个节点，根据其记录的 fd 和 filp，找到对应的进程
         * 3. 通过 file->f_owner（由 F_SETOWN 设置）确定信号接收者
         * 4. 调用 kill_pid() 向目标进程发送 SIGIO 信号
         * 5. 用户空间的信号处理函数被执行
         */
        kill_fasync(&dev->async_queue, SIGIO, POLLOUT);
    }

out:
    mutex_unlock(&dev->lock);
out2:
    remove_wait_queue(&dev->r_wait, &wait);
    set_current_state(TASK_RUNNING); // 唤醒（并数据处理）后，最终该进程转换为运行态

    return ret;
}

static ssize_t globalfifo_write(struct file *filp, const char __user *buf, size_t size, loff_t *ppos)
{
    struct globalfifo_dev *dev = filp->private_data;
    size_t                 count = size;
    ssize_t                ret;
    int                    print = 1;
    DECLARE_WAITQUEUE(wait, current);

    if (count == 0) {
        return 0;
    }

    mutex_lock(&dev->lock);
    add_wait_queue(&dev->w_wait, &wait);

    while (dev->current_len == GLOBALFIFO_SIZE) {
        if (filp->f_flags & O_NONBLOCK) {
            ret = -EAGAIN;
            goto out;
        }

        if (print) {
            print = 0;
            pr_info("fifo full, wait...\n");
        }

        __set_current_state(TASK_INTERRUPTIBLE);
        mutex_unlock(&dev->lock);

        schedule();
        if (signal_pending(current)) {
            ret = -ERESTARTSYS;
            goto out2;
        }

        mutex_lock(&dev->lock);
    }

    count = MYDEV_MIN(count, GLOBALFIFO_SIZE - dev->current_len);

    if (copy_from_user(dev->mem + dev->current_len, buf, count)) {
        ret = -EFAULT;
        goto out;
    }

    dev->current_len += count;
    ret = count;

    pr_info("write %zu bytes at chardev <%d, %d>, current_len %u\n",
        count, MAJOR(dev->cdev.dev), MINOR(dev->cdev.dev), dev->current_len);

    // 唤醒在该读等待队列头下挂接的所有等待读者们
    wake_up_interruptible(&dev->r_wait);

    // 设备被正确写入之后，它变得可读，此时驱动应向所有注册了异步通知的进程释放 SIGIO 信号，
    // 以便应用程序捕获，应用程序收到 SIGIO 后，可以在信号处理函数中执行 read() 操作
    if (dev->async_queue) {
        kill_fasync(&dev->async_queue, SIGIO, POLLIN);
    }

out:
    mutex_unlock(&dev->lock);
out2:
    remove_wait_queue(&dev->w_wait, &wait);
    set_current_state(TASK_RUNNING);

    return ret;
}

/*
 * ============================================================================
 * poll 机制核心数据结构说明
 * ============================================================================
 *
 * typedef void (*poll_queue_proc)(struct file *, wait_queue_head_t *,
 *                                  struct poll_table_struct *);
 *
 * typedef struct poll_table_struct {
 *     poll_queue_proc _qproc;  // 回调函数，由 VFS/select/epoll 层提供
 *     __poll_t        _key;    // 关注的事件掩码（epoll 会设置，select/poll 为 0）
 * } poll_table;
 *
 * static inline void poll_wait(struct file *filp,
 *                               wait_queue_head_t *wait_address,
 *                               poll_table *p)
 * {
 *     if (p && p->_qproc && wait_address)
 *         p->_qproc(filp, wait_address, p);  // 调用上层提供的回调函数
 * }
 *
 * ============================================================================
 *
 * globalfifo_poll - 注册上层的等待队列项 wait 到驱动的等待队列头 dev->r_wait&dev->w_wait 中，查询并返回设备状态
 * @wait: poll_table 结构体指针，由调用层（VFS/select/epoll）提供
 * @retval: 设备当前就绪的事件掩码
 *
 * 调用链分析（以 epoll 为例）：
 * ----------------------------------------------------------------------------
 * 用户程序: epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &event)
 *     ↓
 * 内核: ep_insert()
 *     ↓
 *     初始化 poll_table: init_poll_funcptr(&epq.pt, ep_ptable_queue_proc)
 *     ↓                       ↑
 *     设置 _qproc = ep_ptable_queue_proc  ← 关键：epoll 自定义的回调函数
 *     ↓
 * 内核: ep_item_poll(epi, &epq.pt)
 *     ↓
 * 内核: vfs_poll(filp, pt) → filp->f_op->poll(filp, pt)
 *     ↓
 * 驱动: globalfifo_poll(filp, wait)  ← 当前函数
 *     ↓
 * 驱动调用: poll_wait(filp, &dev->r_wait, wait)
 *     ↓
 *     实际执行: wait->_qproc(filp, &dev->r_wait, wait)
 *     ↓
 *     epoll 回调: ep_ptable_queue_proc(filp, &dev->r_wait, wait)
 *         ↓
 *         将 alloc 分配的 pwq 结构体（某一成员记录者当前 epitem 地址）的
 *         等待队列项 pwq->wait 挂载到驱动的 dev->r_wait 队列上【！！！！！核心⭐！！！！！】
 *     ↓
 * 驱动返回: mask（设备当前就绪的事件）
 *     ↓
 * epoll 层: mask & epi->event.events（只返回用户关心的事件）
 *
 * ============================================================================
 * 关键理解：
 * ----------------------------------------------------------------------------
 * 1. poll_wait() 不会使进程睡眠，它只是：
 *    - 通过 VFS/select/epoll 的回调函数，将它的等待队列项挂载到驱动的等待队列头中【！！！！！核心⭐！！！！！】
 *    - 这样当设备状态变化时，驱动调用 wake_up() 就能通知上层
 *      - 如何感知设备状态变化了？假如现在可读、不可写，当有进程调用 read() 后，驱动的 read() 会在 return 前
 *          调用 wake_up_interruptible(&dev->w_wait)，来唤醒 dev->w_wait 上的等待者，也就是 VFS/select/epoll
 *          挂的等待队列项（这些等待队列项里也有回调函数成员，会一并执行，进而触发 epoll_wait 返回）。
 *
 * 2. wait->_qproc 回调函数由上层提供：
 *    - select/poll: 提供 __pollwait，将当前进程 current 挂载到驱动的等待队列头中
 *    - epoll: 提供 ep_ptable_queue_proc，将包含 epitem 的等待队列项 pwq->wait 挂载到驱动的等待队列头中
 *
 * 3. 驱动需要做的：
 *    - 对每个可能引起阻塞的等待队列项（这里是 dev->r_wait 和 dev->r_wait）调用 poll_wait() 进行注册
 *    - 检查设备当前状态，返回对应的事件掩码
 * ============================================================================
 *
 * ============================================================================
 * 补充说明：驱动中的唤醒点
 * ----------------------------------------------------------------------------
 * 在 read() 和 write() 函数中，当设备状态发生变化时，需要调用 wake_up 函数：
 * 0. 一个 FIFO 队列，select()/epoll() 开始监听时一定有可读事件或可写事件，
 *    用户层开始调用 read() 或 write() 函数
 *
 * 1. read() 函数读取数据后，FIFO 会有更多空间：
 *    wake_up_interruptible(&dev->w_wait);  // 驱动唤醒等待写的进程
 *
 * 2. write() 函数写入数据后，FIFO 会有更多数据：
 *    wake_up_interruptible(&dev->r_wait);  // 驱动唤醒等待读的进程
 *
 * 这些 wake_up 会触发之前通过 poll_wait 注册的等待队列项（如 pwq->wait）里的回调函数，
 * 从而通知上层（VFS/select/epoll）重新检查设备状态。
 * ============================================================================
 */
__poll_t globalfifo_poll(struct file *filp, poll_table *wait)
{
    struct globalfifo_dev *dev = filp->private_data;
    __poll_t               mask = 0;

    mutex_lock(&dev->lock);

    /*
     * 注册等待队列：
     * 将上层（VFS/select/epoll）的回调函数挂载到驱动的读/写等待队列上。
     * 当设备状态变化时，驱动调用 wake_up_interruptible() 会触发这些回调，
     * 从而通知上层检查设备状态变化。
     */
    poll_wait(filp, &dev->r_wait, wait); // 注册读等待队列
    poll_wait(filp, &dev->w_wait, wait); // 注册写等待队列

    /*
     * 检查设备当前状态，返回就绪事件：
     * 注意：这里只是检查当前时刻的状态，不会阻塞。
     * 上层（VFS/select/epoll）会根据返回值决定：
     *   - 如果有就绪事件，立即返回用户态
     *   - 如果没有就绪事件，让进程睡眠，等待 wake_up 唤醒后再次调用此函数
     */

    /* 检查是否有数据可读 */
    if (dev->current_len != 0) {
        mask |= POLLIN | POLLRDNORM;
    }

    /* 检查是否有空间可写 */
    if (dev->current_len != GLOBALFIFO_SIZE) {
        mask |= POLLOUT | POLLWRNORM;
    }

    pr_info("readable=%d, writable=%d\n", !!(mask & POLLIN), !!(mask & POLLOUT));

    mutex_unlock(&dev->lock);

    return mask;
}

/*
 * 为了使设备支持异步通知机制，驱动程序中涉及三项工作：
 * 1. 支持 F_SETOWN 命令，能在这个控制命令的处理中设置 filp->f_owner 为对应的进程 ID。
 *    不过此项工作已由内核完成，设备驱动无需处理。
 *        用户空间调用：fcntl(fd, F_SETOWN, getpid())
 * 2. 支持 F_SETFL 命令的处理，每当 FASYNC 标志改变时，驱动程序中的 fasync() 函数将得以执行。
 *    因此，驱动中应该实现 fasync() 函数，即下面的 globalfifo_fasync() 函数。
 *        用户空间调用：fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | FASYNC)
 * 3. 在设备资源可获得时，调用 kill_fasync() 函数释放相应的信号，进而导致用户空间的信号处理函数执行。
 *        用户空间调用：signal(signo, signal_handler)
 *
 * fasync_helper() 工作原理：
 * ============================================================================
 * 1. 内核维护一个 struct fasync_struct 的链表，链表的头指针存储在驱动中
 *    （即 dev->async_queue）。这个链表记录了所有对该设备启用异步通知的进程。
 *
 * 2. 当用户进程调用 fcntl(fd, F_SETFL, flags | FASYNC) 时：
 *    - mode = 1（添加操作）
 *    - fasync_helper 内部调用 fasync_add_entry()
 *    - 分配并初始化 struct fasync_struct（设置 magic 魔数、记录 fd 和 filp）
 *    - 将新节点添加到链表头部：new->next = *fa; *fa = new;
 *
 * 3. 当用户进程关闭文件描述符或调用 fcntl(fd, F_SETFL, flags & ~FASYNC) 时：
 *    - mode = 0（删除操作）
 *    - fasync_helper 内部调用 fasync_remove_entry()
 *    - 遍历链表，找到匹配的节点（对比 fd 和 filp）
 *    - 将节点从链表中移除并释放内存
 *
 * 4. 关键点：
 *    - fasync_helper 完全负责内存的分配和释放，驱动不应手动分配
 *    - 二级指针参数 &dev->async_queue 允许函数修改驱动中存储的链表头指针
 *    - 添加操作时新节点总是插入链表头部（栈式管理）
 *    - 删除操作会自动更新链表头指针（如果删除的是头节点）
 * ============================================================================
 */
int globalfifo_fasync(int fd, struct file *filp, int mode)
{
    struct globalfifo_dev *dev = filp->private_data;

    pr_info("mode=%d, FASYNC=0x%x\n", mode, FASYNC);

    return fasync_helper(fd, filp, mode, &dev->async_queue);
}

long globalfifo_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
    struct globalfifo_dev *dev = filp->private_data;

    switch (cmd) {
    case GLOBALFIFO_CLEAR:
        mutex_lock(&dev->lock);
        memset(dev->mem, 0, sizeof(dev->mem));
        dev->current_len = 0;
        mutex_unlock(&dev->lock);
        break;
    default:
        return -EINVAL;
    }

    return 0;
}

int globalfifo_release(struct inode *inode, struct file *filp)
{
    // 在文件关闭时，将文件从异步通知列表中删除
    globalfifo_fasync(-1, filp, 0); // mode=0 触发删除

    return 0;
}

static const struct file_operations globalfifo_fops = {
    .owner = THIS_MODULE,
    .open = globalfifo_open,
    .llseek = globalfifo_llseek,
    .read = globalfifo_read,
    .write = globalfifo_write,
    .poll = globalfifo_poll,
    .fasync = globalfifo_fasync,
    .unlocked_ioctl = globalfifo_ioctl,
    .release = globalfifo_release,
};

static int globalfifo_setup(struct globalfifo_dev *dev, int minor_index)
{
    int ret;
    int devno = MKDEV(globalfifo_major, minor_index);

    cdev_init(&dev->cdev, &globalfifo_fops);
    ret = cdev_add(&dev->cdev, devno, 1);
    if (ret) {
        pr_err("add a char dev with devno %d failed: %d\n", devno, ret);
    }

    return ret;
}

static int __init globalfifo_init(void)
{
    int ret, i;

    // 原型：#define MKDEV(ma,mi) ((ma)<<8 | (mi))
    dev_t devno = MKDEV(globalfifo_major, globalfifo_minor);

    // 设备号有效则直接注册，否则系统自行选择一个设备号并注册
    if (devno) {
        ret = register_chrdev_region(devno, GLOBALFIFO_DEVICE_NUM, GLOBALFIFO_DEVNAME);
    } else {
        ret = alloc_chrdev_region(&devno, globalfifo_minor, GLOBALFIFO_DEVICE_NUM, GLOBALFIFO_DEVNAME);
    }

    if (ret) {
        pr_err("register a char dev %s with devno %d failed: %d\n",
            GLOBALFIFO_DEVNAME, devno, ret);
        return ret;
    }

    /*
     * GFP = Get Free Page，GFP_KERNEL - 进程上下文中的常规内存分配标志
     *
     * 特点：
     *   - 允许睡眠：内存不足时，当前进程会进入睡眠状态，等待内核回收内存（可能触发 I/O 操作），直到分配成功
     *   - 只能在进程上下文使用（有 task_struct，可以被调度）
     *
     * 使用限制（不能在以下上下文使用）：
     *   1. 中断上下文（包括软中断、tasklet）
     *      - 中断不属于任何进程，没有 task_struct，无法睡眠调度
     *   2. 自旋锁临界区内
     *      - 如果持有自旋锁时睡眠，其他 CPU 自旋等待该锁的进程会永远自旋，不会让出CPU给已持有锁的进程，导致死锁
     *   3. RCU 读锁临界区内
     *      - RCU 要求读临界区是原子的，睡眠会破坏 RCU 机制，可能导致写者永久等待
     */
    globalfifo_devp = kzalloc(sizeof(*globalfifo_devp) * GLOBALFIFO_DEVICE_NUM, GFP_KERNEL);
    if (!globalfifo_devp) {
        ret = -ENOMEM;
        pr_err("alloc a dev object failed: %d\n", ret);
        goto err_alloc;
    }

    for (i = 0; i < GLOBALFIFO_DEVICE_NUM; i++) {
        mutex_init(&globalfifo_devp[i].lock);
        init_waitqueue_head(&globalfifo_devp[i].r_wait);
        init_waitqueue_head(&globalfifo_devp[i].w_wait);

        // 错误做法。struct fasync_struct 是一个内核内部使用的结构体，不应该由驱动程序手动分配内存。
        // 否则会报错红字：kill_fasync: bad magic number in fasync_struct!
        // fasync_helper() 函数会自己管理这个结构体的内存分配和释放。
        //      https://elixir.bootlin.com/linux/v5.4/source/fs/fcntl.c#L953
        //      内核分配：struct fasync_struct *new = fasync_alloc();
        // globalfifo_devp[i].async_queue = kzalloc(sizeof(struct fasync_struct), GFP_KERNEL);
        globalfifo_devp[i].async_queue = NULL; // 正确做法，不要 kzalloc
    }

    globalfifo_minor = MINOR(devno);

    for (i = 0; i < GLOBALFIFO_DEVICE_NUM; i++) {
        ret = globalfifo_setup(&globalfifo_devp[i], globalfifo_minor + i);
        if (ret) {
            goto err_setup;
        }
    }

    pr_info("%d chrdevs %s init success\n", GLOBALFIFO_DEVICE_NUM, GLOBALFIFO_DEVNAME);

    return 0;

err_setup:
    while (--i >= 0) {
        cdev_del(&globalfifo_devp[i].cdev);
    }

    kfree(globalfifo_devp);
    globalfifo_devp = NULL;

err_alloc:
    unregister_chrdev_region(devno, GLOBALFIFO_DEVICE_NUM);

    return ret;
}

static void __exit globalfifo_exit(void)
{
    int i;

    for (i = 0; i < GLOBALFIFO_DEVICE_NUM; i++) {
        cdev_del(&globalfifo_devp[i].cdev);
    }

    unregister_chrdev_region(MKDEV(globalfifo_major, globalfifo_minor), GLOBALFIFO_DEVICE_NUM);

    kfree(globalfifo_devp);
    globalfifo_devp = NULL;

    pr_info("%d chrdevs %s exit success\n", GLOBALFIFO_DEVICE_NUM, GLOBALFIFO_DEVNAME);
}

module_init(globalfifo_init);
module_exit(globalfifo_exit);

MODULE_AUTHOR("AHA");
MODULE_LICENSE("GPL v2");