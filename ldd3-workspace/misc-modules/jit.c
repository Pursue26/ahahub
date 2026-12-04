/*
 * jit.c -- the just-in-time module (jit init: HZ=250)
 *
 *  root@Ubuntu-18:~/ldd3-workspace/misc-modules# cat /proc/currentime
    0x0000000107829151 0x0000000107829151 1778819457.194483907
                                          1778819457.192877605
    root@Ubuntu-18:~/ldd3-workspace/misc-modules# cat /proc/jitbusy
    4420969090, 4420969340
    root@Ubuntu-18:~/ldd3-workspace/misc-modules# cat /proc/jitsched
    4420971030, 4420971280
    root@Ubuntu-18:~/ldd3-workspace/misc-modules# cat /proc/jitqueue
    4420972526, 4420972784
    root@Ubuntu-18:~/ldd3-workspace/misc-modules# cat /proc/jitschedto
    4420973751, 4420974008
    root@Ubuntu-18:~/ldd3-workspace/misc-modules# cat /proc/jitimer
    time   delta  inirq    pid   cpu command
    4420975304    0     0     21898   4   cat
    4420975315   11     1         0   4   swapper/4
    4420975325   10     1         0   4   swapper/4
    4420975335   10     1         0   4   swapper/4
    4420975345   10     1         0   4   swapper/4
    4420975355   10     1         0   4   swapper/4
    root@Ubuntu-18:~/ldd3-workspace/misc-modules# cat /proc/jitasklet
    time   delta  inirq    pid   cpu command
    4420976708    0     0     21929   4   cat
    4420976708    0     1        36   4   ksoftirqd/4
    4420976708    0     1        36   4   ksoftirqd/4
    4420976708    0     1        36   4   ksoftirqd/4
    4420976708    0     1        36   4   ksoftirqd/4
    4420976708    0     1        36   4   ksoftirqd/4
    root@Ubuntu-18:~/ldd3-workspace/misc-modules# cat /proc/jitasklethi
    time   delta  inirq    pid   cpu command
    4420977869    0     0     21960   5   cat
    4420977869    0     1        42   5   ksoftirqd/5
    4420977869    0     1        42   5   ksoftirqd/5
    4420977869    0     1        42   5   ksoftirqd/5
    4420977869    0     1        42   5   ksoftirqd/5
    4420977869    0     1        42   5   ksoftirqd/5
    root@Ubuntu-18:~/ldd3-workspace/misc-modules#
 */

#include <linux/cdev.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/jiffies.h>
#include <linux/kdev_t.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/proc_fs.h>
#include <linux/sched.h>
#include <linux/sched/signal.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/time.h>
#include <linux/timer.h>
#include <linux/timex.h>
#include <linux/uaccess.h>
#include <linux/wait.h>

#include "access_ok_version.h"
#include "proc_ops_version.h"

int delay = HZ; /* the default delay, expressed in jiffies */
module_param(delay, int, 0);

/* use these as data pointers, to implement four files in one function */
enum jit_files {
    JIT_BUSY, /* 忙等待方案，极不推荐 */
    JIT_SCHED, /* 明确释放 CPU，无法精确延迟*/
    JIT_QUEUE, /* 等待事件超时，需要有等待事件，代码多 */
    JIT_SCHEDTO /* JIT_QUEUE 的简化版本 API */
};

/*
 * This function prints one line of data, after sleeping one second.
 * It can sleep in different ways, according to the data pointer
 */
int jit_fn_show(struct seq_file *m, void *v)
{
    unsigned long     j0, j1; /* jiffies */
    wait_queue_head_t wait_queue;
    long              data = (long)m->private;

    j0 = jiffies;
    j1 = j0 + delay;

    switch (data) {
    case JIT_BUSY:
        /* 若当前 jiffies 是 j1 之前的时间，则返回 true，进行忙等待 */
        while (time_before(jiffies, j1))
            cpu_relax();
        break;

    case JIT_SCHED:
        /* 若当前 jiffies 是 j1 之前的时间，则返回 true，进行忙等待 */
        while (time_before(jiffies, j1))
            schedule();
        break;

    case JIT_QUEUE:
        init_waitqueue_head(&wait_queue);
        wait_event_interruptible_timeout(wait_queue, 0 /* do not wait for any event */, delay /* wait timeout */);
        break;

    case JIT_SCHEDTO:
        set_current_state(TASK_INTERRUPTIBLE);
        schedule_timeout(delay);
        break;

    default:
        break;
    }

    j1 = jiffies;

    seq_printf(m, "%9li, %9li\n", j0, j1);

    return 0;
}

