/*
 * outp.c -- write all the ports specified in hex on the command line.
 *     The program uses the faster ioperm/iopl calls on x86, /dev/port
 *     on other platforms. The program acts as outb/outw/outl according
 *     to its own name
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/io.h> /* linux-specific */
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#ifdef __GLIBC__
#include <sys/perm.h>
#endif

#define PORT_FILE "/dev/port" /* 非x86平台使用的端口设备文件 */

char *prgname;

#ifdef __i386__ /* x86架构：使用ioperm/iopl直接访问端口 */
static int write_one(unsigned int port, unsigned int val, int size) /* port: 端口地址，size: 数据大小 */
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

    /* 根据数据大小写入数据 */
    if (size == 4)
        outl(val, port);
    else if (size == 2)
        outw(val & 0xffff, port);
    else
        outb(val & 0xff, port);

    return 0;
}
#else /* not i386, 非x86架构：通过/dev/port设备文件访问端口 */

static int write_one(unsigned int port, unsigned int val, int size)
{
    static int     fd = -1;
    ssize_t        n;
    unsigned char  b;
    unsigned short w;

    /* 首次调用时打开/dev/port设备 */
    if (fd < 0) {
        fd = open(PORT_FILE, O_WRONLY);
        if (fd < 0) {
            fprintf(stderr, "%s: %s: %s\n", prgname, PORT_FILE, strerror(errno));
            return 1;
        }
    }

    /* 定位到要读取的端口地址 */
    lseek(fd, port, SEEK_SET);

    if (size == 4) {
        n = write(fd, &val, 4);
    } else if (size == 2) {
        w = val;
        n = write(fd, &w, 2);
    } else {
        b = val;
        n = write(fd, &b, 1);
    }

    n = n; /* set and used */

    return 0;
}

#endif /* i386 */

int main(int argc, char **argv)
{
    unsigned int i, n, port, val, size, error = 0;

    prgname = argv[0];

    /* 根据程序名的最后一个字符确定数据大小 */
    switch (prgname[strlen(prgname) - 1]) {
    case 'l':
        size = 4;
        break;
    case 'w':
        size = 2;
        break;
    case 'b':
    case 'p':
    default:
        size = 1;
    }

    /* 如果程序设置了setuid位，则提升权限为root */
    if (0 != setuid(0)) {
        fprintf(stderr, "%s: failed to setuid, strerr: %s\n", argv[0], strerror(errno));
        return 1;
    }

    /* 遍历所有命令行参数（端口地址） */
    for (i = 1; i < argc - 1; i++) {
        /* 解析十六进制端口号，%n用于获取解析的字符数 */
        if (sscanf(argv[i], "%x%n", &port, &n) < 1
            || n != strlen(argv[i])) {
            fprintf(stderr, "%s: argument \"%s\" is not a hex number\n",
                argv[0], argv[i]);
            error++;
            continue;
        }

        /* 检查地址对齐：端口地址必须按数据大小对齐 */
        if (port & (size - 1)) {
            fprintf(stderr, "%s: argument \"%s\" is not properly aligned\n",
                argv[0], argv[i]);
            error++;
            continue;
        }

        /* 解析十六进制数据，%n用于获取解析的字符数 */
        if (sscanf(argv[i + 1], "%x%n", &val, &n) < 1
            || n != strlen(argv[i + 1])) {
            fprintf(stderr, "%s: argument \"%s\" is not a hex number\n",
                argv[0], argv[i + 1]);
            error++;
            continue;
        }

        /* 数据按大小进行溢出判断 */
        if (size < 4 && val > (size == 1 ? 0xff : 0xffff)) {
            fprintf(stderr, "%s: argument \"%s\" out of range\n",
                argv[0], argv[i + 1]);
            error++;
            continue;
        }

        error += write_one(port, val, size);
    }

    exit(error ? 1 : 0);
}
