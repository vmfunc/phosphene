# Build primitive for kbuild. Developer entry points live in the justfile.

KDIR ?= /lib/modules/$(shell uname -r)/build

default: modules

modules:
	$(MAKE) -C $(KDIR) M=$(CURDIR) modules

clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) clean

sparse:
	$(MAKE) -C $(KDIR) M=$(CURDIR) C=2 modules

.PHONY: default modules clean sparse
