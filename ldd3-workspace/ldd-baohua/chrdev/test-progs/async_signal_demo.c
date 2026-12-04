#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/types.h>
#include <unistd.h>

#define MAX_DATA_LEN (1024)

void signal_handler(int signo)
{
    printf("have caught sig N.O. %d\n", signo);
    exit(0);
}

int signal_demo(void)
{
    signal(SIGINT, signal_handler); // ctrl+c
    signal(SIGTERM, signal_handler); // kill pid
    while (1) {
        ;
    }

    return 0;
}

void input_handler(int signo)
{
    char data[MAX_DATA_LEN];

    int len = read(STDIN_FILENO, data, sizeof(data));
    data[len] = 0;
    printf("caught input from sig N.O. %d: %s\n", signo, data);
}

int signal_demo_async_io(void)
{
    int       flags;
    const int fd = STDIN_FILENO;

    // 设置本进程为STDIN_FILENO设备文件的拥有者
    // 没有这一步，内核不会知道应该将信号发给哪个进程
    fcntl(fd, F_SETOWN, getpid()); // 内核完成：设置filp->f_owner为对应进程ID

    flags = fcntl(fd, F_GETFL);
    fcntl(fd, F_SETFL, flags | FASYNC); // 启用异步通知机制

    signal(SIGIO, input_handler);

    // while (1) {
    //     ;
    // }

    return 0;
}

int main(int argc, char *argv[])
{
    signal_demo_async_io();
    signal_demo();

    return 0;
}
