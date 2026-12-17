# SPDX-License-Identifier: GPL-2.0-only

ccflags-y += -Wmissing-prototypes -I$(src)/../cnss_utils

ifeq ($(CONFIG_CNSS_OUT_OF_TREE),y)
ccflags-y += -I$(WLAN_PLATFORM_ROOT)/inc
ccflags-y += -I$(WLAN_PLATFORM_ROOT)/cnss_utils
endif

ifeq ($(CONFIG_CNSS_PREALLOC_DEBUG_LEAK),y)
ccflags-y += -DCONFIG_CNSS_PREALLOC_DEBUG_LEAK
endif

obj-$(CONFIG_WCNSS_MEM_PRE_ALLOC) += cnss_prealloc.o

ccflags-y += -I$(srctree)/include/net -I$(srctree)/drivers/net/wireless/cnss_utils
