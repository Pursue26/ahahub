/*
 * completion.c -- the writers awake the readers
 *
 * 使用 complete_all：
 *      [90514.528497] process 29277 (cat) going to sleep...         // 先执行 cat /dev/mycomplete
 *      [90517.853425] process 29301 (cp) awakening the readers...   // 再执行 cp complete.ko /dev/complete
 *      [90517.853493] awoken 29277 (cat)
 * 使用 complete：
 *      [92494.726587] process 9389 (cat) going to sleep...           // 先后执行 cat /dev/mycomplete
 *      [92497.862827] process 9407 (cat) going to sleep...
 *      [92505.586876] process 9455 (cp) awakening the readers...
 *      [92505.586909] awoken 9389 (cat)                              // 无法提前知道唤醒的是哪一个
 *      [92525.784064] process 9579 (cp) awakening the readers...
 *      [92525.784134] awoken 9407 (cat)
 */

#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>

#include <linux/cdev.h>
#include <linux/completion.h>
#include <linux/fs.h>
#include <linux/kdev_t.h>
#include <linux/sched.h> /* current and everything */

static int complete_major = 0;

struct complete_dev {
    struct cdev cdev;
} comp_dev;

DECLARE_COMPLETION(comp);

ssize_t complete_read(struct file *filp, char __user *buf, size_t count, loff_t *f_ops)
{
    printk(KERN_INFO "process %i (%s) going to sleep...\n", current->pid, current->comm);

    wait_for_completion(&comp);

    printk(KERN_INFO "awoken %i (%s)\n", current->pid, current->comm);

    return 0;
}

ssize_t complete_write(struct file *filp, const char __user *buf, size_t count, loff_t *f_ops)
{
    printk(KERN_INFO "process %i (%s) awakening the readers...\n", current->pid, current->comm);

    complete(&comp); // complete_all(&comp)

    return count; /* succeed, to avoid retrial */
}

struct file_operations complete_fops = {
    .owner = THIS_MODULE,
    .read = complete_read,
    .write = complete_write,
};

static int __init complete_init(void)
{
    dev_t dev_no;
    int res;

    if (complete_major) {
        dev_no = MKDEV(complete_major, 0);
        res = register_chrdev_region(dev_no, 1, "mycomplete");
    } else {
        res = alloc_chrdev_region(&dev_no, 0, 1, "mycomplete");
        complete_major = MAJOR(dev_no);
    }

    if (res < 0) {
        printk(KERN_ERR "mycomplete: can't get major %d\n", complete_major);
        return res;
    }

    cdev_init(&comp_dev.cdev, &complete_fops);
    comp_dev.cdev.owner = THIS_MODULE;

    res = cdev_add(&comp_dev.cdev, dev_no, 1);
    /* 最好优雅的处理失败 */
    if (res) {
        printk(KERN_ERR "mycomplete: error %d adding mycomplete", res);
        unregister_chrdev_region(dev_no, 1);
        return res;
    }

    return 0;
}

static void __exit complete_cleanup(void)
{
    unregister_chrdev_region(comp_dev.cdev.dev, 1);
}

module_init(complete_init);
module_exit(complete_cleanup);

MODULE_LICENSE("Dual BSD/GPL");

