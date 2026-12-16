// SPDX-License-Identifier: GPL-2.0-only
/*
 * AOD and optical fingerprint display controls for OnePlus userspace.
 * The ioctl numbers and panel commands are from the Oplus display driver.
 */

#include <drm/drm_connector.h>
#include <drm/drm_modeset_lock.h>
#include <drm/drm_vblank.h>
#include <linux/compat.h>
#include <linux/kobject.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/msm_drm_notify.h>
#include <linux/of.h>
#include <linux/spinlock.h>
#include <linux/sysfs.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>
#include <soc/oplus/touchpanel_event_notify.h>

#include "dsi_display.h"
#include "sde_crtc.h"

#define PANEL_IOCTL_SET_AOD		_IOW('o', 0x08, unsigned int)
#define PANEL_IOCTL_GET_AOD		_IOWR('o', 0x09, unsigned int)
#define PANEL_IOCTL_SET_DIMLAYER_HBM	_IOW('o', 0x1f, unsigned int)
#define PANEL_IOCTL_SET_FP_PRESS	_IOW('o', 0x29, unsigned int)
#define FOD_PRESS_RETRY_MS		30
#define FOD_PRESS_RETRIES		6
#define FOD_RELEASE_TIMEOUT_MS		40
#define FOD_VBLANK_TIMEOUT_MS		70

static DEFINE_MUTEX(fod_lock);
static struct dsi_display *fod_display;
static struct kobject *fod_kobj;
static bool fod_armed;
static u8 fod_dim_alpha_override;
static unsigned int fod_press_retries;
static void oplus_fod_retry_press(struct work_struct *work);
static void oplus_fod_release_timeout(struct work_struct *work);
static DECLARE_DELAYED_WORK(fod_press_work, oplus_fod_retry_press);
static DECLARE_DELAYED_WORK(fod_release_work, oplus_fod_release_timeout);

static int oplus_aod_set_light_mode(struct dsi_display *display, bool low_light)
{
	struct dsi_panel *panel = display->panel;
	int ret = 0, clock_ret;

	mutex_lock(&panel->panel_lock);
	WRITE_ONCE(panel->aod_low_light, low_light);
	if (!panel->panel_initialized || panel->fingerprint_hbm ||
	    atomic_read(&panel->esd_recovery_pending) ||
	    (panel->power_mode != SDE_MODE_DPMS_LP1 &&
	     panel->power_mode != SDE_MODE_DPMS_LP2))
		goto unlock;

	ret = dsi_display_clk_ctrl(display->dsi_clk_handle,
				   DSI_ALL_CLKS, DSI_CLK_ON);
	if (ret)
		goto unlock;

	ret = dsi_panel_apply_aod_light_mode(panel);
	clock_ret = dsi_display_clk_ctrl(display->dsi_clk_handle,
					 DSI_ALL_CLKS, DSI_CLK_OFF);
	if (!ret)
		ret = clock_ret;

unlock:
	mutex_unlock(&panel->panel_lock);
	return ret;
}

/*
 * Unbind removes the sysfs files and drains their callbacks before freeing
 * the display. The callbacks must run independently of fod_lock, which
 * serializes unbind with the ioctl and registration paths.
 */
static ssize_t aod_light_mode_set_show(struct kobject *kobj,
				       struct kobj_attribute *attr, char *buf)
{
	struct dsi_display *display = READ_ONCE(fod_display);

	if (!display)
		return -ENODEV;

	return sysfs_emit(buf, "%u\n", READ_ONCE(display->panel->aod_low_light));
}

static ssize_t aod_light_mode_set_store(struct kobject *kobj,
					struct kobj_attribute *attr,
					const char *buf, size_t count)
{
	struct dsi_display *display = READ_ONCE(fod_display);
	unsigned int mode;
	int ret;

	if (!display)
		return -ENODEV;

	ret = kstrtouint(buf, 10, &mode);
	if (ret)
		return ret;
	if (mode > 1)
		return -EINVAL;

	ret = oplus_aod_set_light_mode(display, mode);
	return ret ? ret : count;
}

static struct kobj_attribute aod_light_mode_attr = __ATTR_RW(aod_light_mode_set);

static ssize_t dim_alpha_show(struct kobject *kobj,
			      struct kobj_attribute *attr, char *buf)
{
	struct dsi_display *display = READ_ONCE(fod_display);
	u8 alpha = 0;

