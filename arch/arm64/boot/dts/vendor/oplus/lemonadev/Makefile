# SPDX-License-Identifier: GPL-2.0-only
LEMONADEP_BASES := lahaina.dtb lahaina-v2.dtb lahaina-v2.1.dtb
LEMONADEP_OVERLAYS := lemonadep-early-overlay.dtbo lemonadep-t0-early-overlay.dtbo \
	lemonade-early-overlay.dtbo
add-overlays = $(foreach o,$1,$(foreach b,$2,$(eval $(basename $b)-$(basename $o)-dtbs = $b $o) $(basename $b)-$(basename $o).dtb))
dtb-$(CONFIG_ARCH_LAHAINA) += $(LEMONADEP_BASES) $(LEMONADEP_OVERLAYS)
dtb-$(CONFIG_ARCH_LAHAINA) += $(call add-overlays,$(LEMONADEP_OVERLAYS),$(LEMONADEP_BASES))
