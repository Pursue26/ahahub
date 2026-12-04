#include "common.h"
#include <poll.h>
#include <signal.h>

static volatile int sigio_received = 0;

static void sigio_handler(int signum)
{
    printf("receive a signal from globalfifo, signal N.O. %d\n", signum);
    if (signum == SIGIO) {
        sigio_received = 1;
    }
}

static void sigio_handler2(int signum, siginfo_t *info, void *context)
{
    char    buf[4097];
    ssize_t read_bytes, write_bytes;

    printf("receive a signal from globalfifo, signal N.O. %d, band=0x%lx\n",
        signum, info->si_band);

    if (signum != SIGIO) {
        return;
    }

    fill_test_data(buf, sizeof(buf));

    if (info->si_band & POLLIN) {
        read_bytes = read(info->si_fd, buf, sizeof(buf) - 1);
        if (read_bytes > 0) {
            buf[read_bytes] = 0;
            printf("read %zd bytes from fd %d: %s\n", read_bytes, info->si_fd, buf);
        }
    }

    if (info->si_band & POLLOUT) {
        write_bytes = write(info->si_fd, buf, sizeof(buf) - 1);
        if (write_bytes > 0) {
            buf[write_bytes] = 0;
            printf("write %zd bytes to fd %d: %s\n", write_bytes, info->si_fd, buf);
        }
    }

    if (info->si_band & POLLERR) {
        printf("error event occurred\n");
    }
}

static int test_simple_signal(int fd)
{
    int flags;

    fcntl(fd, F_SETOWN, getpid());
    flags = fcntl(fd, F_GETFL);
    fcntl(fd, F_SETFL, flags | FASYNC);
    signal(SIGIO, sigio_handler);

    printf("Simple signal mode - waiting for signals...\n");
    while (1) {
        sleep(1);
    }

    return 0;
}

static int test_sigaction_signal(int fd)
{
    struct sigaction sa = { 0 };
    int              flags;

    sigemptyset(&sa.sa_mask);
    sa.sa_sigaction = sigio_handler2;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGIO, &sa, NULL);

    fcntl(fd, F_SETOWN, getpid());
    flags = fcntl(fd, F_GETFL);
    fcntl(fd, F_SETFL, flags | FASYNC);

    printf("Sigaction mode - waiting for signals with SA_SIGINFO...\n");
    while (1) {
        sleep(1);
    }

    return 0;
}

int main(int argc, char *argv[])
{
    char devname[64];
    int  major = 231, minor = 0;
    int  fd;
    int  use_sigaction = (argc > 1) ? atoi(argv[1]) : 0;

    snprintf(devname, sizeof(devname), "/dev/globalfifo%d", minor);

    /* 创建或打开设备 */
    if (create_or_open_device(devname, major, minor, O_RDWR, &fd) != 0) {
        return -1;
    }

    /* 清除设备 */
    if (ioctl(fd, GLOBALFIFO_CLEAR) < 0) {
        fprintf(stderr, "ioctl failed: %s\n", strerror(errno));
        close(fd);
        return -1;
    }
    printf("ioctl clear mem called\n");

    /* 选择异步通知模式 */
    if (use_sigaction) {
        test_sigaction_signal(fd);
    } else {
        test_simple_signal(fd);
    }

    close(fd);
    return 0;
}
