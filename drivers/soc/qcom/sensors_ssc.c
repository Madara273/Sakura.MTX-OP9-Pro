// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2012-2019, The Linux Foundation. All rights reserved.
 * Android SSC interface adapted from the downstream sensors-ssc driver.
 */

#include <clocksource/arm_arch_timer.h>
#include <linux/cdev.h>
#include <linux/compat.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/jiffies.h>
#include <linux/kobject.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regulator/consumer.h>
#include <linux/remoteproc.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>
#include <uapi/linux/msm_dsps.h>

#define SSC_NAME "sensors"
#define SSC_RETRIES 10
#define SSC_SLOW_COUNTER_HZ 32768U

struct ssc_sensors {
	struct kobject kobj;
	struct rproc *slpi;
	struct mutex lock;
	struct delayed_work load_work;
	struct class *class;
	struct cdev *cdev;
	dev_t devt;
	unsigned int attempts;
	bool booted;
};

static long ssc_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	u64 ticks;

	switch (cmd) {
	case DSPS_IOCTL_READ_SLOW_TIMER:
#ifdef CONFIG_COMPAT
	case _IOR(DSPS_IOCTL_MAGIC, 3, compat_uptr_t):
#endif
		ticks = mul_u64_u32_div(arch_timer_read_counter(),
				       SSC_SLOW_COUNTER_HZ, arch_timer_get_rate());
		return put_user((u32)ticks, (u32 __user *)arg);
	default:
		return -EINVAL;
	}
}

#ifdef CONFIG_COMPAT
static long ssc_compat_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	return ssc_ioctl(file, cmd, (unsigned long)compat_ptr(arg));
}
#endif

static const struct file_operations ssc_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = ssc_ioctl,
#ifdef CONFIG_COMPAT
	.compat_ioctl = ssc_compat_ioctl,
#endif
};

static void ssc_load(struct work_struct *work)
{
	struct ssc_sensors *ssc = container_of(to_delayed_work(work),
					     struct ssc_sensors, load_work);
	int ret;

	mutex_lock(&ssc->lock);
	if (!ssc->attempts)
		goto unlock;

	ssc->attempts--;
	ret = rproc_boot(ssc->slpi);
	if (!ret)
		ssc->booted = true;

	if (ret == -ENOENT && ssc->attempts) {
		mod_delayed_work(system_wq, &ssc->load_work, msecs_to_jiffies(1000));
	} else {
		ssc->attempts = 0;
		if (ret)
			dev_err(&ssc->slpi->dev, "SLPI boot failed: %d\n", ret);
	}
unlock:
	mutex_unlock(&ssc->lock);
}

static int ssc_unload(struct ssc_sensors *ssc)
{
	int ret;

	lockdep_assert_held(&ssc->lock);
	ssc->attempts = 0;
	cancel_delayed_work(&ssc->load_work);
	if (!ssc->booted)
		return 0;

	ret = rproc_shutdown(ssc->slpi);
	if (!ret)
		ssc->booted = false;
	return ret;
}

static ssize_t ssc_boot_store(struct kobject *kobj, struct kobj_attribute *attr,
			      const char *buf, size_t count)
{
	struct ssc_sensors *ssc = container_of(kobj, struct ssc_sensors, kobj);
	int command, ret;

	ret = kstrtoint(buf, 10, &command);
	if (ret)
		return ret;

	mutex_lock(&ssc->lock);
	if (command == 0) {
		ret = ssc_unload(ssc);
	} else if (command == 1 && !ssc->booted && !ssc->attempts) {
		ssc->attempts = SSC_RETRIES;
		mod_delayed_work(system_wq, &ssc->load_work, 0);
	}
	mutex_unlock(&ssc->lock);
	if (ret)
		return ret;

	return count;
}

static ssize_t ssc_ssr_store(struct kobject *kobj, struct kobj_attribute *attr,
			     const char *buf, size_t count)
{
	struct ssc_sensors *ssc = container_of(kobj, struct ssc_sensors, kobj);
	int command, ret;

	ret = kstrtoint(buf, 10, &command);
	if (ret || command != 1)
		return -EINVAL;

	mutex_lock(&ssc->lock);
	if (ssc->booted)
		rproc_report_crash(ssc->slpi, RPROC_FATAL_ERROR);
	else
		ret = -EINVAL;
	mutex_unlock(&ssc->lock);
	if (ret)
		return ret;

	return count;
}

static struct kobj_attribute ssc_boot_attr = __ATTR(boot, 0220, NULL, ssc_boot_store);
static struct kobj_attribute ssc_ssr_attr = __ATTR(ssr, 0220, NULL, ssc_ssr_store);

static struct attribute *ssc_attrs[] = {
	&ssc_boot_attr.attr,
	&ssc_ssr_attr.attr,
	NULL,
};
ATTRIBUTE_GROUPS(ssc);

static void ssc_release(struct kobject *kobj)
{
	struct ssc_sensors *ssc = container_of(kobj, struct ssc_sensors, kobj);

	rproc_put(ssc->slpi);
	kfree(ssc);
}

