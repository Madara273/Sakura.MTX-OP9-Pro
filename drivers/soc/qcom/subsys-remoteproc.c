// SPDX-License-Identifier: GPL-2.0-only
/*
 * Legacy Qualcomm peripheral-manager ABI backed by remoteproc.
 * Based on the subsystem voting interface in the OnePlus 5.4 kernel and the A73 port.
 */
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/remoteproc.h>
#include <linux/remoteproc/qcom_rproc.h>
#include <linux/slab.h>
#include <linux/sysfs.h>
#include <trace/hooks/remoteproc.h>

#define SUBSYS_MINORS 32

enum subsys_state {
	SUBSYS_OFFLINE,
	SUBSYS_ONLINE,
	SUBSYS_OFFLINING,
};

static const char * const subsys_states[] = {
	[SUBSYS_OFFLINE] = "OFFLINE",
	[SUBSYS_ONLINE] = "ONLINE",
	[SUBSYS_OFFLINING] = "OFFLINING",
};

struct subsys_remoteproc {
	struct device dev;
	struct cdev cdev;
	struct mutex lock;
	struct rproc *rproc;
	const char *name;
	dev_t devt;
	bool removed;
	enum subsys_state state;
	struct notifier_block notifier;
	void *notifier_handle;
};

static dev_t subsys_base;
static const struct class subsys_class = { .name = "subsys" };
static const struct bus_type subsys_bus = { .name = "msm_subsys" };

static struct subsys_remoteproc *to_subsys(struct device *dev)
{
	return container_of(dev, struct subsys_remoteproc, dev);
}

static ssize_t name_show(struct device *dev, struct device_attribute *attr,
			 char *buf)
{
	return sysfs_emit(buf, "%s\n", to_subsys(dev)->name);
}
static DEVICE_ATTR_RO(name);

static ssize_t state_show(struct device *dev, struct device_attribute *attr,
			  char *buf)
{
	return sysfs_emit(buf, "%s\n",
			  subsys_states[READ_ONCE(to_subsys(dev)->state)]);
}
static DEVICE_ATTR_RO(state);

static ssize_t crash_count_show(struct device *dev, struct device_attribute *attr,
				char *buf)
{
	return sysfs_emit(buf, "%u\n", READ_ONCE(to_subsys(dev)->rproc->crash_cnt));
}
static DEVICE_ATTR_RO(crash_count);

static ssize_t firmware_name_show(struct device *dev,
				  struct device_attribute *attr, char *buf)
{
	struct rproc *rproc = to_subsys(dev)->rproc;
	const char *name, *suffix;

	guard(mutex)(&rproc->lock);
	name = kbasename(rproc->firmware);
	suffix = strrchr(name, '.');
	if (suffix)
		return sysfs_emit(buf, "%.*s\n", (int)(suffix - name), name);
	return sysfs_emit(buf, "%s\n", name);
}
static DEVICE_ATTR_RO(firmware_name);

static ssize_t restart_level_show(struct device *dev,
				  struct device_attribute *attr, char *buf)
{
	struct rproc *rproc = to_subsys(dev)->rproc;

	return sysfs_emit(buf, "%s\n",
			  READ_ONCE(rproc->recovery_disabled) ? "SYSTEM" : "RELATED");
}

static ssize_t restart_level_store(struct device *dev,
				   struct device_attribute *attr,
				   const char *buf, size_t count)
{
	struct rproc *rproc = to_subsys(dev)->rproc;
	bool disabled = sysfs_streq(buf, "SYSTEM");

	if (!disabled && !sysfs_streq(buf, "RELATED"))
		return -EINVAL;

	guard(mutex)(&rproc->lock);
	rproc->recovery_disabled = disabled;
	trace_android_vh_rproc_recovery_set(rproc);
	return count;
}
static DEVICE_ATTR_RW(restart_level);

