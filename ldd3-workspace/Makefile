# 顶层 Makefile
# 说明：仅编译包含源码的子目录；纯文档/头文件目录（docs、include 等）不参与编译

SUBDIRS = \
	misc-progs \
	misc-modules \
	scull \
	scullc \
	scullp \
	scullv \
	short \
	qemu-pcie/hello_pcie \
	ldd-baohua/chrdev/1-globalmem-simple \
	ldd-baohua/chrdev/2-globalmem-mulit \
	ldd-baohua/chrdev/3-globalmem-mutex \
	ldd-baohua/chrdev/4-globalfifo-simple \
	ldd-baohua/chrdev/5-globalfifo-poll \
	ldd-baohua/chrdev/6-globalfifo-async \
	ldd-baohua/chrdev/7-timer-second \
	ldd-baohua/chrdev/test-progs \
	ldd-baohua/mem-mgmt/mempool_demo \
	embedfire/imx6ull/19_chardev \
	embedfire/imx6ull/20_device_model \
	embedfire/imx6ull/21_platform_driver \
	embedfire/imx6ull/22_device_tree \
	embedfire/imx6ull/23_device_tree_rgb_led \
	embedfire/imx6ull/24_dynamic_device_tree \
	embedfire/imx6ull/25_gpio_subsystem_rgb_led \
	embedfire/imx6ull/28_button_interrupt

# 如需交叉编译 imx6ull 模块，取消下面注释并按需设置
# export KERNELDIR=/path/to/imx6ull/kernel
# export ARCH=arm
# export CROSS_COMPILE=arm-linux-gnueabihf-

.PHONY: all subdirs clean

all: subdirs

subdirs:
	@for n in $(SUBDIRS); do \
		if [ -f "$$n/Makefile" ]; then \
			echo "==> Building $$n"; \
			$(MAKE) -C $$n || exit 1; \
		else \
			echo "==> Skip $$n (no Makefile)"; \
		fi; \
	done

clean:
	@for n in $(SUBDIRS); do \
		if [ -f "$$n/Makefile" ]; then \
			$(MAKE) -C $$n clean; \
		fi; \
	done
