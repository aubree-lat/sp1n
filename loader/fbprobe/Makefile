# phone.symvers: the kernel this was made for. Another kernel refuses the module, which stops a start before the jump.
obj-m += fbprobe.o
KDIR ?= $(error set KDIR to the prepared build folder of Samsung's kernel)
SRCDIR ?= $(error set SRCDIR to Samsung's kernel_platform/common)
PWD := $(shell pwd)
default:
	$(MAKE) -C $(SRCDIR) O=$(KDIR) ARCH=arm64 LLVM=1 LLVM_IAS=1 HOSTCC=gcc HOSTCXX=g++ M=$(PWD) KBUILD_EXTRA_SYMBOLS=$(PWD)/phone.symvers modules
