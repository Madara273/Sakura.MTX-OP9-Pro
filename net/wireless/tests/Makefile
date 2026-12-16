cfg80211-tests-y += module.o fragmentation.o scan.o util.o chan.o

obj-$(CONFIG_CFG80211_KUNIT_TEST) += cfg80211-tests.o

# Qualcomm platform providers
obj-y := $(filter-out cfg80211-tests.o,$(obj-y))
obj-m := $(filter-out cfg80211-tests.o,$(obj-m))
