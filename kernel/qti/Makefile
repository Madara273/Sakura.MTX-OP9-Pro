# SPDX-License-Identifier: GPL-2.0

include $(srctree)/arch/arm64/Makefile.qti-includes

ccflags-y += -I$(src)

# Subdirectories
obj-y += locking/
obj-y += rcu/
obj-y += trace/

obj-$(CONFIG_MSM_SYSSTATS) += msm_sysstats.o

obj-$(CONFIG_TORTURE_TEST) += torture.o

