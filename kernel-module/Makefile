obj-m += kfish.o
kfish-objs := kfish_main.o kfish_pagetable.o kfish_kill.o kfish_proc.o

KERNEL_SRC ?= /lib/modules/$(shell uname -r)/build
PWD := $(shell pwd)

ccflags-y := -I$(PWD) -Wall -O2

all:
	$(MAKE) -C $(KERNEL_SRC) M=$(PWD) modules

clean:
	$(MAKE) -C $(KERNEL_SRC) M=$(PWD) clean

install:
	cp kfish.ko /lib/modules/$(shell uname -r)/kfish.ko
	depmod -a

load:
	sudo insmod kfish.ko

unload:
	sudo rmmod kfish
