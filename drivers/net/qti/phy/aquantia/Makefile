# SPDX-License-Identifier: GPL-2.0

ccflags-y += -I$(src)

obj-$(CONFIG_AQUANTIA_PHY) += aquantia.o
aquantia-objs += aquantia_main.o aquantia_firmware.o aquantia_leds.o

ifdef CONFIG_HWMON
aquantia-objs += aquantia_hwmon.o
endif
