/*
 * jiq.c -- the just-in-queue module exports two files
 * that demonstrate the use of the shared workqueues.
 * (jiq init: HZ=250)
 *
 * 不支持多个进程读取 /proc 文件，有并发问题，如 data->len 的该变没有锁
 *
 * workqueues 现象：读取 /proc/jiqwq 时，每行打印之间没有明显的延迟。相反，当读取 /proc/jiqwqdelay 时，
 * 每行之间存在正好一 jiffy 的延迟。无论哪种情况，我们都会看到打印相同的进程名称；它是实现共享工作队列的内核线程的名称。
 * CPU 编号打印在斜杠之后；我们永远不知道读取 /proc 文件时哪个 CPU 将运行，但此后工作函数将始终在同一 CPU 上运行。
 */

#include <linux/init.h>
#include <linux/module.h>
#include <linux/moduleparam.h>

#include <linux/errno.h>
#include <linux/fs.h>
#include <linux/interrupt.h>
#include <linux/kernel.h>
#include <linux/preempt.h>
#include <linux/proc_fs.h>
#include <linux/sched.h>
#include <linux/seq_file.h>
#include <linux/workqueue.h>

#include "access_ok_version.h"
#include "proc_ops_version.h"

/*
 * the delay for the delayed workqueue timer file.
 */
static long delay = 1;
module_param(delay, long, 0);

/*
 * This module is a silly one: it only embeds short code fragments
 * that show how enqueued tasks `feel` the environment
 */
#define LIMIT (PAGE_SIZE - 128) /* don't print any more after this size */

/*
 * Print information about the current environment. This is called from
 * within the task queues. If the limit is reched, awake the reading
 * process.
 */
static DECLARE_WAIT_QUEUE_HEAD(jiq_wait_queue); // wait_queue_head_t jiq_wait_queue; init_waitqueue_head(&jiq_wait_queue);

/*
 * Keep track of info we need between task queue runs.
 */
static struct clientdata {
    struct work_struct    jiq_work;
    struct delayed_work   jiq_delayed_work;
    struct timer_list     jiq_timer;
    struct tasklet_struct jiq_tasklet;
    struct seq_file      *m;
    int                   len; /* 多次调用 seq_printf 的累计长度 */
    unsigned long         jiffies;
    long                  delay;
} jiq_data;

static void jiq_print_tasklet(unsigned long ptr);

/*
 * do the printing: return non-zero if the task should be rescheduled.
 */
static int jiq_print(struct clientdata *data)
{
    int              len = data->len;
    struct seq_file *m = data->m;
    unsigned long    j = jiffies;

    if (len > LIMIT) {
        wake_up_interruptible(&jiq_wait_queue); /* jiq_read_wq_show() 的唤醒点 */
        return 0;
    }

    /* 仅第一次添加头部 */
    if (len == 0) {
        seq_puts(m, "    time  delta preempt   pid cpu command\n");
        len = m->count;
    } else {
        len = 0;
    }

    seq_printf(m, "%9li  %4li     %3i %5i %3i %s\n",
        j, j - data->jiffies,
        preempt_count() /* 抢占计数，<linux/preempt.h> */, current->pid, smp_processor_id(),
        current->comm);
    len += m->count;

    data->len += len; /* why +=: has `len = 0` before code */
    data->jiffies = j;

    return 1;
}

/*
 * call jiq_print from a work queue
 */
static void jiq_print_wq(struct work_struct *work)
{
    struct clientdata *data = container_of(work, struct clientdata, jiq_work);

    if (!jiq_print(data))
        return;

    /* 未达到打印上限，则重新放 work 任务进全局 workqueue */
    schedule_work(&jiq_data.jiq_work);
}

/*
 * The workqueue example follows
 * ===========================================================
 */

static int jiq_read_wq_show(struct seq_file *m, void *v)
{
    jiq_data.len = 0;
    jiq_data.m = m;
    jiq_data.jiffies = jiffies;
    jiq_data.delay = 0;

    /* 使用内核的共享队列的模板代码 */
    {
        DEFINE_WAIT(wait);
        prepare_to_wait(&jiq_wait_queue, &wait, TASK_INTERRUPTIBLE);
        schedule_work(&jiq_data.jiq_work);
        schedule();
        finish_wait(&jiq_wait_queue, &wait); /* 这是一个同步机制：让 /proc 读取进程等待工作队列异步完成后再返回 */
    }

    return 0;
}

static int jiq_read_wq_open(struct inode *inode, struct file *file)
{
    return single_open(file, jiq_read_wq_show, NULL);
}

