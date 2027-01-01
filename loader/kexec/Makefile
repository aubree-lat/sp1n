obj-m += qkx23.o
qkx23-objs := loader.o transition.o shutdown.o shutdown_io.o
ccflags-y += -DQKX_ENABLE_EXPERIMENTAL_JUMP
KDIR ?= $(error set KDIR to the prepared build folder of Samsung's kernel)
SRCDIR ?= $(error set SRCDIR to Samsung's kernel_platform/common)
PWD := $(shell pwd)
default:
	$(MAKE) -C $(SRCDIR) O=$(KDIR) ARCH=arm64 LLVM=1 LLVM_IAS=1 HOSTCC=gcc HOSTCXX=g++ M=$(PWD) modules
