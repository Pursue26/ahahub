#include <linux/init.h>
#include <linux/module.h>
#include <linux/moduleparam.h>

static char *whom = "world";
static int   howmany = 1;

module_param(whom, charp, 0444 /* S_IRUGO */); // 权限值定义在<linux/stat.h>
module_param(howmany, int, 0644 /* S_IRUGO | S_IWUSR */);

static int __init hello_init(void)
{
    for (int i = 0; i < howmany; i++)
        printk(KERN_ALERT "Hello, %s\n", whom);

    return 0;
}

static void __exit hello_exit(void)
{
    printk(KERN_ALERT "Goodbye, %s\n", whom);
}

module_init(hello_init);
module_exit(hello_exit);

MODULE_LICENSE("Dual BSD/GPL");

/*
# insmod hellop.ko whom="Mom" howmany=3
# dmesg
[764074.689431] Hello, Mom
[764074.689438] Hello, Mom
[764074.689441] Hello, Mom
# cat /sys/module/hellop/parameters/howmany
3
# cat /sys/module/hellop/parameters/whom
Mom
#
*/
