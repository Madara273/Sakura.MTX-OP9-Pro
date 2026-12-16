// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2012-2014, 2017-2019, The Linux Foundation. All rights reserved.
 * Native boot_cdsp interface, adapted to the remoteproc backend.
 */
#include <linux/err.h>
#include <linux/kernel.h>
#include <linux/kobject.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/remoteproc.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/sysfs.h>

#define BOOT_CMD 1
#define IMAGE_UNLOAD_CMD 0

struct cdsp_loader_private {
	struct kobject kobj;
	struct mutex lock;
	struct rproc *rproc;
	bool booted;
};

static int cdsp_loader_set_boot(struct cdsp_loader_private *priv, u32 boot)
{
	int ret = 0;

	mutex_lock(&priv->lock);
	if (boot == BOOT_CMD && !priv->booted) {
		ret = rproc_boot(priv->rproc);
		if (!ret)
			priv->booted = true;
	} else if (boot == IMAGE_UNLOAD_CMD && priv->booted) {
		ret = rproc_shutdown(priv->rproc);
		if (!ret)
			priv->booted = false;
	}
	mutex_unlock(&priv->lock);

	return ret;
}

static ssize_t cdsp_boot_store(struct kobject *kobj,
		struct kobj_attribute *attr, const char *buf, size_t count)
{
	struct cdsp_loader_private *priv = container_of(kobj,
			struct cdsp_loader_private, kobj);
	u32 boot;
	int ret;

	ret = kstrtou32(buf, 0, &boot);
	if (ret)
		return ret;

	/* Preserve native commands 0/1 and the no-op for other numeric values. */
	ret = cdsp_loader_set_boot(priv, boot);
	if (ret)
		return ret;
	return count;
}

static struct kobj_attribute cdsp_boot_attribute =
	__ATTR(boot, 0220, NULL, cdsp_boot_store);
static struct attribute *cdsp_boot_attrs[] = {
	&cdsp_boot_attribute.attr,
	NULL,
};
ATTRIBUTE_GROUPS(cdsp_boot);

static void cdsp_loader_release(struct kobject *kobj)
{
	struct cdsp_loader_private *priv = container_of(kobj,
			struct cdsp_loader_private, kobj);

	rproc_put(priv->rproc);
	kfree(priv);
}

static const struct kobj_type cdsp_loader_ktype = {
	.release = cdsp_loader_release,
	.sysfs_ops = &kobj_sysfs_ops,
	.default_groups = cdsp_boot_groups,
};

static int cdsp_loader_probe(struct platform_device *pdev)
{
	struct cdsp_loader_private *priv;
	struct device_node *np;
	struct rproc *rproc;
	const char *image;
	int ret;

	ret = of_property_read_string(pdev->dev.of_node,
			"qcom,proc-img-to-load", &image);
	if (ret)
		return ret;
	if (strcmp(image, "cdsp"))
		return -ENODEV;

	np = of_parse_phandle(pdev->dev.of_node, "qcom,rproc-handle", 0);
	if (!np)
		return dev_err_probe(&pdev->dev, -EINVAL,
				     "missing CDSP remoteproc handle\n");
	rproc = rproc_get_by_phandle(np->phandle);
	of_node_put(np);
	if (IS_ERR_OR_NULL(rproc))
		return dev_err_probe(&pdev->dev,
				rproc ? PTR_ERR(rproc) : -EPROBE_DEFER,
				"CDSP remoteproc is not available\n");

	priv = kzalloc(sizeof(*priv), GFP_KERNEL);
	if (!priv) {
		rproc_put(rproc);
		return -ENOMEM;
	}
	priv->rproc = rproc;
	mutex_init(&priv->lock);
	ret = kobject_init_and_add(&priv->kobj, &cdsp_loader_ktype,
				  kernel_kobj, "boot_cdsp");
	if (ret) {
		kobject_put(&priv->kobj);
		return ret;
	}
	platform_set_drvdata(pdev, priv);
	return 0;
}

static void cdsp_loader_remove(struct platform_device *pdev)
{
	struct cdsp_loader_private *priv = platform_get_drvdata(pdev);
	int ret;

	/* Remove and drain writes before dropping the loader's power reference. */
	kobject_del(&priv->kobj);
	ret = cdsp_loader_set_boot(priv, IMAGE_UNLOAD_CMD);
	if (ret)
		dev_warn(&pdev->dev, "CDSP shutdown failed: %d\n", ret);
	platform_set_drvdata(pdev, NULL);
	kobject_put(&priv->kobj);
}

static const struct of_device_id cdsp_loader_dt_match[] = {
	{ .compatible = "qcom,cdsp-loader" },
	{ }
};
MODULE_DEVICE_TABLE(of, cdsp_loader_dt_match);

static struct platform_driver cdsp_loader_driver = {
	.driver = {
		.name = "cdsp-loader",
		.of_match_table = cdsp_loader_dt_match,
	},
	.probe = cdsp_loader_probe,
	.remove = cdsp_loader_remove,
};
module_platform_driver(cdsp_loader_driver);
MODULE_DESCRIPTION("Native CDSP loader using remoteproc");
MODULE_LICENSE("GPL v2");