static const struct file_operations jiq_read_wq_fops = {
    .open = jiq_read_wq_open,
    .read = seq_read,
    .llseek = seq_lseek,
    .release = single_release,
};

/*
 * The delayed workqueue example follows
 * ===========================================================
 */

static void jiq_print_wq_delayed(struct work_struct *work)
{
    // 入参 work 是 struct delayed_work *jiq_delayed_work 中的一个成员的地址
    struct clientdata *data = container_of(work, struct clientdata, jiq_delayed_work.work);

    // 写法二：
    // struct delayed_work *dwork = container_of(work, struct delayed_work, work);
    // struct clientdata   *data = container_of(dwork, struct clientdata, jiq_delayed_work);

    if (!jiq_print(data))
        return;

    /* 未达到打印上限，则重新放 work 任务进全局 workqueue */
    schedule_delayed_work(&jiq_data.jiq_delayed_work, data->delay);
}

static int jiq_read_wq_delayed_show(struct seq_file *m, void *v)
{
    jiq_data.len = 0;
    jiq_data.m = m;
    jiq_data.jiffies = jiffies;
    jiq_data.delay = delay;

    /* 使用内核的共享队列的模板代码 */
    {
        DEFINE_WAIT(wait);
        prepare_to_wait(&jiq_wait_queue, &wait, TASK_INTERRUPTIBLE);
        schedule_delayed_work(&jiq_data.jiq_delayed_work, jiq_data.delay);
        schedule();
        finish_wait(&jiq_wait_queue, &wait); /* 这是一个同步机制：让 /proc 读取进程等待工作队列异步完成后再返回 */
    }

    // cancel_delayed_work(&jiq_data.jiq_delayed_work);

    return 0;
}

static int jiq_read_wq_delayed_open(struct inode *inode, struct file *file)
{
    return single_open(file, jiq_read_wq_delayed_show, NULL);
}

static const struct file_operations jiq_read_wq_delayed_fops = {
    .open = jiq_read_wq_delayed_open,
    .read = seq_read,
    .llseek = seq_lseek,
    .release = single_release,
};

/*
 * The tasklet example follows
 * ===========================================================
 */

static void jiq_print_tasklet(unsigned long ptr)
{
    struct clientdata *data = (struct clientdata *)ptr;

    if (jiq_print(data))
        tasklet_schedule(&data->jiq_tasklet);
}

static int jiq_read_tasklet_show(struct seq_file *m, void *v)
{
    jiq_data.len = 0;
    jiq_data.m = m;
    jiq_data.jiffies = jiffies;

    tasklet_schedule(&jiq_data.jiq_tasklet);

    /* 若第二个参数是0，意味着条件永远为假，进程会永久睡眠，永远不会被唤醒 */
    wait_event_interruptible(jiq_wait_queue, (jiq_data.len > LIMIT)); /* sleep till completion */

    return 0;
}

static int jiq_read_tasklet_open(struct inode *inode, struct file *file)
{
    return single_open(file, jiq_read_tasklet_show, NULL);
}

static const struct file_operations jiq_read_tasklet_fops = {
    .open = jiq_read_tasklet_open,
    .read = seq_read,
    .llseek = seq_lseek,
    .release = single_release,
};

/*
 * This one, instead, tests out the timers.
 * ===========================================================
 */

static void jiq_timedout(struct timer_list *t)
{
    struct clientdata *data = from_timer(data, t, jiq_timer);

    jiq_print(data); /* print a line */

    wake_up_interruptible(&jiq_wait_queue); /* awake the process */
}

static int jiq_read_run_timer_show(struct seq_file *m, void *v)
{
    jiq_data.len = 0; /* prepare the argument for jiq_print() */
    jiq_data.m = m;
    jiq_data.jiffies = jiffies;

    jiq_print(&jiq_data); /* print and go to sleep */

    timer_setup(&jiq_data.jiq_timer, jiq_timedout, 0);
    jiq_data.jiq_timer.expires = jiffies + HZ; /* one second */
    add_timer(&jiq_data.jiq_timer);

    /* 若第二个参数是0，意味着条件永远为假，进程会永久睡眠，永远不会被唤醒 */
    wait_event_interruptible(jiq_wait_queue, (jiq_data.len > LIMIT)); /* RACE */

    del_timer_sync(&jiq_data.jiq_timer); /* in case a signal woke us up */

    return 0;
}

static int jiq_read_run_timer_open(struct inode *inode, struct file *file)
{
    return single_open(file, jiq_read_run_timer_show, NULL);
}

