/*
 * Tested with: QEMU 4.2.1, Ubuntu 20.04.6, Kernel 5.4.0
 *              read/write register by devmem2 tools, but shall modify the source code from ulong to uint32_t
 * Test Command:
 *      $ ../devmem2 0xfea00008 w 8 # 计算 8 的阶乘，然后通过 dmesg 可以看到触发了中断，并完成了计算
 *      $ ../devmem2 0xfea00008     # 读取阶乘计算后的结果
 */

#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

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
    int           uio_fd;
    void         *bar0_vaddr;
    uint32_t      irq_count;
    const char   *uio_device_path = "/dev/uio0"; // 根据实际设备节点调整
    const char   *maps_dir = "/sys/class/uio/uio0/maps/map0";
    const char   *pci_device_dir = "/sys/bus/pci/devices/0000:00:04.0";
    unsigned long map_addr;
    unsigned long map_size;
    unsigned long map_offset;
    char          path[256];
    size_t        page_size;
    unsigned long status;
    uint32_t      irq_on;

    /* --- 第一步：打开UIO设备文件 --- */
    uio_fd = open(uio_device_path, O_RDWR);
    if (uio_fd < 0) {
        perror("Failed to open UIO device");
        exit(EXIT_FAILURE);
    }
    printf("Successfully opened device %s\n", uio_device_path);

    /* --- 第二步：从 sysfs 读取 map0 的实际大小 --- */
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

    /* --- 第三步：内存映射 ---
     * UIO 的 mmap offset 约定：offset = map_id * page_size
     *   这里的 offset 是传给 mmap() 系统调用的文件偏移参数，
     *   不是 sysfs 里 maps/mapX/offset 那个文件的值。
     * 对于 mapN，offset = N * page_size。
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

        /* 这里是你的中断处理逻辑：
         * 1. 读取中断状态寄存器，确认中断源。
         * 2. 清除设备的中断标志位。处理中断前，可以选择暂时禁用中断，避免中断处理期间又来中断导致业务丢失
         * 3. 根据中断源处理数据（例如，从DMA缓冲区读取数据包）。
         * 4. 中断处理完成后，可以告知内核中断处理已完成，重新使能中断。
         */

        // 1. 寄存器偏移0x24是中断状态寄存器
        // status = *(uint32_t *)((char *)bar0_vaddr + 0x24);

        // 1. 从 sysfs 读取内核缓存的 irq_status
        snprintf(path, sizeof(path), "%s/last_irq_status", pci_device_dir);
        read_sysfs_ulong(path, &status);

        printf("Received interrupt #%u, status=0x%08lx!\n", irq_count, status);

        // 2. 写回以清除中断标志位（最好在内核驱动完成，要不会短时间频繁触发 UIO 驱动的 uio_interrupt 函数）
        // *(uint32_t *)((char *)bar0_vaddr + 0x64) = (uint32_t)status;

        // 2.1 暂时禁用中断
        irq_on = 0;
        if (write(uio_fd, &irq_on, sizeof(uint32_t)) != sizeof(uint32_t)) {
            perror("Failed to disable interrupt");
            break;
        }

        // 3. 处理具体中断
        if (status & 0x1) {
            // Process IRQ BIT(0): Factorial computation done
            uint32_t result = *(uint32_t *)((char *)bar0_vaddr + 0x08);
            printf("factorial complete, result=0x%08x (%u)\n", result, result);
        }
        if (status & 0x100) {
            // Process IRQ BIT(8): DMA transfer complete
            printf("DMA transfer complete\n");
        }

        // 4. 重新使能中断
        irq_on = 1;
        if (write(uio_fd, &irq_on, sizeof(uint32_t)) != sizeof(uint32_t)) {
            perror("Failed to enable interrupt");
            break;
        }
    }

    munmap(bar0_vaddr, map_size);
    close(uio_fd);
    printf("Program exited.\n");
    return 0;
}