	if (display && READ_ONCE(display->panel->fingerprint_hbm))
		alpha = oplus_fod_dim_alpha(display,
					  READ_ONCE(display->panel->fingerprint_hbm_aod));

	return sysfs_emit(buf, "%u\n", alpha);
}

static ssize_t dim_alpha_store(struct kobject *kobj,
			       struct kobj_attribute *attr,
			       const char *buf, size_t count)
{
	u8 alpha;
	int ret;

	/* The Oplus interface uses hex, with zero selecting the panel LUT. */
	ret = kstrtou8(buf, 16, &alpha);
	if (ret)
		return ret;

	WRITE_ONCE(fod_dim_alpha_override, alpha);
	return count;
}

static struct kobj_attribute fod_dim_alpha_attr = __ATTR_RW(dim_alpha);

#if IS_REACHABLE(CONFIG_TOUCHPANEL_NOTIFY)
static DEFINE_SPINLOCK(fod_touch_lock);
static struct touchpanel_event fod_touch;

static ssize_t fp_state_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	struct touchpanel_event touch;
	unsigned long flags;

	spin_lock_irqsave(&fod_touch_lock, flags);
	touch = fod_touch;
	spin_unlock_irqrestore(&fod_touch_lock, flags);

	return sysfs_emit(buf, "%d,%d,%d\n", touch.x, touch.y, touch.touch_state);
}

static struct kobj_attribute fod_state_attr = __ATTR_RO(fp_state);

static int oplus_fod_touch_event(struct notifier_block *nb, unsigned long action, void *data)
{
	const struct touchpanel_event *touch = data;
	unsigned long flags;

	if (action != EVENT_ACTION_FOR_FINGPRINT || !touch)
		return NOTIFY_DONE;

	spin_lock_irqsave(&fod_touch_lock, flags);
	fod_touch = *touch;
	spin_unlock_irqrestore(&fod_touch_lock, flags);
	sysfs_notify(fod_kobj, NULL, fod_state_attr.attr.name);
	return NOTIFY_OK;
}

static struct notifier_block fod_touch_notifier = {
	.notifier_call = oplus_fod_touch_event,
};

static int oplus_fod_touch_register(void)
{
	int ret;

	ret = sysfs_create_file(fod_kobj, &fod_state_attr.attr);
	if (ret)
		return ret;

	ret = touchpanel_event_register_notifier(&fod_touch_notifier);
	if (ret)
		sysfs_remove_file(fod_kobj, &fod_state_attr.attr);

	return ret;
}

static void oplus_fod_touch_unregister(void)
{
	touchpanel_event_unregister_notifier(&fod_touch_notifier);
	memset(&fod_touch, 0, sizeof(fod_touch));
}
#else
static inline int oplus_fod_touch_register(void)
{
	return 0;
}

static inline void oplus_fod_touch_unregister(void)
{
}
#endif

static int oplus_fod_set_hbm_locked(struct dsi_display *display, bool enabled)
{
	struct dsi_panel *panel = display->panel;
	int ret, clock_ret;

	lockdep_assert_held(&panel->panel_lock);
	if (panel->fingerprint_hbm == enabled)
		return 0;

	ret = dsi_display_clk_ctrl(display->dsi_clk_handle,
				   DSI_ALL_CLKS, DSI_CLK_ON);
	if (ret)
		return ret;

	ret = dsi_panel_set_fingerprint_hbm(panel, enabled,
			dsi_display_scale_backlight(panel, panel->bl_config.bl_level));
	if (!ret && !enabled && panel->power_mode == SDE_MODE_DPMS_ON)
		ret = dsi_display_set_backlight_locked(display,
						       panel->bl_config.bl_level);
	clock_ret = dsi_display_clk_ctrl(display->dsi_clk_handle,
					 DSI_ALL_CLKS, DSI_CLK_OFF);
	if (clock_ret)
		dev_warn(&display->pdev->dev, "Optical fingerprint clock release: %d\n",
			 clock_ret);

	return ret;
}

static int oplus_fod_set_hbm(struct dsi_display *display, bool enabled)
{
	struct dsi_panel *panel = display->panel;
	int ret;

	mutex_lock(&panel->panel_lock);
	WRITE_ONCE(panel->fingerprint_hbm_release_pending, false);
	ret = oplus_fod_set_hbm_locked(display, enabled);
	mutex_unlock(&panel->panel_lock);

	return ret;
}