static const struct file_operations jiq_read_run_timer_fops = {
    .open = jiq_read_run_timer_open,
    .read = seq_read,
    .llseek = seq_lseek,
    .release = single_release,
};

int __init jiq_init(void)
{
    INIT_WORK(&jiq_data.jiq_work, jiq_print_wq);
    INIT_DELAYED_WORK(&jiq_data.jiq_delayed_work, jiq_print_wq_delayed);
    tasklet_init(&jiq_data.jiq_tasklet, jiq_print_tasklet, (unsigned long)&jiq_data);

    /* 当进程读取 /proc/jiqwq 时，模块会立即通过共享工作队列启动一系列动作 */
    proc_create("jiqwq", 0, NULL,
        proc_ops_wrapper(&jiq_read_wq_fops, jiq_read_wq_ppos));

    proc_create("jiqwqdelay", 0, NULL,
        proc_ops_wrapper(&jiq_read_wq_delayed_fops, jiq_read_wq_delayed_ppos));

    proc_create("jiqtimer", 0, NULL,
        proc_ops_wrapper(&jiq_read_run_timer_fops, jiq_read_run_timer_ppos));

    proc_create("jiqtasklet", 0, NULL,
        proc_ops_wrapper(&jiq_read_tasklet_fops, jiq_read_tasklet_ppos));

    printk(KERN_INFO "jiq init: HZ=%u\n", HZ);

    return 0;
}

void __exit jiq_cleanup(void)
{
    remove_proc_entry("jiqwq", NULL);
    remove_proc_entry("jiqwqdelay", NULL);
    remove_proc_entry("jiqtimer", NULL);
    remove_proc_entry("jiqtasklet", NULL);
}

module_init(jiq_init);
module_exit(jiq_cleanup);

MODULE_LICENSE("Dual BSD/GPL");

/*
看 jit.c 文件结尾后的注释知识

工作队列 workqueues：类似于 tasklet，它们允许内核代码请求在将来的某个时间调用某个函数。
    两者之间的主要区别在于，tasklet 在短时间内在软中断上下文中、以原子模式快速执行，
    而 workqueues 在特殊的内核进程（线程）上下文中运行，其函数可能具有较高的延迟，且不一定是原子的（可以睡眠）。

    struct workqueue_struct; <linux/workqueue.h>
    struct work_struct;
    struct delayed_work;

    struct workqueue_struct *create_workqueue(const char *name); // 创建工作队列，它在每个 CPU 上均有一个专用线程
    struct workqueue_struct *create_singlethread_workqueue(const char *name); // 如果不需要那么多线程（单个线程是足够的），则使用这个接口

    DECLARE_WORK(name, func); // 内核 v5.4 宏定义，定义要提交任务的任务，并填充信息
    INIT_WORK(_work, _func);  // 内核 v5.4 宏定义，运行时配置（首次初始化 work_struct 时必须调用它以进行结构体的彻底初始化）
        PREPARE_WORK(struct work_struct *work, void (*function)(void *), void *data);  // 与 INIT_WORK 相似，只是不链接 work_struct 到 workqueue。内核 v5.4 已经没有这个接口了

    bool queue_work(struct workqueue_struct *wq, struct work_struct *work); // 入队 work 到 workqueue。返回 flase 值表明该 work 已经在 队列里了，不会二次添加
    bool queue_delayed_work(struct workqueue_struct *wq, struct delayed_work *dwork, unsigned long delay); // 延迟 delay 个 jiffies 后入队 work 到 workqueue
    bool cancel_delayed_work(struct delayed_work *dwork); // 开始执行前取消返回 true，返回 false 则不能保证该 work 函数不再执行
    bool flush_work(struct work_struct *work); // 调用它，以绝对确保在 cancel_delayed_work 返回 false 后 work 函数不会在系统中的任何位置运行
    void destroy_workqueue(struct workqueue_struct *wq);

共享队列 shared queue：
    驱动使用 workqueues 不多，如果驱动只是偶尔提交任务，可以使用内核提供的供大家共享的默认工作队列。
    与他人共享队列，意味着你不能长时间独占队列（长时间睡眠），并且你的任务可能需要更长的时间才被 CPU 调度执行。

    bool schedule_work(struct work_struct *work); // 放 work 任务进一个全局 workqueue，work 已经在队列中则返回 false
    // 在使用共享队列时使用不同的函数；它只需要 work_struct 结构作为参数。如下：
    {
        prepare_to_wait(&jiq_wait_queue, &wait, TASK_INTERRUPTIBLE);
        schedule_work(&jiq_work); // struct work_struct jiq_work;
        schedule();
        finish_wait(&jiq_wait_queue, &wait);
    }
 */
