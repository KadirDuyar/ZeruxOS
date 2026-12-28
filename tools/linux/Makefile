# Linux'ta derlenir (x86_64); ZeruX imajina girmez.
trace: trace.c names.h
	$(CC) -O2 -Wall -Wextra -o $@ trace.c
names.h:
	echo "#include <asm/unistd_64.h>" | $(CC) -E -dM - | sed -n "s/^#define __NR_\([a-z0-9_]*\) \([0-9]*\)$$/[\2] = \"\1\",/p" > $@
clean:
	rm -f trace names.h
.PHONY: clean