static int jit_fn_open(struct inode *inode, struct file *file)
{
#if LINUX_VERSION_CODE < KERNEL_VERSION(5, 17, 0)
    return single_open(file, jit_fn_show, PDE_DATA(inode));
#else
    return single_open(file, jit_fn_show, pde_data(inode));
#endif
}

static const struct file_operations jit_fn_fops = {
    .open = jit_fn_open,
    .read = seq_read,
    .llseek = seq_lseek,
    .release = single_release,
};

/*
 * This file, on the other hand, returns the current time forever
 * ========================================================================
 */
int jit_currentime_show(struct seq_file *m, void *v)
{
    unsigned long j1;
    u64           j2;

    /* 获取不同精度的时间（jiffies、高精度时间、真实时间、粗粒度时间） */
    j1 = jiffies;
    j2 = get_jiffies_64(); /* 原子地读取 jiffies_64 的值 */

#if LINUX_VERSION_CODE < KERNEL_VERSION(5, 0, 0)
    {
        struct timeval  tv1; /* 秒 + 微秒（真实时间） */
        struct timespec tv2; /* 秒 + 纳秒（粗粒度时间） */
        do_gettimeofday(&tv1); /* 真实时间 API */
        tv2 = current_kernel_time(); /* 粗粒度时间 API */
        seq_printf(m, "0x%016lx 0x%016llX %10i.%06i\n%48i.%09i\n",
            j1, j2,
            (int)tv1.tv_sec, (int)tv1.tv_usec,
            (int)tv2.tv_sec, (int)tv2.tv_nsec);
    }
#else
    {
        struct timespec64 tv1; /* 记录真实时间，微秒精度 */
        struct timespec64 tv2; /* 记录粗粒度的真实时间，纳秒精度但精度较低 */
        ktime_get_real_ts64(&tv1);
        ktime_get_coarse_real_ts64(&tv2);
        seq_printf(m, "0x%016lx 0x%016llX %10i.%09i\n%48i.%09i\n",
            j1, j2,
            (int)tv1.tv_sec, (int)tv1.tv_nsec,
            (int)tv2.tv_sec, (int)tv2.tv_nsec);
    }
#endif

    return 0;
}

static int jit_currentime_open(struct inode *inode, struct file *file)
{
    return single_open(file, jit_currentime_show, NULL);
}

static const struct file_operations jit_currentime_fops = {
    .open = jit_currentime_open,
    .read = seq_read,
    .llseek = seq_lseek,
    .release = single_release,
};

/*
 * The timer example follows
 * ========================================================================
 */

int tdelay = 10;
module_param(tdelay, int, 0);

/* this data structure used as "data" for the timer and tasklet functions */
struct jit_data {
    struct timer_list     timer;
    struct tasklet_struct tlet;
    struct seq_file      *m;
    int                   hi; /* tasklet or tasklet_hi */
    wait_queue_head_t     wait;
    unsigned long         prevjiffies;
    int                   loops;
};
#define JIT_ASYNC_LOOPS (5)

void jit_timer_fn(struct timer_list *t)
{
    /*
    #define from_timer(var, callback_timer, timer_fieldname) \
            container_of(callback_timer, typeof(*var), timer_fieldname)
     */
    struct jit_data *data = from_timer(data, t, timer); // 这里第一个参数 data 就是等号前面声明的局部变量
    unsigned long    j = jiffies;

    seq_printf(data->m, "%9li  %3li     %i    %6i   %i   %s\n",
        j, j - data->prevjiffies, in_interrupt() ? 1 : 0,
        current->pid, smp_processor_id(), current->comm);

    /* 未达到循环次数时，重新添加定时器任务；达到后，唤醒等待者 */
    if (--data->loops) {
        data->timer.expires += tdelay;
        data->prevjiffies = j;
        add_timer(&data->timer);
    } else {
        wake_up_interruptible(&data->wait);
    }
}