static void oplus_fod_notify(bool pressed)
{
	int ready = pressed;
	struct msm_drm_notifier notifier = {
		.id = MSM_DRM_PRIMARY_DISPLAY,
		.data = &ready,
	};

	msm_drm_notifier_call_chain(MSM_DRM_ONSCREENFINGERPRINT_EVENT, &notifier);
}

static bool oplus_fod_uses_session_hbm(const struct dsi_panel *panel)
{
	return panel->bl_config.amb670_curve &&
		READ_ONCE(panel->power_mode) == SDE_MODE_DPMS_ON;
}

bool oplus_fod_session_dim(const struct dsi_display *display)
{
	return display && display == READ_ONCE(fod_display) && READ_ONCE(fod_armed) &&
		oplus_fod_uses_session_hbm(display->panel) &&
		READ_ONCE(display->panel->bl_config.bl_level);
}

bool oplus_fod_hbm_pending(const struct dsi_display *display)
{
	return oplus_fod_session_dim(display) &&
		!READ_ONCE(display->panel->fingerprint_hbm);
}

void oplus_fod_start_session(struct dsi_display *display)
{
	struct dsi_panel *panel;
	int ret;

	if (!oplus_fod_hbm_pending(display))
		return;

	panel = display->panel;
	mutex_lock(&panel->panel_lock);
	if (oplus_fod_hbm_pending(display)) {
		WRITE_ONCE(panel->fingerprint_hbm_release_pending, false);
		ret = oplus_fod_set_hbm_locked(display, true);
		if (ret)
			dev_warn_ratelimited(&display->pdev->dev,
					     "Could not enable fingerprint session HBM: %d\n", ret);
	}
	mutex_unlock(&panel->panel_lock);
}

void oplus_fod_complete_frame(struct dsi_display *display, bool pressed)
{
	if (!display || display != READ_ONCE(fod_display) ||
	    !oplus_fod_uses_session_hbm(display->panel))
		return;

	if (!pressed || (READ_ONCE(fod_armed) &&
			 READ_ONCE(display->panel->fingerprint_hbm)))
		oplus_fod_notify(pressed);
}

void oplus_fod_commit_release(struct dsi_display *display)
{
	struct dsi_panel *panel;
	int ret;

	if (!display || READ_ONCE(fod_display) != display)
		return;

	panel = display->panel;
	if (!READ_ONCE(panel->fingerprint_hbm_release_pending))
		return;

	mutex_lock(&panel->panel_lock);
	if (panel->fingerprint_hbm_release_pending) {
		ret = oplus_fod_set_hbm_locked(display, false);
		if (!ret || !panel->panel_initialized)
			WRITE_ONCE(panel->fingerprint_hbm_release_pending, false);
	}
	mutex_unlock(&panel->panel_lock);
}

static void oplus_fod_release_timeout(struct work_struct *work)
{
	mutex_lock(&fod_lock);
	oplus_fod_commit_release(fod_display);
	mutex_unlock(&fod_lock);
}

static bool oplus_fod_defer_release(struct dsi_display *display, struct drm_crtc *crtc)
{
	struct dsi_panel *panel = display->panel;
	bool pending;

	mutex_lock(&panel->panel_lock);
	pending = panel->fingerprint_hbm_release_pending;
	if (!pending && panel->bl_config.amb670_curve && panel->fingerprint_hbm &&
	    panel->power_mode == SDE_MODE_DPMS_ON &&
	    to_sde_crtc_state(crtc->state)->fod_dim_layer.rect.w) {
		/* Let the first frame without the dim layer end illumination. */
		WRITE_ONCE(panel->fingerprint_hbm_release_pending, true);
		mod_delayed_work(system_wq, &fod_release_work,
				 msecs_to_jiffies(FOD_RELEASE_TIMEOUT_MS));
		pending = true;
	}
	mutex_unlock(&panel->panel_lock);

	return pending;
}

static bool oplus_fod_wait_vblank(struct drm_crtc *crtc)
{
	u64 vblank = drm_crtc_vblank_count(crtc);

	return wait_event_timeout(*drm_crtc_vblank_waitqueue(crtc),
				  drm_crtc_vblank_count(crtc) != vblank,
				  msecs_to_jiffies(FOD_VBLANK_TIMEOUT_MS));
}