static struct attribute *subsys_attrs[] = {
	&dev_attr_name.attr,
	&dev_attr_state.attr,
	&dev_attr_crash_count.attr,
	&dev_attr_firmware_name.attr,
	&dev_attr_restart_level.attr,
	NULL
};
ATTRIBUTE_GROUPS(subsys);

static int subsys_ssr_event(struct notifier_block *block, unsigned long event,
			    void *data)
{
	struct subsys_remoteproc *subsys =
		container_of(block, struct subsys_remoteproc, notifier);
	enum subsys_state state;

	switch (event) {
	case QCOM_SSR_AFTER_POWERUP:
		state = SUBSYS_ONLINE;
		break;
	case QCOM_SSR_BEFORE_SHUTDOWN:
		state = SUBSYS_OFFLINING;
		break;
	case QCOM_SSR_AFTER_SHUTDOWN:
		state = SUBSYS_OFFLINE;
		break;
	default:
		return NOTIFY_DONE;
	}

	WRITE_ONCE(subsys->state, state);
	sysfs_notify(&subsys->dev.kobj, NULL, "state");
	return NOTIFY_OK;
}

static int subsys_open(struct inode *inode, struct file *file)
{
	struct subsys_remoteproc *subsys =
		container_of(inode->i_cdev, struct subsys_remoteproc, cdev);
	int ret;

	guard(mutex)(&subsys->lock);
	if (subsys->removed)
		return -ENODEV;

	ret = rproc_boot(subsys->rproc);
	if (ret)
		return ret;

	get_device(&subsys->dev);
	file->private_data = subsys;
	return 0;
}

static int subsys_close(struct inode *inode, struct file *file)
{
	struct subsys_remoteproc *subsys = file->private_data;
	int ret;

	ret = rproc_shutdown(subsys->rproc);
	if (ret)
		dev_warn(&subsys->dev, "Failed to release remoteproc vote: %d\n", ret);
	put_device(&subsys->dev);
	return 0;
}

static const struct file_operations subsys_fops = {
	.owner = THIS_MODULE,
	.open = subsys_open,
	.release = subsys_close,
	.llseek = noop_llseek,
};

static void subsys_device_release(struct device *dev)
{
	struct subsys_remoteproc *subsys = to_subsys(dev);

	rproc_put(subsys->rproc);
	kfree(subsys);
}

static int subsys_remoteproc_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct subsys_remoteproc *subsys;
	struct device_node *target;
	struct device *character_device;
	const char *name, *ssr_name;
	struct rproc *rproc;
	u32 index;
	int ret;

	ret = of_property_read_string(dev->of_node, "qcom,subsys-name", &name);
	if (ret)
		return ret;
	ret = of_property_read_string(dev->of_node, "qcom,ssr-name", &ssr_name);
	if (ret)
		return ret;
	ret = of_property_read_u32(dev->of_node, "qcom,subsys-index", &index);
	if (ret || index >= SUBSYS_MINORS)
		return -EINVAL;

	target = of_parse_phandle(dev->of_node, "qcom,rproc-handle", 0);
	if (!target)
		return -EINVAL;
	rproc = rproc_get_by_phandle(target->phandle);
	of_node_put(target);
	if (IS_ERR_OR_NULL(rproc))
		return rproc ? PTR_ERR(rproc) : -EPROBE_DEFER;

	subsys = kzalloc(sizeof(*subsys), GFP_KERNEL);
	if (!subsys) {
		rproc_put(rproc);
		return -ENOMEM;
	}

	mutex_init(&subsys->lock);
	subsys->rproc = rproc;
	subsys->name = name;
	subsys->devt = MKDEV(MAJOR(subsys_base), MINOR(subsys_base) + index);
	subsys->state = READ_ONCE(rproc->state) == RPROC_RUNNING ?
			SUBSYS_ONLINE : SUBSYS_OFFLINE;
	subsys->notifier.notifier_call = subsys_ssr_event;

	device_initialize(&subsys->dev);
	subsys->dev.parent = dev;
	subsys->dev.bus = &subsys_bus;
	subsys->dev.groups = subsys_groups;
	subsys->dev.release = subsys_device_release;
	ret = dev_set_name(&subsys->dev, "subsys%u", index);
	if (ret)
		goto put_device;
	ret = device_add(&subsys->dev);
	if (ret)
		goto put_device;

	subsys->notifier_handle = qcom_register_ssr_notifier(ssr_name,
							     &subsys->notifier);
	if (IS_ERR(subsys->notifier_handle)) {
		ret = PTR_ERR(subsys->notifier_handle);
		goto delete_device;
	}

	cdev_init(&subsys->cdev, &subsys_fops);
	subsys->cdev.owner = THIS_MODULE;
	cdev_set_parent(&subsys->cdev, &subsys->dev.kobj);
	ret = cdev_add(&subsys->cdev, subsys->devt, 1);
	if (ret)
		goto remove_notifier;

	character_device = device_create(&subsys_class, &subsys->dev,
					 subsys->devt, NULL, "subsys_%s", name);
	if (IS_ERR(character_device)) {
		ret = PTR_ERR(character_device);
		goto delete_cdev;
	}

	platform_set_drvdata(pdev, subsys);
	return 0;

