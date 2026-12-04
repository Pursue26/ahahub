#include <linux/cdev.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/poll.h>
#include <linux/sched/signal.h>
#include <linux/slab.h>
#include <linux/timer.h>
#include <linux/uaccess.h>
#include <linux/wait.h>

#define MYDEV_MIN(a, b) ((a) < (b) ? (a) : (b))
#define MYDEV_MAX(a, b) ((a) > (b) ? (a) : (b))

#define SECOND_DEVNAME "second"
#define SECOND_SIZE (0x1000)
#define SECOND_DEVICE_NUM (10)

#define GLOBAL_MAGIC (0xff)
#define SECOND_CLEAR _IO(GLOBAL_MAGIC, 0)

static int second_major = 232;
static int second_minor = 0;

/*
 * 库定义宏S_IRUGO = Stat + Inode + Read + User_Group_Other = 0444
 * 一般直接用八进制表示更方便
 */
module_param(second_major, int, 0444);

struct second_dev {
    struct cdev       cdev; // 字符设备对象
    struct mutex      lock;
    atomic_t          refcnt; // 当前打开设备的进程数
    atomic_t          counter;
    struct timer_list s_timer;
};

static struct second_dev *second_devp = NULL;

void second_timer_handler(struct timer_list *timer)
{
    struct second_dev *dev = container_of(timer, struct second_dev, s_timer);

    atomic_inc(&dev->counter);

    mod_timer(&dev->s_timer, jiffies + msecs_to_jiffies(1000)); // jiffies + HZ

    pr_info("current jiffies is %ld, second counter is %d\n",
        jiffies, atomic_read(&dev->counter));
}

static int second_open(struct inode *inode, struct file *filp)
{
    struct second_dev *dev = container_of(inode->i_cdev, struct second_dev, cdev);

    mutex_lock(&dev->lock);
    if (atomic_inc_return(&dev->refcnt) == 1) {
        // 关闭后的首次打开时应该初始化秒计数，并启动定时器
        atomic_set(&dev->counter, 0);
        timer_setup(&dev->s_timer, &second_timer_handler, 0); // 初始化timer的callback和flags
        dev->s_timer.expires = jiffies + HZ; // 定时一秒
        add_timer(&dev->s_timer);
    }
    mutex_unlock(&dev->lock);

    filp->private_data = dev;

    pr_info("open second chardev <%d, %d>\n", MAJOR(dev->cdev.dev), MINOR(dev->cdev.dev));

    return 0;
}

static int second_release(struct inode *inode, struct file *filp)
{
    struct second_dev *dev = filp->private_data;

    mutex_lock(&dev->lock);
    if (atomic_dec_return(&dev->refcnt) == 0) {
        // 在最后一个用户调用close(fd)时删除定时器
        del_timer_sync(&dev->s_timer);
    }
    mutex_unlock(&dev->lock);

    pr_info("release second chardev <%d, %d>\n", MAJOR(dev->cdev.dev), MINOR(dev->cdev.dev));

    return 0;
}

static ssize_t second_read(struct file *filp, char __user *buf, size_t size, loff_t *ppos)
{
    struct second_dev *dev = filp->private_data;
    int                counter;
    ssize_t            ret;

    mutex_lock(&dev->lock);
    counter = atomic_read(&dev->counter);

    if (put_user(counter, (int *)buf)) {
        ret = -EFAULT;
        goto out;
    }

    ret = sizeof(counter);

    pr_info("read %zu bytes at chardev <%d, %d>\n", ret, MAJOR(dev->cdev.dev), MINOR(dev->cdev.dev));

out:
    mutex_unlock(&dev->lock);
    return ret;
}

static const struct file_operations second_fops = {
    .owner = THIS_MODULE,
    .open = second_open,
    .read = second_read,
    .release = second_release,
};

static int second_setup(struct second_dev *dev, int minor_index)
{
    int ret;
    int devno = MKDEV(second_major, minor_index);

    cdev_init(&dev->cdev, &second_fops);
    dev->cdev.owner = THIS_MODULE;

    ret = cdev_add(&dev->cdev, devno, 1);
    if (ret) {
        pr_err("add a char dev with devno %d failed: %d\n", devno, ret);
    }

    return ret;
}

static int __init second_init(void)
{
    int ret, i;

    // 原型：#define MKDEV(ma,mi) ((ma)<<8 | (mi))
    dev_t devno = MKDEV(second_major, second_minor);

    // 设备号有效则直接注册，否则系统自行选择一个设备号并注册
    if (devno) {
        ret = register_chrdev_region(devno, SECOND_DEVICE_NUM, SECOND_DEVNAME);
    } else {
        ret = alloc_chrdev_region(&devno, second_minor, SECOND_DEVICE_NUM, SECOND_DEVNAME);
    }

    if (ret) {
        pr_err("register a char dev %s with devno %d failed: %d\n",
            SECOND_DEVNAME, devno, ret);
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
    second_devp = kzalloc(sizeof(*second_devp) * SECOND_DEVICE_NUM, GFP_KERNEL);
    if (!second_devp) {
        ret = -ENOMEM;
        pr_err("alloc a dev object failed: %d\n", ret);
        goto err_alloc;
    }

    for (i = 0; i < SECOND_DEVICE_NUM; i++) {
        mutex_init(&second_devp[i].lock);
        atomic_set(&second_devp[i].refcnt, 0);
    }

    second_minor = MINOR(devno);

    for (i = 0; i < SECOND_DEVICE_NUM; i++) {
        ret = second_setup(&second_devp[i], second_minor + i);
        if (ret) {
            goto err_setup;
        }
    }

    pr_info("%d chrdevs %s init success\n", SECOND_DEVICE_NUM, SECOND_DEVNAME);

    return 0;

err_setup:
    while (--i >= 0) {
        cdev_del(&second_devp[i].cdev);
    }

    kfree(second_devp);
    second_devp = NULL;

err_alloc:
    unregister_chrdev_region(devno, SECOND_DEVICE_NUM);

    return ret;
}

static void __exit second_exit(void)
{
    int i;

    for (i = 0; i < SECOND_DEVICE_NUM; i++) {
        cdev_del(&second_devp[i].cdev);
    }

    unregister_chrdev_region(MKDEV(second_major, second_minor), SECOND_DEVICE_NUM);

    kfree(second_devp);
    second_devp = NULL;

    pr_info("%d chrdevs %s exit success\n", SECOND_DEVICE_NUM, SECOND_DEVNAME);
}

module_init(second_init);
module_exit(second_exit);

MODULE_AUTHOR("AHA");
MODULE_LICENSE("GPL v2");
