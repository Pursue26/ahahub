#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

char *led_on = "0\n";
char *led_off = "1\n";

int main(void)
{
    int fd0, fd1, fd2;
    printf("led_cdev test\n");

    // 打开设备
    fd0 = open("/dev/led_chrdev0", O_RDWR);

    // 写入数据
    write(fd0, led_on, strlen(led_on));
    sleep(1);

    // 打开设备
    fd1 = open("/dev/led_chrdev1", O_RDWR);

    // 写入数据
    write(fd1, led_on, strlen(led_on));
    sleep(1);

    // 打开设备
    fd2 = open("/dev/led_chrdev2", O_RDWR);

    // 写入数据
    write(fd2, led_on, strlen(led_on));
    sleep(1);

    write(fd0, led_off, strlen(led_off));
    sleep(1);

    write(fd1, led_off, strlen(led_off));
    sleep(1);

    write(fd2, led_off, strlen(led_off));
    sleep(1);

    close(fd1);
    close(fd2);

    while (1) {
        write(fd0, led_on, strlen(led_on));
        printf("led level=%s", led_on);
        sleep(1);
        write(fd0, led_off, strlen(led_off));
        printf("led level=%s", led_off);
        sleep(1);
    }

    close(fd0);

    return 0;
}
