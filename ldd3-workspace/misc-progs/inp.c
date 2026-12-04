/*
 * inp.c -- read all the ports specified in hex on the command line.
 *     The program uses the faster ioperm/iopl calls on x86, /dev/port
 *     on other platforms. The program acts as inb/inw/inl according
 *     to its own name
 *
 * 这个程序是一个用于读取硬件端口（I/O端口）的工具，根据程序名的
 * 最后一个字符（b/w/l）决定读取字节、字或长字。
 *
 * 使用示例：（在物理机上操作 I/O 端口是高风险行为，请确保你知道自己在做什么）
    # 编译：gcc inp.c -O2 -o inb
    # 读取端口0x60（键盘控制器，字节）
        ./inb 60
        # 输出: 0060: 1e
 */

#include <errno.h>
#include <error.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <sys/io.h> /* linux-specific */

#ifdef __GLIBC__
#include <sys/perm.h>
#endif

#define PORT_FILE "/dev/port" /* 非x86平台使用的端口设备文件 */

char *prgname;

#ifdef __i386__ /* x86架构：使用ioperm/iopl直接访问端口 */
static int read_and_print_one(unsigned int port, int size) /* port: 端口地址，size: 数据大小 */
{
    static int iopldone = 0;

    /* 端口大于1024时使用iopl(3)获得全部I/O权限；否则，只申请特定端口的权限 */
    if (port > 1024) {
        if (!iopldone && iopl(3)) {
            fprintf(stderr, "%s: iopl(): %s\n", prgname, strerror(errno));
            return 1;
        }
        iopldone++;
    } else if (ioperm(port, size, 1)) {
        fprintf(stderr, "%s: ioperm(%x): %s\n", prgname,
            port, strerror(errno));
        return 1;
    }

    /* 根据数据大小读取并打印端口值 */
    if (size == 4)
        printf("%04x: %08x\n", port, inl(port));
    else if (size == 2)
        printf("%04x: %04x\n", port, inw(port));
    else
        printf("%04x: %02x\n", port, inb(port));

    return 0;
}
#else /* not i386, 非x86架构：通过/dev/port设备文件访问端口 */

static int read_and_print_one(unsigned int port, int size)
{
    static int     fd = -1;
    ssize_t        n;
    unsigned char  b;
    unsigned short w;
    unsigned int   l;

    /* 首次调用时打开/dev/port设备 */
    if (fd < 0) {
        fd = open(PORT_FILE, O_RDONLY);
        if (fd < 0) {
            fprintf(stderr, "%s: %s: %s\n", prgname, PORT_FILE, strerror(errno));
            return 1;
        }
    }

    /* 定位到要读取的端口地址 */
    lseek(fd, port, SEEK_SET);

    /* 根据数据大小读取并打印端口值 */
    if (size == 4) {
        n = read(fd, &l, 4);
        printf("%04x: 0x%08x\n", port, l);
    } else if (size == 2) {
        n = read(fd, &w, 2);
        printf("%04x: 0x%04x\n", port, w & 0xffff);
    } else {
        n = read(fd, &b, 1);
        printf("%04x: 0x%02x\n", port, b & 0xff);
    }

    n = n; /* set and used */

    return 0;
}
#endif /* i386 */

int main(int argc, char *argv[])
{
    unsigned int i, n, port, size, error = 0;

    prgname = argv[0];

    /* 根据程序名的最后一个字符确定数据大小 */
    switch (prgname[strlen(prgname) - 1]) {
    case 'l': /* inl - 读取32位长字 */
        size = 4;
        break;
    case 'w': /* inw - 读取16位字 */
        size = 2;
        break;
    case 'b': /* inb - 读取8位字节 */
    case 'p': /* inp - 默认字节读取 */
    default:
        size = 1;
        break;
    }

    /* 如果程序设置了setuid位，则提升权限为root */
    if (0 != setuid(0)) {
        fprintf(stderr, "%s: failed to setuid, strerr: %s\n", argv[0], strerror(errno));
        return 1;
    }

    /* 遍历所有命令行参数（端口地址） */
    for (i = 1; i < argc; i++) {
        /* 解析十六进制端口号，%n用于获取解析的字符数 */
        if (sscanf(argv[i], "%x%n", &port, &n) < 1
            || n != strlen(argv[i])) {
            fprintf(stderr, "%s: argument \"%s\" is not a hex number\n", argv[0], argv[i]);
            error++;
            continue;
        }

        /* 检查地址对齐：端口地址必须按数据大小对齐 */
        if (port & (size - 1)) {
            fprintf(stderr, "%s: argument \"%s\" is not properly aligned\n", argv[0], argv[i]);
            error++;
            continue;
        }

        /* 读取并打印该端口的值 */
        error += read_and_print_one(port, size);
    }

    exit(error ? 1 : 0);
}
