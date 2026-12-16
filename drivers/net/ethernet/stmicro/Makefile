# SPDX-License-Identifier: GPL-2.0-only
#
# Makefile for the STMicroelectronics device drivers.
#

obj-$(CONFIG_STMMAC_ETH) += stmmac/

# Qualcomm platform providers
obj-y := $(filter-out stmmac/,$(obj-y))
obj-m := $(filter-out stmmac/,$(obj-m))
