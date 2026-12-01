// SPDX-License-Identifier: GPL-2.0
/* Cancelled timeout CQEs must not advance another timeout's event count. */
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <linux/time_types.h>

#include "liburing.h"

enum {
	GUARD = 1,
	VICTIM = 100,
	CANCEL = 200,
	NOP = 300,
};

static void fail(const char *message)
{
	fprintf(stderr, "FAIL: %s\n", message);
	exit(1);
}

static struct io_uring_sqe *get_sqe(struct io_uring *ring)
{
	struct io_uring_sqe *sqe = io_uring_get_sqe(ring);

	if (!sqe)
		fail("submission ring unexpectedly full");
	memset(sqe, 0, sizeof(*sqe));
	return sqe;
}

static void submit(struct io_uring *ring, unsigned count)
{
	if (io_uring_submit(ring) != (int)count)
		fail("submission failed or was short");
}

static void timeout_sqe(struct io_uring *ring, uint64_t tag, unsigned off,
			struct __kernel_timespec *duration)
{
	struct io_uring_sqe *sqe = get_sqe(ring);

	sqe->opcode = IORING_OP_TIMEOUT;
	sqe->addr = (uintptr_t)duration;
	sqe->len = 1;
	sqe->off = off;
	sqe->user_data = tag;
}

static unsigned drain(struct io_uring *ring, unsigned minimum,
		      unsigned victims, bool *guard)
{
	struct io_uring_cqe *cqe;
	unsigned count = 0;
	int ret;

	for (;;) {
		if (count < minimum)
			ret = io_uring_wait_cqe(ring, &cqe);
		else
			ret = io_uring_peek_cqe(ring, &cqe);
		if (ret)
			fail("cannot read completion");
		if (!cqe)
			return count;
		if (cqe->user_data == GUARD) {
			if (*guard || cqe->res)
				fail("guard timer expired or completed twice");
			*guard = true;
		} else if (cqe->user_data >= VICTIM &&
			   cqe->user_data < VICTIM + victims) {
			if (cqe->res != -ECANCELED)
				fail("victim timer was not cancelled");
		} else if (cqe->user_data == NOP ||
			   (cqe->user_data >= CANCEL &&
			    cqe->user_data < CANCEL + victims)) {
			if (cqe->res)
				fail("NOP or cancellation operation failed");
		} else {
			fail("unexpected completion tag");
		}
		io_uring_cqe_seen(ring, cqe);
		++count;
	}
}

static int test(unsigned opcode, unsigned victims)
{
	struct __kernel_timespec duration = { .tv_sec = 60 };
	struct io_uring ring;
	bool guard = false;
	unsigned i, count, expected_nops = 4 - victims;
	int ret;

	ret = io_uring_queue_init(16, &ring, 0);
	if (ret) {
		if (errno == ENOSYS || errno == EPERM || errno == EACCES) {
			puts("SKIP: io_uring unavailable or setup denied");
			return 4;
		}
		fail("io_uring_queue_init failed");
	}
	for (i = 0; i < victims; ++i)
		timeout_sqe(&ring, VICTIM + i, 100, &duration);
	timeout_sqe(&ring, GUARD, 4, &duration);
	submit(&ring, victims + 1);

	for (i = 0; i < victims; ++i) {
		struct io_uring_sqe *sqe = get_sqe(&ring);

		sqe->opcode = opcode;
		sqe->addr = VICTIM + i;
		sqe->user_data = CANCEL + i;
	}
	submit(&ring, victims);
	count = drain(&ring, 2 * victims, victims, &guard);
	if (guard || count != 2 * victims)
		fail("cancelled timeout CQEs advanced the guard timer");

	for (i = 1; i <= expected_nops; ++i) {
		struct io_uring_sqe *sqe = get_sqe(&ring);

		sqe->opcode = IORING_OP_NOP;
		sqe->user_data = NOP;
		submit(&ring, 1);
		count = drain(&ring, i == expected_nops ? 2 : 1,
			      victims, &guard);
		if (guard != (i == expected_nops) ||
		    count != (i == expected_nops ? 2U : 1U))
			fail("guard timer fired at the wrong completion count");
	}
	io_uring_queue_exit(&ring);
	printf("PASS: %s, %u cancelled timeout(s), %u NOPs\n",
	       opcode == IORING_OP_ASYNC_CANCEL ? "ASYNC_CANCEL" : "TIMEOUT_REMOVE",
	       victims, expected_nops);
	return 0;
}

int main(void)
{
	unsigned victims, method;
	const unsigned opcodes[] = {
		IORING_OP_ASYNC_CANCEL, IORING_OP_TIMEOUT_REMOVE,
	};

	/* Bound hangs if the expected completion never arrives. */
	alarm(10);
	for (method = 0; method < 2; ++method) {
		for (victims = 1; victims <= 2; ++victims) {
			int ret = test(opcodes[method], victims);

			if (ret)
				return ret;
		}
	}
	return 0;
}
