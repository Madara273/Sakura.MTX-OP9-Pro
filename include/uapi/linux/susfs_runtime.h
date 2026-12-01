/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
#ifndef _UAPI_LINUX_SUSFS_RUNTIME_H
#define _UAPI_LINUX_SUSFS_RUNTIME_H

#include <linux/types.h>

#define CMD_SUSFS_GET_RUNTIME_STATE 0x555e5
#define SUSFS_RUNTIME_ABI_VERSION 1

#define SUSFS_RUNTIME_HIDE_MOUNTS (1ULL << 0)
#define SUSFS_RUNTIME_UNAME (1ULL << 1)
#define SUSFS_RUNTIME_CMDLINE (1ULL << 2)

/* Inputs: abi_version, size and reserved (must be zero). Other fields: outputs. */
struct susfs_runtime_state {
	__u32 abi_version;
	__u32 size;
	__u64 supported;
	__u64 enabled;
	__s32 err;
	__u32 reserved;
};

#endif
