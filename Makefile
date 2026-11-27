# Build the blue-screen panic module against the running kernel by default.
# Point KDIR at a specific kernel source tree to build for other versions:
#   make KDIR=/path/to/linux-5.10
KDIR ?= /lib/modules/$(shell uname -r)/build
obj-m := linux_panic.ko

all:
	$(MAKE) -C $(KDIR) M=$(CURDIR) modules

clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) clean

# Build for a specific source tree (run make modules_prepare there first)
build: all

install:
	$(MAKE) -C $(KDIR) M=$(CURDIR) modules_install

load:
	insmod linux_panic.ko

unload:
	rmmod linux_panic

# Safe test: renders the blue screen with dummy data, then restores the console
test:
	echo 1 > /sys/module/linux_panic/parameters/test

.PHONY: all clean build install load unload test
