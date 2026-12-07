#include <fcntl.h>
#include <linux/uio.h> // 可能需要从内核头文件复制uio.h的定义
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

struct uio_info_user {
    char name[32];
    char version[32];
    int  max_maps;
};

/* 如果系统头文件没有，可以简单定义UIO相关的ioctl命令 */
#ifndef UIO_GETINFO
#define UIO_GETINFO _IOR('U', 1, struct uio_info_user)
#endif

/* 从 sysfs 读取一个十六进制/十进制数值字符串 */
static int read_sysfs_ulong(const char *path, unsigned long *out)
{
    FILE *fp = fopen(path, "r");
    if (!fp) {
        perror(path);
        return -1;
    }
    if (fscanf(fp, "%li", out) != 1) {
        fprintf(stderr, "Failed to parse %s\n", path);
        fclose(fp);
        return -1;
    }
    fclose(fp);
    return 0;
}

int main(int argc, char **argv)
{
    int                  uio_fd;
    void                *bar0_vaddr;
    uint32_t             irq_count = 0;
    const char          *uio_device_path = "/dev/uio0"; // 根据实际设备节点调整
    const char          *maps_dir = "/sys/class/uio/uio0/maps/map0";
    const char          *pci_device_dir = "/sys/bus/pci/devices/0000:00:04.0";
    struct uio_info_user info;
    unsigned long        map_addr = 0;
    unsigned long        map_size = 0;
    unsigned long        map_offset = 0;
    char                 path[256];
    size_t               page_size;
    unsigned long        status = 0;

    /* --- 第一步：打开UIO设备文件 --- */
    uio_fd = open(uio_device_path, O_RDWR);
    if (uio_fd < 0) {
        perror("Failed to open UIO device");
        exit(EXIT_FAILURE);
    }
    printf("Successfully opened device %s\n", uio_device_path);

    /* --- 第二步：获取设备信息（可选，需要内核驱动配合实现该IOCTL COMMAND） --- */
    if (ioctl(uio_fd, UIO_GETINFO, &info) == 0) {
        printf("Device name: %s\n", info.name);
        printf("Driver version: %s\n", info.version);
        printf("Number of supported memory regions: %d\n", info.max_maps);
    }

    /* --- 第三步：从 sysfs 读取 map0 的实际大小 --- */
    snprintf(path, sizeof(path), "%s/addr", maps_dir);
    if (read_sysfs_ulong(path, &map_addr) != 0) {
        fprintf(stderr, "Cannot read map addr, aborting\n");
        close(uio_fd);
        exit(EXIT_FAILURE);
    }
    snprintf(path, sizeof(path), "%s/size", maps_dir);
    if (read_sysfs_ulong(path, &map_size) != 0) {
        fprintf(stderr, "Cannot read map size, aborting\n");
        close(uio_fd);
        exit(EXIT_FAILURE);
    }
    snprintf(path, sizeof(path), "%s/offset", maps_dir);
    if (read_sysfs_ulong(path, &map_offset) != 0) {
        fprintf(stderr, "Cannot read map offset, aborting\n");
        close(uio_fd);
        exit(EXIT_FAILURE);
    }
    printf("map0: addr=0x%lx size=0x%lx offset=0x%lx\n",
        map_addr, map_size, map_offset);

    page_size = getpagesize();

    /* --- 第四步：内存映射 ---
     * UIO 的 mmap offset 约定：
     *   offset = map_id * page_size
     *   这里的 offset 是传给 mmap() 系统调用的文件偏移参数，
     *   不是 sysfs 里 maps/mapX/offset 那个文件的值。
     * 对于 map0，offset = 0。
     * 映射长度使用 sysfs 报告的 map0 size。
     */
    bar0_vaddr = mmap(NULL,
        map_size, /* 使用 sysfs 中的实际大小 */
        PROT_READ | PROT_WRITE,
        MAP_SHARED,
        uio_fd,
        0 * page_size); /* map0 对应 offset = 0 * page_size */
    if (bar0_vaddr == MAP_FAILED) {
        perror("Memory mapping failed");
        close(uio_fd);
        exit(EXIT_FAILURE);
    }
    printf("Device registers mapped to user space address: %p (size=0x%lx)\n",
        bar0_vaddr, map_size);

    volatile uint32_t *ident = (volatile uint32_t *)((char *)bar0_vaddr + 0x00);
    printf("QEMU EDU device identification register value: 0x%08x\n", *ident);

    // QEMU EDU liveness register, simple value inversion: read value = ~written value
    volatile uint32_t *liveness = (volatile uint32_t *)((char *)bar0_vaddr + 0x04);
    *liveness = 0x11223344;
    printf("Register value after write: 0x%08x\n", *liveness);

    /* --- 第五步：中断处理循环 --- */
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

        // 1. 寄存器偏移0x24是中断状态寄存器
        // status = *(uint32_t *)((char *)bar0_vaddr + 0x24);

        // 1. 从 sysfs 读取内核缓存的 irq_status
        snprintf(path, sizeof(path), "%s/last_irq_status", pci_device_dir);
        read_sysfs_ulong(path, &status);

        // 2. 处理具体中断
        if (status & 0x1) {
            /* Process IRQ BIT(0): Factorial computation done */
            uint32_t result = *(uint32_t *)((char *)bar0_vaddr + 0x08);
            printf("factorial complete, result=0x%08x (%u)\n", result, result);
        }
        if (status & 0x100) {
            /* Process IRQ BIT(8): DMA transfer complete */
            printf("DMA transfer complete\n");
        }

        // 3. 写回以清除标志（取决于硬件设计）
        // *(uint32_t *)((char *)bar0_vaddr + 0x64) = (uint32_t)status;

        /* 中断处理完成后，必须向设备文件写入任意值（通常是中断计数），
         * 以告知内核中断处理已完成，可以重新使能中断等待。
         */

        /* 向 uio 设备写回以通知内核中断完成 */
        if (write(uio_fd, &irq_count, sizeof(irq_count)) != sizeof(irq_count)) {
            perror("Failed to acknowledge interrupt completion");
            break;
        }
    }

    /* --- 清理 --- */
    munmap(bar0_vaddr, map_size);
    close(uio_fd);
    printf("Program exited.\n");
    return 0;
}