/* the /proc function: allocate everthing to allow concurrency */
int jit_timer_show(struct seq_file *m, void *v)
{
    struct jit_data *data;
    unsigned long    j = jiffies;

    data = kmalloc(sizeof(*data), GFP_KERNEL);
    if (!data)
        return -ENOMEM;

    init_waitqueue_head(&data->wait);

    /* write the first lines in the buffer */
    seq_puts(m, "   time   delta  inirq    pid   cpu command\n");
    seq_printf(m, "%9li  %3li     %i    %6i   %i   %s\n",
        j, 0L, in_interrupt() ? 1 : 0,
        current->pid, smp_processor_id(), current->comm);

    /* fill the data for our timer function */
    data->prevjiffies = j;
    data->m = m;
    data->loops = JIT_ASYNC_LOOPS;

    /* register the timer */
    timer_setup(&data->timer, jit_timer_fn, 0); // 配置定时器函数
    data->timer.expires = j + tdelay;
    add_timer(&data->timer);

    printk(KERN_INFO "jit timer: tdelay=%d jiffies, loops=%d, HZ=%u\n", tdelay, data->loops, HZ);

    /* 等待 buffer 被填充 loops 次后被唤醒 */
    wait_event_interruptible(data->wait, !data->loops);
    if (signal_pending(current))
        return -ERESTARTSYS;

    kfree(data);

    return 0;
}

static int jit_timer_open(struct inode *inode, struct file *filp)
{
    return single_open(filp, jit_timer_show, NULL);
}

static const struct file_operations jit_timer_fops = {
    .owner = THIS_MODULE,

    .open = jit_timer_open,
    .read = seq_read,
    .llseek = seq_lseek,
    .release = single_release,
};

/*
 * The tasklet example follows
 * ========================================================================
 */

void jit_tasklet_fn(unsigned long arg)
{
    struct jit_data *data = (struct jit_data *)arg;
    unsigned long    j = jiffies;

    seq_printf(data->m, "%9li  %3li     %i    %6i   %i   %s\n",
        j, j - data->prevjiffies, in_interrupt() ? 1 : 0,
        current->pid, smp_processor_id(), current->comm);

    /* 未达到循环次数时，重新添加定时器任务；达到后，唤醒等待者 */
    if (--data->loops) {
        data->prevjiffies = j;
        if (data->hi)
            tasklet_hi_schedule(&data->tlet);
        else
            tasklet_schedule(&data->tlet);
    } else {
        wake_up_interruptible(&data->wait);
    }
}

/* the /proc function: allocate everthing to allow concurrency */
int jit_tasklet_show(struct seq_file *m, void *v)
{
    struct jit_data *data;
    unsigned long    j = jiffies;
    long             hi = (long)m->private; /* 对应 proc_create_data() 传入的 data 参数 */

    data = kmalloc(sizeof(*data), GFP_KERNEL);
    if (!data)
        return -ENOMEM;

    init_waitqueue_head(&data->wait);

    /* write the first lines in the buffer */
    seq_puts(m, "   time   delta  inirq    pid   cpu command\n");
    seq_printf(m, "%9li  %3li     %i    %6i   %i   %s\n",
        j, 0L, in_interrupt() ? 1 : 0,
        current->pid, smp_processor_id(), current->comm);

    /* fill the data for our timer function */
    data->prevjiffies = j;
    data->m = m;
    data->loops = JIT_ASYNC_LOOPS;

    /* register the tasklet */
    tasklet_init(&data->tlet, jit_tasklet_fn, (unsigned long)data);
    data->hi = hi;
    if (hi)
        tasklet_hi_schedule(&data->tlet);
    else
        tasklet_schedule(&data->tlet);

    printk(KERN_INFO "jit tasklet: loops=%d, HZ=%u\n", data->loops, HZ);

    /* 等待 buffer 被填充 loops 次后被唤醒 */
    wait_event_interruptible(data->wait, !data->loops);
    if (signal_pending(current))
        return -ERESTARTSYS;

    kfree(data);

    return 0;
}

