# SPDX-License-Identifier: GPL-2.0

include $(srctree)/arch/arm64/Makefile.qti-includes

ccflags-y += -I$(src)
ccflags-y += -I$(srctree)/drivers/char

obj-$(CONFIG_MSM_RDBG) += rdbg.o

obj-$(CONFIG_VIRTIO_CONSOLE) += virtio_console.o

