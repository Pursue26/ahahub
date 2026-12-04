#include "common.h"

int main(int argc, char *argv[])
{
    char    devname[64];
    int     major = 230, minor = 0;
    int     fd;
    char    buf[GLOBALMEM_SIZE + 1] = { 0 };
    ssize_t read_bytes, write_bytes;
    int     ret;

    snprintf(devname, sizeof(devname), "/dev/globalmem%d", minor);

    /* 创建或打开设备 */
    if (create_or_open_device(devname, major, minor, O_RDWR, &fd) != 0) {
        return -1;
    }

    /* 填充测试数据 */
    fill_test_data(buf, GLOBALMEM_SIZE);

    /* 测试写入 */
    lseek(fd, 0, SEEK_SET);
    write_bytes = write(fd, buf, GLOBALMEM_SIZE);
    printf("write %zd bytes: %s\n", write_bytes, buf);

    /* 测试读取前1024字节 */
    lseek(fd, 0, SEEK_SET);
    memset(buf, 0, sizeof(buf));
    read_bytes = read(fd, buf, 1024);
    buf[read_bytes] = '\0';
    printf("read %zd bytes: %s\n", read_bytes, buf);

    /* 测试后续读取 */
    read_bytes = read(fd, buf, 3072);
    buf[read_bytes] = '\0';
    printf("read %zd bytes: %s\n", read_bytes, buf);

    /* 测试IOCTL清除 */
    ret = ioctl(fd, GLOBALMEM_CLEAR);
    if (ret < 0) {
        fprintf(stderr, "ioctl failed: %s\n", strerror(errno));
        goto err;
    }
    printf("ioctl clear mem called\n");

    /* 测试从末尾seek后读取 */
    lseek(fd, -GLOBALMEM_SIZE, SEEK_END);
    read_bytes = read(fd, buf, GLOBALMEM_SIZE);
    buf[read_bytes] = '\0';
    printf("read %zd bytes: %s\n", read_bytes, buf);

err:
    close(fd);
    return 0;
}
