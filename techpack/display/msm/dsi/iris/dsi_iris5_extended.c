// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2015-2019, The Linux Foundation. All rights reserved.
 * Copyright (c) 2017-2020, Pixelworks, Inc.
 *
 * These files contain modifications made by Pixelworks, Inc., in 2019-2020.
 */

#include <video/mipi_display.h>

#include "dsi_display.h"
#include "dsi_panel.h"
#include "dsi_iris5_api.h"
#include "dsi_iris5.h"
#include "dsi_iris5_log.h"


static bool iris_chip_enable;
static bool soft_iris_enable;
static bool iris_dual_enable;

void iris_query_capability(struct dsi_panel *panel)
{
	bool chip_enable = false;
	bool soft_enable = false;
	struct dsi_parser_utils *utils = NULL;

	if (!panel)
		return;

	if (!strcmp(panel->type, "secondary")) {
		IRIS_LOGI("%s(), sencondary panel: %s", __func__, panel->name);
		iris_dual_enable = true;
		return;
	}

	utils = &panel->utils;
	if (!utils)
		return;

	chip_enable = utils->read_bool(utils->data,
			"pxlw,iris-chip-enable");
	soft_enable = utils->read_bool(utils->data,
			"pxlw,soft-iris-enable");

	IRIS_LOGI("%s(), iris chip enable: %s, soft iris enable: %s",
			__func__,
			chip_enable ? "true" : "false",
			soft_enable ? "true" : "false");
	iris_chip_enable = chip_enable;
	soft_iris_enable = soft_enable;
}

bool iris_is_chip_supported(void)
{
	return iris_chip_enable;
}

bool iris_is_softiris_supported(void)
{
	return soft_iris_enable;
}

bool iris_is_dual_supported(void)
{
	return iris_chip_enable && iris_dual_enable;
}


bool iris_is_pt_mode(struct dsi_panel *panel)
{
	return iris_get_abyp_mode(panel) == PASS_THROUGH_MODE;
}

void iris_dsi_display_res_init(struct dsi_display *display)
{
	int ret;

	iris_query_capability(display->panel);
	if (!iris_is_chip_supported() && !iris_is_softiris_supported())
		return;

	IRIS_LOGI("%s(), display type: %s", __func__, display->display_type);

	if (iris_is_chip_supported()) {
		if (NULL != display->display_type && !strcmp(display->display_type, "secondary")) {
			display->panel->is_secondary = true;
			iris_set_cfg_index(DSI_SECONDARY);
		} else {
			display->panel->is_secondary = false;
			iris_set_cfg_index(DSI_PRIMARY);
		}

		ret = iris_parse_param(display);
		if (ret) {
			dev_warn(&display->pdev->dev, "Iris5 panel configuration failed: %d\n",
				 ret);
			if (!display->panel->is_secondary)
				iris_chip_enable = false;
			return;
		}
	}
	ret = iris_init(display, display->panel);
	if (ret) {
		dev_warn(&display->pdev->dev, "Iris5 initialization failed: %d\n", ret);
		if (!display->panel->is_secondary)
			iris_chip_enable = false;
		return;
	}
	display->panel->iris_active = iris_is_chip_supported();
}
