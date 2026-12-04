# SUBDIRS =  misc-progs misc-modules \
#            skull scull scullc scullp lddbus sculld scullv shortprint simple tty \
#            pci usb\
#            sbull snull short

# export KERNELDIR=/home/aha/soft_pkg/WSL2-Linux-Kernel-user-chessturo-6.6.87.2
SUBDIRS =  misc-progs misc-modules \
           scull scullc scullp scullv \
           short \
           ldd-baohua/chrdev/*/ \
           ldd-baohua/mem-mgmt/*/ \
	   embedfire/imx6ull/*/ \
	   qemu_pci/qemu-pcie/*/ \

all: subdirs

subdirs:
	for n in $(SUBDIRS); do $(MAKE) -C $$n || exit 1; done

clean:
	for n in $(SUBDIRS); do $(MAKE) -C $$n clean; done