delete_cdev:
	mutex_lock(&subsys->lock);
	subsys->removed = true;
	mutex_unlock(&subsys->lock);
	cdev_del(&subsys->cdev);
remove_notifier:
	qcom_unregister_ssr_notifier(subsys->notifier_handle, &subsys->notifier);
delete_device:
	device_del(&subsys->dev);
put_device:
	put_device(&subsys->dev);
	return ret;
}

static void subsys_remoteproc_remove(struct platform_device *pdev)
{
	struct subsys_remoteproc *subsys = platform_get_drvdata(pdev);

	mutex_lock(&subsys->lock);
	subsys->removed = true;
	mutex_unlock(&subsys->lock);

	device_destroy(&subsys_class, subsys->devt);
	cdev_del(&subsys->cdev);
	qcom_unregister_ssr_notifier(subsys->notifier_handle, &subsys->notifier);
	device_unregister(&subsys->dev);
}

static const struct of_device_id subsys_remoteproc_of_match[] = {
	{ .compatible = "qcom,subsys-remoteproc" },
	{}
};
MODULE_DEVICE_TABLE(of, subsys_remoteproc_of_match);

static struct platform_driver subsys_remoteproc_driver = {
	.probe = subsys_remoteproc_probe,
	.remove = subsys_remoteproc_remove,
	.driver = {
		.name = "subsys-remoteproc",
		.of_match_table = subsys_remoteproc_of_match,
	},
};

static int __init subsys_remoteproc_init(void)
{
	int ret;

	ret = bus_register(&subsys_bus);
	if (ret)
		return ret;
	ret = class_register(&subsys_class);
	if (ret)
		goto unregister_bus;
	ret = alloc_chrdev_region(&subsys_base, 0, SUBSYS_MINORS, "subsys");
	if (ret)
		goto unregister_class;
	ret = platform_driver_register(&subsys_remoteproc_driver);
	if (!ret)
		return 0;
	unregister_chrdev_region(subsys_base, SUBSYS_MINORS);
unregister_class:
	class_unregister(&subsys_class);
unregister_bus:
	bus_unregister(&subsys_bus);
	return ret;
}
module_init(subsys_remoteproc_init);

static void __exit subsys_remoteproc_exit(void)
{
	platform_driver_unregister(&subsys_remoteproc_driver);
	unregister_chrdev_region(subsys_base, SUBSYS_MINORS);
	class_unregister(&subsys_class);
	bus_unregister(&subsys_bus);
}
module_exit(subsys_remoteproc_exit);

MODULE_DESCRIPTION("Qualcomm legacy subsystem control over remoteproc");
MODULE_LICENSE("GPL");
