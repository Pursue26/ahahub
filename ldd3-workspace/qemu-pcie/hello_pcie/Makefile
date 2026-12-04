# 使用方式：
#   make              # 编译 x86_64 版本
#   make ARCH=arm     # 编译 arm 版本
#   make ARCH=arm64   # 编译 arm64 版本

# 根据 ARCH 变量设置对应的编译选项和内核路径
ifeq ($(ARCH),arm)
	CROSS_COMPILE = arm-linux-gnueabihf-
	KERNELDIR ?= ~/embedfire/imx6ull/ebf_linux_kernel/build_image/build/
endif

ifeq ($(ARCH),arm64)
	CROSS_COMPILE = aarch64-linux-gnu-
	KERNELDIR ?= ~/embedfire/imx6ull/ebf_linux_kernel/build_image/build/
endif

# 如果没有指定 ARCH，使用默认的 x86_64
ARCH ?= x86_64
CROSS_COMPILE ?=
KERNELDIR ?= /lib/modules/$(shell uname -r)/build

export ARCH CROSS_COMPILE

# Comment/uncomment the following line to disable/enable debugging
DEBUG = y

# Add your debugging flag (or not) to CFLAGS
ifeq ($(DEBUG),y)
	DEBFLAGS = -O -g -DEDU_DEBUG # "-O" is needed to expand inlines
else
	DEBFLAGS = -O2
endif

LDDINC=$(PWD)/../include

EXTRA_CFLAGS += -I$(LDDINC)
EXTRA_CFLAGS += $(DEBFLAGS)
EXTRA_CFLAGS += -std=gnu99 -Wno-missing-attributes

ifneq ($(KERNELRELEASE),)
	# call from kernel build system
	obj-m	:= pci_config_parser.o hello_pcie_msix.o hello_pcie_dma.o hello_pcie_cdev.o hello_pcie.o 
else
	PWD       := $(shell pwd)
modules:
	$(MAKE) -C $(KERNELDIR) M=$(PWD) modules
endif

clean:
	rm -rf *.o *~ core .depend .*.cmd *.ko *.mod.c .tmp_versions *.mod modules.order *.symvers

depend .depend dep:
	$(CC) $(EXTRA_CFLAGS) -M *.c > .depend

ifeq (.depend,$(wildcard .depend))
include .depend
endif
