#ifndef __SCULL_H_
#define __SCULL_H_

#include <linux/ioctl.h> /* needed for the _IOW etc stuff used later */

/******************* Macros to help debugging start *******************/

#undef PDEBUG /* undef it, just in case */
#ifdef SCULL_DEBUG
#ifdef __KERNEL__
/* This one if debugging is on, and kernel space */
#define PDEBUG(fmt, args...) printk(KERN_DEBUG "scull: " fmt, ##args)
#else
/* This one for user space */
#define PDEBUG(fmt, args...) fprintf(stderr, fmt, ##args)
#endif
#else
#define PDEBUG(fmt, args...) /* not debugging: nothing */
#endif

#undef PDEBUGG
#define PDEBUGG(fmt, args...) /* nothing: it's a placeholder that can be used to \
                                 easily "comment" print statements without removing them entirely */

/******************* Macros to help debugging end *******************/

#ifndef SCULL_MAJOR
#define SCULL_MAJOR 0 /* 默认使用动态分配设备号 */
#endif

#ifndef SCULL_NR_DEVS
#define SCULL_NR_DEVS 4 /* scull0 through scull3 */
#endif

#ifndef SCULL_P_NR_DEVS
#define SCULL_P_NR_DEVS 4 /* scullpipe0 through scullpipe3 */
#endif

/*
 * 为量子和量子集选择合适的值是一个策略问题，而不是机制问题，最佳大小取决于设备的使用方式。
 * 因此，scull 驱动程序不应强制使用量子和量子集大小的任何特定值。
 * 在 scull 中，用户可以通过多种方式更改它的值：
 *      通过在编译时更改 scull.h 中的宏 SCULL_QUANTUM 和 SCULL_QSET，
 *      通过在模块加载时设置整数值 scull_quantum 和 scull_qset，
 *      或者通过在运行时使用 ioctl 更改当前值和默认值。
 */
#define SCULL_QUANTUM (4000)
#define SCULL_QSET (1000)

#define SCULL_P_BUFFER 4000

/*
 * scull 量子集的结构表示，看LDD3的Figure 3-1. The layout of a scull device
 * 我们将每个存储区域称为一个量子，将数组（或其长度）称为一个量子集
 */
struct scull_qset {
    void             **data; /* 指向指针数组 */
    struct scull_qset *next; /* 指向下一个量子集 */
};

struct scull_dev {
    struct scull_qset *data; /* 指向第一个量子集 */
    int                quantum; /* 量子数据块大小*/
    int                qset; /* 量子集数量（指针数组大小）*/
    unsigned long      size; /* 设备中已存储的数据量 */
    unsigned int       access_key; /* 用于 sculluid 和 scullpriv 的访问密钥 */
    struct mutex       lock; /* 设备间独立无关的互斥访问 */
    struct cdev        cdev; /* 字符设备 */
};

/*
 * Split minors in two parts
 */
#define TYPE(minor) (((minor) >> 4) & 0xf) /* high nibble */
#define NUM(minor) ((minor)&0xf) /* low nibble */

/*
 * The different configurable parameters
 */
extern int scull_major; /* main.c */
extern int scull_nr_devs;
extern int scull_quantum;
extern int scull_qset;

extern int scull_p_buffer; /* pipe.c */
extern int scull_p_nr_devs;

/*
 * Prototypes for shared functions
 */
int     scull_trim(struct scull_dev *dev);
ssize_t scull_read(struct file *filp, char __user *buf, size_t count, loff_t *f_pos);
ssize_t scull_write(struct file *filp, const char __user *buf, size_t count, loff_t *f_pos);
loff_t  scull_llseek(struct file *filp, loff_t off, int whence);
long    scull_ioctl(struct file *filp, unsigned int cmd, unsigned long arg);

int  scull_p_init(dev_t dev);
void scull_p_cleanup(void);

/*
 * ioctl定义
 */

#define SCULL_IOC_MAGIC 'k' // 该驱动的魔数

#define SCULL_IOCRESET _IO(SCULL_IOC_MAGIC, 0)

/*
 * S means "Set" through a pointer
 * T means "Tell" directly with the argument value
 * G means "Get": reply by setting through a pointer
 * Q means "Query": response is on the return value
 * X means "eXchange": switch G and S atomically
 * H means "sHift": switch T and Q atomically
 *
 * 我们选择实现传递整数参数的两种方式：系统调用ioctl的第三个参数通过指针和通过显式值（尽管，根据既定约定，ioctl应该通过指针交换值）。
 * 类似地，这两种方式都用于返回整数：通过指针或通过设置返回值（只要返回值为正整数，此方​​法就有效）。
 *
 * 我们实现了“eXchange”来展示驱动程序如何将单独的操作组合成一个“原子”操作，并实现“sHift”来配对“Tell”和“Query”。
 * 有时需要像这样的atomic test-and-set操作，特别是当应用程序需要设置或释放锁时。
 *
 * 当然，普通的驱动程序不会实现这种混合的调用模式。我们在这里这样做只是为了演示完成任务的不同方式。
 * 然而，通常情况下，数据交换将通过指针或按值一致地执行，并且将避免两种技术的混合。
 */
#define SCULL_IOCSQUANTUM _IOW(SCULL_IOC_MAGIC, 1, int) // 系统调用方式：int quantum; ioctl(fd, SCULL_IOCSQUANTUM, &quantum);
#define SCULL_IOCSQSET _IOW(SCULL_IOC_MAGIC, 2, int)
#define SCULL_IOCTQUANTUM _IO(SCULL_IOC_MAGIC, 3) // 系统调用方式：int quantum; ioctl(fd, SCULL_IOCTQUANTUM, quantum);
#define SCULL_IOCTQSET _IO(SCULL_IOC_MAGIC, 4)
#define SCULL_IOCGQUANTUM _IOR(SCULL_IOC_MAGIC, 5, int) // 系统调用方式：int quantum; ioctl(fd, SCULL_IOCGQUANTUM, &quantum);
#define SCULL_IOCGQSET _IOR(SCULL_IOC_MAGIC, 6, int)
#define SCULL_IOCQQUANTUM _IO(SCULL_IOC_MAGIC, 7) // 系统调用方式：int quantum = ioctl(fd, SCULL_IOCQQUANTUM);
#define SCULL_IOCQQSET _IO(SCULL_IOC_MAGIC, 8)
#define SCULL_IOCXQUANTUM _IOWR(SCULL_IOC_MAGIC, 9, int) // 系统调用方式：int quantum; ioctl(fd, SCULL_IOCXQUANTUM, &quantum);
#define SCULL_IOCXQSET _IOWR(SCULL_IOC_MAGIC, 10, int)
#define SCULL_IOCHQUANTUM _IO(SCULL_IOC_MAGIC, 11) // 系统调用方式：int quantum = ioctl(fd, SCULL_IOCHQUANTUM, quantum);
#define SCULL_IOCHQSET _IO(SCULL_IOC_MAGIC, 12)

/*
 * The other entities only have "Tell" and "Query", because they're
 * not printed in the book, and there's no need to have all six.
 * (The previous stuff was only there to show different ways to do it.
 */
#define SCULL_P_IOCTSIZE _IO(SCULL_IOC_MAGIC, 13)
#define SCULL_P_IOCQSIZE _IO(SCULL_IOC_MAGIC, 14)
/* ... more to come */

#define SCULL_IOC_MAXNR 14

#endif /* __SCULL_H_ */
