// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2015-2019, The Linux Foundation. All rights reserved.
 * Copyright (c) 2017-2020, Pixelworks, Inc.
 *
 * These files contain modifications made by Pixelworks, Inc., in 2019-2020.
 */
#include <linux/capability.h>
#include <linux/cred.h>

#include "dsi_iris5_api.h"
#include "msm_drv.h"
#include "msm_kms.h"

#define IRIS_ANDROID_SYSTEM_UID 1000


int msm_ioctl_iris_operate_conf(struct drm_device *dev, void *data,
		struct drm_file *file)
{
	struct msm_drm_private *priv = dev->dev_private;
	struct msm_kms *kms = priv->kms;

	if (!uid_eq(current_euid(), KUIDT_INIT(IRIS_ANDROID_SYSTEM_UID)) &&
	    !capable(CAP_SYS_RAWIO))
		return -EPERM;
	if (!kms || !kms->funcs->iris_operate)
		return -ENODEV;

	return kms->funcs->iris_operate(kms, DRM_MSM_IRIS_OPERATE_CONF, data);
}

int msm_ioctl_iris_operate_tool(struct drm_device *dev, void *data,
		struct drm_file *file)
{
	struct msm_drm_private *priv = dev->dev_private;
	struct msm_kms *kms = priv->kms;

	if (!capable(CAP_SYS_RAWIO))
		return -EPERM;
	if (!kms || !kms->funcs->iris_operate)
		return -ENODEV;

	return kms->funcs->iris_operate(kms, DRM_MSM_IRIS_OPERATE_TOOL, data);
}
