obj-m := sbpipe.o

KDIR ?= /lib/modules/$(shell uname -r)/build

.PHONY: all clean

all:
	$(MAKE) -C "$(KDIR)" M="$(CURDIR)" modules

clean:
	$(MAKE) -C "$(KDIR)" M="$(CURDIR)" clean

.PHONY: tests
tests: tests/functional tests/stress

tests/%: tests/%.c
	$(CC) -std=gnu11 -O2 -Wall -Wextra -Werror -pthread $< -o $@

.PHONY: control
control: tests/control/sbpipe.ko

tests/control/sbpipe.ko: sbpipe.c Makefile
	mkdir -p tests/control
	cp sbpipe.c tests/control/sbpipe.c
	printf 'obj-m := sbpipe.o\nccflags-y += -DSBPIPE_TEST_SKIP_RELOCK\n' > tests/control/Makefile
	$(MAKE) -C "$(KDIR)" M="$(CURDIR)/tests/control" modules