static int jit_tasklet_open(struct inode *inode, struct file *filp)
{
#if LINUX_VERSION_CODE < KERNEL_VERSION(5, 17, 0)
    /*
     * 第三个参数：获取通过 proc_create_data() 注册时传入的私有数据指针，
     * 最终会传给 jit_tasklet_show() 的 m->private 参数。
     *
     * jit_tasklet_show() 的 v 参数是读取 /proc 文件时通过 seq_read() 内部
     * 把 seq_file->private 作为 v 传给 jit_tasklet_show() 的。
     */
    return single_open(filp, jit_tasklet_show, PDE_DATA(inode));
#else
    return single_open(filp, jit_tasklet_show, pde_data(inode));
#endif
}

static const struct file_operations jit_tasklet_fops = {
    .owner = THIS_MODULE,

    .open = jit_tasklet_open,
    .read = seq_read,
    .llseek = seq_lseek,
    .release = single_release,
};

int __init jit_init(void)
{
    proc_create("currentime", 0, NULL,
        proc_ops_wrapper(&jit_currentime_fops, jit_currentime_pops));

    /* 驱动延迟相对较长的时间方案 */

    proc_create_data("jitbusy", 0 /* default mode */,
        NULL /* parent dir */, proc_ops_wrapper(&jit_fn_fops, jit_fn_pops),
        (void *)JIT_BUSY /* client data */);

    proc_create_data("jitsched", 0 /* default mode */,
        NULL /* parent dir */, proc_ops_wrapper(&jit_fn_fops, jit_fn_pops),
        (void *)JIT_SCHED /* client data */);

    proc_create_data("jitqueue", 0 /* default mode */,
        NULL /* parent dir */, proc_ops_wrapper(&jit_fn_fops, jit_fn_pops),
        (void *)JIT_QUEUE /* client data */);

    proc_create_data("jitschedto", 0 /* default mode */,
        NULL /* parent dir */, proc_ops_wrapper(&jit_fn_fops, jit_fn_pops),
        (void *)JIT_SCHEDTO /* client data */);

    /* 短时间定时，到期后执行给定的定时任务 */

    proc_create("jitimer", 0, NULL,
        proc_ops_wrapper(&jit_timer_fops, jit_timer_ppos));

    proc_create("jitasklet", 0, NULL,
        proc_ops_wrapper(&jit_tasklet_fops, jit_tasklet_ppos));

    proc_create_data("jitasklethi", 0 /* default mode */,
        NULL /* parent dir */, proc_ops_wrapper(&jit_tasklet_fops, jit_tasklet_ppos),
        (void *)1 /* client data */);

    printk(KERN_INFO "jit init: HZ=%u\n", HZ);

    return 0;
}

void __exit jit_cleanup(void)
{
    remove_proc_entry("currentime", NULL);
    remove_proc_entry("jitbusy", NULL);
    remove_proc_entry("jitsched", NULL);
    remove_proc_entry("jitqueue", NULL);
    remove_proc_entry("jitschedto", NULL);

    remove_proc_entry("jitimer", NULL);
    remove_proc_entry("jitasklet", NULL);
    remove_proc_entry("jitasklethi", NULL);
}

module_init(jit_init);
module_exit(jit_cleanup);

MODULE_LICENSE("Dual BSD/GPL");

