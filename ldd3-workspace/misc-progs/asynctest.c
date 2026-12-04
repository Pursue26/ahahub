/*
 * aysnctest.c: use async notification to read stdin
 * 程序通过SIGIO信号异步通知来读取标准输入，并将内容输出到标准输出。
 */

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int  gotdata = 0;
char buffer[4096];

void sighandler(int signo)
{
    /*
     * There is one remaining problem with input notification.
     * When a process receives a SIGIO, it doesn’t know which input file has new input to offer.
     * If more than one file is enabled to asynchronously notify the process of pending input,
     * the application must still resort to poll or select to find out what happened.
     */
    if (signo == SIGIO) {
        gotdata++;
        printf("receive a signal SIGIO %d\n", signo);
    }
}

int main(int argc, char *argv[])
{
    int count;

    struct sigaction sa;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = sighandler;
    sa.sa_flags = 0;

    sigaction(SIGIO, &sa, NULL); // 为SIGIO信号注册处理函数

    fcntl(STDIN_FILENO, F_SETOWN, getpid());
    fcntl(STDIN_FILENO, F_SETFL, fcntl(STDIN_FILENO, F_GETFL) | FASYNC);

    while (1) {
        /*
         * this only returns if a signal arrives：使进程休眠，但会被信号中断
         */
        sleep(86400); /* one day */

        if (!gotdata)
            continue;

        // 有数据时读取并写入
        count = read(STDIN_FILENO, buffer, 4096);
        count = write(STDOUT_FILENO, buffer, count);

        // 重置计数
        gotdata = 0;
    }
}
