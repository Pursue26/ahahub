#include <linux/cdev.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/uaccess.h>

#define MYDEV_MIN(a, b) ((a) < (b) ? (a) : (b))
#define MYDEV_MAX(a, b) ((a) > (b) ? (a) : (b))

#define GLOBALMEM_DEVNAME "globalmem"
#define GLOBALMEM_SIZE (0x1000)
#define GLOBALMEM_DEVICE_NUM (10)

#define GLOBAL_MAGIC (0xff)
#define GLOBALMEM_CLEAR _IO(GLOBAL_MAGIC, 0)

static int globalmem_major = 230;
static int globalmem_minor = 0;

/*
 * 库定义宏S_IRUGO = Stat + Inode + Read + User_Group_Other = 0444
 * 一般直接用八进制表示更方便
 */
module_param(globalmem_major, int, 0444);

struct globalmem_dev {
    struct cdev   cdev;
    unsigned char mem[GLOBALMEM_SIZE];
    struct mutex  lock;
};

struct globalmem_dev *globalmem_devp = NULL;

static int globalmem_open(struct inode *inode, struct file *filp)
{
    struct globalmem_dev *dev = container_of(inode->i_cdev, struct globalmem_dev, cdev);
    filp->private_data = dev;

    pr_info("open chardev <%d, %d>\n", MAJOR(dev->cdev.dev), MINOR(dev->cdev.dev));

    return 0;
}

static loff_t globalmem_llseek(struct file *filp, loff_t offset, int orig)
{
    loff_t newpos;

    switch (orig) {
    case SEEK_SET: // 从文件开头位置seek
        newpos = offset;
        break;
    case SEEK_CUR: // 从文件当前位置seek
        newpos = filp->f_pos + offset;
        break;
    case SEEK_END: // 从文件结尾位置seek
        newpos = GLOBALMEM_SIZE + offset;
        break;
    default:
        return -EINVAL;
    }

    if (newpos < 0 || newpos > GLOBALMEM_SIZE) {
        return -EINVAL;
    }

    filp->f_pos = newpos;

    return newpos;
}

static ssize_t globalmem_read(struct file *filp, char __user *buf, size_t size, loff_t *ppos)
{
    struct globalmem_dev *dev = filp->private_data;
    unsigned long         p = *ppos;
    size_t                count = size;

    if (count == 0 || p >= GLOBALMEM_SIZE) {
        return 0;
    }

    count = MYDEV_MIN(count, GLOBALMEM_SIZE - p);

    mutex_lock(&dev->lock);
    if (copy_to_user(buf, dev->mem + p, count)) {
        mutex_unlock(&dev->lock);
        return -EFAULT;
    }
    *ppos += count;
    mutex_unlock(&dev->lock);

    pr_info("read %zu bytes from %lu position at chardev <%d, %d>\n",
        count, p, MAJOR(dev->cdev.dev), MINOR(dev->cdev.dev));

    return count;
}

static ssize_t globalmem_write(struct file *filp, const char __user *buf, size_t size, loff_t *ppos)
{
    struct globalmem_dev *dev = filp->private_data;
    unsigned long         p = *ppos;
    size_t                count = size;

    if (count == 0 || p >= GLOBALMEM_SIZE) {
        return 0;
    }

    count = MYDEV_MIN(count, GLOBALMEM_SIZE - p);

    mutex_lock(&dev->lock);
    if (copy_from_user(dev->mem + p, buf, count)) {
        mutex_unlock(&dev->lock);
        return -EFAULT;
    }
    *ppos += count;
    mutex_unlock(&dev->lock);

    pr_info("write %zu bytes from %lu position at chardev <%d, %d>\n",
        count, p, MAJOR(dev->cdev.dev), MINOR(dev->cdev.dev));

    return count;
}

long globalmem_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
    struct globalmem_dev *dev = filp->private_data;

    switch (cmd) {
    case GLOBALMEM_CLEAR:
        mutex_lock(&dev->lock);
        memset(dev->mem, 0, sizeof(dev->mem));
        mutex_unlock(&dev->lock);
        break;
    default:
        return -EINVAL;
    }

    return 0;
}

int globalmem_release(struct inode *inode, struct file *filp)
{
    return 0;
}

static const struct file_operations globalmem_fops = {
    .owner = THIS_MODULE,
    .open = globalmem_open,
    .llseek = globalmem_llseek,
    .read = globalmem_read,
    .write = globalmem_write,
    .unlocked_ioctl = globalmem_ioctl,
    .release = globalmem_release,
};

static int globalmem_setup(struct globalmem_dev *dev, int minor_index)
{
    int ret;
    int devno = MKDEV(globalmem_major, minor_index);

    cdev_init(&dev->cdev, &globalmem_fops);
    ret = cdev_add(&dev->cdev, devno, 1);
    if (ret) {
        pr_err("add a char dev with devno %d failed: %d\n", devno, ret);
    }

    return ret;
}

static int __init globalmem_init(void)
{
    int ret, i;

    // 原型：#define MKDEV(ma,mi) ((ma)<<8 | (mi))
    dev_t devno = MKDEV(globalmem_major, globalmem_minor);

    // 设备号有效则直接注册，否则系统自行选择一个设备号并注册
    if (devno) {
        ret = register_chrdev_region(devno, GLOBALMEM_DEVICE_NUM, GLOBALMEM_DEVNAME);
    } else {
        ret = alloc_chrdev_region(&devno, globalmem_minor, GLOBALMEM_DEVICE_NUM, GLOBALMEM_DEVNAME);
    }

    if (ret) {
        pr_err("register a char dev %s with devno %d failed: %d\n",
            GLOBALMEM_DEVNAME, devno, ret);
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
    globalmem_devp = kzalloc(sizeof(*globalmem_devp) * GLOBALMEM_DEVICE_NUM, GFP_KERNEL);
    if (!globalmem_devp) {
        ret = -ENOMEM;
        pr_err("alloc a dev object failed: %d\n", ret);
        goto err_alloc;
    }

    for (i = 0; i < GLOBALMEM_DEVICE_NUM; i++) {
        mutex_init(&globalmem_devp[i].lock);
    }

    // 原型：#define MINOR(dev) ((dev) & 0xff)
    globalmem_minor = MINOR(devno);

    for (i = 0; i < GLOBALMEM_DEVICE_NUM; i++) {
        ret = globalmem_setup(&globalmem_devp[i], globalmem_minor + i);
        if (ret) {
            goto err_setup;
        }
    }

    pr_info("%d chrdevs %s init success\n", GLOBALMEM_DEVICE_NUM, GLOBALMEM_DEVNAME);

    return 0;

err_setup:
    while (--i >= 0) {
        cdev_del(&globalmem_devp[i].cdev);
    }
    kfree(globalmem_devp);
    globalmem_devp = NULL;

err_alloc:
    unregister_chrdev_region(devno, GLOBALMEM_DEVICE_NUM);

    return ret;
}

static void __exit globalmem_exit(void)
{
    int i;

    for (i = 0; i < GLOBALMEM_DEVICE_NUM; i++) {
        cdev_del(&globalmem_devp[i].cdev);
    }
    unregister_chrdev_region(MKDEV(globalmem_major, globalmem_minor), GLOBALMEM_DEVICE_NUM);
    kfree(globalmem_devp);
    globalmem_devp = NULL;

    pr_info("%d chrdevs %s exit success\n", GLOBALMEM_DEVICE_NUM, GLOBALMEM_DEVNAME);
}

module_init(globalmem_init);
module_exit(globalmem_exit);

MODULE_AUTHOR("AHA");
MODULE_LICENSE("GPL v2");