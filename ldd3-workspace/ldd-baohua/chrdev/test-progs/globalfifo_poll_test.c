#include "common.h"
#include <math.h>
#include <sys/epoll.h>
#include <sys/select.h>

#define TEST_BUF_SIZE (32)

static void test_select(int fd)
{
    char    buf[GLOBALFIFO_SIZE + 1] = { 0 };
    ssize_t read_bytes, write_bytes;
    fd_set  rfds, wfds;
    int     retval;

    fill_test_data(buf, GLOBALFIFO_SIZE);

    while (1) {
        FD_ZERO(&rfds);
        FD_ZERO(&wfds);
        FD_SET(fd, &rfds);
        FD_SET(fd, &wfds);

        retval = select(fd + 1, &rfds, &wfds, NULL, NULL);
        if (retval > 0) {
            if (FD_ISSET(fd, &rfds)) {
                char rbuf[17];
                read_bytes = read(fd, rbuf, sizeof(rbuf) - 1);
                if (read_bytes > 0) {
                    rbuf[read_bytes] = '\0';
                    printf("read %zd bytes: %s\n", read_bytes, rbuf);
                }
            }

            if (FD_ISSET(fd, &wfds)) {
                write_bytes = write(fd, buf, TEST_BUF_SIZE);
                if (write_bytes > 0) {
                    char c = buf[write_bytes];
                    buf[write_bytes] = '\0';
                    printf("write %zd bytes: %s\n", write_bytes, buf);
                    buf[write_bytes] = c;
                }
            }
        } else if (retval == -1) {
            fprintf(stderr, "select failed: %s\n", strerror(errno));
            break;
        }
    }
}

static void test_epoll(int fd)
{
    int                epfd;
    struct epoll_event event;
    struct epoll_event events[16];
    int                ret;
    char               buf[GLOBALFIFO_SIZE + 1] = { 0 };
    ssize_t            read_bytes, write_bytes;

    fill_test_data(buf, GLOBALFIFO_SIZE);

    epfd = epoll_create(16);
    if (epfd < 0) {
        fprintf(stderr, "epoll_create failed: %s\n", strerror(errno));
        return;
    }

    event.events = EPOLLIN | EPOLLOUT;
    event.data.fd = fd;
    if (epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &event) < 0) {
        fprintf(stderr, "epoll_ctl failed: %s\n", strerror(errno));
        close(epfd);
        return;
    }

    while (1) {
        ret = epoll_wait(epfd, events, 16, 0);
        if (ret < 0) {
            fprintf(stderr, "epoll_wait failed: %s\n", strerror(errno));
            break;
        }

        for (int i = 0; i < ret; i++) {
            if (events[i].events & EPOLLIN) {
                char rbuf[17];
                read_bytes = read(fd, rbuf, sizeof(rbuf) - 1);
                if (read_bytes > 0) {
                    rbuf[read_bytes] = '\0';
                    printf("read %zd bytes: %s\n", read_bytes, rbuf);
                }
            }

            if (events[i].events & EPOLLOUT) {
                write_bytes = write(fd, buf, TEST_BUF_SIZE);
                if (write_bytes > 0) {
                    char c = buf[write_bytes];
                    buf[write_bytes] = '\0';
                    printf("write %zd bytes: %s\n", write_bytes, buf);
                    buf[write_bytes] = c;
                }
            }
        }
    }

    close(epfd);
}

int main(int argc, char *argv[])
{
    char devname[64];
    int  major = 231, minor = 0;
    int  fd;
    int  use_epoll = (argc > 1) ? atoi(argv[1]) : 0;

    snprintf(devname, sizeof(devname), "/dev/globalfifo%d", minor);

    /* 创建或打开非阻塞设备 */
    if (create_or_open_device(devname, major, minor, O_RDWR | O_NONBLOCK, &fd) != 0) {
        return -1;
    }

    /* 清除设备 */
    if (ioctl(fd, GLOBALFIFO_CLEAR) < 0) {
        fprintf(stderr, "ioctl failed: %s\n", strerror(errno));
        close(fd);
        return -1;
    }
    printf("ioctl clear mem called\n");

    /* 选择测试模式 */
    if (use_epoll) {
        printf("Testing epoll mode...\n");
        test_epoll(fd);
    } else {
        printf("Testing select mode...\n");
        test_select(fd);
    }

    close(fd);
    return 0;
}
