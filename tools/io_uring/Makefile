# SPDX-License-Identifier: GPL-2.0
# Makefile for io_uring test tools
CFLAGS += -Wall -Wextra -g -D_GNU_SOURCE
LDLIBS += -lpthread

all: io_uring-cp io_uring-bench timeout-cancel
%: %.c
	$(CC) $(CFLAGS) -o $@ $^

io_uring-bench: syscall.o io_uring-bench.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

io_uring-cp: setup.o syscall.o queue.o

timeout-cancel: timeout-cancel.o setup.o syscall.o queue.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

clean:
	$(RM) io_uring-cp io_uring-bench timeout-cancel *.o

.PHONY: all clean