/*
Data structres with its API or macro:
    rw_semaphore        <linux/rwsem.h>
    completion          <linux/completion.h>
        DECLARE_COMPLETION(my_completion);      // 静态初始化
        struct completion my_completion; init_completion(&my_completion);        // 动态初始化
        void wait_for_completion(struct completion *x);                 // 等待任务A完成（不可中断地等待）
        int wait_for_completion_interruptible(struct completion *x);    // 等待任务A完成（可被中断地等待）
        void completion(struct completion *x);
        void completion_all(struct completion *x);              // 通知全部的等待该任务的任务
        void reinit_completion(struct completion *x);           // 重新初始化，这在使用complete_all()之后尤其重要
        // 可以用在内核模块将要退出时，通知它的内核线程，然后 @wait_for_completion，内核线程退出前调用 @complete_and_exit 通知内核模块
        void complete_and_exit(struct completion *x, long retval);

Data structres with its API or macro:
    spinlock_t <linux/spinlock.h>       // 所有自旋锁等待本质上都是不可中断的
        spinklock_t my_lock = SPIN_LOCK_UNLOCKED;       // 编译时初始化
        void spin_lock_init(spinlock_t *lock);          // 运行时初始化

        void spin_lock(spinlock_t *lock);                               // 进入临界区前获取锁
        void spin_lock_irqsave(spinlock_t *lock, unsigned long flags);  // 在获取自旋锁之前禁用中断（仅在本地 CPU 上），先前的中断状态存储在 flags 中
        void spin_lock_irq(spinlock_t *lock);                           // 在获取自旋锁之前禁用中断（仅在本地 CPU 上），但不记录中断状态
        void spin_lock_bh(spinlock_t *lock);                            // 在获取锁定之前禁用软件中断，但启用硬件中断

        void spin_unlock(spinlock_t *lock);
        void spin_unlock_irqrestore(spinlock_t *lock, unsigned log flags);  // 传入的 flags 是 spin_lock_irqsave 时传入的 flags
        void spin_unlock_irq(spinlock_t *lock);
        void spin_unlock_bh(spinlock_t *lock);

        int spin_trylock(spinlock_t *lock);             // 成功获取锁时返回非 0 值，否则返回 0 值
        int spin_trylock_bh(spinlock_t *lock);

    rwlock_t <linux/rwlock_types.h>     // 读写形式的自旋锁
        DEFINE_RWLOCK(my_rwlock);       // 静态方式定义读写锁：rwlock_t my_rwlock = __RW_LOCK_UNLOCKED(my_rwlock);
        rwlock_init(&my_rwlock);        // 动态方式

        void read_lock(rwlock_t *lock);
        void read_lock_irqsave(rwlock_t *lock, unsigned long flags);
        void read_lock_irq(rwlock_t *lock);
        void read_lock_bh(rwlock_t *lock);

        void read_unlock(rwlock_t *lock);
        void read_unlock_irqrestore(rwlock_t *lock, unsigned long flags);
        void read_unlock_irq(rwlock_t *lock);
        void read_unlock_bh(rwlock_t *lock);

        void write_lock(rwlock_t *lock);
        void write_lock_irqsave(rwlock_t *lock, unsigned long flags);
        void write_lock_irq(rwlock_t *lock);
        void write_lock_bh(rwlock_t *lock);
        int write_trylock(rwlock_t *lock);      // 没有 read_trylock

        void write_unlock(rwlock_t *lock);
        void write_unlock_irqsave(rwlock_t *lock, unsigned long flags);
        void write_unlock_irq(rwlock_t *lock);
        void write_unlock_bh(rwlock_t *lock);

    atomic_t <linux/types.h>
        typedef struct {
            int counter;
        } atomic_t; // An atomic_t holds an int value on all supported architectures.

        void atomic_set(atomic_t *v, int i);
        atomic_t v = ATOMIC_INIT(0);

        int atomic_read(atomic_t *v);
        void atomic_add(int i, atomic_t *v);    // 无返回值，因为返回新值会产生额外的成本，而且大多数时候不需要知道它
        void atomic_sub(int i, atomic_t *v);
        void atomic_inc(atomic_t *v);
        void atomic_dec(atomic_t *v);   // add, subtract, increment, decrement

        int atomic_inc_and_test(atomic *v);     // 执行操作并测试结果：如果操作后原子值为 0，则返回值为 true，否则为 false
        int atomic_dec_and_test(atomic *v);
        int atomic_sub_and_test(int i, atomic *v);  // there is no atomic_add_and_test

        int atomic_add_negative(int i, atomic *v);  // 增加后判断返回值是否为负值，是则返回 true

        int atomic_add_return(int i, atomic_t *v);
        int atomic_sub_return(int i, atomic_t *v);
        int atomic_inc_return(atomic_t *v);
        int atomic_dec_return(atomic_t *v);

    <asm/bitops.h>  // 这些操作是原子操作，但这些操作可能不会使 CPU 立即看见，可能需要配合内存屏障使用
        void set_bit(int nr, volatile void *addr);  // 参数依赖于体系结构，nr 也可能是 ulong，addr 也可能是 void *
        void clear_bit(int nr, volatile void *addr);
        void change_bit(int nr, volatile void *addr);
        test_bit(int nr, volatile void *addr);

        int test_and_set_bit(int nr, volatile void *addr);      // 返回操作前的对应 bit 的值
        int test_and_clear_bit(int nr, volatile void *addr);
        int test_and_change_bit(int nr, volatile void *addr);
 */
