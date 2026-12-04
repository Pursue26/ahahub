#include <malloc.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

#define SOME_SIZES (10 * 1024 * 1024) // 10MB

int main(int argc, char *argv[])
{
    unsigned char *buffer;
    long           page_size = sysconf(_SC_PAGESIZE);
    int            i;
    int            ret;

    /*
     * mlockall() lock all of the calling process's virtual address space into RAM, preventing that memory from being paged to
       the swap area.
     * MCL_CURRENT Lock all pages which are currently mapped into the address space of the process.
     * MCL_FUTURE  Lock  all  pages  which  will  become  mapped  into  the address space of the process in the future.  These could be, for instance, new pages
                   required by a growing heap and stack as well as new memory-mapped files or shared memory regions.
     * 以下代码锁定所有当前已映射和未来会映射的内存页：防止任何内存页被交换到swap分区，确保内存访问始终在物理RAM中。
     */
    ret = mlockall(MCL_CURRENT | MCL_FUTURE);
    if (0 != ret) {
        // 失败时采用备选方案
        fprintf(stderr, "mlockall failed\n");
        /*
         * The mallopt() function adjusts parameters that control the behavior of the memory-allocation functions (see malloc(3)).
         *      The param argument specifies the parameter to be modified, and value specifies the new value for that parameter.
         * M_TRIM_THRESHOLD
              When  the amount of contiguous free memory at the top of the heap grows sufficiently large, free(3) employs sbrk(2) to release this memory back to
              the system.  (This can be useful in programs that continue to execute for a long period after  freeing  a  significant  amount  of  memory.)   The
              M_TRIM_THRESHOLD parameter specifies the minimum size (in bytes) that this block of memory must reach before sbrk(2) is used to trim the heap.

              The default value for this parameter is 128*1024.  Setting M_TRIM_THRESHOLD to -1 disables trimming completely.
         * M_MMAP_MAX
              This  parameter  specifies  the  maximum  number  of allocation requests that may be simultaneously serviced using mmap(2).  This parameter exists
              because some systems have a limited number of internal tables for use by mmap(2), and using more than a few of them may degrade performance.

              The default value is 65,536, a value which has no special significance and which serves only as a safeguard.  Setting this parameter to 0 disables
              the use of mmap(2) for servicing large allocation requests.
         * 以下代码禁用内存紧缩：
         *      正常情况下，当堆顶有大量空闲内存时，free()会调用sbrk()归还给系统；
         *      禁用后，释放的内存会保留在进程中，避免将来再次分配时产生系统调用延迟。
         */
        ret = mallopt(M_TRIM_THRESHOLD, -1);
        if (1 != ret) {
            fprintf(stderr, "mallopt failed\n");
            return -1;
        }
    }

    /*
     * 以下代码禁止malloc对大内存块使用mmap系统调用
     *      正常情况下，超过阈值（通常128KB）的分配会用mmap，释放时直接munmap归还系统；
     *      禁用后，所有分配都在堆（heap）中进行，通过brk/sbrk管理。
     * 为什么这样做？
     *      mmap/munmap涉及内核操作，延迟不可预测
     */
    ret = mallopt(M_MMAP_MAX, 0);
    if (1 != ret) {
        fprintf(stderr, "mallopt failed\n");
        return -1;
    }

    buffer = malloc(SOME_SIZES);
    if (!buffer) {
        fprintf(stderr, "malloc failed\n");
        exit(-1);
    }

    /*
     * Linux内核总是采用按需调页（Demand Paging）——因此当malloc成功返回时，内核并没有真正的给这个进程内存，
     * 这时如果去读申请的内存，内容全部是0，这个页面的映射是只读的。
     * 只有当写入数据到某个页面的时候，内核才在页错误后，真正把这个页面给这个进程。
     */

    /*
     * touch each page in this piece of memory to get it mapped into RAM
     */
    for (i = 0; i < SOME_SIZES; i += page_size) {
        buffer[i] = 0; // 每页写入一个字节，把这个页面给到这个进程
    }
    free(buffer); // 释放的内存会保留在进程中，而非归还系统

    /* do your RT-thing */

    return 0;
}
