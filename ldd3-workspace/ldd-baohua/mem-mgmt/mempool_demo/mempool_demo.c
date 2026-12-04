#include <linux/blkdev.h>
#include <linux/mempool.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/slab.h>

#define MEMPOOL_MIN_NR (1024)
#define STU_MAX_NUM (40)

struct student {
    char name[16];
    int  age;
    int  gender; // male=1, female=0
};

struct student   **class = NULL; // 一个班级的学生集合
struct kmem_cache *mycache = NULL;
mempool_t         *mypool = NULL;

/* 复制于内核中的内存池的slab分配和释放回调函数 */
#if 0
/*
 * A commonly used alloc and free fn.
 */
void *mempool_alloc_slab(gfp_t gfp_mask, void *pool_data)
{
	struct kmem_cache *mem = pool_data;
	VM_BUG_ON(mem->ctor);
	return kmem_cache_alloc(mem, gfp_mask);
}
EXPORT_SYMBOL(mempool_alloc_slab);

void mempool_free_slab(void *element, void *pool_data)
{
	struct kmem_cache *mem = pool_data;
	kmem_cache_free(mem, element);
}
EXPORT_SYMBOL(mempool_free_slab);
#endif

#if 0
static void mycache_constructor(void *addr)
{
    /* 即使为空，也能阻止缓存合并 */
}
#endif

static int __init mymempool_init(void)
{
    struct student *stu;
    int             i = 0, j;

    /* 创建slab缓存，
     * SLAB_HWCACHE_ALIGN：硬件缓存行对齐，作用是将对象对齐到CPU硬件缓存行的大小（通常为32/64/128，取决于架构），
     *      以确保一个对象不会跨两个缓存行
     * SLAB_POISON：内存毒化，作用是在分配和释放内存时，用特定的测试模式（0xa5a5a5a5）填充内存区域，
     *      以捕获对未初始化内存的引用或释放后的使用（use-after-free）
     * cat /proc/slabinfo | grep my_cache：
     *      1）对于sizeof(struct student)=24，若仅使用SLAB_HWCACHE_ALIGN标志，cat命令可能没有输出，
     *         最可能的原因是内核的SLUB分配器将用户创建的my_cache与一个现有的、参数相同（大小、对齐方式、标志位
     *         都完全相同的缓存）的slab缓存合并了（即直接将新创建的对象指向已有的缓存，如"kmalloc-32"）。
     *      2）让cat命令可以输出my_cache：使用SLAB_POISON标志，或者使用私有的构造函数（即使它什么也不做）
     */
    mycache = kmem_cache_create("student", sizeof(struct student), 0, SLAB_HWCACHE_ALIGN, NULL /*&mycache_constructor*/);
    if (!mycache) {
        printk(KERN_ERR "kmem_cache_create failed\n");
        goto slab_err;
    }

    printk(KERN_INFO "slab cache created successfully, object size = %d bytes\n", kmem_cache_size(mycache));

    /* 基于slab缓存创建内存池，使用内核提供的、常用的分配与释放回调函数 */
    mypool = mempool_create(MEMPOOL_MIN_NR, mempool_alloc_slab, mempool_free_slab, mycache);
    if (!mypool) {
        printk(KERN_ERR "mempool_create failed\n");
        goto mempool_err;
    }

    printk(KERN_INFO "mempool created successfully, mempool size = %d\n", MEMPOOL_MIN_NR);

    /* 内存池使用测试 */
    {
        /* 分配指针数组，用来存放班级里的学生 */
        class = kzalloc(STU_MAX_NUM * sizeof(struct student *), GFP_KERNEL);
        if (!class) {
            printk(KERN_ERR "kzalloc for class array failed\n");
            goto class_err;
        }

        /* 从内存池中分配一批学生，初始化并添加到班级中 */
        for (i = 0; i < 20; i++) {
            stu = mempool_alloc(mypool, GFP_KERNEL);
            if (!stu) {
                printk(KERN_ERR "mempool_alloc %d-th student failed\n", i);
                goto stu_err;
            }

            /* 初始化学生信息 */
            snprintf(stu->name, sizeof(stu->name), "stu%d", i);
            stu->age = i % 2 ? 18 + i % 3 : 18 - i % 3;
            stu->gender = i % 2;

            class[i] = stu;

            printk(KERN_INFO "Created student %d: name=%s, age=%d, gender=%s\n",
                i, stu->name, stu->age, stu->gender ? "male" : "female");
        }
    }

    printk(KERN_INFO "mempool module init successfully\n");

    return 0;

stu_err:
    /* 释放已分配的学生对象 */
    for (j = 0; j < i; j++) {
        if (class[j]) {
            mempool_free(class[j], mypool);
            class[j] = NULL;
        }
    }
    kfree(class);
    class = NULL;

class_err:
    mempool_destroy(mypool);
    mypool = NULL;

mempool_err:
    kmem_cache_destroy(mycache);
    mycache = NULL;

slab_err:
    return -ENOMEM;
}

static void __exit mymempool_exit(void)
{
    int i;

    /* 释放所有学生对象 */
    if (class) {
        for (i = 0; i < STU_MAX_NUM; i++) {
            if (class[i]) {
                mempool_free(class[i], mypool);
                class[i] = NULL;
            }
        }
        kfree(class);
        class = NULL;
    }

    printk(KERN_INFO "all students freed\n");

    if (mypool) {
        mempool_destroy(mypool);
        mypool = NULL;
    }

    printk(KERN_INFO "mempool destroyed\n");

    if (mycache) {
        kmem_cache_destroy(mycache);
        mycache = NULL;
    }

    printk(KERN_INFO "slab cache destroyed\n");

    printk(KERN_INFO "mempool module exit successfully\n");
}

module_init(mymempool_init);
module_exit(mymempool_exit);

MODULE_LICENSE("GPL v2");
MODULE_AUTHOR("AHA");
MODULE_DESCRIPTION("Tested on https://elixir.bootlin.com/linux/v5.4");
MODULE_VERSION("0.1");
