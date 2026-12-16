# SPDX-License-Identifier: GPL-2.0

include $(srctree)/arch/arm64/Makefile.qti-includes

ccflags-y += -I$(src)

# KGSL carries the governor pair matching its private devfreq interface.
ifeq ($(CONFIG_QCOM_KGSL),)
obj-$(CONFIG_DEVFREQ_GOV_QCOM_GPUBW_MON) += governor_gpubw_mon.o

obj-$(CONFIG_DEVFREQ_GOV_QCOM_ADRENO_TZ) += governor_msm_adreno_tz.o

endif

obj-$(CONFIG_DEVFREQ_GOV_QCOM_ADRENO_RO) += governor_msm_adreno_ro.o

