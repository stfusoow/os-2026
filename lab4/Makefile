CC = gcc
CFLAGS = -std=c11 -Wall -Wextra -O2

all: libimpl1.so libimpl2.so program1 program2

lib%.so: %.c contracts.h
	$(CC) $(CFLAGS) -fPIC -shared $< -o $@ -lm

program1: main_static.c common.h contracts.h libimpl1.so
	$(CC) $(CFLAGS) $< -o $@ -L. -limpl1 -lm -Wl,-rpath,'$$ORIGIN'

program2: main_dynamic.c common.h
	$(CC) $(CFLAGS) $< -o $@ -ldl -lm

clean:
	rm -f *.so program1 program2

.PHONY: all clean