/*
 Data structres with its API or macro:
    jiffies     <linux/jiffies.h>
    HZ      表示一秒
    HZ/2    表示半秒
    HZ/1000 表示一毫秒

常用 API：
    u64 get_jiffies_64(void);   // 获取 u64 的 jiffy 计数，在 64-bit 架构上是 jiffies，在 32-bit 上用该 API 保证读取正确

解决 jiffies 溢出回绕的几个宏
    int time_after(unsigned long a, unsigned long b);       // 若 a 是 b 之后的时间，则返回 true
    int time_befor(unsigned long a, unsigned long b);
    int time_after_eq(unsigned long a, unsigned long b);    // 若 a 是 b 之后（包括相等）的时间，则返回 true
    int time_befor_eq(unsigned long a, unsigned long b);

获取两次 jiffies 间的时间差：
    diff = (long)t2 - (long)t1;
    mesc = diff * 1000 / HZ;    // 转换结果到毫秒

用户空间时间与内核 jiffies 之间的转化：
    #include <linux/time.h>     // 早前 struct timeval 包含秒和微秒，后期 struct timespec 包含秒和纳秒
    unsigned long timespec_to_jiffies(struct timespec *value);
    void jiffies_to_timespec(unsigned long jiffies, struct timespec *value);
    unsigned long timeval_to_jiffies(struct timeval *value);
    void jiffies_to_timeval(unsigned long jiffies, struct timeval *value);

读取 64-bit TSC (timestamp counter) 计数器寄存器的值：
    <asm/msr.h>     // x86 平台特有的宏
        rdtsc(low32, high32);   // 原子地读取64-it的值，存入两个32-bit的变量中
        rdtscl(low32);          // 原子地读取64-it的值，丢弃高32-bit，记录低32-bit
        rdtscll(var64);         // 原子地读取64-bit的值到一个64-bit的变量中
    <linux/timex.h>   // 平台无关的宏，可以代替rdtsc
        cycles_t get_cycles(void);  // 无TSC寄存器时返回 0，否则返回一个整数值（适当的无符号类型）

将时钟时间（一般时间时间仅在用户程序中使用、驱动不使用）转换为 jiffies：
    unsigned long mktime(unsigned int year, unsigned int mon, unsigned int day,
                         unsigned int hour, unsigned int min, unsigned int sec);

时间获取相关：
    <linux/time.h>
    int gettimeofday(struct timeval *tv, struct timezone *tz);  // 处理时间戳到人类可读的时间
    struct timespec current_kernel_time(void);      // 获取内核的当前时间（秒+纳秒）

驱动延迟相对较长的时间（超过一个时钟周期），从低级到高级的技术：
    1）忙等待：循环监视 jiffies 计数，直到达到延迟时间。极不推荐！
        j1 = jiffies + HZ * 60; // 计划延迟 60s
        while (time_befor(jiffies, j1)) // 循环退出时是大约 60s，无法精确延迟
            cpu_relax();

        该技术特点：在非抢占式系统上，会一直占着 CPU，系统像“死机”似的；抢占式系统上忙等待的成本仍然很高。
                   更糟糕的是，在进入循环时中断恰好被禁用，则 jiffies 将不会更新，while 将永远为真，只能重启系统。
    2）明确释放 CPU：
        while (time_befor(jiffies, j1)) // 无法精确延迟
            schedule();

        该技术特点：当前进程除了释放 CPU 外什么也不做，但仍保留在运行队列中。
                   并且可能会延迟更久，如到期前被调度到其它进程，从其他进程返回后已经到期很久了。
    3）等待事件超时：
        wait_queue_head_t wait;
        init_waitqueue_head(&wait);
        wait_event_interruptible_timeout(wait, 0, delay);   // 延迟 delay 个 jiffies，0 表示不等待事件（一般也不再调用 wake_up）
        // 如果超时，函数返回 0；如果进程被另一个事件唤醒，则返回以 jiffies 表示的剩余延迟。
        // 返回值永远不会为负，即使由于系统负载而导致延迟大于预期。

        <linux/sched.h> // 上面的 wait_queue 需要等待事件且代码多，内核提供了延迟执行而不等待特定事件的 API。
        signed long schedule_timeout(signed long timeout);  // 函数返回 0 或超时前返回响应信号
        使用方式：再次值得注意的是，在超时到期和进程实际计划执行之间可能会经过额外的时间间隔。
            set_current_state(TASK_INTERRUPTIBLE);  // 先设置进程状态
            schedule_timeout(delay);                // 再延迟
    4）短延迟：当设备驱动程序需要处理其硬件中的延迟时，所涉及的延迟通常最多为几十微秒。在这种情况下，依靠时钟滴答绝对不是可行的方法。
        <linux/delay.h> // 实现的延迟至少是所请求的值，但也可能更高
        void ndelay(unsigned long msecs);   // nanoseconds，几乎没有平台没有平台能够达到纳秒精度
        void udelay(unsigned long usecs);   // microseconds，这几个延迟都是基于 CPU 执行速度的软件循环（busy-waiting 忙等待）
        void mdelay(unsigned long msecs);   // milliseconds

        void msleep(unsigned int millisecs);    // 至少延迟给定的 ms 数，不可被中断
        void msleep_interruptible(unsigned int millisecs);  // 至少延迟给定的 ms 数，可被中断，返回值是 0 或剩余延迟时间
        void ssleep(unsigned int seconds);      // 至少延迟给定的 s 数，不可被中断

内核定时器 timer：
    <linux/timer.h>
    timer 是一种数据结构，它指示内核在用户定义的时间使用用户定义的参数执行用户定义的函数。
        1. 进程执行时，它的定时器函数几乎不会执行。 (LDD3 Page 196)
        2. 定时器函数运行时，它的进程可能处于睡眠、在其它 CPU 上执行、完全退出。
        3. 定时器函数必须是原子的，可以使用原子函数、自旋锁，不能睡眠。
        4. 定时器不运行在进程的上下中，故不允许访问用户空间、访问 current 没有意义、不能执行可能睡眠的函数或被 schedule/wait_event_*。
        5. 可以使用内核的 in_interrupt() API 判断是否正在中断上下文中运行。
        6. 可以使用内核的 in_atomic() API 判断是否可以被调度，当返回非零值时，不可以被 schedule（这包括硬中断或软中断上下文、手握自旋锁时）。
        7. 可以使用定时器再次注册这个任务稍后再次执行。
        8. 在 SMP 系统中，定时器函数由注册它的同一个 CPU 执行，以尽可能实现更好的缓存局部性。
        9. 定时器也会有潜在的并发问题，应通过原子操作或自旋锁来保护临界资源来免受并发访问。

    struct timer_list;  <linux/timer.h>
    // 一般流程：定义定时器 -> 配置回调函数 -> 设置到期时间 -> 等待 _expires 个 jiffies 后到期执行 _func(&name)
    DEFINE_TIMER(_name, _function);
    timer_setup(timer, callback, flags);

    void add_timer(struct timer_list *timer);
    int del_timer(struct timer_list *timer);   // 在注册的定时器到期前删除它
    int del_timer_sync(struct timer_list *timer);   // 保证当它返回时，定时器函数不在任何CPU上运行。非原子上下文中可能会睡眠（其它情景会忙等待）
    int mod_timer(struct timer_list *timer, unsigned long expires);
    int timer_pending(const struct timer_list * timer);     // 定时器是否处于挂起状态

内核小任务 tasklets：
    <linux/interrupt.h>
    tasklets 与 timer 的相似点与不同点：
        1. 相同点：总是在中断时运行，总是在调度它的同一个 CPU 上运行。
                   tasklet 就像 timer 一样，在“软中断”上下文中执行（以原子模式）。
        2. 不同点：与 timer 不同的是，您不能要求 tasklet 在特定时间执行回调函数。通过调度一个 tasklet，
                   你只是请求内核在稍后的某个时间执行它——具体时间由内核选择。

    struct tasklet_struct;  <linux/timer.h> // 每个 CPU 一个数据结构，使用简单链表（不像 timer 那样按时间排序）管理多个 tasklet。
    void tasklet_init(struct tasklet_struct *t, void (*func)(unsigned long), unsigned long data);
    DECLARE_TASKLET(name, func, data);
    DECLARE_TASKLET_DISABLE(name, func, data);

    void tasklet_disable(struct tasklet_struct *t); // 禁用 tasklet，再次使能 tasklet 后才能被 schedule。若禁用时 tasklet 正在运行，则忙等待它运行结束
    void tasklet_disable_nosync(struct tasklet_struct *t);  // 禁用 tasklet并不等待地直接返回（返回时 tasklet 可能仍在另一个 CPU 上运行）。
    void tasklet_enable(struct tasklet_struct *t);  // 与禁用接口配对使用，因为内核会对每个 tasklet 进行“禁用计数”
    void tasklet_schedule(struct tasklet_struct *t);    // 调度在运行前，则 tasklet 只运行一次；调度在运行时，则 tasklet 会在完成后再次运行。
    void tasklet_hi_schedule(struct tasklet_struct *t); // 以更高的优先级调度 tasklet 执行。
    void tasklet_kill(struct tasklet_struct *t); // 确保 tasklet 不会被调度再次运行；通常在关闭设备或删除模块时调用它。若调用时 tasklet 正在执行则等待。
 */