static int oplus_fod_set_pressed(struct dsi_display *display, bool pressed)
{
	struct dsi_panel *panel = display->panel;
	struct drm_crtc *crtc;
	int ret;

	drm_modeset_lock_all(display->drm_dev);
	if (!display->drm_conn || !display->drm_conn->state ||
	    !display->drm_conn->state->crtc) {
		ret = pressed ? -EAGAIN : oplus_fod_set_hbm(display, false);
		goto unlock;
	}
	crtc = display->drm_conn->state->crtc;
	if (!pressed) {
		if (oplus_fod_defer_release(display, crtc)) {
			ret = 0;
			goto unlock;
		}
		if (READ_ONCE(panel->fingerprint_hbm) &&
		    READ_ONCE(panel->power_mode) == SDE_MODE_DPMS_ON &&
		    !drm_crtc_vblank_get(crtc)) {
			oplus_fod_wait_vblank(crtc);
			drm_crtc_vblank_put(crtc);
		}
		ret = oplus_fod_set_hbm(display, false);
		goto unlock;
	}

	ret = drm_crtc_vblank_get(crtc);
	if (ret) {
		if (ret == -EINVAL)
			ret = -EAGAIN;
		goto unlock;
	}
	ret = oplus_fod_set_hbm(display, true);
	if (!ret && !oplus_fod_wait_vblank(crtc)) {
		oplus_fod_set_hbm(display, false);
		ret = -ETIMEDOUT;
	}
	drm_crtc_vblank_put(crtc);
unlock:
	drm_modeset_unlock_all(display->drm_dev);
	if (!ret)
		oplus_fod_notify(pressed);
	return ret;
}

static void oplus_fod_retry_press(struct work_struct *work)
{
	int ret;

	mutex_lock(&fod_lock);
	if (!fod_display || !fod_armed || !fod_press_retries)
		goto unlock;

	ret = oplus_fod_set_pressed(fod_display, true);
	if (ret == -EAGAIN && --fod_press_retries) {
		schedule_delayed_work(&fod_press_work, msecs_to_jiffies(FOD_PRESS_RETRY_MS));
	} else {
		fod_press_retries = 0;
		if (ret)
			dev_dbg(&fod_display->pdev->dev, "Optical fingerprint panel readiness: %d\n", ret);
	}

unlock:
	mutex_unlock(&fod_lock);
}

static long oplus_fod_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	unsigned int enable;
	long ret = 0;

	if (cmd != PANEL_IOCTL_GET_AOD && cmd != PANEL_IOCTL_SET_AOD &&
	    cmd != PANEL_IOCTL_SET_DIMLAYER_HBM && cmd != PANEL_IOCTL_SET_FP_PRESS)
		return -ENOTTY;
	if (cmd != PANEL_IOCTL_GET_AOD) {
		if (get_user(enable, (unsigned int __user *)arg))
			return -EFAULT;
		if (enable > 1)
			return -EINVAL;
	}

	mutex_lock(&fod_lock);
	if (!fod_display) {
		ret = -ENODEV;
	} else if (cmd == PANEL_IOCTL_GET_AOD) {
		ret = put_user((unsigned int)READ_ONCE(fod_display->panel->aod_low_light),
			       (unsigned int __user *)arg);
	} else if (cmd == PANEL_IOCTL_SET_AOD) {
		ret = oplus_aod_set_light_mode(fod_display, enable);
	} else if (cmd == PANEL_IOCTL_SET_DIMLAYER_HBM) {
		WRITE_ONCE(fod_armed, enable);
		if (enable) {
			cancel_delayed_work(&fod_release_work);
			mutex_lock(&fod_display->panel->panel_lock);
			WRITE_ONCE(fod_display->panel->fingerprint_hbm_release_pending, false);
			mutex_unlock(&fod_display->panel->panel_lock);
		} else {
			fod_press_retries = 0;
			cancel_delayed_work(&fod_press_work);
			ret = oplus_fod_set_pressed(fod_display, false);
		}
	} else if (fod_armed && oplus_fod_uses_session_hbm(fod_display->panel)) {
		/* The pressed plane signals readiness. The armed session owns HBM. */
		ret = 0;
	} else if (!enable || fod_armed) {
		fod_press_retries = 0;
		cancel_delayed_work(&fod_press_work);
		ret = oplus_fod_set_pressed(fod_display, enable);
		if (enable && ret == -EAGAIN) {
			fod_press_retries = FOD_PRESS_RETRIES;
			schedule_delayed_work(&fod_press_work, msecs_to_jiffies(FOD_PRESS_RETRY_MS));
			ret = 0;
		}
	} else {
		ret = -EAGAIN;
	}
	mutex_unlock(&fod_lock);
	return ret;
}

