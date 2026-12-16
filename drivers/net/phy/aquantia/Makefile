# SPDX-License-Identifier: GPL-2.0
aquantia-objs			+= aquantia_main.o aquantia_firmware.o aquantia_leds.o
ifdef CONFIG_HWMON
aquantia-objs			+= aquantia_hwmon.o
endif
obj-$(CONFIG_AQUANTIA_PHY)	+= aquantia.o

# Qualcomm platform providers
obj-y := $(filter-out aquantia.o,$(obj-y))
obj-m := $(filter-out aquantia.o,$(obj-m))
