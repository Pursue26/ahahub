#ifndef __COMMON_H__
#define __COMMON_H__

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <unistd.h>

/* 设备名称和大小定义 */
#define GLOBALMEM_SIZE (0x1000)
#define GLOBALFIFO_SIZE (0x1000)

/* IOCTL 魔术字 */
#define GLOBAL_MAGIC (0xff)
#define GLOBALMEM_CLEAR _IO(GLOBAL_MAGIC, 0)
#define GLOBALFIFO_CLEAR _IO(GLOBAL_MAGIC, 0)

/* 函数声明 */
int  create_or_open_device(const char *devname, int major, int minor,
    int flags, int *fd);
int  create_device_node(const char *devname, int major, int minor);
int  open_device(const char *devname, int flags);
void fill_test_data(char *buf, size_t size);
void print_device_info(const char *devname, int major, int minor);

#endif /* __COMMON_H__ */
