/*
 * sleepy.c -- the writers awake the readers
 *
 * 使用：
 *      [852532.355988] process 20536 (cat) going to sleep...         // 先执行 cat /dev/mysleepy
 *      [852549.352714] process 20639 (cp) awakening the readers...   // 再执行 cp sleepy.ko /dev/mysleepy
 *      [852549.352776] awoken 20536 (cat)
 */

#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>

#include <linux/cdev.h>
#include <linux/fs.h>
#include <linux/kdev_t.h>
#include <linux/sched.h> /* current and everything */
#include <linux/types.h>
#include <linux/wait.h>

static int sleepy_major = 0;

struct sleepy_dev {
    wait_queue_head_t wq;
    struct cdev       cdev;
};

struct sleepy_dev sleepy_dev = { 0 };
static int        flag = 0;

ssize_t sleepy_read(struct file *filp, char __user *buf, size_t count, loff_t *f_ops)
{
    printk(KERN_INFO "process %i (%s) going to sleep...\n", current->pid, current->comm);

    /*
     * 考虑如果调用 sleepy_write 时两个进程正在等待会发生什么。
     * wake_up_interruptible 调用将导致两个睡眠进程被唤醒。
     * 他们完全有可能在有机会重置标志（flag = 0）之前都注意到标志不为零。
     * 对于真正的驱动来说，如果正确的操作要求恰好有一个进程看到非零值，则必须以原子方式对其进行测试。
     */
    wait_event_interruptible(sleepy_dev.wq, flag != 0);

    flag = 0;

    printk(KERN_INFO "awoken %i (%s)\n", current->pid, current->comm);

    return 0;
}

ssize_t sleepy_write(struct file *filp, const char __user *buf, size_t count, loff_t *f_ops)
{
    printk(KERN_INFO "process %i (%s) awakening the readers...\n", current->pid, current->comm);

    flag = 1;

    wake_up_interruptible(&sleepy_dev.wq);

    return count; /* succeed, to avoid retrial */
}

struct file_operations sleepy_fops = {
    .owner = THIS_MODULE,
    .read = sleepy_read,
    .write = sleepy_write,
};

static int __init sleepy_init(void)
{
    dev_t dev_no;

    int res;

    if (sleepy_major) {
        dev_no = MKDEV(sleepy_major, 0);
        res = register_chrdev_region(dev_no, 1, "mysleepy");
    } else {
        res = alloc_chrdev_region(&dev_no, 0, 1, "mysleepy");
        sleepy_major = MAJOR(dev_no);
    }

    if (res < 0) {
        printk(KERN_ERR "mysleepy: can't get major %d\n", sleepy_major);
        return res;
    }

    init_waitqueue_head(&sleepy_dev.wq);

    cdev_init(&sleepy_dev.cdev, &sleepy_fops);
    sleepy_dev.cdev.owner = THIS_MODULE;

    res = cdev_add(&sleepy_dev.cdev, dev_no, 1);
    /* 最好优雅的处理失败 */
    if (res) {
        printk(KERN_ERR "mysleepy: error %d adding mysleepy", res);
        unregister_chrdev_region(dev_no, 1);
        return res;
    }

    return 0;
}

static void __exit sleepy_cleanup(void)
{
    unregister_chrdev_region(sleepy_dev.cdev.dev, 1);
}

module_init(sleepy_init);
module_exit(sleepy_cleanup);

MODULE_LICENSE("Dual BSD/GPL");

/*
等待队列相关：
    wait_queue_head_t my_queue;

    DECLARE_WAIT_QUEUE_HEAD(name);      // 静态方式初始化等待队列头
    init_waitqueue_head(&my_queue);     // 动态方式初始化

    wait_event(wq_head, condition);     // 不可被中断地睡眠：TASK_UNINTERRUPTIBLE
    wait_event_interruptible(wq_head, condition);
    wait_event_timeout(wq_head, condition, timeout);
    wait_event_interruptible_timeout(wq_head, condition, timeout);

    void wake_up(wait_queue_head_t *queue); // 唤醒所有非独占等待者 + 一个独占等待者（如果存在）
    void wake_up_interruptible(wait_queue_head_t *queue); // 同 wake_up，只是不唤醒不可中断的等待者

    wake_up_nr(wait_queue_head_t *queue, int nr); // 同 wake_up，但可至多唤醒 nr 个独占等待者（nr=0 时为全部唤醒）
    wake_up_interruptible_nr(wait_queue_head_t *queue, int nr); // 同 wake_up_nr，只是不唤醒不可中断的等待者

    wake_up_all(wait_queue_head_t *queue); // 唤醒所有等待者，不管是不是独占等待
    wake_up_interruptible_all(wait_queue_head_t *queue); // 同 wake_up_all，只是不唤醒不可中断的等待者

    
 */
