# SPDX-License-Identifier: GPL-2.0-only
# Keep firmware tables and motor tuning local to these drivers.
ccflags-y += -DOPLUS_FEATURE_CHG_BASIC -DCONFIG_OPLUS_HAPTIC_OOS
obj-$(CONFIG_AW8697_HAPTIC) += aw8697.o haptic.o
haptic-objs := aw8692x.o haptic_hv.o
