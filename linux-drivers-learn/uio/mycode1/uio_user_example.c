#include <fcntl.h>
#include <linux/uio.h> // 可能需要从内核头文件复制uio.h的定义
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

/* 如果系统头文件没有，可以简单定义UIO相关的ioctl命令 */
#ifndef UIO_GETINFO
#define UIO_GETINFO _IOR('U', 1, struct uio_info_user)
struct uio_info_user {
    char name[32];
    char version[32];
    int  max_maps;
};
#endif

int main(int argc, char **argv)
{
    int                  uio_fd;
    void                *regs;
    uint32_t             irq_count = 0;
    const char          *uio_device = "/dev/uio0"; // 根据实际设备节点调整
    struct uio_info_user info;

    /* --- 第一步：打开UIO设备文件 --- */
    uio_fd = open(uio_device, O_RDWR);
    if (uio_fd < 0) {
        perror("Failed to open UIO device");
        exit(EXIT_FAILURE);
    }
    printf("Successfully opened device %s\n", uio_device);

    /* --- 第二步：获取设备信息（可选） --- */
    if (ioctl(uio_fd, UIO_GETINFO, &info) == 0) {
        printf("Device name: %s\n", info.name);
        printf("Driver version: %s\n", info.version);
        printf("Number of supported memory regions: %d\n", info.max_maps);
    }

    /* --- 第三步：内存映射（核心操作） --- */
    /* 通过mmap，将设备的物理内存区域映射到用户空间的虚拟地址。
     * offset参数通常为 map_id * getpagesize()。
     * 对于第一个区域(map0)，offset为0。
     */
    regs = mmap(NULL, // 让系统自动选择映射地址
        getpagesize(), // 映射大小，应与驱动中设置的一致
        PROT_READ | PROT_WRITE, // 可读可写
        MAP_SHARED, // 共享映射
        uio_fd, // UIO设备文件描述符
        0); // 偏移量，对应map0

    if (regs == MAP_FAILED) {
        perror("Memory mapping failed");
        close(uio_fd);
        exit(EXIT_FAILURE);
    }
    printf("Device registers mapped to user space address: %p\n", regs);

    /* 现在，你可以像操作普通内存一样读写'regs'指针指向的区域！
     * 这相当于直接读写硬件寄存器。
     */
    volatile uint32_t *reg_ptr = (volatile uint32_t *)regs;
    printf("Initial register value: 0x%08x\n", reg_ptr[0]);
    reg_ptr[0] = 0xDEADBEEF; // 向寄存器写入一个值
    printf("Register value after write: 0x%08x\n", reg_ptr[0]);

    /* --- 第四步：中断处理循环 --- */
    printf("Entering interrupt wait loop... (Press Ctrl+C to exit)\n");
    while (1) {
        /* read() 会阻塞，直到内核UIO框架通知有中断发生。
         * 读取到的值（irq_count）是自设备打开以来发生的中断次数。
         */
        ssize_t bytes_read = read(uio_fd, &irq_count, sizeof(irq_count));
        if (bytes_read != sizeof(irq_count)) {
            perror("Failed to read interrupt count");
            break;
        }

        printf("Received interrupt #%u!\n", irq_count);

        /* 这里是你的中断处理逻辑：
         * 1. 读取设备状态寄存器，确认中断源。
         * 2. 处理数据（例如，从DMA缓冲区读取数据包）。
         * 3. 清除设备中的中断标志位（通过写映射的内存regs）。
         */
        // 示例：假设寄存器偏移0x04是中断状态寄存器
        // uint32_t status = reg_ptr[1];
        // if (status & 0x1) { /* 处理类型1中断 */ }
        // reg_ptr[1] = status; // 写回以清除标志（取决于硬件设计）

        /* 中断处理完成后，必须向设备文件写入任意值（通常是中断计数），
         * 以告知内核中断处理已完成，可以重新使能中断等待。
         */
        if (write(uio_fd, &irq_count, sizeof(irq_count)) != sizeof(irq_count)) {
            perror("Failed to acknowledge interrupt completion");
            break;
        }
    }

    /* --- 清理工作 --- */
    munmap(regs, getpagesize());
    close(uio_fd);
    printf("Program exited.\n");
    return 0;
}