static const struct file_operations oplus_fod_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = oplus_fod_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
};

static struct miscdevice oplus_fod_device = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "oplus_display",
	.fops = &oplus_fod_fops,
	.mode = 0600,
};

u8 oplus_fod_dim_alpha(const struct dsi_display *display, bool aod)
{
	const struct dsi_panel *panel;
	const __be32 *table;
	u32 brightness, last_level, last_alpha, level, alpha;
	int length, i, mode;

	/* The CRTC locks nest inside fod_lock on the fingerprint ioctl path. */
	if (!display || display != READ_ONCE(fod_display) || !READ_ONCE(fod_armed))
		return 0;

	panel = display->panel;
	if (READ_ONCE(panel->fingerprint_hbm_release_pending))
		return 0;

	mode = READ_ONCE(panel->power_mode);
	if (aod && (mode == SDE_MODE_DPMS_LP1 || mode == SDE_MODE_DPMS_LP2))
		return U8_MAX;

	alpha = READ_ONCE(fod_dim_alpha_override);
	if (alpha)
		return alpha;

	table = of_get_property(display->panel_node, "oplus,dsi-fod-brightness", &length);
	if (!table || length < 2 * sizeof(*table) || length > 128 * sizeof(*table) ||
	    length % (2 * sizeof(*table)))
		return 0;

	brightness = READ_ONCE(panel->bl_config.bl_level);
	last_level = be32_to_cpu(table[0]);
	last_alpha = be32_to_cpu(table[1]);
	if (last_alpha > U8_MAX)
		return 0;
	if (brightness <= last_level)
		return last_alpha;

	for (i = 2; i < length / sizeof(*table); i += 2) {
		level = be32_to_cpu(table[i]);
		alpha = be32_to_cpu(table[i + 1]);
		if (level <= last_level || alpha > U8_MAX || alpha > last_alpha)
			return 0;
		if (brightness <= level)
			return last_alpha - mult_frac((u64)(brightness - last_level),
					last_alpha - alpha, level - last_level);
		last_level = level;
		last_alpha = alpha;
	}

	return last_alpha;
}

int oplus_fod_register(struct dsi_display *display)
{
	int ret = 0;

	if (!display->display_type || strcmp(display->display_type, "primary") ||
	    !of_property_present(display->panel_node, "oplus,dsi-fod-brightness"))
		return 0;

	mutex_lock(&fod_lock);
	if (!fod_display) {
		ret = misc_register(&oplus_fod_device);
		if (!ret) {
			int sysfs_ret, touch_ret;

			WRITE_ONCE(fod_display, display);
			fod_kobj = kobject_create_and_add("oplus_display", kernel_kobj);
			if (!fod_kobj) {
				dev_warn(&display->pdev->dev, "Could not create oplus_display sysfs directory\n");
				goto unlock;
			}

			sysfs_ret = sysfs_create_file(fod_kobj, &aod_light_mode_attr.attr);
			if (sysfs_ret)
				dev_warn(&display->pdev->dev, "Could not register AOD light mode: %d\n",
					 sysfs_ret);
			sysfs_ret = sysfs_create_file(fod_kobj, &fod_dim_alpha_attr.attr);
			if (sysfs_ret)
				dev_warn(&display->pdev->dev, "Could not register fingerprint dim alpha: %d\n",
					 sysfs_ret);
			touch_ret = oplus_fod_touch_register();
			if (touch_ret)
				dev_warn(&display->pdev->dev, "Could not register fp_state: %d\n",
					 touch_ret);
		}
	}
unlock:
	mutex_unlock(&fod_lock);
	return ret;
}

void oplus_fod_unregister(struct dsi_display *display)
{
	mutex_lock(&fod_lock);
	if (fod_display == display) {
		WRITE_ONCE(fod_armed, false);
		WRITE_ONCE(fod_display, NULL);
		fod_press_retries = 0;
		cancel_delayed_work(&fod_press_work);
		cancel_delayed_work(&fod_release_work);
		if (fod_kobj) {
			oplus_fod_touch_unregister();
			kobject_del(fod_kobj);
			kobject_put(fod_kobj);
			fod_kobj = NULL;
		}
		WRITE_ONCE(fod_dim_alpha_override, 0);
		misc_deregister(&oplus_fod_device);
	}
	mutex_unlock(&fod_lock);
}
