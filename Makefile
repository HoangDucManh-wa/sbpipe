obj-m += sbpipe.o

ARCH ?= arm64
CROSS_COMPILE ?= aarch64-linux-gnu-
KDIR ?= /root/linux-arm64
CC_USER = $(CROSS_COMPILE)gcc

all: module test

module:
	$(MAKE) -C $(KDIR) M=$(PWD) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) modules

test: test_sbpipe

test_sbpipe: test_sbpipe.c
	$(CC_USER) -static -pthread -O2 -Wall -Wextra -o $@ $<

# Ban co y bo lock, dung de chung minh bo test phat hien duoc loi
bug:
	$(MAKE) -C $(KDIR) M=$(PWD) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) clean
	$(MAKE) -C $(KDIR) M=$(PWD) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) KCFLAGS=-DBUG_NO_LOCK modules
	cp sbpipe.ko sbpipe_bug.ko
	$(MAKE) -C $(KDIR) M=$(PWD) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) clean

clean:
	$(MAKE) -C $(KDIR) M=$(PWD) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) clean
	rm -f test_sbpipe sbpipe_bug.ko

.PHONY: all module test bug clean
