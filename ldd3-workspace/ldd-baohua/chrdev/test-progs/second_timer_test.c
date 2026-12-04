#include "common.h"
#include <pthread.h>

static volatile int running = 1;

static void *read_thread(void *arg)
{
    int counter;
    int fd = *(int *)arg;
    int thread_id = *(int *)(arg + sizeof(int));

    while (running) {
        if (read(fd, &counter, sizeof(counter)) == sizeof(counter)) {
            printf("Thread %d (fd=%d): counter=%d\n", thread_id, fd, counter);
        }
        sleep(thread_id); /* 线程1睡1秒，线程2睡2秒 */
    }

    return NULL;
}

int main(int argc, char *argv[])
{
    char      devname[64];
    int       major = 232, minor = 0;
    int       fd1, fd2;
    pthread_t tid1, tid2;
    int       thread_args1[2] = { 0, 1 }; /* {fd, thread_id} */
    int       thread_args2[2] = { 0, 2 };
    int       test_duration = 60;

    if (argc > 1) {
        test_duration = atoi(argv[1]);
    }

    snprintf(devname, sizeof(devname), "/dev/second%d", minor);

    /* 创建或打开设备（两次打开获取不同的文件描述符）*/
    if (create_or_open_device(devname, major, minor, O_RDWR, &fd1) != 0) {
        return -1;
    }

    if (create_or_open_device(devname, major, minor, O_RDWR, &fd2) != 0) {
        close(fd1);
        return -1;
    }

    thread_args1[0] = fd1;
    thread_args2[0] = fd2;

    /* 创建两个读取线程 */
    pthread_create(&tid1, NULL, read_thread, thread_args1);
    pthread_create(&tid2, NULL, read_thread, thread_args2);

    /* 运行指定时间 */
    printf("Testing for %d seconds...\n", test_duration);
    sleep(test_duration);
    running = 0;

    /* 等待线程结束 */
    pthread_join(tid1, NULL);
    pthread_join(tid2, NULL);

    close(fd1);
    close(fd2);

    printf("Test finished\n");
    return 0;
}
