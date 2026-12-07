obj-m += example_uio.o
KDIR := /lib/modules/$(shell uname -r)/build
PWD := $(shell pwd)

all:
	$(MAKE) -C $(KDIR) M=$(PWD) modules
	gcc -o uio_user_example uio_user_example.c

clean:
	$(MAKE) -C $(KDIR) M=$(PWD) clean
