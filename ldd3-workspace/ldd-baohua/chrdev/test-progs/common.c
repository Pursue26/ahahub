#include "common.h"

int create_device_node(const char *devname, int major, int minor)
{
    if (mknod(devname, S_IFCHR | 0664, makedev(major, minor)) != 0) {
        fprintf(stderr, "mknod failed: %s\n", strerror(errno));
        return -1;
    }
    printf("create chrdev: major=%d, minor=%d, dev path %s\n",
        major, minor, devname);
    return 0;
}

int open_device(const char *devname, int flags)
{
    int fd = open(devname, flags);
    if (fd == -1) {
        fprintf(stderr, "open chrdev failed: %s\n", strerror(errno));
    }
    return fd;
}

int create_or_open_device(const char *devname, int major, int minor,
    int flags, int *fd)
{
    struct stat statbuf = { 0 };

    if (stat(devname, &statbuf) == 0) {
        if (!S_ISCHR(statbuf.st_mode)) {
            fprintf(stderr, "%s exists but not a char device\n", devname);
            return -1;
        }
        /* 设备已存在，直接使用 */
        major = major(statbuf.st_rdev);
        minor = minor(statbuf.st_rdev);
        printf("exist chrdev: major=%d, minor=%d, dev path %s\n",
            major, minor, devname);
    } else {
        if (errno != ENOENT) {
            fprintf(stderr, "stat failed: %s\n", strerror(errno));
            return -1;
        }
        /* 设备不存在，创建 */
        if (create_device_node(devname, major, minor) != 0) {
            return -1;
        }
    }

    /* 修改设备权限 */
    chmod(devname, 0666);

    /* 打开设备 */
    *fd = open_device(devname, flags);
    if (*fd == -1) {
        return -1;
    }

    return 0;
}

void fill_test_data(char *buf, size_t size)
{
    for (size_t i = 0; i < size; i++) {
        buf[i] = 'a' + (i % 26);
    }
    if (size > 0) {
        buf[size - 1] = '\0';
    }
}

void print_device_info(const char *devname, int major, int minor)
{
    printf("Device: %s [major=%d, minor=%d]\n", devname, major, minor);
}
