# Build the kernel panic blue-screen module.
#
# Default: build against the running kernel's headers.
#   make
# Build for another kernel tree (run "make modules_prepare" there first):
#   make KDIR=/path/to/linux-5.10

obj-m := linux_panic.o linux_panic_guard.o
KDIR ?= /lib/modules/$(shell uname -r)/build
PWD  := $(CURDIR)

all:
	$(MAKE) -C $(KDIR) M=$(PWD) modules

clean:
	$(RM) *.o *.ko *.mod *.mod.c Module.symvers modules.order .*.cmd
	$(RM) -r .tmp_versions

install:
	$(MAKE) -C $(KDIR) M=$(PWD) modules_install

load:
	insmod linux_panic.ko

unload:
	rmmod linux_panic

# Safe test: renders the blue screen with dummy data, then restores the console
test:
	echo 1 > /sys/module/linux_panic/parameters/test

package:
	./tools/package.sh

.PHONY: all clean install load unload test package
