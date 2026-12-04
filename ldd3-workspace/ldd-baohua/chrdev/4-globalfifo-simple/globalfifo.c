#include <linux/cdev.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/mutex.h>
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
    struct cdev       cdev;
    unsigned int      current_len;
    unsigned char     mem[GLOBALFIFO_SIZE];
    struct mutex      lock;
    wait_queue_head_t r_wait;
    wait_queue_head_t w_wait;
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

    wake_up_interruptible(&dev->w_wait); // 唤醒等待的写者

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

    wake_up_interruptible(&dev->r_wait);

out:
    mutex_unlock(&dev->lock);
out2:
    remove_wait_queue(&dev->w_wait, &wait);
    set_current_state(TASK_RUNNING);

    return ret;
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
    return 0;
}

static const struct file_operations globalfifo_fops = {
    .owner = THIS_MODULE,
    .open = globalfifo_open,
    .llseek = globalfifo_llseek,
    .read = globalfifo_read,
    .write = globalfifo_write,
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