static const struct kobj_type ssc_ktype = {
	.release = ssc_release,
	.sysfs_ops = &kobj_sysfs_ops,
	.default_groups = ssc_groups,
};

static void ssc_disable_regulator(void *data)
{
	regulator_disable(data);
}

static int ssc_enable_supply(struct device *dev, const char *name, int min, int max)
{
	struct regulator *rail = devm_regulator_get(dev, name);
	int ret;

	if (IS_ERR(rail))
		return dev_err_probe(dev, PTR_ERR(rail), "Missing %s supply\n", name);

	ret = regulator_set_voltage(rail, min, max);
	if (ret)
		return dev_err_probe(dev, ret, "Cannot set %s voltage\n", name);

	ret = regulator_enable(rail);
	if (ret)
		return dev_err_probe(dev, ret, "Cannot enable %s\n", name);

	return devm_add_action_or_reset(dev, ssc_disable_regulator, rail);
}

static int ssc_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *node;
	struct device *ssc_dev;
	struct ssc_sensors *ssc;
	struct rproc *slpi;
	int ret;

	node = of_parse_phandle(dev->of_node, "qcom,rproc-handle", 0);
	if (!node)
		return dev_err_probe(dev, -EINVAL, "Missing SLPI remoteproc handle\n");

	slpi = rproc_get_by_phandle(node->phandle);
	of_node_put(node);
	if (!slpi)
		return dev_err_probe(dev, -EPROBE_DEFER, "Waiting for SLPI remoteproc\n");

	ssc = kzalloc(sizeof(*ssc), GFP_KERNEL);
	if (!ssc) {
		rproc_put(slpi);
		return -ENOMEM;
	}

	ssc->slpi = slpi;
	mutex_init(&ssc->lock);
	INIT_DELAYED_WORK(&ssc->load_work, ssc_load);
	kobject_init(&ssc->kobj, &ssc_ktype);

	ret = ssc_enable_supply(dev, "vdd", 2800000, 3304000);
	if (ret)
		goto put_kobj;

	msleep(10);
	ret = ssc_enable_supply(dev, "vddio", 1800000, 1952000);
	if (ret)
		goto put_kobj;

	ssc->class = class_create("ssc");
	if (IS_ERR(ssc->class)) {
		ret = PTR_ERR(ssc->class);
		goto put_kobj;
	}

	ret = alloc_chrdev_region(&ssc->devt, 0, 1, SSC_NAME);
	if (ret)
		goto destroy_class;

	ssc->cdev = cdev_alloc();
	if (!ssc->cdev) {
		ret = -ENOMEM;
		goto unregister_region;
	}
	ssc->cdev->owner = THIS_MODULE;
	ssc->cdev->ops = &ssc_fops;
	ret = cdev_add(ssc->cdev, ssc->devt, 1);
	if (ret) {
		kobject_put(&ssc->cdev->kobj);
		goto unregister_region;
	}

	ssc_dev = device_create(ssc->class, NULL, ssc->devt, NULL, SSC_NAME);
	if (IS_ERR(ssc_dev)) {
		ret = PTR_ERR(ssc_dev);
		goto del_cdev;
	}

	ret = kobject_add(&ssc->kobj, kernel_kobj, "boot_slpi");
	if (ret)
		goto destroy_device;

	platform_set_drvdata(pdev, ssc);
	return 0;

destroy_device:
	device_destroy(ssc->class, ssc->devt);
del_cdev:
	cdev_del(ssc->cdev);
unregister_region:
	unregister_chrdev_region(ssc->devt, 1);
destroy_class:
	class_destroy(ssc->class);
put_kobj:
	kobject_put(&ssc->kobj);
	return ret;
}

static void ssc_remove(struct platform_device *pdev)
{
	struct ssc_sensors *ssc = platform_get_drvdata(pdev);
	int ret;

	kobject_del(&ssc->kobj);
	cancel_delayed_work_sync(&ssc->load_work);
	mutex_lock(&ssc->lock);
	ret = ssc_unload(ssc);
	mutex_unlock(&ssc->lock);
	if (ret)
		dev_warn(&pdev->dev, "SLPI shutdown failed: %d\n", ret);

	device_destroy(ssc->class, ssc->devt);
	cdev_del(ssc->cdev);
	unregister_chrdev_region(ssc->devt, 1);
	class_destroy(ssc->class);
	kobject_put(&ssc->kobj);
}

static const struct of_device_id ssc_match[] = {
	{ .compatible = "qcom,msm-ssc-sensors" },
	{}
};
MODULE_DEVICE_TABLE(of, ssc_match);

static struct platform_driver ssc_driver = {
	.probe = ssc_probe,
	.remove = ssc_remove,
	.driver = {
		.name = "sensors-ssc",
		.of_match_table = ssc_match,
	},
};
module_platform_driver(ssc_driver);

MODULE_DESCRIPTION("Qualcomm SSC Android SLPI and timestamp interface");
MODULE_LICENSE("GPL");
