// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2012-2014, 2017-2021, The Linux Foundation. All rights reserved.
 *
 * Android vendor init boot control, adapted from the OnePlus audio
 * adsp-loader to the remoteproc backend.
 */

#include <linux/err.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/kobject.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/remoteproc.h>
#include <linux/slab.h>
#include <linux/sysfs.h>
#include <linux/workqueue.h>

#define ADSP_UNLOAD		0
#define ADSP_BOOT_ASYNC		1
#define ADSP_BOOT_SYNC		2
#define ADSP_BOOT_RETRIES	10

struct adsp_loader {
	struct kobject kobj;
	struct mutex lock;
	struct delayed_work boot_work;
	struct rproc *rproc;
	unsigned int attempts;
	bool booted;
};

static int adsp_loader_boot(struct adsp_loader *loader)
{
	int ret;

	lockdep_assert_held(&loader->lock);
	if (loader->booted)
		return 0;

	ret = rproc_boot(loader->rproc);
	if (!ret)
		loader->booted = true;
	return ret;
}

static int adsp_loader_unload(struct adsp_loader *loader)
{
	int ret;

	lockdep_assert_held(&loader->lock);
	if (!loader->booted)
		return 0;

	ret = rproc_shutdown(loader->rproc);
	if (!ret)
		loader->booted = false;
	return ret;
}

static void adsp_loader_boot_work(struct work_struct *work)
{
	struct adsp_loader *loader = container_of(to_delayed_work(work),
						  struct adsp_loader, boot_work);
	int ret;

	mutex_lock(&loader->lock);
	if (!loader->attempts)
		goto unlock;

	loader->attempts--;
	ret = adsp_loader_boot(loader);
	/* The firmware filesystem may still be mounting when init writes boot. */
	if (ret == -ENOENT && loader->attempts) {
		mod_delayed_work(system_wq, &loader->boot_work,
				 msecs_to_jiffies(1000));
	} else {
		loader->attempts = 0;
		if (ret)
			dev_err(&loader->rproc->dev, "ADSP boot failed: %d\n", ret);
	}

unlock:
	mutex_unlock(&loader->lock);
}

static ssize_t adsp_boot_store(struct kobject *kobj,
			       struct kobj_attribute *attr, const char *buf,
			       size_t count)
{
	struct adsp_loader *loader = container_of(kobj, struct adsp_loader, kobj);
	int command, ret;

	ret = kstrtoint(buf, 10, &command);
	if (ret)
		return ret;

	mutex_lock(&loader->lock);
	switch (command) {
	case ADSP_UNLOAD:
		loader->attempts = 0;
		cancel_delayed_work(&loader->boot_work);
		ret = adsp_loader_unload(loader);
		break;
	case ADSP_BOOT_ASYNC:
		if (!loader->booted && !loader->attempts) {
			loader->attempts = ADSP_BOOT_RETRIES + 1;
			mod_delayed_work(system_wq, &loader->boot_work, 0);
		}
		break;
	case ADSP_BOOT_SYNC:
		loader->attempts = 0;
		cancel_delayed_work(&loader->boot_work);
		ret = adsp_loader_boot(loader);
		break;
	}
	mutex_unlock(&loader->lock);

	if (ret)
		return ret;
	return count;
}

static struct kobj_attribute adsp_boot_attribute =
	__ATTR(boot, 0220, NULL, adsp_boot_store);

static struct attribute *adsp_boot_attrs[] = {
	&adsp_boot_attribute.attr,
	NULL,
};
ATTRIBUTE_GROUPS(adsp_boot);

static void adsp_loader_release(struct kobject *kobj)
{
	struct adsp_loader *loader = container_of(kobj, struct adsp_loader, kobj);

	rproc_put(loader->rproc);
	kfree(loader);
}

static const struct kobj_type adsp_loader_ktype = {
	.release = adsp_loader_release,
	.sysfs_ops = &kobj_sysfs_ops,
	.default_groups = adsp_boot_groups,
};

static int adsp_loader_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct adsp_loader *loader;
	struct device_node *np;
	struct rproc *rproc;
	int ret;

	np = of_parse_phandle(dev->of_node, "qcom,rproc-handle", 0);
	if (!np)
		return dev_err_probe(dev, -EINVAL, "missing ADSP remoteproc handle\n");

	rproc = rproc_get_by_phandle(np->phandle);
	of_node_put(np);
	if (IS_ERR_OR_NULL(rproc))
		return dev_err_probe(dev, rproc ? PTR_ERR(rproc) : -EPROBE_DEFER,
				     "ADSP remoteproc is not available\n");

	loader = kzalloc(sizeof(*loader), GFP_KERNEL);
	if (!loader) {
		rproc_put(rproc);
		return -ENOMEM;
	}
	loader->rproc = rproc;
	mutex_init(&loader->lock);
	INIT_DELAYED_WORK(&loader->boot_work, adsp_loader_boot_work);

	ret = kobject_init_and_add(&loader->kobj, &adsp_loader_ktype,
				   kernel_kobj, "boot_adsp");
	if (ret) {
		kobject_put(&loader->kobj);
		return ret;
	}

	platform_set_drvdata(pdev, loader);
	return 0;
}

static void adsp_loader_remove(struct platform_device *pdev)
{
	struct adsp_loader *loader = platform_get_drvdata(pdev);
	int ret;

	kobject_del(&loader->kobj);
	cancel_delayed_work_sync(&loader->boot_work);
	mutex_lock(&loader->lock);
	ret = adsp_loader_unload(loader);
	mutex_unlock(&loader->lock);
	if (ret)
		dev_warn(&pdev->dev, "ADSP shutdown failed: %d\n", ret);
	kobject_put(&loader->kobj);
}

static const struct of_device_id adsp_loader_match[] = {
	{ .compatible = "qcom,adsp-loader" },
	{}
};
MODULE_DEVICE_TABLE(of, adsp_loader_match);

static struct platform_driver adsp_loader_driver = {
	.probe = adsp_loader_probe,
	.remove = adsp_loader_remove,
	.driver = {
		.name = "adsp-loader",
		.of_match_table = adsp_loader_match,
	},
};
module_platform_driver(adsp_loader_driver);

MODULE_DESCRIPTION("Android ADSP boot interface using remoteproc");
MODULE_LICENSE("GPL v2");
