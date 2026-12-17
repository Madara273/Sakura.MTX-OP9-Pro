/*
 * Copyright (c) 2013-2021 The Linux Foundation. All rights reserved.
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 *
 * Permission to use, copy, modify, and/or distribute this software for
 * any purpose with or without fee is hereby granted, provided that the
 * above copyright notice and this permission notice appear in all
 * copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL
 * WARRANTIES WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED
 * WARRANTIES OF MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE
 * AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL
 * DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR
 * PROFITS, WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER
 * TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION WITH THE USE OR
 * PERFORMANCE OF THIS SOFTWARE.
 */

/**
 *  DOC:    wma_data.c
 *  This file contains tx/rx and data path related functions.
 */

/* Header files */

#include "wma.h"
#include "enet.h"
#include "wma_api.h"
#include "cds_api.h"
#include "wmi_unified_api.h"
#include "wlan_qct_sys.h"
#include "wni_api.h"
#include "ani_global.h"
#include "wmi_unified.h"
#include "wni_cfg.h"
#include <cdp_txrx_tx_throttle.h>
#if defined(CONFIG_HL_SUPPORT)
#include "wlan_tgt_def_config_hl.h"
#else
#include "wlan_tgt_def_config.h"
#endif
#include "qdf_nbuf.h"
#include "qdf_types.h"
#include "qdf_mem.h"
#include "qdf_util.h"

#include "wma_types.h"
#include "lim_api.h"
#include "lim_session_utils.h"

#include "cds_utils.h"

#if !defined(REMOVE_PKT_LOG)
#include "pktlog_ac.h"
#endif /* REMOVE_PKT_LOG */

#include "dbglog_host.h"
#include "csr_api.h"
#include "ol_fw.h"

#include "wma_internal.h"
#include "cdp_txrx_flow_ctrl_legacy.h"
#include "cdp_txrx_cmn.h"
#include "cdp_txrx_ctrl.h"
#include "cdp_txrx_misc.h"
#include <cdp_txrx_peer_ops.h>
#include <cdp_txrx_cfg.h>
#include "cdp_txrx_stats.h"
#include <cdp_txrx_misc.h>
#include <cdp_txrx_mon.h>
#include "wlan_mgmt_txrx_utils_api.h"
#include "wlan_objmgr_psoc_obj.h"
#include "wlan_objmgr_pdev_obj.h"
#include "wlan_objmgr_vdev_obj.h"
#include "wlan_objmgr_peer_obj.h"
#include <cdp_txrx_handle.h>
#include "cfg_ucfg_api.h"
#include "wlan_policy_mgr_ucfg.h"
#include <wlan_pmo_ucfg_api.h>
#include "wlan_lmac_if_api.h"
#include <wlan_cp_stats_mc_ucfg_api.h>
#include <wlan_crypto_global_api.h>
#include <wlan_mlme_main.h>
#include <wlan_cm_api.h>
#include "wlan_pkt_capture_ucfg_api.h"
#include "wma_eht.h"

#ifdef FEATURE_FRAME_INJECTION_SUPPORT
#include <linux/atomic.h>
#include <linux/completion.h>
#include <linux/module.h>
#include <linux/jiffies.h>
#include <linux/moduleparam.h>
#include <linux/mutex.h>
#include <linux/wait.h>
#include <linux/workqueue.h>
#include <linux/ieee80211.h>
#include <linux/unaligned.h>
#include <cdp_txrx_injection.h>
#include <wlan_cmn.h>
#include "wlan_cm_ucfg_api.h"
#include "wlan_reg_services_api.h"
#include "wlan_vdev_mlme_api.h"
#include "wlan_vdev_mgr_tgt_if_tx_api.h"
#include "wlan_mlme_api.h"
#include "wlan_osif_priv.h"
#include "sme_api.h"
#include "init_deinit_lmac.h"
#include "target_if.h"
#include "target_type.h"
#include <../../core/src/vdev_mgr_ops.h>

#define WMA_INJECTION_DESC_BASE 0xf000
#define WMA_INJECTION_DESC_MASK 0x0fff
#define WMA_INJECTION_SLOT_COUNT 256
#define WMA_INJECTION_INFLIGHT_LIMIT 1
#define WMA_INJECTION_DP_INFLIGHT_DEFAULT 4
#define WMA_INJECTION_DP_INFLIGHT_MAX 32
#define WMA_INJECTION_QUEUE_LIMIT 256
#define WMA_INJECTION_TIMEOUT (2 * HZ)
#define WMA_INJECTION_RETRY_DELAY msecs_to_jiffies(20)
#define WMA_INJECTION_VDEV_RSP_TIMEOUT HZ
#define WMA_INJECTION_CHANNEL_HOLD msecs_to_jiffies(500)
#define WMA_INJECTION_HELPER_IDLE msecs_to_jiffies(500)

static unsigned int wma_injection_dp_inflight_limit =
	WMA_INJECTION_DP_INFLIGHT_DEFAULT;
module_param_named(injection_dp_inflight_limit,
		   wma_injection_dp_inflight_limit, uint, 0644);
MODULE_PARM_DESC(injection_dp_inflight_limit,
		 "Maximum direct-DP frames awaiting completion (1-32)");

struct wma_injection_slot {
	qdf_nbuf_t nbuf;
	struct cdp_tx_injection_params params;
	uint64_t generation;
	uint8_t monitor_vdev_id;
	uint16_t desc_id;
	unsigned long submitted;
	int32_t completion_status;
	bool direct_dp;
	bool timeout_reported;
};

/* WMA owns skb->cb while queued; reset it before handing the skb to QDF/DP. */
struct wma_injection_cb {
	uint64_t generation;
	unsigned long queued_at;
	struct cdp_tx_injection_params params;
	uint8_t monitor_vdev_id;
};

static atomic64_t injection_accepted = ATOMIC64_INIT(0);
static atomic64_t injection_submitted = ATOMIC64_INIT(0);
static atomic64_t injection_eapol_submitted = ATOMIC64_INIT(0);
static atomic64_t injection_data_submitted = ATOMIC64_INIT(0);
static atomic64_t injection_control_submitted = ATOMIC64_INIT(0);
static atomic64_t injection_send_failed = ATOMIC64_INIT(0);
static atomic64_t injection_completed = ATOMIC64_INIT(0);
static atomic64_t injection_completion_failed = ATOMIC64_INIT(0);
static atomic64_t injection_transmitted_noack = ATOMIC64_INIT(0);
static atomic64_t injection_completion_unknown = ATOMIC64_INIT(0);
static atomic64_t injection_timed_out = ATOMIC64_INIT(0);
static atomic64_t injection_retried = ATOMIC64_INIT(0);


struct wma_injection_helper {
	/* Private native owner; none of these fields changes an exported ABI. */
	struct wlan_objmgr_vdev *vdev;
	struct vdev_start_params start;
	struct reg_tpc_power_info power;
	struct wlan_objmgr_vdev *power_owner;
	uint64_t power_revision;
	uint8_t power_owner_id;
	bool power_programmed;
	struct completion start_done;
	struct completion stop_done;
	struct completion delete_done;
	uint64_t generation;
	QDF_STATUS create_status;
	QDF_STATUS start_status;
	QDF_STATUS stop_status;
	QDF_STATUS delete_status;
	uint8_t expected_mac_id;
	bool native;
	bool raw_owned;
	/* Identity only; late responses must not dereference a retired WMA handle. */
	struct wlan_objmgr_psoc *raw_psoc;
	bool peer_delete_requested;
	bool start_requested;
	bool stop_requested;
	bool delete_requested;
	bool delete_sent;
	bool delete_confirmed;
	bool rx_bound;
	bool created;
	bool wmi_created;
	bool wmi_started;
	bool wmi_up;
	bool fw_peer_created;
	bool dp_attached;
	bool dp_peer_attached;
	bool dp_peer_torn_down;
	bool flow_pool_mapped;
	uint8_t vdev_id;
	uint8_t monitor_vdev_id;
	uint16_t peer_id;
	uint32_t chanfreq;
	uint8_t interface_mac[QDF_MAC_ADDR_SIZE];
	uint8_t mac_addr[QDF_MAC_ADDR_SIZE];
	uint8_t peer_addr[QDF_MAC_ADDR_SIZE];
};

static struct {
	spinlock_t lock;
	struct mutex helper_lock;
	struct mutex lifecycle_lock;
	qdf_nbuf_queue_t pending;
	struct work_struct work;
	struct delayed_work retry_work;
	struct delayed_work reaper;
	wait_queue_head_t refill_wait;
	wait_queue_head_t idle_wait;
	wait_queue_head_t peer_map_wait;
	struct wma_injection_slot slots[WMA_INJECTION_SLOT_COUNT];
	struct wma_injection_helper helper;
	atomic_t refill_busy;
	tp_wma_handle wma;
	uint16_t next_desc;
	uint16_t in_flight;
	bool active;
	bool paused;
	bool channel_change_paused;
	uint8_t channel_hold_vdev_id;
	uint32_t channel_hold_freq;
	unsigned long channel_hold_until;
	unsigned long last_tx;
	/* Fresh context or a completed stop, never a timeout/retune shortcut. */
	bool coex_resume_ready;
} wma_injection_ctx;

static int wma_injection_stats_get(char *buffer, const struct kernel_param *kp)
{
	return scnprintf(buffer, PAGE_SIZE,
		"accepted=%lld submitted=%lld data=%lld eapol=%lld control=%lld send_failed=%lld completed=%lld completion_failed=%lld transmitted_noack=%lld completion_unknown=%lld timed_out=%lld retried=%lld active=%u paused=%u resume_ready=%u channel_paused=%u pending=%u in_flight=%u refill=%d helper=%u started=%u up=%u\n",
		atomic64_read(&injection_accepted),
		atomic64_read(&injection_submitted),
		atomic64_read(&injection_data_submitted),
		atomic64_read(&injection_eapol_submitted),
		atomic64_read(&injection_control_submitted),
		atomic64_read(&injection_send_failed),
		atomic64_read(&injection_completed),
		atomic64_read(&injection_completion_failed),
		atomic64_read(&injection_transmitted_noack),
		atomic64_read(&injection_completion_unknown),
		atomic64_read(&injection_timed_out),
		atomic64_read(&injection_retried),
		READ_ONCE(wma_injection_ctx.active),
		READ_ONCE(wma_injection_ctx.paused),
		READ_ONCE(wma_injection_ctx.coex_resume_ready),
		READ_ONCE(wma_injection_ctx.channel_change_paused),
		qdf_nbuf_queue_len(&wma_injection_ctx.pending),
		READ_ONCE(wma_injection_ctx.in_flight),
		atomic_read(&wma_injection_ctx.refill_busy),
		READ_ONCE(wma_injection_ctx.helper.created),
		READ_ONCE(wma_injection_ctx.helper.wmi_started),
		READ_ONCE(wma_injection_ctx.helper.wmi_up));
}

static const struct kernel_param_ops wma_injection_stats_ops = {
	.get = wma_injection_stats_get,
};
module_param_cb(injection_stats, &wma_injection_stats_ops, NULL, 0444);
MODULE_PARM_DESC(injection_stats, "Monitor TX counters; submitted is not an RF receipt");

struct wma_injection_power_entry {
	/* Identity only; every dereference uses the caller's live vdev reference. */
	struct wlan_objmgr_vdev *owner;
	struct reg_tpc_power_info power;
	struct wlan_channel channel;
	uint64_t revision;
	uint64_t ticket;
	unsigned int pending;
	bool valid;
	bool conflict;
	bool overridden;
};

/* Permanent lock: regulatory callbacks can precede WMA injection init. */
static DEFINE_SPINLOCK(wma_injection_power_lock);
static struct wma_injection_power_state {
	struct wlan_objmgr_psoc *psoc;
	uint64_t serial;
	uint64_t epoch;
	unsigned int reg_updates;
	struct wma_injection_power_entry entry[WLAN_UMAC_PSOC_MAX_VDEVS];
} wma_injection_power;

static void wma_injection_power_init(struct wlan_objmgr_psoc *psoc)
{
	unsigned long flags;

	spin_lock_irqsave(&wma_injection_power_lock, flags);
	qdf_mem_zero(wma_injection_power.entry,
		     sizeof(wma_injection_power.entry));
	wma_injection_power.psoc = psoc;
	wma_injection_power.reg_updates = 0;
	/* Never reuse a pre-reset send ticket, even when a psoc address repeats. */
	wma_injection_power.epoch = ++wma_injection_power.serial;
	spin_unlock_irqrestore(&wma_injection_power_lock, flags);
}

static void
wma_injection_power_invalidate(struct wma_injection_power_entry *entry)
{
	entry->valid = false;
	entry->revision = ++wma_injection_power.serial;
	if (entry->pending)
		entry->conflict = true;
}

void wma_injection_power_set_owner(struct wlan_objmgr_vdev *vdev, bool attached)
{
	struct wlan_objmgr_psoc *psoc = wlan_vdev_get_psoc(vdev);
	uint8_t id = wlan_vdev_get_id(vdev);
	struct wma_injection_power_entry *entry;
	unsigned long flags;

	if (id >= WLAN_UMAC_PSOC_MAX_VDEVS)
		return;
	spin_lock_irqsave(&wma_injection_power_lock, flags);
	if (wma_injection_power.psoc == psoc) {
		entry = &wma_injection_power.entry[id];
		if (entry->owner)
			wlan_mlme_sta_mon_power_changed(psoc, id);
		wma_injection_power_invalidate(entry);
		entry->owner = attached &&
			(wlan_vdev_mlme_get_opmode(vdev) == QDF_STA_MODE ||
			 wlan_vdev_mlme_get_opmode(vdev) == QDF_MONITOR_MODE ||
			 (wlan_vdev_mlme_get_opmode(vdev) == QDF_SAP_MODE &&
			  !wlan_vdev_is_injection_helper(vdev))) ?
			vdev : NULL;
		entry->overridden = false;
	}
	spin_unlock_irqrestore(&wma_injection_power_lock, flags);
}

void wma_injection_power_reset(struct wlan_objmgr_vdev *vdev)
{
	struct wlan_objmgr_psoc *psoc = wlan_vdev_get_psoc(vdev);
	uint8_t id = wlan_vdev_get_id(vdev);
	struct wma_injection_power_entry *entry;
	unsigned long flags;

	if (id >= WLAN_UMAC_PSOC_MAX_VDEVS)
		return;
	spin_lock_irqsave(&wma_injection_power_lock, flags);
	entry = &wma_injection_power.entry[id];
	if (wma_injection_power.psoc == psoc && entry->owner == vdev) {
		wma_injection_power_invalidate(entry);
		wlan_mlme_sta_mon_power_changed(psoc, id);
	}
	spin_unlock_irqrestore(&wma_injection_power_lock, flags);
}

void wma_injection_power_override(uint8_t id)
{
	struct wma_injection_power_entry *entry;
	unsigned long flags;

	if (id >= WLAN_UMAC_PSOC_MAX_VDEVS)
		return;
	spin_lock_irqsave(&wma_injection_power_lock, flags);
	entry = &wma_injection_power.entry[id];
	if (wma_injection_power.psoc && entry->owner) {
		/* Scalar/scale limits are not represented in the effective TPC table.
		 * Keep admission closed until this native vdev lifetime ends, even
		 * after a failed command, START or a later successful TPC update.
		 */
		entry->overridden = true;
		wma_injection_power_invalidate(entry);
		wlan_mlme_sta_mon_invalidate(wma_injection_power.psoc, id);
	}
	spin_unlock_irqrestore(&wma_injection_power_lock, flags);
}

/* Compare only fields used by the non-PSD WMI command, not padding/TPE inputs. */
static bool wma_injection_power_equal(const struct reg_tpc_power_info *a,
				      const struct reg_tpc_power_info *b)
{
	unsigned int i;

	if (a->is_psd_power || b->is_psd_power ||
	    a->is_power_type_client_sp || b->is_power_type_client_sp ||
	    a->power_type_6g || b->power_type_6g ||
	    a->eirp_power != b->eirp_power ||
	    a->num_pwr_levels != b->num_pwr_levels ||
	    !a->num_pwr_levels || a->num_pwr_levels > MAX_NUM_PWR_LEVEL)
		return false;
	for (i = 0; i < a->num_pwr_levels; i++)
		if (a->chan_power_info[i].chan_cfreq !=
		    b->chan_power_info[i].chan_cfreq ||
		    a->chan_power_info[i].tx_power != b->chan_power_info[i].tx_power)
			return false;
	return true;
}

uint64_t wma_injection_tpc_begin(struct wlan_objmgr_vdev *vdev,
				const struct reg_tpc_power_info *power)
{
	struct wlan_objmgr_psoc *psoc = wlan_vdev_get_psoc(vdev);
	struct wlan_channel *channel = wlan_vdev_mlme_get_bss_chan(vdev);
	uint8_t id = wlan_vdev_get_id(vdev);
	struct wma_injection_power_entry *entry;
	uint64_t ticket = 0;
	unsigned long flags;

	if (id >= WLAN_UMAC_PSOC_MAX_VDEVS || !channel)
		return 0;
	spin_lock_irqsave(&wma_injection_power_lock, flags);
	entry = &wma_injection_power.entry[id];
	if (wma_injection_power.psoc != psoc || entry->owner != vdev)
		goto out;
	if (!entry->pending) {
		entry->ticket = ++wma_injection_power.serial;
		entry->conflict = !!wma_injection_power.reg_updates;
		if (!entry->valid || entry->overridden || entry->conflict ||
		    qdf_mem_cmp(&entry->channel, channel, sizeof(*channel)) ||
		    !wma_injection_power_equal(&entry->power, power)) {
			wma_injection_power_invalidate(entry);
			/* Gate descriptor publication before changed limits reach FW. */
			wlan_mlme_sta_mon_power_changed(psoc, id);
		}
		qdf_mem_copy(&entry->power, power, sizeof(*power));
		qdf_mem_copy(&entry->channel, channel, sizeof(*channel));
	} else {
		/* Completions do not prove ordering of overlapping WMI sends.
		 * Reject the entire batch until every outstanding sender drains.
		 */
		wma_injection_power_invalidate(entry);
		wlan_mlme_sta_mon_power_changed(psoc, id);
	}
	entry->pending++;
	ticket = entry->ticket;
out:
	spin_unlock_irqrestore(&wma_injection_power_lock, flags);
	return ticket;
}

void wma_injection_tpc_end(struct wlan_objmgr_vdev *vdev, uint64_t ticket,
			   QDF_STATUS status)
{
	struct wlan_objmgr_psoc *psoc = wlan_vdev_get_psoc(vdev);
	uint8_t id = wlan_vdev_get_id(vdev);
	struct wma_injection_power_entry *entry;
	unsigned long flags;

	if (!ticket || id >= WLAN_UMAC_PSOC_MAX_VDEVS)
		return;
	spin_lock_irqsave(&wma_injection_power_lock, flags);
	entry = &wma_injection_power.entry[id];
	if (wma_injection_power.psoc != psoc || ticket != entry->ticket ||
	    !entry->pending)
		goto out;
	entry->pending--;
	if (QDF_IS_STATUS_ERROR(status) || entry->owner != vdev ||
	    wma_injection_power.reg_updates || entry->overridden || entry->conflict) {
		wma_injection_power_invalidate(entry);
		wlan_mlme_sta_mon_power_changed(psoc, id);
	} else if (!entry->pending) {
		entry->valid = true;
	}
out:
	spin_unlock_irqrestore(&wma_injection_power_lock, flags);
}

uint64_t wma_injection_reg_begin(struct wlan_objmgr_pdev *pdev)
{
	struct wlan_objmgr_psoc *psoc = wlan_pdev_get_psoc(pdev);
	unsigned long flags;
	uint64_t ticket = 0;
	unsigned int i;

	spin_lock_irqsave(&wma_injection_power_lock, flags);
	if (wma_injection_power.psoc == psoc) {
		wma_injection_power.reg_updates++;
		for (i = 0; i < WLAN_UMAC_PSOC_MAX_VDEVS; i++)
			wma_injection_power_invalidate(&wma_injection_power.entry[i]);
		wlan_mlme_sta_mon_update_begin(psoc);
		ticket = wma_injection_power.epoch;
	}
	spin_unlock_irqrestore(&wma_injection_power_lock, flags);
	return ticket;
}

void wma_injection_reg_end(struct wlan_objmgr_pdev *pdev, uint64_t ticket)
{
	struct wlan_objmgr_psoc *psoc = wlan_pdev_get_psoc(pdev);
	unsigned long flags;
	unsigned int i;

	if (!ticket)
		return;
	spin_lock_irqsave(&wma_injection_power_lock, flags);
	if (wma_injection_power.psoc == psoc) {
		if (ticket != wma_injection_power.epoch) {
			/* WMA can reset before this worker drains, retaining the
			 * same psoc. Reject new-epoch TPC captured during old work.
			 */
			for (i = 0; i < WLAN_UMAC_PSOC_MAX_VDEVS; i++)
				wma_injection_power_invalidate(
					&wma_injection_power.entry[i]);
		} else if (wma_injection_power.reg_updates) {
			wma_injection_power.reg_updates--;
		}
	}
	/* The pdev reference outlives this computation. Balance its MLME gate
	 * even when detach/reinit has replaced the private cache's epoch.
	 */
	wlan_mlme_sta_mon_update_end(psoc);
	spin_unlock_irqrestore(&wma_injection_power_lock, flags);
}

/* Only complete, non-PSD 20/40/80 MHz tables in 2.4/5 GHz are supported.
 * PE uses primary frequency without TPE and per-bandwidth centers with TPE.
 */
static bool
wma_injection_power_layout(const struct reg_tpc_power_info *power,
			   const struct wlan_channel *channel, int16_t *limit)
{
	uint32_t width, first, primary, center, bw;
	unsigned int levels, i;
	bool primary_layout = true, center_layout = true;

	if ((!wlan_reg_is_24ghz_ch_freq(channel->ch_freq) &&
	     !wlan_reg_is_5ghz_ch_freq(channel->ch_freq)) ||
	    power->is_psd_power || power->is_power_type_client_sp ||
	    power->power_type_6g || channel->ch_cfreq2)
		return false;
#ifdef WLAN_FEATURE_11BE
	if (channel->puncture_bitmap)
		return false;
#endif
	switch (channel->ch_width) {
	case CH_WIDTH_20MHZ:
		width = 20;
		levels = 1;
		break;
	case CH_WIDTH_40MHZ:
		width = 40;
		levels = 2;
		break;
	case CH_WIDTH_80MHZ:
		width = 80;
		levels = 3;
		break;
	default:
		return false;
	}
	if (power->num_pwr_levels != levels ||
	    channel->ch_cfreq1 < width / 2 - 10)
		return false;
	first = channel->ch_cfreq1 - width / 2 + 10;
	if (channel->ch_freq < first || channel->ch_freq >= first + width ||
	    (channel->ch_freq - first) % 20)
		return false;
	primary = (channel->ch_freq - first) / 20;
	*limit = 127;
	for (i = 0, bw = 20; i < levels; i++, bw *= 2) {
		int16_t pwr = power->chan_power_info[i].tx_power;
		uint32_t freq = power->chan_power_info[i].chan_cfreq;

		/* Do not reinterpret PE's unsigned-wrapped negative limits. */
		if (pwr < -128 || pwr > 127)
			return false;
		center = first + (primary / (bw / 20)) * bw + bw / 2 - 10;
		primary_layout &= freq == channel->ch_freq;
		center_layout &= freq == center;
		*limit = QDF_MIN(*limit, pwr);
	}
	return primary_layout || center_layout;
}

static bool
wma_injection_native_power_valid(struct wma_injection_helper *helper)
{
	struct wma_injection_power_entry *entry;
	unsigned long flags;
	bool valid;

	if (!helper->vdev || !helper->power_owner ||
	    helper->power_owner_id >= WLAN_UMAC_PSOC_MAX_VDEVS)
		return false;
	spin_lock_irqsave(&wma_injection_power_lock, flags);
	entry = &wma_injection_power.entry[helper->power_owner_id];
	valid = wma_injection_power.psoc == wlan_vdev_get_psoc(helper->vdev) &&
		!wma_injection_power.reg_updates && !entry->pending &&
		entry->valid && !entry->overridden &&
		entry->owner == helper->power_owner &&
		entry->revision == helper->power_revision;
	spin_unlock_irqrestore(&wma_injection_power_lock, flags);
	return valid;
}

static bool wma_injection_power_channel_allowed(enum channel_state state,
					       bool require_enabled)
{
	if (require_enabled)
		return state == CHANNEL_STATE_ENABLE;
	/* Only a connected STA can lend its subordinate DFS/passive permission.
	 * AP-owned and exclusive injection require an actively enabled channel.
	 */
	return state == CHANNEL_STATE_ENABLE || state == CHANNEL_STATE_DFS ||
		state == CHANNEL_STATE_PASSIVE;
}

static QDF_STATUS
wma_injection_native_power(tp_wma_handle wma, struct wma_injection_helper *helper,
			   struct wlan_objmgr_vdev *sta,
			   const struct wlan_channel *channel, bool require_enabled,
			   int8_t *start_limit)
{
	uint8_t id = wlan_vdev_get_id(sta);
	struct wma_injection_power_entry *entry;
	unsigned long flags;
	int16_t limit;
	uint8_t reg_power;
	uint32_t width, first, freq, secondary = 0;
	enum channel_state state;
	unsigned int i;
	QDF_STATUS status = QDF_STATUS_E_NOSUPPORT;

	if (id >= WLAN_UMAC_PSOC_MAX_VDEVS ||
	    !wlan_reg_is_ext_tpc_supported(wma->psoc))
		return status;
	spin_lock_irqsave(&wma_injection_power_lock, flags);
	entry = &wma_injection_power.entry[id];
	if (wma_injection_power.psoc != wma->psoc ||
	    wma_injection_power.reg_updates || entry->pending ||
	    !entry->valid || entry->overridden || entry->owner != sta ||
	    qdf_mem_cmp(&entry->channel, channel, sizeof(*channel)) ||
	    !wma_injection_power_layout(&entry->power, channel, &limit))
		goto out;
	width = 20U << (entry->power.num_pwr_levels - 1);
	first = channel->ch_cfreq1 - width / 2 + 10;
	/* The begin/end regulatory gate protects these current-list reads. */
	if (width == 40 && wlan_reg_is_24ghz_ch_freq(channel->ch_freq))
		secondary = 2 * channel->ch_cfreq1 - channel->ch_freq;
	state = wlan_reg_get_bonded_channel_state_for_pwrmode(
		wma->pdev, channel->ch_freq, channel->ch_width, secondary,
		REG_CURRENT_PWR_MODE);
	if (!wma_injection_power_channel_allowed(state, require_enabled))
		goto out;
	for (freq = first; freq < first + width; freq += 20) {
		state = wlan_reg_get_bonded_channel_state_for_pwrmode(
			wma->pdev, freq, CH_WIDTH_20MHZ, 0, REG_CURRENT_PWR_MODE);
		if (!wma_injection_power_channel_allowed(state, require_enabled))
			goto out;
		reg_power = wlan_reg_get_channel_reg_power_for_freq(wma->pdev, freq);
		if (reg_power == REG_INVALID_TXPOWER || reg_power > 127)
			goto out;
		limit = QDF_MIN(limit, reg_power);
	}
	qdf_mem_copy(&helper->power, &entry->power, sizeof(helper->power));
	/* A uniform lower ceiling is conservative for every supported bandwidth. */
	for (i = 0; i < helper->power.num_pwr_levels; i++)
		helper->power.chan_power_info[i].tx_power = limit;
	helper->power.eirp_power = QDF_MIN(helper->power.eirp_power, limit);
	helper->power_owner = sta;
	helper->power_owner_id = id;
	helper->power_revision = entry->revision;
	*start_limit = limit;
	status = QDF_STATUS_SUCCESS;
out:
	spin_unlock_irqrestore(&wma_injection_power_lock, flags);
	return status;
}

static void wma_injection_work(struct work_struct *work);
static void wma_injection_reaper(struct work_struct *work);
static bool wma_injection_wait_for_idle(void);
static bool __wma_injection_destroy_helper(tp_wma_handle wma);

static bool wma_injection_coex_token(void *arg, uint8_t monitor_vdev_id,
				     uint64_t generation)
{
	return wlan_mlme_sta_mon_token_valid(arg, monitor_vdev_id, generation);
}

static bool wma_injection_native_valid(struct wma_injection_helper *helper)
{
	return helper->native && helper->vdev &&
		!wlan_vdev_injection_fw_uncertain(helper->vdev) &&
		wlan_mlme_sta_mon_token_valid(
			wlan_vdev_get_psoc(helper->vdev),
			helper->monitor_vdev_id, helper->generation);
}

QDF_STATUS wma_injection_helper_attach_vdev(struct wlan_objmgr_vdev *vdev)
{
	struct wma_injection_helper *helper = &wma_injection_ctx.helper;

	if (!helper->native || helper->vdev ||
	    !wlan_mlme_sta_mon_token_valid(wlan_vdev_get_psoc(vdev),
					  helper->monitor_vdev_id,
					  helper->generation))
		return QDF_STATUS_E_AGAIN;

	/* This ref reserves the objmgr ID through the actual DELETE response. */
	wlan_objmgr_vdev_get_ref(vdev, WLAN_LEGACY_SME_ID);
	helper->vdev_id = wlan_vdev_get_id(vdev);
	WRITE_ONCE(helper->vdev, vdev);
	return QDF_STATUS_SUCCESS;
}

void wma_injection_helper_create_result(struct wlan_objmgr_vdev *vdev,
					QDF_STATUS status)
{
	struct wma_injection_helper *helper = &wma_injection_ctx.helper;

	if (helper->native && helper->vdev == vdev)
		helper->create_status = status;
}

bool wma_injection_helper_has_self_peer(struct wlan_objmgr_vdev *vdev)
{
	struct wma_injection_helper *helper = &wma_injection_ctx.helper;

	return helper->native && helper->vdev == vdev &&
		helper->fw_peer_created;
}

void wma_injection_helper_peer_created(uint8_t vdev_id)
{
	struct wma_injection_helper *helper = &wma_injection_ctx.helper;

	/* Record the accepted FW command even if later host peer setup fails. */
	if (helper->native && helper->vdev_id == vdev_id)
		helper->fw_peer_created = true;
}

bool wma_injection_helper_self_peer_deleted(struct wlan_objmgr_vdev *vdev,
					   QDF_STATUS status)
{
	struct wma_injection_helper *helper = &wma_injection_ctx.helper;
	struct vdev_mlme_obj *mlme;

	if (!wlan_vdev_is_injection_helper(vdev))
		return false;
	if (!helper->native || helper->vdev != vdev)
		return true;
	if (QDF_IS_STATUS_ERROR(status) ||
	    wlan_vdev_injection_fw_uncertain(vdev)) {
		helper->delete_status = QDF_STATUS_E_FAILURE;
		complete_all(&helper->delete_done);
		return true;
	}
	helper->fw_peer_created = false;
	mlme = wlan_vdev_mlme_get_cmpt_obj(vdev);
	if (!mlme || helper->delete_sent) {
		helper->delete_status = QDF_STATUS_E_FAILURE;
		complete_all(&helper->delete_done);
		return true;
	}
	/* Native target timers own the response; no delay substitutes for it. */
	helper->delete_sent = true;
	status = vdev_mgr_delete_send(mlme);
	if (QDF_IS_STATUS_ERROR(status)) {
		helper->delete_status = status;
		complete_all(&helper->delete_done);
	}
	return true;
}

QDF_STATUS wma_injection_helper_delete_no_peer(struct wlan_objmgr_vdev *vdev)
{
	tp_wma_handle wma = wma_injection_ctx.wma;

	if (wma && wma->interfaces[wlan_vdev_get_id(vdev)].vdev == vdev)
		wma_cleanup_vdev(vdev);
	wma_injection_helper_self_peer_deleted(vdev, QDF_STATUS_SUCCESS);
	return QDF_STATUS_SUCCESS;
}

bool wma_injection_helper_deleted(uint8_t vdev_id)
{
	struct wma_injection_helper *helper = &wma_injection_ctx.helper;
	struct wlan_objmgr_vdev *vdev;

	if (!helper->native || helper->vdev_id != vdev_id)
		return false;
	vdev = READ_ONCE(helper->vdev);
	if (!vdev || !helper->delete_sent ||
	    wlan_vdev_injection_fw_uncertain(vdev)) {
		helper->delete_status = QDF_STATUS_E_FAILURE;
		complete_all(&helper->delete_done);
		return true;
	}
	/* MLME destruction skips a second FW DELETE for this private owner. */
	wlan_objmgr_vdev_release_ref(vdev, WLAN_LEGACY_SME_ID);
	WRITE_ONCE(helper->vdev, NULL);
	helper->delete_status = QDF_STATUS_SUCCESS;
	helper->delete_confirmed = true;
	complete_all(&helper->delete_done);
	return true;
}

void wma_injection_peer_map_notify(uint8_t vdev_id)
{
	struct wma_injection_helper *helper = &wma_injection_ctx.helper;

	if ((READ_ONCE(helper->native) || READ_ONCE(helper->raw_owned)) &&
	    READ_ONCE(helper->vdev_id) == vdev_id)
		wake_up_all(&wma_injection_ctx.peer_map_wait);
}

bool wma_injection_coex_is_quiesced(void)
{
	return !READ_ONCE(wma_injection_ctx.helper.native) &&
		!READ_ONCE(wma_injection_ctx.helper.raw_owned) &&
		!READ_ONCE(wma_injection_ctx.in_flight);
}

QDF_STATUS wma_injection_coex_resource_check(uint8_t additional_vdevs)
{
	tp_wma_handle wma = cds_get_context(QDF_MODULE_ID_WMA);
	struct wlan_objmgr_psoc_objmgr *objmgr;
	struct wlan_objmgr_vdev *vdev;
	target_resource_config *cfg;
	uint32_t limit, peer_limit, count, peers, beacons = 0, free_ids = 0;
	uint16_t id;
	bool available;

	if (!additional_vdevs || additional_vdevs > 2)
		return QDF_STATUS_E_INVAL;
	if (!wma || !wma->psoc || !wma->wmi_handle ||
	    cds_is_fw_down() || cds_is_driver_recovering())
		return QDF_STATUS_E_AGAIN;
	cfg = lmac_get_tgt_res_cfg(wma->psoc);
	if (!cfg || !cfg->num_vdevs || !cfg->num_peers ||
	    !cfg->beacon_tx_offload_max_vdev ||
	    !wmi_service_enabled(wma->wmi_handle, wmi_service_sync_delete_cmds) ||
	    (!wmi_service_enabled(wma->wmi_handle,
		wmi_service_dual_beacon_on_single_mac_scc_support) &&
	     !wmi_service_enabled(wma->wmi_handle,
		wmi_service_dual_beacon_on_single_mac_mcc_support)))
		return QDF_STATUS_E_NOSUPPORT;

	/* num_vdevs already reflects any firmware-owned NAN reservation.
	 * Count allocated objects, including down and deleting interfaces, not
	 * just connected roles. No firmware command is sent by this preflight.
	 */
	wlan_psoc_obj_lock(wma->psoc);
	objmgr = &wma->psoc->soc_objmgr;
	limit = qdf_min(cfg->num_vdevs,
			(uint32_t)qdf_min(objmgr->max_vdev_count, wma->max_bssid));
	limit = qdf_min(limit, (uint32_t)WLAN_UMAC_PSOC_MAX_VDEVS);
	peer_limit = qdf_min(cfg->num_peers, (uint32_t)objmgr->max_peer_count);
	count = objmgr->wlan_vdev_count;
	peers = objmgr->wlan_peer_count;
	for (id = 0; id < WLAN_UMAC_PSOC_MAX_VDEVS; id++) {
		if (id < limit && !qdf_test_bit(id, objmgr->wlan_vdev_id_map))
			free_ids++;
		vdev = objmgr->wlan_vdev_list[id];
		if (vdev && (wlan_vdev_mlme_get_opmode(vdev) == QDF_SAP_MODE ||
			     wlan_vdev_mlme_get_opmode(vdev) == QDF_P2P_GO_MODE))
			beacons++;
	}
	/* A monitor may need a native self peer on some target layouts.
	 * Account for one per new vdev, including the private SAP helper.
	 */
	available = free_ids >= additional_vdevs &&
		count + additional_vdevs <= limit &&
		peers + additional_vdevs <= peer_limit &&
		beacons < cfg->beacon_tx_offload_max_vdev;
	wlan_psoc_obj_unlock(wma->psoc);
	if (!available) {
		wma_err_rl("STA/AP monitor capacity: vdevs %u+%u/%u peers %u+%u/%u beacon vdevs %u+1/%u",
			   count, additional_vdevs, limit, peers, additional_vdevs,
			   peer_limit, beacons, cfg->beacon_tx_offload_max_vdev);
		return QDF_STATUS_E_BUSY;
	}
	return QDF_STATUS_SUCCESS;
}

bool wma_injection_handoff_is_quiesced(void)
{
	struct wma_injection_helper *helper = &wma_injection_ctx.helper;
	unsigned long flags;
	bool quiesced;

	if (!READ_ONCE(wma_injection_ctx.active))
		return false;
	mutex_lock(&wma_injection_ctx.lifecycle_lock);
	mutex_lock(&wma_injection_ctx.helper_lock);
	spin_lock_irqsave(&wma_injection_ctx.lock, flags);
	quiesced = wma_injection_ctx.active && wma_injection_ctx.wma &&
		wma_injection_ctx.paused && wma_injection_ctx.coex_resume_ready &&
		!wma_injection_ctx.channel_change_paused &&
		!wma_injection_ctx.in_flight &&
		!atomic_read_acquire(&wma_injection_ctx.refill_busy) &&
		!qdf_nbuf_queue_len(&wma_injection_ctx.pending) &&
		!helper->native && !helper->created && !helper->wmi_created &&
		!helper->dp_attached;
	spin_unlock_irqrestore(&wma_injection_ctx.lock, flags);
	mutex_unlock(&wma_injection_ctx.helper_lock);
	mutex_unlock(&wma_injection_ctx.lifecycle_lock);
	return quiesced;
}

QDF_STATUS wma_injection_helper_start_send(struct vdev_mlme_obj *mlme,
					   uint16_t data_len, void *data)
{
	struct wma_injection_helper *helper = &wma_injection_ctx.helper;
	QDF_STATUS status;

	if (helper->vdev != mlme->vdev || !wma_injection_native_valid(helper) ||
	    !wma_injection_native_power_valid(helper))
		status = QDF_STATUS_E_AGAIN;
	else
		status = tgt_vdev_mgr_start_send(mlme, &helper->start);
	if (QDF_IS_STATUS_ERROR(status)) {
		helper->start_status = status;
		complete_all(&helper->start_done);
		wlan_vdev_mlme_sm_deliver_evt(mlme->vdev,
					      WLAN_VDEV_SM_EV_START_REQ_FAIL,
					      0, NULL);
	}
	return status;
}

QDF_STATUS wma_injection_helper_start_rsp(struct vdev_mlme_obj *mlme,
					  struct vdev_start_response *rsp)
{
	struct wma_injection_helper *helper = &wma_injection_ctx.helper;
	tp_wma_handle wma = wma_injection_ctx.wma;
	target_resource_config *res;
	uint32_t mac_id;

	if (helper->vdev != mlme->vdev || rsp->vdev_id != helper->vdev_id)
		return QDF_STATUS_E_INVAL;
	if (rsp->status != QDF_STATUS_SUCCESS ||
	    wlan_vdev_injection_fw_uncertain(mlme->vdev)) {
		helper->start_status = QDF_STATUS_E_FAILURE;
		complete_all(&helper->start_done);
		if (!wlan_vdev_injection_fw_uncertain(mlme->vdev))
			wlan_vdev_mlme_sm_deliver_evt(mlme->vdev,
						      WLAN_VDEV_SM_EV_START_REQ_FAIL,
						      0, NULL);
		return QDF_STATUS_E_FAILURE;
	}
	helper->wmi_started = true;
	res = lmac_get_tgt_res_cfg(wma->psoc);
	mac_id = !res ? MAX_MAC : res->use_pdev_id ?
		 WMA_PDEV_TO_MAC_MAP(rsp->mac_id) : rsp->mac_id;
	helper->start_status = mac_id < MAX_MAC &&
		mac_id == helper->expected_mac_id ?
		QDF_STATUS_SUCCESS : QDF_STATUS_E_INVAL;
	if (QDF_IS_STATUS_SUCCESS(helper->start_status)) {
		qdf_mem_copy(wlan_vdev_mlme_get_bss_chan(mlme->vdev),
			     wlan_vdev_mlme_get_des_chan(mlme->vdev),
			     sizeof(struct wlan_channel));
		wma->interfaces[helper->vdev_id].ch_freq = helper->chanfreq;
		wma->interfaces[helper->vdev_id].tx_streams = rsp->cfgd_tx_streams;
		wlan_mlme_set_vdev_mac_id(wma->pdev, helper->vdev_id, mac_id);
		cdp_update_mac_id(wlan_psoc_get_dp_handle(wma->psoc),
				 helper->vdev_id, mac_id);
	}
	return wlan_vdev_mlme_sm_deliver_evt(mlme->vdev,
					    WLAN_VDEV_SM_EV_START_RESP, 0, NULL);
}

QDF_STATUS wma_injection_helper_start_continue(struct vdev_mlme_obj *mlme,
					       uint16_t data_len, void *data)
{
	struct wma_injection_helper *helper = &wma_injection_ctx.helper;
	struct wlan_lmac_if_reg_tx_ops *tx_ops;
	QDF_STATUS status = QDF_STATUS_E_AGAIN;

	if (QDF_IS_STATUS_ERROR(helper->start_status) ||
	    !wma_injection_native_valid(helper) ||
	    !wma_injection_native_power_valid(helper))
		goto fail;
	tx_ops = wlan_reg_get_tx_ops(wlan_vdev_get_psoc(mlme->vdev));
	if (!tx_ops || !tx_ops->set_tpc_power) {
		status = QDF_STATUS_E_NOSUPPORT;
		goto fail;
	}
	/* No PE session exists for this private vdev: program its own TPC table
	 * explicitly after START and before UP can make it ready for raw TX.
	 */
	status = tx_ops->set_tpc_power(wlan_vdev_get_psoc(mlme->vdev),
				     helper->vdev_id, &helper->power);
	if (QDF_IS_STATUS_ERROR(status))
		goto fail;
	if (!wma_injection_native_valid(helper) ||
	    !wma_injection_native_power_valid(helper)) {
		status = QDF_STATUS_E_AGAIN;
		goto fail;
	}
	helper->power_programmed = true;
	return wlan_vdev_mlme_sm_deliver_evt(mlme->vdev,
					    WLAN_VDEV_SM_EV_START_SUCCESS, 0, NULL);
fail:
	helper->start_status = status;
	complete_all(&helper->start_done);
	return status;
}

QDF_STATUS wma_injection_helper_up_send(struct vdev_mlme_obj *mlme,
					uint16_t data_len, void *data)
{
	struct wma_injection_helper *helper = &wma_injection_ctx.helper;
	struct vdev_up_params up = { .vdev_id = helper->vdev_id };
	QDF_STATUS status;

	if (!wma_injection_native_valid(helper) || !helper->power_programmed ||
	    !wma_injection_native_power_valid(helper))
		status = QDF_STATUS_E_AGAIN;
	else
		status = tgt_vdev_mgr_up_send(mlme, &up);
	if (QDF_IS_STATUS_ERROR(status)) {
		helper->start_status = status;
		complete_all(&helper->start_done);
	} else {
		helper->wmi_up = true;
	}
	return status;
}

QDF_STATUS wma_injection_helper_notify_up(struct vdev_mlme_obj *mlme,
					  uint16_t data_len, void *data)
{
	struct wma_injection_helper *helper = &wma_injection_ctx.helper;

	helper->start_status = QDF_STATUS_SUCCESS;
	complete_all(&helper->start_done);
	return QDF_STATUS_SUCCESS;
}

QDF_STATUS wma_injection_helper_disconnect(struct vdev_mlme_obj *mlme,
					   uint16_t data_len, void *data,
					   bool legacy_only)
{
	return wlan_vdev_mlme_sm_deliver_evt(mlme->vdev,
					    WLAN_VDEV_SM_EV_DISCONNECT_COMPLETE,
					    0, NULL);
}

QDF_STATUS wma_injection_helper_stop_send(struct vdev_mlme_obj *mlme,
					  uint16_t data_len, void *data)
{
	struct wma_injection_helper *helper = &wma_injection_ctx.helper;
	struct vdev_stop_params stop = { .vdev_id = helper->vdev_id };
	QDF_STATUS status;

	helper->stop_requested = true;
	status = tgt_vdev_mgr_stop_send(mlme, &stop);
	if (QDF_IS_STATUS_ERROR(status)) {
		helper->stop_status = status;
		complete_all(&helper->stop_done);
	}
	return status;
}

QDF_STATUS wma_injection_helper_stop_rsp(struct vdev_mlme_obj *mlme,
					 struct vdev_stop_response *rsp)
{
	struct wma_injection_helper *helper = &wma_injection_ctx.helper;

	if (helper->vdev != mlme->vdev ||
	    wlan_vdev_injection_fw_uncertain(mlme->vdev)) {
		helper->stop_status = QDF_STATUS_E_FAILURE;
		complete_all(&helper->stop_done);
		return QDF_STATUS_E_FAILURE;
	}
	helper->wmi_started = false;
	return wlan_vdev_mlme_sm_deliver_evt(mlme->vdev,
					    WLAN_VDEV_SM_EV_STOP_RESP, 0, NULL);
}

QDF_STATUS wma_injection_helper_stop_continue(struct vdev_mlme_obj *mlme,
					      uint16_t data_len, void *data)
{
	return wlan_vdev_mlme_sm_deliver_evt(mlme->vdev,
					    WLAN_VDEV_SM_EV_MLME_DOWN_REQ, 0, NULL);
}

QDF_STATUS wma_injection_helper_down_send(struct vdev_mlme_obj *mlme,
					  uint16_t data_len, void *data)
{
	struct wma_injection_helper *helper = &wma_injection_ctx.helper;
	struct vdev_down_params down = { .vdev_id = helper->vdev_id };
	QDF_STATUS status;

	status = tgt_vdev_mgr_down_send(mlme, &down);
	helper->stop_status = status;
	if (QDF_IS_STATUS_ERROR(status)) {
		complete_all(&helper->stop_done);
		return status;
	}
	helper->wmi_up = false;
	return wlan_vdev_mlme_sm_deliver_evt(mlme->vdev,
					    WLAN_VDEV_SM_EV_DOWN_COMPLETE, 0, NULL);
}

QDF_STATUS wma_injection_helper_notify_down(struct vdev_mlme_obj *mlme,
					    uint16_t data_len, void *data)
{
	struct wma_injection_helper *helper = &wma_injection_ctx.helper;

	if (!helper->wmi_started && !helper->wmi_up)
		complete_all(&helper->stop_done);
	return QDF_STATUS_SUCCESS;
}

struct wma_injection_helper_snapshot {
	uint8_t vdev_id;
	uint16_t peer_id;
	bool direct_dp;
};

static void wma_injection_queue_work(void)
{
	if (READ_ONCE(wma_injection_ctx.active))
		queue_work(system_highpri_wq, &wma_injection_ctx.work);
}

static bool
wma_injection_get_helper_snapshot(uint8_t monitor_vdev_id,
				  uint32_t chanfreq,
				  const uint8_t *interface_mac,
				  uint64_t generation,
				  struct wma_injection_helper_snapshot *snapshot)
{
	struct wma_injection_helper *helper = &wma_injection_ctx.helper;

	/* A parked helper retains its cached channel while firmware is down. */
	if (!smp_load_acquire(&helper->created) ||
	    !READ_ONCE(helper->wmi_started) ||
	    !READ_ONCE(helper->wmi_up) ||
	    READ_ONCE(helper->native) != !!generation ||
	    READ_ONCE(helper->generation) != generation ||
	    READ_ONCE(helper->monitor_vdev_id) != monitor_vdev_id ||
	    READ_ONCE(helper->chanfreq) != chanfreq ||
	    qdf_mem_cmp(helper->interface_mac, interface_mac, QDF_MAC_ADDR_SIZE))
		return false;

	snapshot->vdev_id = READ_ONCE(helper->vdev_id);
	snapshot->peer_id = READ_ONCE(helper->peer_id);
	snapshot->direct_dp = READ_ONCE(helper->dp_attached) &&
			      READ_ONCE(helper->dp_peer_attached) &&
			      READ_ONCE(helper->wmi_started) &&
			      READ_ONCE(helper->wmi_up);
	return true;
}

static void wma_injection_select_mac(uint8_t *helper_mac,
				     const uint8_t *interface_mac,
				     const uint8_t *monitor_mac)
{
	/*
	 * On MLO-capable adapters the netdev/MLD address differs from the
	 * monitor link address. Give the helper the address userspace uses so
	 * firmware can handle replies to it. Never derive it from a raw TA:
	 * injected frames may deliberately contain another transmitter.
	 */
	qdf_mem_copy(helper_mac, interface_mac, QDF_MAC_ADDR_SIZE);
	if (!qdf_mem_cmp(interface_mac, monitor_mac, QDF_MAC_ADDR_SIZE)) {
		/* Preserve the distinct helper on layouts with a shared address. */
		helper_mac[0] = (helper_mac[0] ^ 0x04) | 0x02;
		helper_mac[0] &= ~0x01;
	}
}

static QDF_STATUS
wma_injection_attach_dp(tp_wma_handle wma,
			struct wma_injection_helper *helper)
{
	ol_txrx_soc_handle soc = cds_get_context(QDF_MODULE_ID_SOC);
	struct cdp_vdev_info vdev_info = {0};
	cdp_config_param_type val = {0};
	QDF_STATUS status;

	if (!soc || !wma->pdev)
		return QDF_STATUS_E_INVAL;

	vdev_info.vdev_mac_addr = helper->mac_addr;
	vdev_info.vdev_id = helper->vdev_id;
	vdev_info.vdev_stats_id = helper->vdev_id;
	vdev_info.op_mode = wlan_op_mode_ap;
	vdev_info.subtype = wlan_op_subtype_none;
	vdev_info.qdf_opmode = QDF_SAP_MODE;
	status = cdp_vdev_attach(soc,
			wlan_objmgr_pdev_get_pdev_id(wma->pdev), &vdev_info);
	if (QDF_IS_STATUS_ERROR(status))
		return status;
	helper->dp_attached = true;

	status = cdp_flow_pool_map(soc, OL_TXRX_PDEV_ID,
				   helper->vdev_id);
	if (QDF_IS_STATUS_ERROR(status))
		goto detach_vdev;
	helper->flow_pool_mapped = true;

	val.cdp_vdev_param_tx_encap = htt_cmn_pkt_type_raw;
	status = cdp_txrx_set_vdev_param(soc, helper->vdev_id,
					   CDP_TX_ENCAP_TYPE, val);
	if (QDF_IS_STATUS_SUCCESS(status))
		return status;

	cdp_flow_pool_unmap(soc, OL_TXRX_PDEV_ID,
			    helper->vdev_id);
	helper->flow_pool_mapped = false;

detach_vdev:
	cdp_vdev_detach(soc, helper->vdev_id, NULL, NULL);
	helper->dp_attached = false;
	return status;
}

static void
wma_injection_detach_dp(struct wma_injection_helper *helper)
{
	ol_txrx_soc_handle soc = cds_get_context(QDF_MODULE_ID_SOC);

	if (helper->dp_peer_attached && soc)
		cdp_peer_delete(soc, helper->vdev_id, helper->peer_addr, 0);
	helper->dp_peer_attached = false;
	helper->dp_peer_torn_down = false;

	if (helper->flow_pool_mapped && soc)
		cdp_flow_pool_unmap(soc, OL_TXRX_PDEV_ID,
				    helper->vdev_id);
	helper->flow_pool_mapped = false;

	if (helper->dp_attached && soc)
		cdp_vdev_detach(soc, helper->vdev_id, NULL, NULL);
	helper->dp_attached = false;
}

static void wma_injection_unmap_free(tp_wma_handle wma, qdf_nbuf_t nbuf)
{
#ifndef CONFIG_HL_SUPPORT
	qdf_nbuf_unmap_single(wma->qdf_dev, nbuf, QDF_DMA_TO_DEVICE);
#endif
	qdf_nbuf_free(nbuf);
}

static bool wma_injection_destroy_native(tp_wma_handle wma)
{
	struct wma_injection_helper *helper = &wma_injection_ctx.helper;
	struct wlan_objmgr_vdev *vdev;
	ol_txrx_soc_handle soc = wlan_psoc_get_dp_handle(wma->psoc);
	QDF_STATUS status;

	smp_store_release(&helper->created, false);
	/* The DELETE callback may be releasing vdev on another CPU now. */
	if (helper->delete_requested)
		goto wait_delete;
	vdev = READ_ONCE(helper->vdev);
	if (!vdev)
		goto cleared;
	if (!wma_injection_wait_for_idle() ||
	    wlan_vdev_injection_fw_uncertain(vdev))
		return false;
	if (helper->start_requested &&
	    !wait_for_completion_timeout(&helper->start_done, 6 * HZ))
		return false;
	if (helper->wmi_started || helper->wmi_up) {
		if (!helper->stop_requested) {
			reinit_completion(&helper->stop_done);
			helper->stop_status = QDF_STATUS_SUCCESS;
			status = wlan_vdev_mlme_sm_deliver_evt(vdev,
							 WLAN_VDEV_SM_EV_DOWN,
							 0, NULL);
			if (QDF_IS_STATUS_ERROR(status))
				return false;
		}
		if (!wait_for_completion_timeout(&helper->stop_done, 6 * HZ) ||
		    QDF_IS_STATUS_ERROR(helper->stop_status) ||
		    helper->wmi_started || helper->wmi_up ||
		    wlan_vdev_injection_fw_uncertain(vdev))
			return false;
	}
	if (helper->rx_bound) {
		dp_mon_sta_coex_unbind_helper(soc, helper->vdev_id);
		helper->rx_bound = false;
	}
	if (helper->flow_pool_mapped) {
		cdp_flow_pool_unmap(soc,
				    wlan_objmgr_pdev_get_pdev_id(wma->pdev),
				    helper->vdev_id);
		helper->flow_pool_mapped = false;
	}
	helper->delete_requested = true;
	status = sme_vdev_delete(cds_get_context(QDF_MODULE_ID_SME), vdev);
	if (QDF_IS_STATUS_ERROR(status))
		return false;
wait_delete:
	if (!wait_for_completion_timeout(&helper->delete_done, 6 * HZ) ||
	    !helper->delete_confirmed || READ_ONCE(helper->vdev) ||
	    QDF_IS_STATUS_ERROR(helper->delete_status))
		return false;

cleared:
	wma_info("Native injection helper released: monitor=%u helper=%u",
		 helper->monitor_vdev_id, helper->vdev_id);
	qdf_mem_zero(helper, sizeof(*helper));
	/* Quarantined native owners keep this pin, including after a timeout. */
	module_put(THIS_MODULE);
	return true;
}

static bool
wma_injection_native_companion_valid(tp_wma_handle wma,
			 const struct wlan_mlme_sta_mon_snapshot *snapshot,
			 const uint8_t *helper_mac)
{
	struct wlan_objmgr_vdev *sta;
	struct wlan_channel *channel;
	bool valid;

	if (!snapshot->sta_ap_coexist)
		return true;
	if (!snapshot->ap_owner || snapshot->exclusive ||
	    snapshot->companion_sta_vdev_id == WLAN_INVALID_VDEV_ID ||
	    snapshot->companion_sta_vdev_id == snapshot->sta_vdev_id ||
	    snapshot->companion_sta_vdev_id == snapshot->mon_vdev_id)
		return false;
	sta = wlan_objmgr_get_vdev_by_id_from_psoc(wma->psoc,
			snapshot->companion_sta_vdev_id, WLAN_LEGACY_WMA_ID);
	if (!sta)
		return false;
	channel = wlan_vdev_get_active_channel(sta);
	valid = wlan_vdev_mlme_get_opmode(sta) == QDF_STA_MODE &&
		!wlan_vdev_mlme_is_mlo_vdev(sta) &&
		!wlan_vdev_is_injection_helper(sta) &&
		ucfg_cm_is_vdev_connected(sta) &&
		QDF_IS_STATUS_SUCCESS(wlan_vdev_is_up_active_state(sta)) &&
		wlan_vdev_get_pdev(sta) == wma->pdev &&
		wlan_mlme_get_vdev_mac_id(sta) == snapshot->mac_id &&
		qdf_mem_cmp(wlan_vdev_mlme_get_macaddr(sta), helper_mac,
			    QDF_MAC_ADDR_SIZE) &&
		qdf_mem_cmp(wlan_vdev_mlme_get_mldaddr(sta), helper_mac,
			    QDF_MAC_ADDR_SIZE) &&
		channel && channel->ch_freq == snapshot->channel.ch_freq &&
		channel->ch_width == snapshot->channel.ch_width &&
		channel->ch_cfreq1 == snapshot->channel.ch_cfreq1 &&
		channel->ch_cfreq2 == snapshot->channel.ch_cfreq2;
#ifdef WLAN_FEATURE_11BE
	valid = valid && channel->puncture_bitmap == snapshot->channel.puncture_bitmap;
#endif
	wlan_objmgr_vdev_release_ref(sta, WLAN_LEGACY_WMA_ID);
	return valid;
}

static QDF_STATUS
wma_injection_native_channel(tp_wma_handle wma,
			     struct wma_injection_helper *helper,
			     const struct wlan_mlme_sta_mon_snapshot *snapshot)
{
	struct wlan_objmgr_vdev *owner;
	struct vdev_mlme_obj *owner_mlme;
	struct vdev_mlme_obj *mlme;
	struct vdev_start_params *start = &helper->start;
	const struct wlan_channel *channel = &snapshot->channel;
	uint8_t *owner_mac, *owner_mld;
	uint32_t dfs_region = 0;
	int8_t power_limit, min_power;
	QDF_STATUS status = QDF_STATUS_E_AGAIN;

	if (!wma_injection_native_companion_valid(wma, snapshot, helper->mac_addr))
		return status;
	owner = wlan_objmgr_get_vdev_by_id_from_psoc(wma->psoc,
				snapshot->exclusive ? snapshot->mon_vdev_id :
				snapshot->sta_vdev_id, WLAN_LEGACY_WMA_ID);
	if (!owner)
		return status;
	owner_mlme = wlan_vdev_mlme_get_cmpt_obj(owner);
	mlme = wlan_vdev_mlme_get_cmpt_obj(helper->vdev);
	owner_mac = wlan_vdev_mlme_get_macaddr(owner);
	owner_mld = wlan_vdev_mlme_get_mldaddr(owner);
	if (!owner_mlme || !mlme ||
	    !qdf_mem_cmp(owner_mac, helper->mac_addr, QDF_MAC_ADDR_SIZE) ||
	    !qdf_mem_cmp(owner_mld, helper->mac_addr, QDF_MAC_ADDR_SIZE) ||
	    qdf_mem_cmp(wlan_vdev_mlme_get_bss_chan(owner), channel,
			sizeof(*channel)))
		goto out;

	status = wma_injection_native_power(wma, helper, owner, channel,
					    snapshot->exclusive || snapshot->ap_owner,
					    &power_limit);
	if (QDF_IS_STATUS_ERROR(status))
		goto out;
	/* The legacy MLME byte holds the firmware's signed dBm minimum. */
	min_power = (int8_t)owner_mlme->mgmt.generic.minpower;
	if (power_limit < min_power) {
		status = QDF_STATUS_E_NOSUPPORT;
		goto out;
	}
	status = QDF_STATUS_E_AGAIN;
	qdf_mem_copy(wlan_vdev_mlme_get_des_chan(helper->vdev), channel,
		     sizeof(*channel));
	qdf_mem_copy(mlme->mgmt.generic.bssid, helper->mac_addr,
		     QDF_MAC_ADDR_SIZE);
	start->vdev_id = helper->vdev_id;
	start->channel.chan_id = channel->ch_ieee;
	start->channel.pwr = power_limit;
	start->channel.mhz = channel->ch_freq;
	start->channel.half_rate = owner_mlme->mgmt.rate_info.half_rate;
	start->channel.quarter_rate = owner_mlme->mgmt.rate_info.quarter_rate;
	start->channel.dfs_set = wlan_reg_is_dfs_for_freq(wma->pdev,
							channel->ch_freq);
	start->channel.is_chan_passive = start->channel.dfs_set;
	start->channel.allow_ht = owner_mlme->proto.ht_info.allow_ht;
	start->channel.allow_vht = owner_mlme->proto.vht_info.allow_vht;
	start->channel.phy_mode = owner_mlme->mgmt.generic.phy_mode;
	start->channel.cfreq1 = channel->ch_cfreq1;
	start->channel.cfreq2 = channel->ch_cfreq2;
	start->channel.maxpower = power_limit;
	start->channel.minpower = min_power;
	start->channel.maxregpower = power_limit;
	start->channel.antennamax = owner_mlme->mgmt.generic.antennamax;
	start->channel.reg_class_id = owner_mlme->mgmt.generic.reg_class_id;
#ifdef WLAN_FEATURE_11BE
	start->channel.puncture_bitmap = channel->puncture_bitmap;
	start->eht_ops = owner_mlme->proto.eht_ops_info.eht_ops;
#endif
	start->preferred_tx_streams = 1;
	start->preferred_rx_streams = 1;
	wlan_reg_get_dfs_region(wma->pdev, &dfs_region);
	start->regdomain = dfs_region;
	start->he_ops = owner_mlme->proto.he_ops_info.he_ops;
	helper->expected_mac_id = snapshot->mac_id;
	if (wma_injection_native_valid(helper) &&
	    wma_injection_native_power_valid(helper))
		status = QDF_STATUS_SUCCESS;
out:
	wlan_objmgr_vdev_release_ref(owner, WLAN_LEGACY_WMA_ID);
	return status;
}

static bool
wma_injection_native_mac_available(tp_wma_handle wma,
				 const struct wlan_mlme_sta_mon_snapshot *snapshot,
				 const uint8_t *mac)
{
	struct wlan_objmgr_vdev *vdev;
	bool available;

	if (!wma_injection_native_companion_valid(wma, snapshot, mac))
		return false;
	/* Reject every native link address before firmware CREATE can touch it. */
	vdev = wlan_objmgr_get_vdev_by_macaddr_from_pdev_no_state(
			wma->pdev, (uint8_t *)mac, WLAN_LEGACY_WMA_ID);
	if (vdev) {
		wlan_objmgr_vdev_release_ref(vdev, WLAN_LEGACY_WMA_ID);
		return false;
	}
	vdev = wlan_objmgr_get_vdev_by_id_from_psoc(wma->psoc,
				snapshot->exclusive ? snapshot->mon_vdev_id :
				snapshot->sta_vdev_id, WLAN_LEGACY_WMA_ID);
	if (!vdev)
		return false;
	available = qdf_mem_cmp(wlan_vdev_mlme_get_macaddr(vdev), mac,
				QDF_MAC_ADDR_SIZE) &&
		qdf_mem_cmp(wlan_vdev_mlme_get_mldaddr(vdev), mac,
			    QDF_MAC_ADDR_SIZE);
	wlan_objmgr_vdev_release_ref(vdev, WLAN_LEGACY_WMA_ID);
	return available;
}

static QDF_STATUS
__wma_injection_ensure_native(tp_wma_handle wma, uint8_t monitor_vdev_id,
			      uint32_t chanfreq, const uint8_t *interface_mac,
			      uint64_t generation)
{
	struct wma_injection_helper *helper = &wma_injection_ctx.helper;
	struct wlan_mlme_sta_mon_snapshot snapshot;
	struct wlan_vdev_create_params create = {0};
	struct wlan_objmgr_vdev *vdev;
	ol_txrx_soc_handle soc = wlan_psoc_get_dp_handle(wma->psoc);
	cdp_config_param_type val = {0};
	uint8_t peer_vdev_id;
	QDF_STATUS status;
	const char *stage = "ownership";

	if (!wlan_mlme_sta_mon_get_snapshot(wma->psoc, monitor_vdev_id,
					   generation, &snapshot) ||
	    snapshot.channel.ch_freq != chanfreq || !soc ||
	    snapshot.pdev_id != wlan_objmgr_pdev_get_pdev_id(wma->pdev) ||
	    !wmi_service_enabled(wma->wmi_handle, wmi_service_sync_delete_cmds) ||
	    wlan_psoc_nif_feat_cap_get(wma->psoc, WLAN_SOC_F_TESTMODE_ENABLE))
		return QDF_STATUS_E_AGAIN;
	/* The real AP must remain supported when the private SAP comes up. */
	if (snapshot.ap_owner &&
	    !wmi_service_enabled(wma->wmi_handle,
		wmi_service_dual_beacon_on_single_mac_scc_support) &&
	    !wmi_service_enabled(wma->wmi_handle,
		wmi_service_dual_beacon_on_single_mac_mcc_support))
		return QDF_STATUS_E_NOSUPPORT;
	if (helper->native || helper->raw_owned || helper->created) {
		if (!wma_injection_wait_for_idle())
			return QDF_STATUS_E_BUSY;
		__wma_injection_destroy_helper(wma);
		if (helper->native || helper->raw_owned || helper->created)
			return QDF_STATUS_E_BUSY;
	}
	if (snapshot.sta_ap_coexist) {
		status = wma_injection_coex_resource_check(1);
		if (QDF_IS_STATUS_ERROR(status))
			return status;
	}
	if (qdf_is_macaddr_zero((struct qdf_mac_addr *)interface_mac) ||
	    qdf_is_macaddr_group((struct qdf_mac_addr *)interface_mac) ||
	    !wma_injection_native_mac_available(wma, &snapshot, interface_mac) ||
	    wma_objmgr_peer_exist(wma, (uint8_t *)interface_mac, &peer_vdev_id))
		return QDF_STATUS_E_INVAL;
	if (!try_module_get(THIS_MODULE))
		return QDF_STATUS_E_CANCELED;

	qdf_mem_zero(helper, sizeof(*helper));
	init_completion(&helper->start_done);
	init_completion(&helper->stop_done);
	init_completion(&helper->delete_done);
	helper->monitor_vdev_id = monitor_vdev_id;
	helper->vdev_id = WLAN_INVALID_VDEV_ID;
	helper->chanfreq = chanfreq;
	helper->generation = generation;
	helper->peer_id = CDP_INVALID_PEER;
	helper->create_status = QDF_STATUS_E_FAILURE;
	qdf_mem_copy(helper->interface_mac, interface_mac, QDF_MAC_ADDR_SIZE);
	qdf_mem_copy(helper->mac_addr, interface_mac, QDF_MAC_ADDR_SIZE);
	qdf_mem_copy(helper->peer_addr, interface_mac, QDF_MAC_ADDR_SIZE);
	WRITE_ONCE(helper->native, true);

	stage = "native_create";
	create.opmode = QDF_SAP_MODE;
	create.flags = WLAN_VDEV_C_INJECTION_HELPER;
	create.size_vdev_priv = sizeof(struct vdev_osif_priv);
	create.mlo_sap_sync_disable = true;
	qdf_mem_copy(create.macaddr, interface_mac, QDF_MAC_ADDR_SIZE);
	vdev = sme_vdev_create(cds_get_context(QDF_MODULE_ID_SME), &create);
	status = helper->create_status;
	if (!vdev || QDF_IS_STATUS_ERROR(status)) {
		status = QDF_STATUS_E_FAILURE;
		goto fail;
	}
	helper->dp_attached = true;
	stage = "native_self_peer";
	status = sme_vdev_post_vdev_create_setup(
				cds_get_context(QDF_MODULE_ID_SME), vdev);
	if (QDF_IS_STATUS_ERROR(status))
		goto fail;
	helper->dp_peer_attached = true;

	stage = "native_channel";
	status = wma_injection_native_channel(wma, helper, &snapshot);
	if (QDF_IS_STATUS_ERROR(status))
		goto fail;
	stage = "raw_datapath";
	status = cdp_flow_pool_map(soc, snapshot.pdev_id, helper->vdev_id);
	if (QDF_IS_STATUS_ERROR(status))
		goto fail;
	helper->flow_pool_mapped = true;
	val.cdp_vdev_param_tx_encap = htt_cmn_pkt_type_raw;
	status = cdp_txrx_set_vdev_param(soc, helper->vdev_id,
					CDP_TX_ENCAP_TYPE, val);
	if (QDF_IS_STATUS_ERROR(status))
		goto fail;
	val.cdp_vdev_param_rx_decap = htt_cmn_pkt_type_raw;
	status = cdp_txrx_set_vdev_param(soc, helper->vdev_id,
					CDP_RX_DECAP_TYPE, val);
	if (QDF_IS_STATUS_ERROR(status))
		goto fail;
	status = wma_vdev_set_param(wma->wmi_handle, helper->vdev_id,
				   wmi_vdev_param_tx_encap_type,
				   htt_cmn_pkt_type_raw);
	if (QDF_IS_STATUS_ERROR(status))
		goto fail;
	status = wma_vdev_set_param(wma->wmi_handle, helper->vdev_id,
				   wmi_vdev_param_rx_decap_type,
				   htt_cmn_pkt_type_raw);
	if (QDF_IS_STATUS_ERROR(status))
		goto fail;
	stage = "native_peer_map";
	if (!wait_event_timeout(wma_injection_ctx.peer_map_wait,
		cdp_get_peer_id(soc, helper->vdev_id, helper->peer_addr) !=
		CDP_INVALID_PEER, 2 * HZ)) {
		status = QDF_STATUS_E_TIMEOUT;
		goto fail;
	}
	helper->peer_id = cdp_get_peer_id(soc, helper->vdev_id,
					 helper->peer_addr);
	status = cdp_peer_state_update(soc, helper->peer_addr,
				       OL_TXRX_PEER_STATE_AUTH);
	if (QDF_IS_STATUS_ERROR(status))
		goto fail;
	status = cdp_peer_authorize(soc, helper->vdev_id, helper->peer_addr, 1);
	if (QDF_IS_STATUS_ERROR(status))
		goto fail;
	status = wma_set_peer_param(wma, helper->peer_addr,
				    WMI_HOST_PEER_AUTHORIZE, 1, helper->vdev_id);
	if (QDF_IS_STATUS_ERROR(status))
		goto fail;
	stage = "native_rx_binding";
	status = dp_mon_sta_coex_bind_helper(soc, helper->vdev_id,
					    monitor_vdev_id, generation,
					    wma_injection_coex_token, wma->psoc);
	if (QDF_IS_STATUS_ERROR(status))
		goto fail;
	helper->rx_bound = true;
	stage = "native_start";
	helper->start_requested = true;
	status = wlan_vdev_mlme_sm_deliver_evt(vdev, WLAN_VDEV_SM_EV_START,
					      0, NULL);
	if (QDF_IS_STATUS_ERROR(status)) {
		helper->start_requested = false;
		goto fail;
	}
	if (!wait_for_completion_timeout(&helper->start_done, 6 * HZ)) {
		status = QDF_STATUS_E_TIMEOUT;
		goto fail;
	}
	status = helper->start_status;
	if (QDF_IS_STATUS_ERROR(status))
		goto fail;
	if (!wma_injection_native_valid(helper) || !helper->power_programmed ||
	    !wma_injection_native_power_valid(helper)) {
		status = QDF_STATUS_E_AGAIN;
		goto fail;
	}
	smp_store_release(&helper->created, true);
	wma_info("Native injection ready: monitor=%u helper=%u peer=%u generation=%llu freq=%u power=%d mac=%pM",
		 monitor_vdev_id, helper->vdev_id, helper->peer_id,
		 generation, chanfreq, helper->start.channel.maxregpower,
		 helper->mac_addr);
	return QDF_STATUS_SUCCESS;
fail:
	wma_err("Native injection setup failed: stage=%s monitor=%u helper=%u status=%d",
		stage, monitor_vdev_id, helper->vdev_id, status);
	wlan_mlme_sta_mon_invalidate_owner(wma->psoc, monitor_vdev_id);
	if (!wma_injection_destroy_native(wma))
		wma_err("Native injection owner retained pending real completion");
	return status;
}

static bool
wma_injection_raw_owner(struct wlan_objmgr_psoc *psoc, uint8_t vdev_id)
{
	struct wma_injection_helper *helper = &wma_injection_ctx.helper;

	return READ_ONCE(helper->raw_psoc) == psoc &&
		READ_ONCE(helper->raw_owned) &&
		!READ_ONCE(helper->native) &&
		READ_ONCE(helper->vdev_id) == vdev_id;
}

bool wma_injection_vdev_start_complete(struct wlan_objmgr_psoc *psoc,
				      const struct vdev_start_response *rsp)
{
	struct wma_injection_helper *helper = &wma_injection_ctx.helper;

	if (!rsp || !wma_injection_raw_owner(psoc, rsp->vdev_id))
		return false;
	if (READ_ONCE(helper->start_requested) &&
	    rsp->resp_type == (helper->start.is_restart ?
		WMI_HOST_VDEV_RESTART_RESP_EVENT : WMI_HOST_VDEV_START_RESP_EVENT)) {
		helper->start_status = rsp->status == WLAN_MLME_HOST_VDEV_START_OK ?
			QDF_STATUS_SUCCESS : QDF_STATUS_E_FAILURE;
		WRITE_ONCE(helper->wmi_started,
			   QDF_IS_STATUS_SUCCESS(helper->start_status));
		complete_all(&helper->start_done);
	}
	/* A private WMI-only owner has no MLME object or MLME response timer. */
	return true;
}

bool wma_injection_vdev_stop_complete(struct wlan_objmgr_psoc *psoc,
				     uint8_t vdev_id)
{
	struct wma_injection_helper *helper = &wma_injection_ctx.helper;

	if (!wma_injection_raw_owner(psoc, vdev_id))
		return false;
	if (READ_ONCE(helper->stop_requested)) {
		WRITE_ONCE(helper->wmi_started, false);
		helper->stop_status = QDF_STATUS_SUCCESS;
		complete_all(&helper->stop_done);
	}
	return true;
}

bool wma_injection_vdev_delete_complete(struct wlan_objmgr_psoc *psoc,
				       uint8_t vdev_id)
{
	struct wma_injection_helper *helper = &wma_injection_ctx.helper;

	if (!wma_injection_raw_owner(psoc, vdev_id))
		return false;
	if (READ_ONCE(helper->delete_requested)) {
		WRITE_ONCE(helper->wmi_created, false);
		WRITE_ONCE(helper->delete_confirmed, true);
		helper->delete_status = QDF_STATUS_SUCCESS;
		complete_all(&helper->delete_done);
	}
	return true;
}

static QDF_STATUS
wma_injection_start_raw(tp_wma_handle wma,
			struct wma_injection_helper *helper,
			struct vdev_start_params *start)
{
	QDF_STATUS status;

	if (helper->start_requested || helper->stop_requested ||
	    helper->delete_requested)
		return QDF_STATUS_E_AGAIN;
	reinit_completion(&helper->start_done);
	helper->start_status = QDF_STATUS_E_AGAIN;
	helper->start = *start;
	WRITE_ONCE(helper->start_requested, true);
	status = wmi_unified_vdev_start_send(wma->wmi_handle, start);
	if (QDF_IS_STATUS_ERROR(status)) {
		WRITE_ONCE(helper->start_requested, false);
		return status;
	}
	if (!wait_for_completion_timeout(&helper->start_done,
					WMA_INJECTION_VDEV_RSP_TIMEOUT)) {
		wma_warn("Injection helper start response timed out: vdev=%u",
			 helper->vdev_id);
		return QDF_STATUS_E_TIMEOUT;
	}
	helper->start_requested = false;
	return helper->start_status;
}

static bool wma_injection_quiesce_raw(tp_wma_handle wma)
{
	struct wma_injection_helper *helper = &wma_injection_ctx.helper;
	struct vdev_stop_params stop = { .vdev_id = helper->vdev_id };
	QDF_STATUS status;

	if (!wma || !wma->wmi_handle)
		return false;
	if (helper->start_requested) {
		if (!wait_for_completion_timeout(&helper->start_done,
						WMA_INJECTION_VDEV_RSP_TIMEOUT))
			return false;
		helper->start_requested = false;
	}
	if (helper->wmi_started && !helper->stop_requested) {
		reinit_completion(&helper->stop_done);
		helper->stop_status = QDF_STATUS_E_AGAIN;
		WRITE_ONCE(helper->stop_requested, true);
		status = wmi_unified_vdev_stop_send(wma->wmi_handle, &stop);
		if (QDF_IS_STATUS_ERROR(status)) {
			WRITE_ONCE(helper->stop_requested, false);
			return false;
		}
	}
	if (helper->stop_requested) {
		if (!wait_for_completion_timeout(&helper->stop_done,
						WMA_INJECTION_VDEV_RSP_TIMEOUT)) {
			wma_warn("Injection helper stop response timed out: vdev=%u",
				 helper->vdev_id);
			return false;
		}
		helper->stop_requested = false;
	}
	if (helper->wmi_up) {
		status = wmi_unified_vdev_down_send(wma->wmi_handle,
						   helper->vdev_id);
		if (QDF_IS_STATUS_ERROR(status))
			return false;
		helper->wmi_up = false;
	}
	return true;
}

static bool __wma_injection_destroy_helper(tp_wma_handle wma)
{
	struct peer_delete_cmd_params peer_delete = {0};
	struct wma_injection_helper *helper = &wma_injection_ctx.helper;
	ol_txrx_soc_handle soc = cds_get_context(QDF_MODULE_ID_SOC);
	bool raw_owned = helper->raw_owned;
	QDF_STATUS status;

	if (helper->native)
		return wma_injection_destroy_native(wma);
	/* Unpublish the snapshot before retiring its firmware and DMA resources. */
	smp_store_release(&helper->created, false);
	if (!wma || !wma->wmi_handle || !wma_injection_quiesce_raw(wma))
		return false;
	if (helper->dp_peer_attached && !helper->dp_peer_torn_down) {
		if (!soc)
			return false;
		/* HTT unmap must follow the host's logical peer deletion. */
		cdp_peer_teardown(soc, helper->vdev_id, helper->peer_addr);
		helper->dp_peer_torn_down = true;
	}
	if (helper->fw_peer_created) {
		if (!soc)
			return false;
		if (!helper->peer_delete_requested) {
			peer_delete.vdev_id = helper->vdev_id;
			status = wmi_unified_peer_delete_send(wma->wmi_handle,
						 helper->peer_addr, &peer_delete);
			if (QDF_IS_STATUS_ERROR(status))
				return false;
			helper->peer_delete_requested = true;
		}
		if (!wait_event_timeout(wma_injection_ctx.peer_map_wait,
			cdp_get_peer_id(soc, helper->vdev_id, helper->peer_addr) ==
							CDP_INVALID_PEER,
			WMA_INJECTION_VDEV_RSP_TIMEOUT)) {
			wma_warn("Injection peer unmap timed out: vdev=%u peer=%u",
				 helper->vdev_id, helper->peer_id);
			return false;
		}
		helper->fw_peer_created = false;
	}
	wma_injection_detach_dp(helper);
	if (helper->wmi_created || helper->delete_requested) {
		if (!helper->delete_requested) {
			reinit_completion(&helper->delete_done);
			helper->delete_confirmed = false;
			WRITE_ONCE(helper->delete_requested, true);
			status = wmi_unified_vdev_delete_send(wma->wmi_handle,
							   helper->vdev_id);
			if (QDF_IS_STATUS_ERROR(status)) {
				WRITE_ONCE(helper->delete_requested, false);
				return false;
			}
		}
		if (!wait_for_completion_timeout(&helper->delete_done,
						WMA_INJECTION_VDEV_RSP_TIMEOUT) ||
		    !helper->delete_confirmed) {
			wma_warn("Injection helper delete response timed out: vdev=%u",
				 helper->vdev_id);
			return false;
		}
	}
	wma_info("Injection helper released: monitor=%u helper=%u",
		 helper->monitor_vdev_id, helper->vdev_id);
	qdf_mem_zero(helper, sizeof(*helper));
	if (raw_owned)
		module_put(THIS_MODULE);
	return true;
}

static bool wma_injection_recreate_on_retune(tp_wma_handle wma)
{
	struct target_psoc_info *target;

	target = wlan_psoc_get_tgt_if_handle(wma->psoc);
	/* QCA6490 must not reuse the private peer's stopped TX queues. */
	return target &&
		target_psoc_get_target_type(target) == TARGET_TYPE_QCA6490;
}

static QDF_STATUS
__wma_injection_ensure_helper(tp_wma_handle wma, uint8_t monitor_vdev_id,
			      uint32_t chanfreq, const uint8_t *interface_mac,
			      uint64_t generation)
{
	struct vdev_create_params create = {0};
	struct vdev_start_params start = {0};
	struct vdev_up_params up = {0};
	struct vdev_set_params encap = {0};
	struct peer_create_params peer = {0};
	struct wma_injection_helper *helper = &wma_injection_ctx.helper;
	struct wlan_objmgr_vdev *monitor_vdev;
	struct vdev_mlme_obj *monitor_mlme;
	struct wlan_channel *monitor_chan;
	ol_txrx_soc_handle soc = cds_get_context(QDF_MODULE_ID_SOC);
	uint8_t *monitor_mac;
	uint8_t peer_vdev_id;
	uint32_t dfs_region = 0;
	const char *stage = "validate";
	int i, max_id;
	QDF_STATUS status;
	QDF_STATUS peer_state_status;
	QDF_STATUS peer_authorize_status;
	QDF_STATUS fw_authorize_status;

	if (generation)
		return __wma_injection_ensure_native(wma, monitor_vdev_id,
						     chanfreq, interface_mac,
						     generation);
	if (helper->native)
		return QDF_STATUS_E_BUSY;


	if (!soc || monitor_vdev_id >= wma->max_bssid ||
	    !wma->interfaces[monitor_vdev_id].vdev)
		return QDF_STATUS_E_INVAL;
	monitor_vdev = wma->interfaces[monitor_vdev_id].vdev;
	monitor_mac = wlan_vdev_mlme_get_macaddr(monitor_vdev);
	if (!monitor_mac)
		return QDF_STATUS_E_INVAL;
	monitor_mlme = wlan_vdev_mlme_get_cmpt_obj(monitor_vdev);
	monitor_chan = wlan_vdev_mlme_get_des_chan(monitor_vdev);
	if (!monitor_chan || monitor_chan->ch_freq != chanfreq)
		monitor_chan = wlan_vdev_mlme_get_bss_chan(monitor_vdev);
	if (!monitor_mlme || !monitor_chan ||
	    monitor_chan->ch_freq != chanfreq)
		return QDF_STATUS_E_AGAIN;

	if (helper->raw_owned) {
		if (!helper->created || helper->monitor_vdev_id != monitor_vdev_id ||
		    (helper->chanfreq != chanfreq &&
		     wma_injection_recreate_on_retune(wma)) ||
		    qdf_mem_cmp(helper->interface_mac, interface_mac,
				QDF_MAC_ADDR_SIZE)) {
			if (!wma_injection_wait_for_idle() ||
			    !__wma_injection_destroy_helper(wma))
				return QDF_STATUS_E_AGAIN;
		} else {
			if (helper->chanfreq == chanfreq && helper->wmi_started &&
			    helper->wmi_up)
				return QDF_STATUS_SUCCESS;
			if (!wma_injection_wait_for_idle() ||
			    !wma_injection_quiesce_raw(wma))
				return QDF_STATUS_E_AGAIN;
			goto start_helper;
		}
	}

	max_id = qdf_min((int)wma->max_bssid - 1,
			 CFG_TGT_NUM_VDEV - 2);
	for (i = max_id; i >= 0; i--)
		if (i != monitor_vdev_id && !wma->interfaces[i].vdev)
			break;
	if (i < 0)
		return QDF_STATUS_E_RESOURCES;

	if (!try_module_get(THIS_MODULE))
		return QDF_STATUS_E_BUSY;
	init_completion(&helper->start_done);
	init_completion(&helper->stop_done);
	init_completion(&helper->delete_done);
	helper->raw_owned = true;
	helper->raw_psoc = wma->psoc;
	helper->vdev_id = i;
	helper->monitor_vdev_id = monitor_vdev_id;
	helper->chanfreq = chanfreq;
	qdf_mem_copy(helper->interface_mac, interface_mac, QDF_MAC_ADDR_SIZE);
	wma_injection_select_mac(helper->mac_addr, interface_mac, monitor_mac);
	qdf_mem_copy(helper->peer_addr, helper->mac_addr, QDF_MAC_ADDR_SIZE);
	helper->peer_id = CDP_INVALID_PEER;

	stage = "peer_address";
	if (wma_objmgr_peer_exist(wma, helper->mac_addr, &peer_vdev_id)) {
		status = QDF_STATUS_E_BUSY;
		goto fail;
	}

	stage = "vdev_create";
	create.vdev_id = helper->vdev_id;
	create.type = WMI_VDEV_TYPE_AP;
	create.nss_2g = 1;
	create.nss_5g = 1;
	status = wmi_unified_vdev_create_send(wma->wmi_handle,
					      helper->mac_addr, &create);
	if (QDF_IS_STATUS_ERROR(status))
		goto fail;
	helper->wmi_created = true;

	stage = "dp_attach";
	status = wma_injection_attach_dp(wma, helper);
	if (QDF_IS_STATUS_ERROR(status))
		goto fail;

	stage = "raw_encap";
	encap.vdev_id = helper->vdev_id;
	encap.param_id = wmi_vdev_param_tx_encap_type;
	encap.param_value = htt_cmn_pkt_type_raw;
	status = wmi_unified_vdev_set_param_send(wma->wmi_handle, &encap);
	if (QDF_IS_STATUS_ERROR(status))
		goto fail;

	stage = "dp_peer_create";
	status = cdp_peer_create(soc, helper->vdev_id, helper->peer_addr);
	if (QDF_IS_STATUS_ERROR(status))
		goto fail;
	helper->dp_peer_attached = true;

	stage = "fw_peer_create";
	peer.peer_addr = helper->peer_addr;
	peer.peer_type = WMI_PEER_TYPE_DEFAULT;
	peer.vdev_id = helper->vdev_id;
	status = wmi_unified_peer_create_send(wma->wmi_handle, &peer);
	if (QDF_IS_STATUS_ERROR(status))
		goto fail;
	helper->fw_peer_created = true;

	stage = "peer_map";
	if (!wait_event_timeout(wma_injection_ctx.peer_map_wait,
		cdp_get_peer_id(soc, helper->vdev_id, helper->peer_addr) !=
						CDP_INVALID_PEER,
		WMA_INJECTION_VDEV_RSP_TIMEOUT)) {
		status = QDF_STATUS_E_AGAIN;
		goto fail;
	}
	helper->peer_id = cdp_get_peer_id(soc, helper->vdev_id, helper->peer_addr);

	stage = "peer_setup";
	status = cdp_peer_setup(soc, helper->vdev_id,
				helper->peer_addr, NULL);
	if (QDF_IS_STATUS_ERROR(status))
		goto fail;

start_helper:
	stage = "vdev_start";
	start.vdev_id = helper->vdev_id;
	start.channel.chan_id = monitor_chan->ch_ieee;
	start.channel.pwr = monitor_mlme->mgmt.generic.tx_power;
	start.channel.mhz = chanfreq;
	start.channel.half_rate = monitor_mlme->mgmt.rate_info.half_rate;
	start.channel.quarter_rate = monitor_mlme->mgmt.rate_info.quarter_rate;
	start.channel.dfs_set = wlan_reg_is_dfs_for_freq(wma->pdev,
							 chanfreq);
	start.channel.is_chan_passive = start.channel.dfs_set;
	start.channel.allow_ht = monitor_mlme->proto.ht_info.allow_ht;
	start.channel.allow_vht = monitor_mlme->proto.vht_info.allow_vht;
	/* MLME stores the firmware/WMI phymode required by vdev_start. */
	start.channel.phy_mode = monitor_mlme->mgmt.generic.phy_mode;
	start.channel.cfreq1 = monitor_chan->ch_cfreq1 ?: chanfreq;
	start.channel.cfreq2 = monitor_chan->ch_cfreq2;
	start.channel.maxpower = monitor_mlme->mgmt.generic.maxpower;
	start.channel.minpower = monitor_mlme->mgmt.generic.minpower;
	start.channel.maxregpower = monitor_mlme->mgmt.generic.maxregpower;
	start.channel.antennamax = monitor_mlme->mgmt.generic.antennamax;
	start.channel.reg_class_id = monitor_mlme->mgmt.generic.reg_class_id;
#ifdef WLAN_FEATURE_11BE
	start.channel.puncture_bitmap = monitor_chan->puncture_bitmap;
	start.eht_ops = monitor_mlme->proto.eht_ops_info.eht_ops;
#endif
	start.preferred_tx_streams = 1;
	start.preferred_rx_streams = 1;
	wlan_reg_get_dfs_region(wma->pdev, &dfs_region);
	start.regdomain = dfs_region;
	start.he_ops = monitor_mlme->proto.he_ops_info.he_ops;
	status = wma_injection_start_raw(wma, helper, &start);
	if (QDF_IS_STATUS_ERROR(status))
		goto fail;

	peer_state_status = cdp_peer_state_update(
			soc, helper->peer_addr, OL_TXRX_PEER_STATE_AUTH);
	peer_authorize_status = cdp_peer_authorize(
			soc, helper->vdev_id, helper->peer_addr, 1);
	fw_authorize_status = wma_set_peer_param(
			wma, helper->peer_addr, WMI_HOST_PEER_AUTHORIZE, 1,
			helper->vdev_id);
	if (QDF_IS_STATUS_ERROR(peer_state_status) ||
	    QDF_IS_STATUS_ERROR(peer_authorize_status) ||
	    QDF_IS_STATUS_ERROR(fw_authorize_status))
		wma_warn("Injection helper authorization incomplete: state=%d host=%d fw=%d",
			 peer_state_status, peer_authorize_status,
			 fw_authorize_status);

	stage = "vdev_up";
	up.vdev_id = helper->vdev_id;
	status = wmi_unified_vdev_up_send(wma->wmi_handle,
					  helper->mac_addr, &up);
	if (QDF_IS_STATUS_ERROR(status))
		goto fail;
	helper->wmi_up = true;
	helper->chanfreq = chanfreq;

	stage = "monitor_filters";
	status = cdp_refresh_monitor_mode(soc, OL_TXRX_PDEV_ID,
					  monitor_vdev_id);
	if (QDF_IS_STATUS_ERROR(status))
		goto fail;

	smp_store_release(&helper->created, true);
	wma_info("Injection TX helper ready: monitor=%u helper=%u peer=%u freq=%u mac=%pM bssid=%pM",
		 monitor_vdev_id, helper->vdev_id, helper->peer_id,
		 chanfreq, helper->mac_addr, helper->peer_addr);
	return QDF_STATUS_SUCCESS;
fail:
	wma_err("Injection helper setup failed: stage=%s monitor=%u helper=%u status=%d peer=%u",
		stage, monitor_vdev_id, helper->vdev_id, status,
		helper->peer_id);
	__wma_injection_destroy_helper(wma);
	return status;
}

static bool wma_injection_wait_for_idle(void)
{
	return wait_event_timeout(wma_injection_ctx.idle_wait,
				  !READ_ONCE(wma_injection_ctx.in_flight),
				  2 * HZ) != 0;
}

static bool wma_injection_wait_for_refill(void)
{
	return wait_event_timeout(wma_injection_ctx.refill_wait,
				  !atomic_read_acquire(
					  &wma_injection_ctx.refill_busy),
				  2 * HZ) != 0;
}

static uint16_t wma_injection_next_desc(void)
{
	uint16_t desc = WMA_INJECTION_DESC_BASE |
		(wma_injection_ctx.next_desc++ & WMA_INJECTION_DESC_MASK);

	if (!desc)
		desc = WMA_INJECTION_DESC_BASE;
	return desc;
}

static uint16_t wma_injection_inflight_limit(void)
{
	if (!smp_load_acquire(&wma_injection_ctx.helper.created))
		return WMA_INJECTION_INFLIGHT_LIMIT;

	return clamp_t(unsigned int,
		       READ_ONCE(wma_injection_dp_inflight_limit), 1,
		       WMA_INJECTION_DP_INFLIGHT_MAX);
}

static QDF_STATUS
wma_injection_send(tp_wma_handle wma, qdf_nbuf_t nbuf,
		   uint8_t monitor_vdev_id,
		   const struct cdp_tx_injection_params *tx_params,
		   uint64_t generation, bool allow_setup)
{
	struct wmi_mgmt_params params = {0};
	struct cdp_tx_exception_metadata tx_exc = {0};
	struct wma_injection_helper_snapshot helper;
	struct wma_injection_slot *slot;
	ol_txrx_soc_handle soc;
	qdf_nbuf_t unsent;
	bool direct_dp;
	uint32_t chanfreq;
	uint16_t desc_id;
	__le16 frame_control;
	QDF_STATUS status;

	if (generation) {
		if (!wlan_mlme_sta_mon_token_valid(wma->psoc, monitor_vdev_id,
						    generation))
			return QDF_STATUS_E_CANCELED;
	} else if (wlan_mlme_sta_mon_is_owner(wma->psoc, monitor_vdev_id)) {
		return QDF_STATUS_E_CANCELED;
	}
	if (monitor_vdev_id >= wma->max_bssid ||
	    !wma->interfaces[monitor_vdev_id].vdev)
		return QDF_STATUS_E_INVAL;
	chanfreq = wma->interfaces[monitor_vdev_id].ch_freq;
	if (!chanfreq)
		return QDF_STATUS_E_INVAL;
	if (tx_params->chanfreq && tx_params->chanfreq != chanfreq)
		return QDF_STATUS_E_INVAL;
	if (tx_params->rate_valid &&
	    tx_params->preamble == CDP_INJECTION_CCK &&
	    (chanfreq < 2400 || chanfreq >= 2500))
		return QDF_STATUS_E_INVAL;
	frame_control = cpu_to_le16(get_unaligned_le16(qdf_nbuf_data(nbuf)));

	if (!wma_injection_get_helper_snapshot(monitor_vdev_id, chanfreq,
					       tx_params->interface_mac,
					       generation,
					       &helper)) {
		if (!allow_setup)
			return QDF_STATUS_E_AGAIN;
		mutex_lock(&wma_injection_ctx.helper_lock);
		status = __wma_injection_ensure_helper(wma, monitor_vdev_id,
						       chanfreq,
						       tx_params->interface_mac,
						       generation);
		if (!QDF_IS_STATUS_ERROR(status) &&
		    !wma_injection_get_helper_snapshot(monitor_vdev_id, chanfreq,
						       tx_params->interface_mac,
						       generation,
						       &helper))
			status = QDF_STATUS_E_AGAIN;
		mutex_unlock(&wma_injection_ctx.helper_lock);
		if (QDF_IS_STATUS_ERROR(status))
			return status;
	}
	if (!allow_setup && !helper.direct_dp)
		return QDF_STATUS_E_AGAIN;
	/* WMI management fallback cannot carry raw data/control or HTT options. */
	if (!helper.direct_dp &&
	    (!ieee80211_is_mgmt(frame_control) || tx_params->rate_valid ||
	     tx_params->bandwidth_valid || tx_params->gi_valid))
		return QDF_STATUS_E_NOSUPPORT;
	if (tx_params->no_ack)
		pr_info_once("wlan injection: NOACK uses one TX attempt; firmware ACK timing and raw sequence preservation require RF validation\n");

	desc_id = wma_injection_next_desc();
	slot = &wma_injection_ctx.slots[desc_id % WMA_INJECTION_SLOT_COUNT];
	direct_dp = helper.direct_dp;
	spin_lock_bh(&wma_injection_ctx.lock);
	if (slot->nbuf) {
		spin_unlock_bh(&wma_injection_ctx.lock);
		return QDF_STATUS_E_BUSY;
	}

	params.tx_frame = nbuf;
	params.frm_len = qdf_nbuf_len(nbuf);
	params.vdev_id = helper.vdev_id;
	params.tx_type = GENERIC_NODOWLOAD_ACK_COMP_INDEX;
	params.chanfreq = chanfreq;
	params.desc_id = desc_id;
	params.pdata = qdf_nbuf_data(nbuf);
	params.qdf_ctx = cds_get_context(QDF_MODULE_ID_QDF_DEVICE);
	params.tx_params_valid = true;
	params.tx_param.retry_limit = tx_params->retries_valid ?
				     tx_params->retries : 1;

	slot->nbuf = nbuf;
	slot->params = *tx_params;
	slot->generation = generation;
	slot->monitor_vdev_id = monitor_vdev_id;
	slot->params.chanfreq = chanfreq;
	slot->desc_id = desc_id;
	slot->submitted = jiffies;
	slot->completion_status = -ENODATA;
	slot->direct_dp = direct_dp;
	wma_injection_ctx.in_flight++;
	spin_unlock_bh(&wma_injection_ctx.lock);
	if (direct_dp) {
		soc = cds_get_context(QDF_MODULE_ID_SOC);
		qdf_nbuf_set_next(nbuf, NULL);
		QDF_NBUF_CB_TX_PACKET_TO_FW(nbuf) = 0;
		QDF_NBUF_CB_MGMT_TXRX_DESC_ID(nbuf) = desc_id;
		tx_exc.peer_id = helper.peer_id;
		tx_exc.tid = tx_params->tid;
		tx_exc.tx_encap_type = htt_cmn_pkt_type_raw;
		tx_exc.sec_type = CDP_INVALID_SEC_TYPE;
		tx_exc.is_tx_sniffer = 1;
		tx_exc.ppdu_cookie = desc_id;
		unsent = nbuf;
		if (soc && (!generation || wlan_mlme_sta_mon_token_valid(
				wma->psoc, monitor_vdev_id, generation)))
			unsent = cdp_tx_send_exc(soc, params.vdev_id, nbuf, &tx_exc);
		if (unsent) {
			status = QDF_STATUS_E_BUSY;
		} else {
			/* Completion releases this slot from the wifi3 free path. */
			status = QDF_STATUS_SUCCESS;
		}
	} else {
		status = wmi_mgmt_unified_cmd_send(wma->wmi_handle, &params);
	}
	if (QDF_IS_STATUS_ERROR(status)) {
		spin_lock_bh(&wma_injection_ctx.lock);
		if (slot->nbuf && slot->desc_id == desc_id) {
			qdf_mem_zero(slot, sizeof(*slot));
			if (wma_injection_ctx.in_flight)
				wma_injection_ctx.in_flight--;
		}
		spin_unlock_bh(&wma_injection_ctx.lock);
		wake_up_all(&wma_injection_ctx.idle_wait);
	} else {
		atomic64_inc(&injection_submitted);
		if (tx_params->is_data)
			atomic64_inc(&injection_data_submitted);
		if (tx_params->is_eapol)
			atomic64_inc(&injection_eapol_submitted);
		if (ieee80211_is_ctl(frame_control))
			atomic64_inc(&injection_control_submitted);
	}
	return status;
}

static void wma_injection_refill(bool allow_setup)
{
	qdf_nbuf_t nbuf;
	struct wma_injection_cb cb;
	uint8_t monitor_vdev_id;
	unsigned long flags;
	bool defer_to_worker = false;
	bool kick_worker;
	QDF_STATUS status;

	if (atomic_cmpxchg_acquire(&wma_injection_ctx.refill_busy, 0, 1)) {
		if (!allow_setup)
			wma_injection_queue_work();
		return;
	}

	while (true) {
		spin_lock_irqsave(&wma_injection_ctx.lock, flags);
		if (!wma_injection_ctx.active ||
		    !qdf_nbuf_queue_len(&wma_injection_ctx.pending) ||
		    wma_injection_ctx.paused ||
		    wma_injection_ctx.in_flight >=
					wma_injection_inflight_limit()) {
			spin_unlock_irqrestore(&wma_injection_ctx.lock, flags);
			break;
		}
		nbuf = qdf_nbuf_queue_remove(&wma_injection_ctx.pending);
		spin_unlock_irqrestore(&wma_injection_ctx.lock, flags);

		memcpy(&cb, nbuf->cb, sizeof(cb));
		monitor_vdev_id = cb.monitor_vdev_id;
		qdf_nbuf_reset_ctxt(nbuf);
		status = wma_injection_send(wma_injection_ctx.wma, nbuf,
					    monitor_vdev_id, &cb.params,
					    cb.generation, allow_setup);
		if (QDF_IS_STATUS_ERROR(status)) {
			if ((status == QDF_STATUS_E_AGAIN ||
			     status == QDF_STATUS_E_BUSY) &&
			    time_before(jiffies, cb.queued_at + WMA_INJECTION_TIMEOUT)) {
				spin_lock_irqsave(&wma_injection_ctx.lock, flags);
				if (wma_injection_ctx.active) {
					memcpy(nbuf->cb, &cb, sizeof(cb));
					qdf_nbuf_queue_insert_head(
						&wma_injection_ctx.pending, nbuf);
					nbuf = NULL;
					defer_to_worker = true;
					atomic64_inc(&injection_retried);
				}
				spin_unlock_irqrestore(&wma_injection_ctx.lock,
						       flags);
				if (nbuf)
					qdf_nbuf_free(nbuf);
				break;
			}
			wma_err_rl("Injection send failed: status=%d vdev=%u",
				   status, monitor_vdev_id);
			atomic64_inc(&injection_send_failed);
			qdf_nbuf_free(nbuf);
		}
	}

	atomic_set_release(&wma_injection_ctx.refill_busy, 0);
	wake_up_all(&wma_injection_ctx.refill_wait);
	spin_lock_irqsave(&wma_injection_ctx.lock, flags);
	kick_worker = wma_injection_ctx.active &&
		      !wma_injection_ctx.paused &&
		      qdf_nbuf_queue_len(&wma_injection_ctx.pending) &&
		      wma_injection_ctx.in_flight <
					wma_injection_inflight_limit();
	spin_unlock_irqrestore(&wma_injection_ctx.lock, flags);
	if (defer_to_worker) {
		mod_delayed_work(system_highpri_wq, &wma_injection_ctx.retry_work,
				 WMA_INJECTION_RETRY_DELAY);
		return;
	}
	if (kick_worker)
		wma_injection_queue_work();
}

static void wma_injection_work(struct work_struct *work)
{
	wma_injection_refill(true);
}

static void wma_injection_retry_work(struct work_struct *work)
{
	wma_injection_queue_work();
}

static void wma_injection_retire_idle_helper(void)
{
	struct wma_injection_helper *helper = &wma_injection_ctx.helper;
	tp_wma_handle wma = wma_injection_ctx.wma;
	struct target_psoc_info *target;
	ol_txrx_soc_handle soc;
	unsigned long flags;
	uint8_t monitor_id;
	bool resume;
	QDF_STATUS status;

	if (!wma || !wma->psoc)
		return;
	target = wlan_psoc_get_tgt_if_handle(wma->psoc);
	if (!target || target_psoc_get_target_type(target) != TARGET_TYPE_QCA6490)
		return;

	mutex_lock(&wma_injection_ctx.lifecycle_lock);
	spin_lock_irqsave(&wma_injection_ctx.lock, flags);
	if (!wma_injection_ctx.active || wma_injection_ctx.paused ||
	    !helper->raw_owned || !helper->created || helper->native ||
	    wma_injection_ctx.in_flight ||
	    atomic_read_acquire(&wma_injection_ctx.refill_busy) ||
	    qdf_nbuf_queue_len(&wma_injection_ctx.pending) ||
	    time_before(jiffies, wma_injection_ctx.last_tx +
				 WMA_INJECTION_HELPER_IDLE)) {
		spin_unlock_irqrestore(&wma_injection_ctx.lock, flags);
		mutex_unlock(&wma_injection_ctx.lifecycle_lock);
		return;
	}
	/* Queued arrivals wait until the private AP has returned monitor RX. */
	wma_injection_ctx.paused = true;
	monitor_id = helper->monitor_vdev_id;
	spin_unlock_irqrestore(&wma_injection_ctx.lock, flags);

	mutex_lock(&wma_injection_ctx.helper_lock);
	if (__wma_injection_destroy_helper(wma)) {
		soc = cds_get_context(QDF_MODULE_ID_SOC);
		/* DELETE completion orders firmware state before reapplying HTT. */
		if (soc && monitor_id < wma->max_bssid &&
		    wma->interfaces[monitor_id].vdev) {
			status = cdp_refresh_monitor_mode(soc, OL_TXRX_PDEV_ID,
							  monitor_id);
			if (QDF_IS_STATUS_ERROR(status))
				wma_warn("Idle injection monitor restore failed: %d", status);
			else
				wma_info("Idle injection helper retired; monitor RX restored");
		}
	} else {
		wma_warn("Idle injection helper cleanup is incomplete");
	}
	mutex_unlock(&wma_injection_ctx.helper_lock);

	spin_lock_irqsave(&wma_injection_ctx.lock, flags);
	resume = wma_injection_ctx.active;
	if (resume)
		wma_injection_ctx.paused = false;
	spin_unlock_irqrestore(&wma_injection_ctx.lock, flags);
	mutex_unlock(&wma_injection_ctx.lifecycle_lock);
	if (resume)
		wma_injection_queue_work();
}

static void wma_injection_reaper(struct work_struct *work)
{
	struct wma_injection_slot *slot;
	qdf_nbuf_t nbuf;
	bool wake_worker = false;
	bool invalidate = false;
	int i;

	for (i = 0; i < WMA_INJECTION_SLOT_COUNT; i++) {
		slot = &wma_injection_ctx.slots[i];
		nbuf = NULL;
		spin_lock_bh(&wma_injection_ctx.lock);
		if (!slot->nbuf ||
		    !time_after(jiffies, slot->submitted + WMA_INJECTION_TIMEOUT)) {
			spin_unlock_bh(&wma_injection_ctx.lock);
			continue;
		}
		if (slot->direct_dp) {
			if (!slot->timeout_reported) {
				slot->timeout_reported = true;
				wma_warn("Direct injection completion timed out: desc=%u",
					 slot->desc_id);
				atomic64_inc(&injection_timed_out);
			}
			/* Only the DP completion path may return DMA ownership. */
			wma_injection_ctx.paused = true;
			wma_injection_ctx.coex_resume_ready = false;
			invalidate |= slot->generation != 0;
			spin_unlock_bh(&wma_injection_ctx.lock);
			continue;
		}
		atomic64_inc(&injection_timed_out);
		nbuf = slot->nbuf;
		qdf_mem_zero(slot, sizeof(*slot));
		if (wma_injection_ctx.in_flight)
			wma_injection_ctx.in_flight--;
		wake_worker = true;
		spin_unlock_bh(&wma_injection_ctx.lock);
		wma_injection_unmap_free(wma_injection_ctx.wma, nbuf);
	}
	if (invalidate)
		wlan_mlme_sta_mon_invalidate_owner(wma_injection_ctx.wma->psoc,
					wma_injection_ctx.helper.monitor_vdev_id);
	wake_up_all(&wma_injection_ctx.idle_wait);
	if (wake_worker && wma_injection_ctx.active)
		wma_injection_queue_work();
	wma_injection_retire_idle_helper();
	if (wma_injection_ctx.active)
		schedule_delayed_work(&wma_injection_ctx.reaper, HZ);
}

void wma_injection_monitor_up(uint8_t monitor_vdev_id)
{
	struct wma_injection_helper *helper = &wma_injection_ctx.helper;
	tp_wma_handle wma = wma_injection_ctx.wma;
	unsigned long flags;
	bool resume = false;

	if (!READ_ONCE(wma_injection_ctx.active) || !wma ||
	    monitor_vdev_id >= wma->max_bssid ||
	    !wma->interfaces[monitor_vdev_id].vdev ||
	    wlan_mlme_sta_mon_is_owner(wma->psoc, monitor_vdev_id))
		return;

	spin_lock_irqsave(&wma_injection_ctx.lock, flags);
	/* Only a completed STOP/DELETE can authorize a fresh standalone UP. */
	if (wma_injection_ctx.active && wma_injection_ctx.paused &&
	    wma_injection_ctx.coex_resume_ready &&
	    !wma_injection_ctx.channel_change_paused &&
	    !wma_injection_ctx.in_flight &&
	    !atomic_read_acquire(&wma_injection_ctx.refill_busy) &&
	    !helper->native && !helper->raw_owned && !helper->created &&
	    !helper->wmi_created && !helper->dp_attached) {
		wma_injection_ctx.coex_resume_ready = false;
		wma_injection_ctx.paused = false;
		resume = true;
	}
	spin_unlock_irqrestore(&wma_injection_ctx.lock, flags);
	if (resume) {
		wma_info("Standalone injection resumed after confirmed monitor UP");
		wma_injection_queue_work();
	}
}

QDF_STATUS wma_injection_tx(qdf_nbuf_t nbuf, uint8_t monitor_vdev_id,
			    const struct cdp_tx_injection_params *params)
{
	struct wma_injection_cb cb = {
		.params = *params,
		.queued_at = jiffies,
		.monitor_vdev_id = monitor_vdev_id,
	};
	unsigned long flags;
	bool kick_worker;

	spin_lock_irqsave(&wma_injection_ctx.lock, flags);
	if (!wma_injection_ctx.active) {
		spin_unlock_irqrestore(&wma_injection_ctx.lock, flags);
		return QDF_STATUS_E_AGAIN;
	}
	if (wlan_mlme_sta_mon_is_owner(wma_injection_ctx.wma->psoc,
					monitor_vdev_id) &&
	    !wlan_mlme_sta_mon_get_token(wma_injection_ctx.wma->psoc,
					monitor_vdev_id, &cb.generation)) {
		spin_unlock_irqrestore(&wma_injection_ctx.lock, flags);
		return QDF_STATUS_E_AGAIN;
	}
	if (cb.generation && wma_injection_ctx.paused) {
		spin_unlock_irqrestore(&wma_injection_ctx.lock, flags);
		return QDF_STATUS_E_AGAIN;
	}
	if (qdf_nbuf_queue_len(&wma_injection_ctx.pending) >=
	    WMA_INJECTION_QUEUE_LIMIT) {
		spin_unlock_irqrestore(&wma_injection_ctx.lock, flags);
		return QDF_STATUS_E_BUSY;
	}
	BUILD_BUG_ON(sizeof(cb) > sizeof(nbuf->cb));
	memcpy(nbuf->cb, &cb, sizeof(cb));
	qdf_nbuf_queue_add(&wma_injection_ctx.pending, nbuf);
	/* Leave a reply window for addressed frames before a userspace hop. */
	if (!cb.generation && qdf_nbuf_len(nbuf) >= 10 &&
	    !(qdf_nbuf_data(nbuf)[4] & 0x01) &&
	    monitor_vdev_id < wma_injection_ctx.wma->max_bssid) {
		tp_wma_handle wma = wma_injection_ctx.wma;
		uint32_t freq = READ_ONCE(wma->interfaces[monitor_vdev_id].ch_freq);

		if (freq && (!params->chanfreq || params->chanfreq == freq)) {
			wma_injection_ctx.channel_hold_vdev_id = monitor_vdev_id;
			wma_injection_ctx.channel_hold_freq = freq;
			wma_injection_ctx.channel_hold_until =
				jiffies + WMA_INJECTION_CHANNEL_HOLD;
		}
	}
	/* Queuing while stopped must not consume the confirmed resume token. */
	if (!wma_injection_ctx.paused)
		wma_injection_ctx.coex_resume_ready = false;
	wma_injection_ctx.last_tx = jiffies;
	atomic64_inc(&injection_accepted);
	kick_worker = !wma_injection_ctx.paused &&
		      wma_injection_ctx.in_flight <
					wma_injection_inflight_limit();
	spin_unlock_irqrestore(&wma_injection_ctx.lock, flags);
	if (kick_worker)
		wma_injection_queue_work();
	return QDF_STATUS_SUCCESS;
}

bool wma_injection_get_tx_params(qdf_nbuf_t nbuf,
				struct cdp_tx_injection_params *params)
{
	uint16_t desc_id = QDF_NBUF_CB_MGMT_TXRX_DESC_ID(nbuf);
	struct wma_injection_slot *slot;
	bool found = false;

	if (!cdp_nbuf_is_injection(nbuf))
		return false;
	slot = &wma_injection_ctx.slots[desc_id % WMA_INJECTION_SLOT_COUNT];
	spin_lock_bh(&wma_injection_ctx.lock);
	if (slot->nbuf == nbuf && slot->desc_id == desc_id && slot->direct_dp) {
		*params = slot->params;
		found = true;
	}
	spin_unlock_bh(&wma_injection_ctx.lock);
	return found;
}

bool wma_injection_tx_begin(qdf_nbuf_t nbuf,
			    struct cdp_injection_tx_guard *guard)
{
	uint16_t desc_id = QDF_NBUF_CB_MGMT_TXRX_DESC_ID(nbuf);
	struct wma_injection_slot *slot;
	struct wlan_objmgr_psoc *psoc;
	uint64_t generation;
	uint8_t monitor_vdev_id;
	unsigned long flags;

	guard->held = false;
	if (!cdp_nbuf_is_injection(nbuf))
		return true;
	slot = &wma_injection_ctx.slots[desc_id % WMA_INJECTION_SLOT_COUNT];
	spin_lock_irqsave(&wma_injection_ctx.lock, flags);
	if (!wma_injection_ctx.active || wma_injection_ctx.paused ||
	    slot->nbuf != nbuf || slot->desc_id != desc_id || !slot->direct_dp) {
		spin_unlock_irqrestore(&wma_injection_ctx.lock, flags);
		return false;
	}
	generation = slot->generation;
	monitor_vdev_id = slot->monitor_vdev_id;
	psoc = wma_injection_ctx.wma->psoc;
	spin_unlock_irqrestore(&wma_injection_ctx.lock, flags);
	if (!generation)
		return true;
	guard->held = wlan_mlme_sta_mon_tx_begin(psoc, monitor_vdev_id,
						generation, &guard->flags);
	return guard->held;
}

void wma_injection_tx_end(struct cdp_injection_tx_guard *guard)
{
	if (guard->held) {
		wlan_mlme_sta_mon_tx_end(guard->flags);
		guard->held = false;
	}
}

QDF_STATUS wma_injection_coex_resume(uint8_t monitor_vdev_id,
				     uint64_t generation)
{
	struct wlan_mlme_sta_mon_snapshot snapshot;
	struct wma_injection_helper *helper = &wma_injection_ctx.helper;
	QDF_STATUS status = QDF_STATUS_E_BUSY;
	tp_wma_handle wma;
	unsigned long flags;

	if (!generation || !READ_ONCE(wma_injection_ctx.active))
		return QDF_STATUS_E_AGAIN;
	mutex_lock(&wma_injection_ctx.lifecycle_lock);
	mutex_lock(&wma_injection_ctx.helper_lock);
	spin_lock_irqsave(&wma_injection_ctx.lock, flags);
	wma = wma_injection_ctx.wma;
	if (!wma_injection_ctx.active || !wma || !wma->wmi_handle ||
	    !wma_injection_ctx.coex_resume_ready ||
	    wma_injection_ctx.channel_change_paused ||
	    wma_injection_ctx.in_flight ||
	    atomic_read_acquire(&wma_injection_ctx.refill_busy) ||
	    helper->native || helper->created || helper->wmi_created ||
	    helper->dp_attached || qdf_nbuf_queue_len(&wma_injection_ctx.pending))
		goto out;
	/* HDD enters READY only after validating both vdevs' complete channel. */
	if (monitor_vdev_id >= wma->max_bssid ||
	    !wma->interfaces[monitor_vdev_id].vdev ||
	    !wlan_mlme_sta_mon_get_snapshot(wma->psoc, monitor_vdev_id,
					   generation, &snapshot) ||
	    snapshot.channel.ch_freq != wma->interfaces[monitor_vdev_id].ch_freq ||
	    !wlan_mlme_sta_mon_token_valid(wma->psoc, monitor_vdev_id, generation)) {
		status = QDF_STATUS_E_CANCELED;
		goto out;
	}
	wma_injection_ctx.coex_resume_ready = false;
	wma_injection_ctx.paused = false;
	status = QDF_STATUS_SUCCESS;
out:
	spin_unlock_irqrestore(&wma_injection_ctx.lock, flags);
	mutex_unlock(&wma_injection_ctx.helper_lock);
	mutex_unlock(&wma_injection_ctx.lifecycle_lock);
	if (QDF_IS_STATUS_SUCCESS(status)) {
		wma_info("STA monitor injection resumed: monitor=%u generation=%llu",
			 monitor_vdev_id, generation);
		wma_injection_queue_work();
	}
	return status;
}

QDF_STATUS
wma_injection_exclusive_resume(uint8_t monitor_id, uint64_t generation,
				const uint8_t *interface_mac)
{
	struct wma_injection_helper *helper = &wma_injection_ctx.helper;
	struct wlan_mlme_sta_mon_snapshot snapshot;
	ol_txrx_soc_handle soc = NULL;
	tp_wma_handle wma;
	unsigned long flags, guard_flags;
	QDF_STATUS status = QDF_STATUS_E_BUSY;

	if (!generation || !interface_mac ||
	    !READ_ONCE(wma_injection_ctx.active))
		return QDF_STATUS_E_AGAIN;
	mutex_lock(&wma_injection_ctx.lifecycle_lock);
	mutex_lock(&wma_injection_ctx.helper_lock);
	spin_lock_irqsave(&wma_injection_ctx.lock, flags);
	wma = wma_injection_ctx.wma;
	if (!wma_injection_ctx.active || !wma || !wma->wmi_handle ||
	    !wma_injection_ctx.paused || !wma_injection_ctx.coex_resume_ready ||
	    wma_injection_ctx.channel_change_paused ||
	    wma_injection_ctx.in_flight ||
	    atomic_read_acquire(&wma_injection_ctx.refill_busy) ||
	    helper->native || helper->created || helper->wmi_created ||
	    helper->dp_attached || qdf_nbuf_queue_len(&wma_injection_ctx.pending)) {
		spin_unlock_irqrestore(&wma_injection_ctx.lock, flags);
		goto out;
	}
	wma_injection_ctx.coex_resume_ready = false;
	spin_unlock_irqrestore(&wma_injection_ctx.lock, flags);
	soc = wlan_psoc_get_dp_handle(wma->psoc);
	if (!soc || monitor_id >= wma->max_bssid ||
	    !wma->interfaces[monitor_id].vdev ||
	    !wlan_mlme_sta_mon_get_snapshot(wma->psoc, monitor_id, generation,
					   &snapshot) || !snapshot.exclusive ||
	    snapshot.channel.ch_freq != wma->interfaces[monitor_id].ch_freq) {
		status = QDF_STATUS_E_CANCELED;
		goto fail;
	}
	/* Visit every old mon_lock while delivery is paused, remove stale lmac
	 * views and bind the retained parent to its confirmed new radio/channel.
	 */
	status = dp_mon_sta_coex_rebind(soc, monitor_id, snapshot.mac_id,
				       snapshot.channel.ch_freq);
	if (QDF_IS_STATUS_ERROR(status))
		goto fail;
	status = __wma_injection_ensure_native(wma, monitor_id,
					     snapshot.channel.ch_freq, interface_mac,
					     generation);
	if (QDF_IS_STATUS_ERROR(status))
		goto fail;
	/* Clearing the pause bit is nonblocking. Share the publication guard so
	 * a concurrent regulatory/owner invalidation cannot lose its pause.
	 */
	if (!wlan_mlme_sta_mon_tx_begin(wma->psoc, monitor_id, generation,
					&guard_flags)) {
		status = QDF_STATUS_E_CANCELED;
		goto fail;
	}
	dp_mon_sta_coex_unpause(soc);
	wlan_mlme_sta_mon_tx_end(guard_flags);
	/* Helper setup changes RXDMA routing: success includes restoring it. */
	status = cdp_refresh_monitor_mode(soc, snapshot.pdev_id, monitor_id);
	if (QDF_IS_STATUS_ERROR(status))
		goto fail;
	if (!wma_injection_native_valid(helper) ||
	    !wma_injection_native_power_valid(helper)) {
		status = QDF_STATUS_E_CANCELED;
		goto fail;
	}
	spin_lock_irqsave(&wma_injection_ctx.lock, flags);
	if (!wma_injection_ctx.active ||
	    !wlan_mlme_sta_mon_token_valid(wma->psoc, monitor_id, generation)) {
		spin_unlock_irqrestore(&wma_injection_ctx.lock, flags);
		status = QDF_STATUS_E_CANCELED;
		goto fail;
	}
	wma_injection_ctx.paused = false;
	spin_unlock_irqrestore(&wma_injection_ctx.lock, flags);
	status = QDF_STATUS_SUCCESS;
	goto out;
fail:
	if (soc)
		dp_mon_sta_coex_pause(soc);
	wlan_mlme_sta_mon_invalidate_owner(wma->psoc, monitor_id);
	/* No data descriptor has been published while this context was paused.
	 * Native cleanup still requires genuine STOP and DELETE confirmations.
	 */
	if (helper->native && !wma_injection_destroy_native(wma))
		wma_err("Exclusive monitor helper retained pending real completion");
out:
	mutex_unlock(&wma_injection_ctx.helper_lock);
	mutex_unlock(&wma_injection_ctx.lifecycle_lock);
	if (QDF_IS_STATUS_SUCCESS(status)) {
		wma_info("Exclusive monitor injection resumed: monitor=%u generation=%llu",
			 monitor_id, generation);
		wma_injection_queue_work();
	}
	return status;
}

QDF_STATUS
wma_injection_channel_change_begin(uint8_t monitor_vdev_id,
				   uint32_t chanfreq)
{
	tp_wma_handle wma = wma_injection_ctx.wma;
	struct wma_injection_helper *helper = &wma_injection_ctx.helper;
	QDF_STATUS status = QDF_STATUS_SUCCESS;
	unsigned long flags;

	if (!READ_ONCE(wma_injection_ctx.active) || !wma)
		return QDF_STATUS_SUCCESS;
	if (!chanfreq || monitor_vdev_id >= wma->max_bssid ||
	    !wma->interfaces[monitor_vdev_id].vdev)
		return QDF_STATUS_E_INVAL;

	mutex_lock(&wma_injection_ctx.lifecycle_lock);
	spin_lock_irqsave(&wma_injection_ctx.lock, flags);
	if (!wma_injection_ctx.active) {
		spin_unlock_irqrestore(&wma_injection_ctx.lock, flags);
		mutex_unlock(&wma_injection_ctx.lifecycle_lock);
		return QDF_STATUS_SUCCESS;
	}
	if (wma_injection_ctx.channel_hold_freq &&
	    wma_injection_ctx.channel_hold_vdev_id == monitor_vdev_id &&
	    wma_injection_ctx.channel_hold_freq != chanfreq &&
	    time_before(jiffies, wma_injection_ctx.channel_hold_until)) {
		spin_unlock_irqrestore(&wma_injection_ctx.lock, flags);
		mutex_unlock(&wma_injection_ctx.lifecycle_lock);
		return QDF_STATUS_E_ALREADY;
	}
	if (wma_injection_ctx.channel_change_paused) {
		spin_unlock_irqrestore(&wma_injection_ctx.lock, flags);
		mutex_unlock(&wma_injection_ctx.lifecycle_lock);
		return QDF_STATUS_E_BUSY;
	}
	wma_injection_ctx.paused = true;
	wma_injection_ctx.channel_change_paused = true;
	wma_injection_ctx.coex_resume_ready = false;
	spin_unlock_irqrestore(&wma_injection_ctx.lock, flags);
	cancel_delayed_work_sync(&wma_injection_ctx.retry_work);
	flush_work(&wma_injection_ctx.work);

	if (!wma_injection_wait_for_refill()) {
		wma_warn("Timed out draining injection refill for channel change");
		status = QDF_STATUS_E_TIMEOUT;
	} else {
		mutex_lock(&wma_injection_ctx.helper_lock);
		if (!wma_injection_wait_for_idle()) {
			wma_warn("Timed out draining injection for channel change");
			status = QDF_STATUS_E_BUSY;
		} else if ((READ_ONCE(helper->created) || helper->raw_owned) &&
			   (helper->monitor_vdev_id != monitor_vdev_id ||
			    helper->chanfreq != chanfreq)) {
			if (helper->native || !helper->created ||
			    helper->monitor_vdev_id != monitor_vdev_id ||
			    wma_injection_recreate_on_retune(wma)) {
				if (!__wma_injection_destroy_helper(wma))
					status = QDF_STATUS_E_AGAIN;
			} else if (!wma_injection_quiesce_raw(wma)) {
				status = QDF_STATUS_E_AGAIN;
			}
		}
		mutex_unlock(&wma_injection_ctx.helper_lock);
	}

	if (QDF_IS_STATUS_ERROR(status)) {
		spin_lock_irqsave(&wma_injection_ctx.lock, flags);
		wma_injection_ctx.channel_change_paused = false;
		wma_injection_ctx.paused = false;
		spin_unlock_irqrestore(&wma_injection_ctx.lock, flags);
	}
	mutex_unlock(&wma_injection_ctx.lifecycle_lock);
	if (QDF_IS_STATUS_ERROR(status))
		wma_injection_queue_work();

	return status;
}

void wma_injection_channel_change_end(void)
{
	unsigned long flags;
	bool resume = false;

	mutex_lock(&wma_injection_ctx.lifecycle_lock);
	spin_lock_irqsave(&wma_injection_ctx.lock, flags);
	if (wma_injection_ctx.channel_change_paused) {
		wma_injection_ctx.channel_change_paused = false;
		if (wma_injection_ctx.active) {
			wma_injection_ctx.paused = false;
			resume = true;
		}
	}
	spin_unlock_irqrestore(&wma_injection_ctx.lock, flags);
	mutex_unlock(&wma_injection_ctx.lifecycle_lock);

	if (resume)
		wma_injection_queue_work();
}

bool wma_injection_complete(void *wma_context, uint16_t desc_id,
			    uint32_t status)
{
	tp_wma_handle wma = wma_context;
	struct wma_injection_slot *slot;
	qdf_nbuf_t nbuf;

	if ((desc_id & ~WMA_INJECTION_DESC_MASK) != WMA_INJECTION_DESC_BASE)
		return false;
	slot = &wma_injection_ctx.slots[desc_id % WMA_INJECTION_SLOT_COUNT];
	spin_lock_bh(&wma_injection_ctx.lock);
	if (!slot->nbuf || slot->desc_id != desc_id || slot->direct_dp) {
		spin_unlock_bh(&wma_injection_ctx.lock);
		return true;
	}
	nbuf = slot->nbuf;
	qdf_mem_zero(slot, sizeof(*slot));
	if (wma_injection_ctx.in_flight)
		wma_injection_ctx.in_flight--;
	spin_unlock_bh(&wma_injection_ctx.lock);
	if (status != WMI_MGMT_TX_COMP_TYPE_COMPLETE_OK)
		wma_warn("Injection completion failed: desc=%u status=%u",
			 desc_id, status);
	wma_injection_unmap_free(wma, nbuf);
	wake_up_all(&wma_injection_ctx.idle_wait);
	if (wma_injection_ctx.active)
		wma_injection_queue_work();
	return true;
}

bool wma_injection_dp_complete(void *wma_context, qdf_nbuf_t nbuf,
			       int32_t status)
{
	uint16_t desc_id = QDF_NBUF_CB_MGMT_TXRX_DESC_ID(nbuf);
	struct wma_injection_slot *slot;
	bool found = false;

	(void)wma_context;

	if ((desc_id & ~WMA_INJECTION_DESC_MASK) != WMA_INJECTION_DESC_BASE)
		return false;
	slot = &wma_injection_ctx.slots[desc_id % WMA_INJECTION_SLOT_COUNT];
	spin_lock_bh(&wma_injection_ctx.lock);
	if (slot->nbuf == nbuf && slot->desc_id == desc_id && slot->direct_dp) {
		/* Status precedes DMA unmap and is not proof of returned ownership. */
		slot->completion_status = status;
		found = true;
	}
	spin_unlock_bh(&wma_injection_ctx.lock);

	return found;
}

void wma_injection_dp_release(qdf_nbuf_t nbuf, uint8_t slot_index)
{
	struct wma_injection_slot *slot;
	int32_t status = -ENODATA;
	bool refill = false;

	BUILD_BUG_ON(WMA_INJECTION_SLOT_COUNT != 256);
	/*
	 * DP has unmapped DMA and returned the descriptor. nbuf is now only an
	 * identity token: its memory, including skb->cb, may already be recycled.
	 * The slot stays reserved until here, so an identical recycled pointer in
	 * a different slot cannot release this transmission early.
	 */
	slot = &wma_injection_ctx.slots[slot_index];
	spin_lock_bh(&wma_injection_ctx.lock);
	if (slot->nbuf == nbuf && slot->direct_dp) {
		status = slot->completion_status;
		qdf_mem_zero(slot, sizeof(*slot));
		if (wma_injection_ctx.in_flight)
			wma_injection_ctx.in_flight--;
		refill = true;
	}
	spin_unlock_bh(&wma_injection_ctx.lock);

	if (refill)
		wake_up_all(&wma_injection_ctx.idle_wait);
	if (refill && wma_injection_ctx.active)
		wma_injection_refill(false);
	if (refill) {
		atomic64_inc(&injection_completed);
		if (status < 0)
			atomic64_inc(&injection_completion_unknown);
		else if (status == CDP_INJECTION_STATUS_SENT_NO_ACK)
			atomic64_inc(&injection_transmitted_noack);
		else if (status)
			atomic64_inc(&injection_completion_failed);
	}
}

void wma_injection_pre_stop_cleanup(void)
{
	struct wma_injection_helper *helper = &wma_injection_ctx.helper;
	qdf_nbuf_queue_t pending;
	qdf_nbuf_t nbuf;
	unsigned long flags;
	bool drained = false;

	if (!wma_injection_ctx.active)
		return;
	mutex_lock(&wma_injection_ctx.lifecycle_lock);
	spin_lock_irqsave(&wma_injection_ctx.lock, flags);
	wma_injection_ctx.paused = true;
	wma_injection_ctx.channel_change_paused = false;
	wma_injection_ctx.coex_resume_ready = false;
	wma_injection_ctx.channel_hold_until = 0;
	spin_unlock_irqrestore(&wma_injection_ctx.lock, flags);
	cancel_delayed_work_sync(&wma_injection_ctx.retry_work);
	flush_work(&wma_injection_ctx.work);
	/* A running refill can rearm the retry after the first cancellation. */
	cancel_delayed_work_sync(&wma_injection_ctx.retry_work);
	if (!wma_injection_wait_for_refill()) {
		wma_warn("Timed out draining injection refill before WLAN stop");
	} else {
		mutex_lock(&wma_injection_ctx.helper_lock);
		if (!wma_injection_wait_for_idle()) {
			wma_warn("Timed out draining injection before WLAN stop");
		} else {
			__wma_injection_destroy_helper(wma_injection_ctx.wma);
			drained = !helper->native && !helper->created &&
				  !helper->wmi_created && !helper->dp_attached;
		}
		mutex_unlock(&wma_injection_ctx.helper_lock);
	}
	/* Queued host buffers have no DMA owner and belong to the stopped session. */
	qdf_nbuf_queue_init(&pending);
	spin_lock_irqsave(&wma_injection_ctx.lock, flags);
	qdf_nbuf_queue_append(&pending, &wma_injection_ctx.pending);
	qdf_nbuf_queue_init(&wma_injection_ctx.pending);
	wma_injection_ctx.coex_resume_ready = drained &&
		wma_injection_ctx.active && !wma_injection_ctx.in_flight &&
		!atomic_read_acquire(&wma_injection_ctx.refill_busy);
	spin_unlock_irqrestore(&wma_injection_ctx.lock, flags);
	while ((nbuf = qdf_nbuf_queue_remove(&pending))) {
		qdf_nbuf_reset_ctxt(nbuf);
		qdf_nbuf_free(nbuf);
	}
	mutex_unlock(&wma_injection_ctx.lifecycle_lock);
}

static void wma_injection_init(tp_wma_handle wma)
{
	if (READ_ONCE(wma_injection_ctx.helper.native) ||
	    READ_ONCE(wma_injection_ctx.helper.raw_owned) ||
	    READ_ONCE(wma_injection_ctx.in_flight)) {
		wma_err("Refusing to overwrite an injection owner still awaiting completion");
		return;
	}
	wma_injection_power_init(wma->psoc);
	qdf_mem_zero(&wma_injection_ctx, sizeof(wma_injection_ctx));
	spin_lock_init(&wma_injection_ctx.lock);
	mutex_init(&wma_injection_ctx.helper_lock);
	mutex_init(&wma_injection_ctx.lifecycle_lock);
	qdf_nbuf_queue_init(&wma_injection_ctx.pending);
	atomic_set(&wma_injection_ctx.refill_busy, 0);
	init_waitqueue_head(&wma_injection_ctx.refill_wait);
	init_waitqueue_head(&wma_injection_ctx.idle_wait);
	init_waitqueue_head(&wma_injection_ctx.peer_map_wait);
	INIT_WORK(&wma_injection_ctx.work, wma_injection_work);
	INIT_DELAYED_WORK(&wma_injection_ctx.retry_work, wma_injection_retry_work);
	INIT_DELAYED_WORK(&wma_injection_ctx.reaper, wma_injection_reaper);
	wma_injection_ctx.wma = wma;
	wma_injection_ctx.active = true;
	wma_injection_ctx.coex_resume_ready = true;
	schedule_delayed_work(&wma_injection_ctx.reaper, HZ);
}

static void wma_injection_deinit(tp_wma_handle wma)
{
	unsigned long flags;
	qdf_nbuf_t nbuf;
	int i;

	spin_lock_irqsave(&wma_injection_ctx.lock, flags);
	wma_injection_ctx.active = false;
	wma_injection_ctx.paused = true;
	wma_injection_ctx.channel_change_paused = false;
	wma_injection_ctx.coex_resume_ready = false;
	spin_unlock_irqrestore(&wma_injection_ctx.lock, flags);
	wma_injection_power_init(NULL);
	cancel_delayed_work_sync(&wma_injection_ctx.reaper);
	cancel_delayed_work_sync(&wma_injection_ctx.retry_work);
	cancel_work_sync(&wma_injection_ctx.work);
	/* No refill may leave a timer referencing the next WMA context. */
	cancel_delayed_work_sync(&wma_injection_ctx.retry_work);
	mutex_lock(&wma_injection_ctx.lifecycle_lock);
	if (!wma_injection_wait_for_refill()) {
		wma_warn("Timed out draining injection refill during WMA deinit");
		wait_event(wma_injection_ctx.refill_wait,
			   !atomic_read_acquire(
				   &wma_injection_ctx.refill_busy));
	}
	mutex_lock(&wma_injection_ctx.helper_lock);
	if (!wma_injection_wait_for_idle()) {
		wma_warn("Timed out draining injection during WMA deinit");
	} else {
		__wma_injection_destroy_helper(wma);
	}
	mutex_unlock(&wma_injection_ctx.helper_lock);
	mutex_unlock(&wma_injection_ctx.lifecycle_lock);
	while ((nbuf = qdf_nbuf_queue_remove(&wma_injection_ctx.pending))) {
		qdf_nbuf_reset_ctxt(nbuf);
		qdf_nbuf_free(nbuf);
	}
	for (i = 0; i < WMA_INJECTION_SLOT_COUNT; i++) {
		bool direct_dp;

		spin_lock_bh(&wma_injection_ctx.lock);
		nbuf = wma_injection_ctx.slots[i].nbuf;
		direct_dp = wma_injection_ctx.slots[i].direct_dp;
		/* DP still owns these buffers until its completion/free callback. */
		if (!direct_dp) {
			qdf_mem_zero(&wma_injection_ctx.slots[i],
				     sizeof(wma_injection_ctx.slots[i]));
			if (nbuf && wma_injection_ctx.in_flight)
				wma_injection_ctx.in_flight--;
		}
		spin_unlock_bh(&wma_injection_ctx.lock);
		if (nbuf && !direct_dp)
			wma_injection_unmap_free(wma, nbuf);
	}
}
#endif /* FEATURE_FRAME_INJECTION_SUPPORT */
#include "wlan_mlo_mgr_sta.h"
#include "wlan_fw_offload_main.h"
#include "target_if_fwol.h"

struct wma_search_rate {
	int32_t rate;
	uint8_t flag;
};

#define WMA_MAX_OFDM_CCK_RATE_TBL_SIZE 12
/* In ofdm_cck_rate_tbl->flag, if bit 7 is 1 it's CCK, otherwise it ofdm.
 * Lower bit carries the ofdm/cck index for encoding the rate
 */
static struct wma_search_rate ofdm_cck_rate_tbl[WMA_MAX_OFDM_CCK_RATE_TBL_SIZE] = {
	{540, 4},               /* 4: OFDM 54 Mbps */
	{480, 0},               /* 0: OFDM 48 Mbps */
	{360, 5},               /* 5: OFDM 36 Mbps */
	{240, 1},               /* 1: OFDM 24 Mbps */
	{180, 6},               /* 6: OFDM 18 Mbps */
	{120, 2},               /* 2: OFDM 12 Mbps */
	{110, (1 << 7)},        /* 0: CCK 11 Mbps Long */
	{90, 7},                /* 7: OFDM 9 Mbps  */
	{60, 3},                /* 3: OFDM 6 Mbps  */
	{55, ((1 << 7) | 1)},   /* 1: CCK 5.5 Mbps Long */
	{20, ((1 << 7) | 2)},   /* 2: CCK 2 Mbps Long   */
	{10, ((1 << 7) | 3)} /* 3: CCK 1 Mbps Long   */
};

#define WMA_MAX_VHT20_RATE_TBL_SIZE 9
/* In vht20_400ns_rate_tbl flag carries the mcs index for encoding the rate */
static struct wma_search_rate vht20_400ns_rate_tbl[WMA_MAX_VHT20_RATE_TBL_SIZE] = {
	{867, 8},               /* MCS8 1SS short GI */
	{722, 7},               /* MCS7 1SS short GI */
	{650, 6},               /* MCS6 1SS short GI */
	{578, 5},               /* MCS5 1SS short GI */
	{433, 4},               /* MCS4 1SS short GI */
	{289, 3},               /* MCS3 1SS short GI */
	{217, 2},               /* MCS2 1SS short GI */
	{144, 1},               /* MCS1 1SS short GI */
	{72, 0} /* MCS0 1SS short GI */
};

/* In vht20_800ns_rate_tbl flag carries the mcs index for encoding the rate */
static struct wma_search_rate vht20_800ns_rate_tbl[WMA_MAX_VHT20_RATE_TBL_SIZE] = {
	{780, 8},               /* MCS8 1SS long GI */
	{650, 7},               /* MCS7 1SS long GI */
	{585, 6},               /* MCS6 1SS long GI */
	{520, 5},               /* MCS5 1SS long GI */
	{390, 4},               /* MCS4 1SS long GI */
	{260, 3},               /* MCS3 1SS long GI */
	{195, 2},               /* MCS2 1SS long GI */
	{130, 1},               /* MCS1 1SS long GI */
	{65, 0} /* MCS0 1SS long GI */
};

#define WMA_MAX_VHT40_RATE_TBL_SIZE 10
/* In vht40_400ns_rate_tbl flag carries the mcs index for encoding the rate */
static struct wma_search_rate vht40_400ns_rate_tbl[WMA_MAX_VHT40_RATE_TBL_SIZE] = {
	{2000, 9},              /* MCS9 1SS short GI */
	{1800, 8},              /* MCS8 1SS short GI */
	{1500, 7},              /* MCS7 1SS short GI */
	{1350, 6},              /* MCS6 1SS short GI */
	{1200, 5},              /* MCS5 1SS short GI */
	{900, 4},               /* MCS4 1SS short GI */
	{600, 3},               /* MCS3 1SS short GI */
	{450, 2},               /* MCS2 1SS short GI */
	{300, 1},               /* MCS1 1SS short GI */
	{150, 0},               /* MCS0 1SS short GI */
};

static struct wma_search_rate vht40_800ns_rate_tbl[WMA_MAX_VHT40_RATE_TBL_SIZE] = {
	{1800, 9},              /* MCS9 1SS long GI */
	{1620, 8},              /* MCS8 1SS long GI */
	{1350, 7},              /* MCS7 1SS long GI */
	{1215, 6},              /* MCS6 1SS long GI */
	{1080, 5},              /* MCS5 1SS long GI */
	{810, 4},               /* MCS4 1SS long GI */
	{540, 3},               /* MCS3 1SS long GI */
	{405, 2},               /* MCS2 1SS long GI */
	{270, 1},               /* MCS1 1SS long GI */
	{135, 0} /* MCS0 1SS long GI */
};

#define WMA_MAX_VHT80_RATE_TBL_SIZE 10
static struct wma_search_rate vht80_400ns_rate_tbl[WMA_MAX_VHT80_RATE_TBL_SIZE] = {
	{4333, 9},              /* MCS9 1SS short GI */
	{3900, 8},              /* MCS8 1SS short GI */
	{3250, 7},              /* MCS7 1SS short GI */
	{2925, 6},              /* MCS6 1SS short GI */
	{2600, 5},              /* MCS5 1SS short GI */
	{1950, 4},              /* MCS4 1SS short GI */
	{1300, 3},              /* MCS3 1SS short GI */
	{975, 2},               /* MCS2 1SS short GI */
	{650, 1},               /* MCS1 1SS short GI */
	{325, 0} /* MCS0 1SS short GI */
};

static struct wma_search_rate vht80_800ns_rate_tbl[WMA_MAX_VHT80_RATE_TBL_SIZE] = {
	{3900, 9},              /* MCS9 1SS long GI */
	{3510, 8},              /* MCS8 1SS long GI */
	{2925, 7},              /* MCS7 1SS long GI */
	{2633, 6},              /* MCS6 1SS long GI */
	{2340, 5},              /* MCS5 1SS long GI */
	{1755, 4},              /* MCS4 1SS long GI */
	{1170, 3},              /* MCS3 1SS long GI */
	{878, 2},               /* MCS2 1SS long GI */
	{585, 1},               /* MCS1 1SS long GI */
	{293, 0} /* MCS0 1SS long GI */
};

#define WMA_MAX_HT20_RATE_TBL_SIZE 8
static struct wma_search_rate ht20_400ns_rate_tbl[WMA_MAX_HT20_RATE_TBL_SIZE] = {
	{722, 7},               /* MCS7 1SS short GI */
	{650, 6},               /* MCS6 1SS short GI */
	{578, 5},               /* MCS5 1SS short GI */
	{433, 4},               /* MCS4 1SS short GI */
	{289, 3},               /* MCS3 1SS short GI */
	{217, 2},               /* MCS2 1SS short GI */
	{144, 1},               /* MCS1 1SS short GI */
	{72, 0} /* MCS0 1SS short GI */
};

static struct wma_search_rate ht20_800ns_rate_tbl[WMA_MAX_HT20_RATE_TBL_SIZE] = {
	{650, 7},               /* MCS7 1SS long GI */
	{585, 6},               /* MCS6 1SS long GI */
	{520, 5},               /* MCS5 1SS long GI */
	{390, 4},               /* MCS4 1SS long GI */
	{260, 3},               /* MCS3 1SS long GI */
	{195, 2},               /* MCS2 1SS long GI */
	{130, 1},               /* MCS1 1SS long GI */
	{65, 0} /* MCS0 1SS long GI */
};

#define WMA_MAX_HT40_RATE_TBL_SIZE 8
static struct wma_search_rate ht40_400ns_rate_tbl[WMA_MAX_HT40_RATE_TBL_SIZE] = {
	{1500, 7},              /* MCS7 1SS short GI */
	{1350, 6},              /* MCS6 1SS short GI */
	{1200, 5},              /* MCS5 1SS short GI */
	{900, 4},               /* MCS4 1SS short GI */
	{600, 3},               /* MCS3 1SS short GI */
	{450, 2},               /* MCS2 1SS short GI */
	{300, 1},               /* MCS1 1SS short GI */
	{150, 0} /* MCS0 1SS short GI */
};

static struct wma_search_rate ht40_800ns_rate_tbl[WMA_MAX_HT40_RATE_TBL_SIZE] = {
	{1350, 7},              /* MCS7 1SS long GI */
	{1215, 6},              /* MCS6 1SS long GI */
	{1080, 5},              /* MCS5 1SS long GI */
	{810, 4},               /* MCS4 1SS long GI */
	{540, 3},               /* MCS3 1SS long GI */
	{405, 2},               /* MCS2 1SS long GI */
	{270, 1},               /* MCS1 1SS long GI */
	{135, 0} /* MCS0 1SS long GI */
};

/**
 * wma_bin_search_rate() - binary search function to find rate
 * @tbl: rate table
 * @tbl_size: table size
 * @mbpsx10_rate: return mbps rate
 * @ret_flag: return flag
 *
 * Return: none
 */
static void wma_bin_search_rate(struct wma_search_rate *tbl, int32_t tbl_size,
				int32_t *mbpsx10_rate, uint8_t *ret_flag)
{
	int32_t upper, lower, mid;

	/* the table is descenting. index holds the largest value and the
	 * bottom index holds the smallest value
	 */

	upper = 0;              /* index 0 */
	lower = tbl_size - 1;   /* last index */

	if (*mbpsx10_rate >= tbl[upper].rate) {
		/* use the largest rate */
		*mbpsx10_rate = tbl[upper].rate;
		*ret_flag = tbl[upper].flag;
		return;
	} else if (*mbpsx10_rate <= tbl[lower].rate) {
		/* use the smallest rate */
		*mbpsx10_rate = tbl[lower].rate;
		*ret_flag = tbl[lower].flag;
		return;
	}
	/* now we do binery search to get the floor value */
	while (lower - upper > 1) {
		mid = (upper + lower) >> 1;
		if (*mbpsx10_rate == tbl[mid].rate) {
			/* found the exact match */
			*mbpsx10_rate = tbl[mid].rate;
			*ret_flag = tbl[mid].flag;
			return;
		}
		/* not found. if mid's rate is larger than input move
		 * upper to mid. If mid's rate is larger than input
		 * move lower to mid.
		 */
		if (*mbpsx10_rate > tbl[mid].rate)
			lower = mid;
		else
			upper = mid;
	}
	/* after the bin search the index is the ceiling of rate */
	*mbpsx10_rate = tbl[upper].rate;
	*ret_flag = tbl[upper].flag;
	return;
}

/**
 * wma_fill_ofdm_cck_mcast_rate() - fill ofdm cck mcast rate
 * @mbpsx10_rate: mbps rates
 * @nss: nss
 * @rate: rate
 *
 * Return: QDF status
 */
static QDF_STATUS wma_fill_ofdm_cck_mcast_rate(int32_t mbpsx10_rate,
					       uint8_t nss, uint8_t *rate)
{
	uint8_t idx = 0;

	wma_bin_search_rate(ofdm_cck_rate_tbl, WMA_MAX_OFDM_CCK_RATE_TBL_SIZE,
			    &mbpsx10_rate, &idx);

	/* if bit 7 is set it uses CCK */
	if (idx & 0x80)
		*rate |= (1 << 6) | (idx & 0xF); /* set bit 6 to 1 for CCK */
	else
		*rate |= (idx & 0xF);
	return QDF_STATUS_SUCCESS;
}

/**
 * wma_set_ht_vht_mcast_rate() - set ht/vht mcast rate
 * @shortgi: short guard interval
 * @mbpsx10_rate: mbps rates
 * @sgi_idx: shortgi index
 * @sgi_rate: shortgi rate
 * @lgi_idx: longgi index
 * @lgi_rate: longgi rate
 * @premable: preamble
 * @rate: rate
 * @streaming_rate: streaming rate
 *
 * Return: none
 */
static void wma_set_ht_vht_mcast_rate(uint32_t shortgi, int32_t mbpsx10_rate,
				      uint8_t sgi_idx, int32_t sgi_rate,
				      uint8_t lgi_idx, int32_t lgi_rate,
				      uint8_t premable, uint8_t *rate,
				      int32_t *streaming_rate)
{
	if (shortgi == 0) {
		*rate |= (premable << 6) | (lgi_idx & 0xF);
		*streaming_rate = lgi_rate;
	} else {
		*rate |= (premable << 6) | (sgi_idx & 0xF);
		*streaming_rate = sgi_rate;
	}
}

/**
 * wma_fill_ht20_mcast_rate() - fill ht20 mcast rate
 * @shortgi: short guard interval
 * @mbpsx10_rate: mbps rates
 * @nss: nss
 * @rate: rate
 * @streaming_rate: streaming rate
 *
 * Return: QDF status
 */
static QDF_STATUS wma_fill_ht20_mcast_rate(uint32_t shortgi,
					   int32_t mbpsx10_rate, uint8_t nss,
					   uint8_t *rate,
					   int32_t *streaming_rate)
{
	uint8_t sgi_idx = 0, lgi_idx = 0;
	int32_t sgi_rate, lgi_rate;

	if (nss == 1)
		mbpsx10_rate = mbpsx10_rate >> 1;

	sgi_rate = mbpsx10_rate;
	lgi_rate = mbpsx10_rate;
	if (shortgi)
		wma_bin_search_rate(ht20_400ns_rate_tbl,
				    WMA_MAX_HT20_RATE_TBL_SIZE, &sgi_rate,
				    &sgi_idx);
	else
		wma_bin_search_rate(ht20_800ns_rate_tbl,
				    WMA_MAX_HT20_RATE_TBL_SIZE, &lgi_rate,
				    &lgi_idx);

	wma_set_ht_vht_mcast_rate(shortgi, mbpsx10_rate, sgi_idx, sgi_rate,
				  lgi_idx, lgi_rate, 2, rate, streaming_rate);
	if (nss == 1)
		*streaming_rate = *streaming_rate << 1;
	return QDF_STATUS_SUCCESS;
}

/**
 * wma_fill_ht40_mcast_rate() - fill ht40 mcast rate
 * @shortgi: short guard interval
 * @mbpsx10_rate: mbps rates
 * @nss: nss
 * @rate: rate
 * @streaming_rate: streaming rate
 *
 * Return: QDF status
 */
static QDF_STATUS wma_fill_ht40_mcast_rate(uint32_t shortgi,
					   int32_t mbpsx10_rate, uint8_t nss,
					   uint8_t *rate,
					   int32_t *streaming_rate)
{
	uint8_t sgi_idx = 0, lgi_idx = 0;
	int32_t sgi_rate, lgi_rate;

	/* for 2x2 divide the rate by 2 */
	if (nss == 1)
		mbpsx10_rate = mbpsx10_rate >> 1;

	sgi_rate = mbpsx10_rate;
	lgi_rate = mbpsx10_rate;
	if (shortgi)
		wma_bin_search_rate(ht40_400ns_rate_tbl,
				    WMA_MAX_HT40_RATE_TBL_SIZE, &sgi_rate,
				    &sgi_idx);
	else
		wma_bin_search_rate(ht40_800ns_rate_tbl,
				    WMA_MAX_HT40_RATE_TBL_SIZE, &lgi_rate,
				    &lgi_idx);

	wma_set_ht_vht_mcast_rate(shortgi, mbpsx10_rate, sgi_idx, sgi_rate,
				  lgi_idx, lgi_rate, 2, rate, streaming_rate);

	return QDF_STATUS_SUCCESS;
}

/**
 * wma_fill_vht20_mcast_rate() - fill vht20 mcast rate
 * @shortgi: short guard interval
 * @mbpsx10_rate: mbps rates
 * @nss: nss
 * @rate: rate
 * @streaming_rate: streaming rate
 *
 * Return: QDF status
 */
static QDF_STATUS wma_fill_vht20_mcast_rate(uint32_t shortgi,
					    int32_t mbpsx10_rate, uint8_t nss,
					    uint8_t *rate,
					    int32_t *streaming_rate)
{
	uint8_t sgi_idx = 0, lgi_idx = 0;
	int32_t sgi_rate, lgi_rate;

	/* for 2x2 divide the rate by 2 */
	if (nss == 1)
		mbpsx10_rate = mbpsx10_rate >> 1;

	sgi_rate = mbpsx10_rate;
	lgi_rate = mbpsx10_rate;
	if (shortgi)
		wma_bin_search_rate(vht20_400ns_rate_tbl,
				    WMA_MAX_VHT20_RATE_TBL_SIZE, &sgi_rate,
				    &sgi_idx);
	else
		wma_bin_search_rate(vht20_800ns_rate_tbl,
				    WMA_MAX_VHT20_RATE_TBL_SIZE, &lgi_rate,
				    &lgi_idx);

	wma_set_ht_vht_mcast_rate(shortgi, mbpsx10_rate, sgi_idx, sgi_rate,
				  lgi_idx, lgi_rate, 3, rate, streaming_rate);
	if (nss == 1)
		*streaming_rate = *streaming_rate << 1;
	return QDF_STATUS_SUCCESS;
}

/**
 * wma_fill_vht40_mcast_rate() - fill vht40 mcast rate
 * @shortgi: short guard interval
 * @mbpsx10_rate: mbps rates
 * @nss: nss
 * @rate: rate
 * @streaming_rate: streaming rate
 *
 * Return: QDF status
 */
static QDF_STATUS wma_fill_vht40_mcast_rate(uint32_t shortgi,
					    int32_t mbpsx10_rate, uint8_t nss,
					    uint8_t *rate,
					    int32_t *streaming_rate)
{
	uint8_t sgi_idx = 0, lgi_idx = 0;
	int32_t sgi_rate, lgi_rate;

	/* for 2x2 divide the rate by 2 */
	if (nss == 1)
		mbpsx10_rate = mbpsx10_rate >> 1;

	sgi_rate = mbpsx10_rate;
	lgi_rate = mbpsx10_rate;
	if (shortgi)
		wma_bin_search_rate(vht40_400ns_rate_tbl,
				    WMA_MAX_VHT40_RATE_TBL_SIZE, &sgi_rate,
				    &sgi_idx);
	else
		wma_bin_search_rate(vht40_800ns_rate_tbl,
				    WMA_MAX_VHT40_RATE_TBL_SIZE, &lgi_rate,
				    &lgi_idx);

	wma_set_ht_vht_mcast_rate(shortgi, mbpsx10_rate,
				  sgi_idx, sgi_rate, lgi_idx, lgi_rate,
				  3, rate, streaming_rate);
	if (nss == 1)
		*streaming_rate = *streaming_rate << 1;
	return QDF_STATUS_SUCCESS;
}

/**
 * wma_fill_vht80_mcast_rate() - fill vht80 mcast rate
 * @shortgi: short guard interval
 * @mbpsx10_rate: mbps rates
 * @nss: nss
 * @rate: rate
 * @streaming_rate: streaming rate
 *
 * Return: QDF status
 */
static QDF_STATUS wma_fill_vht80_mcast_rate(uint32_t shortgi,
					    int32_t mbpsx10_rate, uint8_t nss,
					    uint8_t *rate,
					    int32_t *streaming_rate)
{
	uint8_t sgi_idx = 0, lgi_idx = 0;
	int32_t sgi_rate, lgi_rate;

	/* for 2x2 divide the rate by 2 */
	if (nss == 1)
		mbpsx10_rate = mbpsx10_rate >> 1;

	sgi_rate = mbpsx10_rate;
	lgi_rate = mbpsx10_rate;
	if (shortgi)
		wma_bin_search_rate(vht80_400ns_rate_tbl,
				    WMA_MAX_VHT80_RATE_TBL_SIZE, &sgi_rate,
				    &sgi_idx);
	else
		wma_bin_search_rate(vht80_800ns_rate_tbl,
				    WMA_MAX_VHT80_RATE_TBL_SIZE, &lgi_rate,
				    &lgi_idx);

	wma_set_ht_vht_mcast_rate(shortgi, mbpsx10_rate, sgi_idx, sgi_rate,
				  lgi_idx, lgi_rate, 3, rate, streaming_rate);
	if (nss == 1)
		*streaming_rate = *streaming_rate << 1;
	return QDF_STATUS_SUCCESS;
}

/**
 * wma_fill_ht_mcast_rate() - fill ht mcast rate
 * @shortgi: short guard interval
 * @chwidth: channel width
 * @chanmode: channel mode
 * @mhz: frequency
 * @mbpsx10_rate: mbps rates
 * @nss: nss
 * @rate: rate
 * @streaming_rate: streaming rate
 *
 * Return: QDF status
 */
static QDF_STATUS wma_fill_ht_mcast_rate(uint32_t shortgi,
					 uint32_t chwidth, int32_t mbpsx10_rate,
					 uint8_t nss, uint8_t *rate,
					 int32_t *streaming_rate)
{
	int32_t ret = 0;

	*streaming_rate = 0;
	if (chwidth == 0)
		ret = wma_fill_ht20_mcast_rate(shortgi, mbpsx10_rate,
					       nss, rate, streaming_rate);
	else if (chwidth == 1)
		ret = wma_fill_ht40_mcast_rate(shortgi, mbpsx10_rate,
					       nss, rate, streaming_rate);
	else
		wma_err("Error, Invalid chwidth enum %d", chwidth);
	return (*streaming_rate != 0) ? QDF_STATUS_SUCCESS : QDF_STATUS_E_INVAL;
}

/**
 * wma_fill_vht_mcast_rate() - fill vht mcast rate
 * @shortgi: short guard interval
 * @chwidth: channel width
 * @chanmode: channel mode
 * @mhz: frequency
 * @mbpsx10_rate: mbps rates
 * @nss: nss
 * @rate: rate
 * @streaming_rate: streaming rate
 *
 * Return: QDF status
 */
static QDF_STATUS wma_fill_vht_mcast_rate(uint32_t shortgi,
					  uint32_t chwidth,
					  int32_t mbpsx10_rate, uint8_t nss,
					  uint8_t *rate,
					  int32_t *streaming_rate)
{
	int32_t ret = 0;

	*streaming_rate = 0;
	if (chwidth == 0)
		ret = wma_fill_vht20_mcast_rate(shortgi, mbpsx10_rate, nss,
						rate, streaming_rate);
	else if (chwidth == 1)
		ret = wma_fill_vht40_mcast_rate(shortgi, mbpsx10_rate, nss,
						rate, streaming_rate);
	else if (chwidth == 2)
		ret = wma_fill_vht80_mcast_rate(shortgi, mbpsx10_rate, nss,
						rate, streaming_rate);
	else
		wma_err("chwidth enum %d not supported", chwidth);
	return (*streaming_rate != 0) ? QDF_STATUS_SUCCESS : QDF_STATUS_E_INVAL;
}

#define WMA_MCAST_1X1_CUT_OFF_RATE 2000
/**
 * wma_encode_mc_rate() - fill mc rates
 * @shortgi: short guard interval
 * @chwidth: channel width
 * @chanmode: channel mode
 * @mhz: frequency
 * @mbpsx10_rate: mbps rates
 * @nss: nss
 * @rate: rate
 *
 * Return: QDF status
 */
static QDF_STATUS wma_encode_mc_rate(uint32_t shortgi, uint32_t chwidth,
			     A_UINT32 mhz, int32_t mbpsx10_rate, uint8_t nss,
			     uint8_t *rate)
{
	int32_t ret = 0;

	/* nss input value: 0 - 1x1; 1 - 2x2; 2 - 3x3
	 * the phymode selection is based on following assumption:
	 * (1) if the app specifically requested 1x1 or 2x2 we hornor it
	 * (2) if mbpsx10_rate <= 540: always use BG
	 * (3) 540 < mbpsx10_rate <= 2000: use 1x1 HT/VHT
	 * (4) 2000 < mbpsx10_rate: use 2x2 HT/VHT
	 */
	wma_debug("Input: nss = %d, mbpsx10 = 0x%x, chwidth = %d, shortgi = %d",
		  nss, mbpsx10_rate, chwidth, shortgi);
	if ((mbpsx10_rate & 0x40000000) && nss > 0) {
		/* bit 30 indicates user inputted nss,
		 * bit 28 and 29 used to encode nss
		 */
		uint8_t user_nss = (mbpsx10_rate & 0x30000000) >> 28;

		nss = (user_nss < nss) ? user_nss : nss;
		/* zero out bits 19 - 21 to recover the actual rate */
		mbpsx10_rate &= ~0x70000000;
	} else if (mbpsx10_rate <= WMA_MCAST_1X1_CUT_OFF_RATE) {
		/* if the input rate is less or equal to the
		 * 1x1 cutoff rate we use 1x1 only
		 */
		nss = 0;
	}
	/* encode NSS bits (bit 4, bit 5) */
	*rate = (nss & 0x3) << 4;
	/* if mcast input rate exceeds the ofdm/cck max rate 54mpbs
	 * we try to choose best ht/vht mcs rate
	 */
	if (540 < mbpsx10_rate) {
		/* cannot use ofdm/cck, choose closest ht/vht mcs rate */
		uint8_t rate_ht = *rate;
		uint8_t rate_vht = *rate;
		int32_t stream_rate_ht = 0;
		int32_t stream_rate_vht = 0;
		int32_t stream_rate = 0;

		ret = wma_fill_ht_mcast_rate(shortgi, chwidth, mbpsx10_rate,
					     nss, &rate_ht,
					     &stream_rate_ht);
		if (ret != QDF_STATUS_SUCCESS)
			stream_rate_ht = 0;
		if (mhz < WMA_2_4_GHZ_MAX_FREQ) {
			/* not in 5 GHZ frequency */
			*rate = rate_ht;
			stream_rate = stream_rate_ht;
			goto ht_vht_done;
		}
		/* capable doing 11AC mcast so that search vht tables */
		ret = wma_fill_vht_mcast_rate(shortgi, chwidth, mbpsx10_rate,
					      nss, &rate_vht,
					      &stream_rate_vht);
		if (ret != QDF_STATUS_SUCCESS) {
			if (stream_rate_ht != 0)
				ret = QDF_STATUS_SUCCESS;
			*rate = rate_ht;
			stream_rate = stream_rate_ht;
			goto ht_vht_done;
		}
		if (stream_rate_ht == 0) {
			/* only vht rate available */
			*rate = rate_vht;
			stream_rate = stream_rate_vht;
		} else {
			/* set ht as default first */
			*rate = rate_ht;
			stream_rate = stream_rate_ht;
			if (stream_rate < mbpsx10_rate) {
				if (mbpsx10_rate <= stream_rate_vht ||
				    stream_rate < stream_rate_vht) {
					*rate = rate_vht;
					stream_rate = stream_rate_vht;
				}
			} else {
				if (stream_rate_vht >= mbpsx10_rate &&
				    stream_rate_vht < stream_rate) {
					*rate = rate_vht;
					stream_rate = stream_rate_vht;
				}
			}
		}
ht_vht_done:
		wma_debug("NSS = %d, freq = %d", nss, mhz);
		wma_debug("input_rate = %d, chwidth = %d rate = 0x%x, streaming_rate = %d",
			 mbpsx10_rate, chwidth, *rate, stream_rate);
	} else {
		if (mbpsx10_rate > 0)
			ret = wma_fill_ofdm_cck_mcast_rate(mbpsx10_rate,
							   nss, rate);
		else
			*rate = 0xFF;

		wma_debug("NSS = %d, input_rate = %d, rate = 0x%x",
			  nss, mbpsx10_rate, *rate);
	}
	return ret;
}

/**
 * wma_cp_stats_set_rate_flag() - set rate flags within cp_stats priv object
 * @wma: wma handle
 * @vdev_id: vdev id
 *
 * Return: none
 */
static void wma_cp_stats_set_rate_flag(tp_wma_handle wma, uint8_t vdev_id)
{
	struct wlan_objmgr_vdev *vdev;
	struct wlan_objmgr_psoc *psoc = wma->psoc;
	struct wma_txrx_node *iface = &wma->interfaces[vdev_id];
	uint32_t rate_flag;
	QDF_STATUS status;

	vdev = wlan_objmgr_get_vdev_by_id_from_psoc(psoc, vdev_id,
						    WLAN_LEGACY_WMA_ID);
	if (!vdev) {
		wma_err("vdev not found for id: %d", vdev_id);
		return;
	}

	status = wma_get_vdev_rate_flag(iface->vdev, &rate_flag);
	if (QDF_IS_STATUS_ERROR(status)) {
		wma_err("vdev not found for id: %d", vdev_id);
		wlan_objmgr_vdev_release_ref(vdev, WLAN_LEGACY_WMA_ID);
		return;
	}
	ucfg_mc_cp_stats_set_rate_flags(vdev, rate_flag);
	wlan_objmgr_vdev_release_ref(vdev, WLAN_LEGACY_WMA_ID);
}

#ifdef WLAN_FEATURE_11AX
/**
 * wma_set_bss_rate_flags_he() - set rate flags based on BSS capability
 * @rate_flags: rate_flags pointer
 * @add_bss: add_bss params
 *
 * Return: QDF_STATUS
 */
static QDF_STATUS wma_set_bss_rate_flags_he(enum tx_rate_info *rate_flags,
					    struct bss_params *add_bss)
{
	if (!add_bss->he_capable)
		return QDF_STATUS_E_NOSUPPORT;

	*rate_flags |= wma_get_he_rate_flags(add_bss->ch_width);

	wma_debug("he_capable %d rate_flags 0x%x", add_bss->he_capable,
		  *rate_flags);
	return QDF_STATUS_SUCCESS;
}

static bool wma_get_bss_he_capable(struct bss_params *add_bss)
{
	return add_bss->he_capable;
}
#else
static QDF_STATUS wma_set_bss_rate_flags_he(enum tx_rate_info *rate_flags,
					    struct bss_params *add_bss)
{
	return QDF_STATUS_E_NOSUPPORT;
}

static bool wma_get_bss_he_capable(struct bss_params *add_bss)
{
	return false;
}
#endif

enum tx_rate_info wma_get_vht_rate_flags(enum phy_ch_width ch_width)
{
	enum tx_rate_info rate_flags = 0;

	if (ch_width == CH_WIDTH_80P80MHZ)
		rate_flags |= TX_RATE_VHT160 | TX_RATE_VHT80 | TX_RATE_VHT40 |
				TX_RATE_VHT20;
	if (ch_width == CH_WIDTH_160MHZ)
		rate_flags |= TX_RATE_VHT160 | TX_RATE_VHT80 | TX_RATE_VHT40 |
				TX_RATE_VHT20;
	if (ch_width == CH_WIDTH_80MHZ)
		rate_flags |= TX_RATE_VHT80 | TX_RATE_VHT40 | TX_RATE_VHT20;
	else if (ch_width)
		rate_flags |= TX_RATE_VHT40 | TX_RATE_VHT20;
	else
		rate_flags |= TX_RATE_VHT20;
	return rate_flags;
}

enum tx_rate_info wma_get_ht_rate_flags(enum phy_ch_width ch_width)
{
	enum tx_rate_info rate_flags = 0;

	if (ch_width)
		rate_flags |= TX_RATE_HT40 | TX_RATE_HT20;
	else
		rate_flags |= TX_RATE_HT20;

	return rate_flags;
}

enum tx_rate_info wma_get_he_rate_flags(enum phy_ch_width ch_width)
{
	enum tx_rate_info rate_flags = 0;

	if (ch_width == CH_WIDTH_160MHZ ||
	    ch_width == CH_WIDTH_80P80MHZ)
		rate_flags |= TX_RATE_HE160 | TX_RATE_HE80 | TX_RATE_HE40 |
				TX_RATE_HE20;
	else if (ch_width == CH_WIDTH_80MHZ)
		rate_flags |= TX_RATE_HE80 | TX_RATE_HE40 | TX_RATE_HE20;
	else if (ch_width)
		rate_flags |= TX_RATE_HE40 | TX_RATE_HE20;
	else
		rate_flags |= TX_RATE_HE20;

	return rate_flags;
}

void wma_set_bss_rate_flags(tp_wma_handle wma, uint8_t vdev_id,
			    struct bss_params *add_bss)
{
	struct wma_txrx_node *iface = &wma->interfaces[vdev_id];
	struct vdev_mlme_obj *vdev_mlme;
	enum tx_rate_info *rate_flags;
	QDF_STATUS qdf_status;

	vdev_mlme = wlan_vdev_mlme_get_cmpt_obj(iface->vdev);
	if (!vdev_mlme) {
		wma_err("Failed to get mlme obj for vdev_%d", vdev_id);
		return;
	}
	rate_flags = &vdev_mlme->mgmt.rate_info.rate_flags;
	*rate_flags = 0;

	qdf_status = wma_set_bss_rate_flags_eht(rate_flags, add_bss);
	if (QDF_IS_STATUS_ERROR(qdf_status)) {
		if (QDF_STATUS_SUCCESS !=
			wma_set_bss_rate_flags_he(rate_flags, add_bss)) {
			if (add_bss->vhtCapable)
				*rate_flags = wma_get_vht_rate_flags(add_bss->ch_width);
			/* avoid to conflict with htCapable flag */
			else if (add_bss->htCapable)
				*rate_flags |= wma_get_ht_rate_flags(add_bss->ch_width);
		}
	}

	if (add_bss->staContext.fShortGI20Mhz ||
	    add_bss->staContext.fShortGI40Mhz)
		*rate_flags |= TX_RATE_SGI;

	if (!add_bss->htCapable && !add_bss->vhtCapable &&
	    !wma_get_bss_he_capable(add_bss) &&
	    !wma_get_bss_eht_capable(add_bss))
		*rate_flags = TX_RATE_LEGACY;

	wma_debug("capable: vht %u, ht %u, rate_flags %x, ch_width %d",
		  add_bss->vhtCapable, add_bss->htCapable,
		  *rate_flags, add_bss->ch_width);

	wma_cp_stats_set_rate_flag(wma, vdev_id);
}

void wma_set_vht_txbf_cfg(struct mac_context *mac, uint8_t vdev_id)
{
	wmi_vdev_txbf_en txbf_en = {0};
	QDF_STATUS status;
	tp_wma_handle wma = cds_get_context(QDF_MODULE_ID_WMA);

	if (!wma)
		return;

	txbf_en.sutxbfee = mac->mlme_cfg->vht_caps.vht_cap_info.su_bformee;
	txbf_en.mutxbfee =
		mac->mlme_cfg->vht_caps.vht_cap_info.enable_mu_bformee;
	txbf_en.sutxbfer = mac->mlme_cfg->vht_caps.vht_cap_info.su_bformer;

	status = wma_vdev_set_param(wma->wmi_handle, vdev_id,
				    wmi_vdev_param_txbf,
				    *((A_UINT8 *)&txbf_en));
	if (QDF_IS_STATUS_ERROR(status))
		wma_err("failed to set VHT TXBF(status = %d)", status);
}

/**
 * wmi_unified_send_txbf() - set txbf parameter to fw
 * @wma: wma handle
 * @params: txbf parameters
 *
 * Return: 0 for success or error code
 */
int32_t wmi_unified_send_txbf(tp_wma_handle wma, tpAddStaParams params)
{
	wmi_vdev_txbf_en txbf_en = {0};

	/* This is set when Other partner is Bformer
	 * and we are capable bformee(enabled both in ini and fw)
	 */
	txbf_en.sutxbfee = params->vhtTxBFCapable;
	txbf_en.mutxbfee = params->vhtTxMUBformeeCapable;
	txbf_en.sutxbfer = params->enable_su_tx_bformer;

	/* When MU TxBfee is set, SU TxBfee must be set by default */
	if (txbf_en.mutxbfee)
		txbf_en.sutxbfee = txbf_en.mutxbfee;

	wma_debug("txbf_en.sutxbfee %d txbf_en.mutxbfee %d, sutxbfer %d",
		 txbf_en.sutxbfee, txbf_en.mutxbfee, txbf_en.sutxbfer);

	return wma_vdev_set_param(wma->wmi_handle,
						params->smesessionId,
						wmi_vdev_param_txbf,
						*((A_UINT8 *) &txbf_en));
}

/**
 * wma_data_tx_ack_work_handler() - process data tx ack
 * @ack_work: work structure
 *
 * Return: none
 */
static void wma_data_tx_ack_work_handler(void *ack_work)
{
	struct wma_tx_ack_work_ctx *work;
	tp_wma_handle wma_handle;
	wma_tx_ota_comp_callback ack_cb;

	work = (struct wma_tx_ack_work_ctx *)ack_work;

	wma_handle = work->wma_handle;
	if (!wma_handle || cds_is_load_or_unload_in_progress()) {
		wma_err("Driver load/unload in progress");
		goto free_frame;
	}

	wma_debug("Data Tx Ack Cb Status %d", work->status);
	ack_cb = wma_handle->umac_data_ota_ack_cb;
	if (!ack_cb) {
		wma_err("Data Tx Ack Cb is NULL");
		goto free_frame;
	}

	ack_cb(wma_handle->mac_context, work->frame, work->status,
	       NULL);
	goto end;

free_frame:
	if (work->frame)
		qdf_nbuf_free(work->frame);

end:
	qdf_mem_free(work);

	if (wma_handle) {
		wma_handle->umac_data_ota_ack_cb = NULL;
		wma_handle->last_umac_data_nbuf = NULL;
		wma_handle->ack_work_ctx = NULL;
	}
}

/**
 * wma_data_tx_ack_comp_hdlr() - handles tx data ack completion
 * @context: context with which the handler is registered
 * @netbuf: tx data nbuf
 * @err: status of tx completion
 *
 * This is the cb registered with TxRx for
 * Ack Complete
 *
 * Return: none
 */
void
wma_data_tx_ack_comp_hdlr(void *wma_context, qdf_nbuf_t netbuf, int32_t status)
{
	tp_wma_handle wma_handle = (tp_wma_handle) wma_context;
	struct wma_tx_ack_work_ctx *ack_work;
	QDF_STATUS qdf_status;

	if (wma_validate_handle(wma_handle))
		return;

	if (!netbuf) {
		wma_debug("netbuf is NULL");
		return;
	}

	/*
	 * if netBuf does not match with pending nbuf then just free the
	 * netbuf and do not call ack cb
	 */
	if (wma_handle->last_umac_data_nbuf != netbuf) {
		wma_err("nbuf does not match but umac_data_ota_ack_cb is %s null",
			wma_handle->umac_data_ota_ack_cb ? "not" : "");
		goto free_nbuf;
	}

	if (!wma_handle->umac_data_ota_ack_cb) {
		wma_err_rl("ota_ack cb not registered");
		goto free_nbuf;
	}

	ack_work = qdf_mem_malloc(sizeof(struct wma_tx_ack_work_ctx));
	if (ack_work) {
		wma_handle->ack_work_ctx = ack_work;

		ack_work->wma_handle = wma_handle;
		ack_work->sub_type = 0;
		ack_work->status = status;
		ack_work->frame = netbuf;

		/*
		 * free of the netbuf will be done by the scheduled work so
		 * just do unmap here
		 */
		qdf_nbuf_unmap_single(wma_handle->qdf_dev, netbuf,
				      QDF_DMA_TO_DEVICE);

		qdf_status = qdf_create_work(0, &ack_work->ack_cmp_work,
					     wma_data_tx_ack_work_handler,
					     ack_work);
		if (QDF_IS_STATUS_ERROR(qdf_status)) {
			qdf_nbuf_free(netbuf);
			wma_err("Failed to create TX ack work");
			return;
		}

		qdf_sched_work(0, &ack_work->ack_cmp_work);
		return;
	}

free_nbuf:
	/* unmap and freeing the tx buf as txrx is not taking care */
	qdf_nbuf_unmap_single(wma_handle->qdf_dev, netbuf, QDF_DMA_TO_DEVICE);
	qdf_nbuf_free(netbuf);
}

/**
 * wma_check_txrx_chainmask() - check txrx chainmask
 * @num_rf_chains: number of rf chains
 * @cmd_value: command value
 *
 * Return: QDF_STATUS_SUCCESS for success or error code
 */
QDF_STATUS wma_check_txrx_chainmask(int num_rf_chains, int cmd_value)
{
	if ((cmd_value > WMA_MAX_RF_CHAINS(num_rf_chains)) ||
	    (cmd_value < WMA_MIN_RF_CHAINS)) {
		wma_err("Requested value %d over the range", cmd_value);
		return QDF_STATUS_E_INVAL;
	}
	return QDF_STATUS_SUCCESS;
}

/**
 * wma_set_enable_disable_mcc_adaptive_scheduler() -enable/disable mcc scheduler
 * @mcc_adaptive_scheduler: enable/disable
 *
 * This function enable/disable mcc adaptive scheduler in fw.
 *
 * Return: QDF_STATUS_SUCCESS for success or error code
 */
QDF_STATUS wma_set_enable_disable_mcc_adaptive_scheduler(uint32_t
							 mcc_adaptive_scheduler)
{
	tp_wma_handle wma = NULL;
	uint32_t pdev_id;

	wma = cds_get_context(QDF_MODULE_ID_WMA);
	if (!wma)
		return QDF_STATUS_E_FAULT;

	/*
	 * Since there could be up to two instances of OCS in FW (one per MAC),
	 * FW provides the option of enabling and disabling MAS on a per MAC
	 * basis. But, Host does not have enable/disable option for individual
	 * MACs. So, FW agreed for the Host to send down a 'pdev id' of 0.
	 * When 'pdev id' of 0 is used, FW treats this as a SOC level command
	 * and applies the same value to both MACs. Irrespective of the value
	 * of 'WMI_SERVICE_DEPRECATED_REPLACE', the pdev id needs to be '0'
	 * (SOC level) for WMI_RESMGR_ADAPTIVE_OCS_ENABLE_DISABLE_CMDID
	 */
	pdev_id = WMI_PDEV_ID_SOC;

	return wmi_unified_set_enable_disable_mcc_adaptive_scheduler_cmd(
			wma->wmi_handle, mcc_adaptive_scheduler, pdev_id);
}

/**
 * wma_set_mcc_channel_time_latency() -set MCC channel time latency
 * @wma: wma handle
 * @mcc_channel: mcc channel
 * @mcc_channel_time_latency: MCC channel time latency.
 *
 * Currently used to set time latency for an MCC vdev/adapter using operating
 * channel of it and channel number. The info is provided run time using
 * iwpriv command: iwpriv <wlan0 | p2p0> setMccLatency <latency in ms>.
 *
 * Return: QDF status
 */
QDF_STATUS wma_set_mcc_channel_time_latency(tp_wma_handle wma,
	uint32_t mcc_channel, uint32_t mcc_channel_time_latency)
{
	bool mcc_adapt_sch = false;
	struct mac_context *mac = NULL;
	uint32_t channel1 = mcc_channel;
	uint32_t chan1_freq = cds_chan_to_freq(channel1);

	if (!wma) {
		wma_err("NULL wma ptr. Exiting");
		QDF_ASSERT(0);
		return QDF_STATUS_E_FAILURE;
	}
	mac = cds_get_context(QDF_MODULE_ID_PE);
	if (!mac) {
		QDF_ASSERT(0);
		return QDF_STATUS_E_FAILURE;
	}

	/* First step is to confirm if MCC is active */
	if (!lim_is_in_mcc(mac)) {
		wma_err("MCC is not active. Exiting");
		QDF_ASSERT(0);
		return QDF_STATUS_E_FAILURE;
	}
	/* Confirm MCC adaptive scheduler feature is disabled */
	if (policy_mgr_get_dynamic_mcc_adaptive_sch(mac->psoc,
						    &mcc_adapt_sch) ==
	    QDF_STATUS_SUCCESS) {
		if (mcc_adapt_sch) {
			wma_debug("Can't set channel latency while MCC ADAPTIVE SCHED is enabled. Exit");
			return QDF_STATUS_SUCCESS;
		}
	} else {
		wma_err("Failed to get value for MCC_ADAPTIVE_SCHED, "
			 "Exit w/o setting latency");
		QDF_ASSERT(0);
		return QDF_STATUS_E_FAILURE;
	}

	return wmi_unified_set_mcc_channel_time_latency_cmd(wma->wmi_handle,
						chan1_freq,
						mcc_channel_time_latency);
}

/**
 * wma_set_mcc_channel_time_quota() -set MCC channel time quota
 * @wma: wma handle
 * @adapter_1_chan_number: adapter 1 channel number
 * @adapter_1_quota: adapter 1 quota
 * @adapter_2_chan_number: adapter 2 channel number
 * @band_1: Band bitmap for @adapter_1_chan_number
 * @band_2: Band bitmap for @adapter_2_chan_number
 *
 * Currently used to set time quota for 2 MCC vdevs/adapters using (operating
 * channel, quota) for each mode . The info is provided run time using
 * iwpriv command: iwpriv <wlan0 | p2p0> setMccQuota <quota in ms>.
 * Note: the quota provided in command is for the same mode in cmd. HDD
 * checks if MCC mode is active, gets the second mode and its operating chan.
 * Quota for the 2nd role is calculated as 100 - quota of first mode.
 *
 * Return: QDF status
 */
QDF_STATUS wma_set_mcc_channel_time_quota(tp_wma_handle wma,
		uint32_t adapter_1_chan_number,	uint32_t adapter_1_quota,
		uint32_t adapter_2_chan_number, uint8_t band_1, uint8_t band_2)
{
	bool mcc_adapt_sch = false;
	struct mac_context *mac = NULL;
	uint32_t chan1_freq;
	uint32_t chan2_freq;

	if (!wma) {
		wma_err("NULL wma ptr. Exiting");
		QDF_ASSERT(0);
		return QDF_STATUS_E_FAILURE;
	}
	mac = cds_get_context(QDF_MODULE_ID_PE);
	if (!mac) {
		QDF_ASSERT(0);
		return QDF_STATUS_E_FAILURE;
	}

	/* First step is to confirm if MCC is active */
	if (!lim_is_in_mcc(mac)) {
		wma_debug("MCC is not active. Exiting");
		QDF_ASSERT(0);
		return QDF_STATUS_E_FAILURE;
	}

	chan1_freq = wlan_reg_chan_band_to_freq(wma->pdev,
						adapter_1_chan_number,
						BIT(band_1));
	chan2_freq = wlan_reg_chan_band_to_freq(wma->pdev,
						adapter_2_chan_number,
						BIT(band_2));

	/* Confirm MCC adaptive scheduler feature is disabled */
	if (policy_mgr_get_dynamic_mcc_adaptive_sch(mac->psoc,
						    &mcc_adapt_sch) ==
	    QDF_STATUS_SUCCESS) {
		if (mcc_adapt_sch) {
			wma_debug("Can't set channel quota while MCC_ADAPTIVE_SCHED is enabled. Exit");
			return QDF_STATUS_SUCCESS;
		}
	} else {
		wma_err("Failed to retrieve WNI_CFG_ENABLE_MCC_ADAPTIVE_SCHED. Exit");
		QDF_ASSERT(0);
		return QDF_STATUS_E_FAILURE;
	}

	return wmi_unified_set_mcc_channel_time_quota_cmd(wma->wmi_handle,
						chan1_freq,
						adapter_1_quota,
						chan2_freq);
}

#define MAX_VDEV_PROCESS_RATE_PARAMS 2
/* params being sent:
 * wmi_vdev_param_sgi
 * wmi_vdev_param_mcast_data_rate
 */
QDF_STATUS wma_process_rate_update_indicate(tp_wma_handle wma,
					    tSirRateUpdateInd *
					    pRateUpdateParams)
{
	int32_t ret = 0;
	uint8_t vdev_id = 0;
	int32_t mbpsx10_rate = -1;
	uint32_t paramid;
	uint8_t rate = 0;
	uint32_t short_gi, rate_flag;
	struct wma_txrx_node *intr = wma->interfaces;
	QDF_STATUS status;
	struct dev_set_param setparam[MAX_VDEV_PROCESS_RATE_PARAMS] = {};
	uint8_t index = 0;

	/* Get the vdev id */
	if (wma_find_vdev_id_by_addr(wma, pRateUpdateParams->bssid.bytes,
				     &vdev_id)) {
		wma_err("vdev handle is invalid for "QDF_MAC_ADDR_FMT,
			 QDF_MAC_ADDR_REF(pRateUpdateParams->bssid.bytes));
		qdf_mem_free(pRateUpdateParams);
		return QDF_STATUS_E_INVAL;
	}
	short_gi = intr[vdev_id].config.shortgi;

	status = wma_get_vdev_rate_flag(intr[vdev_id].vdev, &rate_flag);
	if (QDF_IS_STATUS_ERROR(status)) {
		wma_err("Failed to get rate_flag for VDEV_%d", vdev_id);
		qdf_mem_free(pRateUpdateParams);
		return QDF_STATUS_E_INVAL;
	}

	if (short_gi == 0)
		short_gi = (rate_flag & TX_RATE_SGI) ? true : false;
	/* first check if reliable TX mcast rate is used. If not check the bcast
	 * Then is mcast. Mcast rate is saved in mcastDataRate24GHz
	 */
	if (pRateUpdateParams->reliableMcastDataRateTxFlag > 0) {
		mbpsx10_rate = pRateUpdateParams->reliableMcastDataRate;
		paramid = wmi_vdev_param_mcast_data_rate;
		if (pRateUpdateParams->
		    reliableMcastDataRateTxFlag & TX_RATE_SGI)
			short_gi = 1;   /* upper layer specified short GI */
	} else if (pRateUpdateParams->bcastDataRate > -1) {
		mbpsx10_rate = pRateUpdateParams->bcastDataRate;
		paramid = wmi_vdev_param_bcast_data_rate;
	} else {
		mbpsx10_rate = pRateUpdateParams->mcastDataRate24GHz;
		paramid = wmi_vdev_param_mcast_data_rate;
		if (pRateUpdateParams->
		    mcastDataRate24GHzTxFlag & TX_RATE_SGI)
			short_gi = 1;   /* upper layer specified short GI */
	}
	wma_debug("dev_id = %d, dev_type = %d, dev_mode = %d,",
		 vdev_id, intr[vdev_id].type,
		 pRateUpdateParams->dev_mode);
	wma_debug("mac = "QDF_MAC_ADDR_FMT", config.shortgi = %d, rate_flags = 0x%x",
		 QDF_MAC_ADDR_REF(pRateUpdateParams->bssid.bytes),
		 intr[vdev_id].config.shortgi, rate_flag);
	ret = wma_encode_mc_rate(short_gi, intr[vdev_id].config.chwidth,
				 intr[vdev_id].ch_freq, mbpsx10_rate,
				 pRateUpdateParams->nss, &rate);
	if (ret != QDF_STATUS_SUCCESS) {
		wma_err("Error, Invalid input rate value");
		qdf_mem_free(pRateUpdateParams);
		return ret;
	}

	ret = mlme_check_index_setparam(setparam, wmi_vdev_param_sgi, short_gi,
					index++, MAX_VDEV_PROCESS_RATE_PARAMS);
	if (QDF_IS_STATUS_ERROR(status)) {
		wma_debug("failed at wmi_vdev_param_sgi");
		goto error;
	}

	ret = mlme_check_index_setparam(setparam, paramid, rate, index++,
					MAX_VDEV_PROCESS_RATE_PARAMS);
	if (QDF_IS_STATUS_ERROR(status)) {
		wma_debug("failed at paramid:%d", paramid);
		goto error;
	}

	ret = wma_send_multi_pdev_vdev_set_params(MLME_VDEV_SETPARAM,
						  vdev_id, setparam, index);
	if (QDF_IS_STATUS_ERROR(ret))
		wma_debug("failed to send vdev set params");
error:
	qdf_mem_free(pRateUpdateParams);
	return ret;
}

/**
 * wma_mgmt_tx_ack_comp_hdlr() - handles tx ack mgmt completion
 * @context: context with which the handler is registered
 * @netbuf: tx mgmt nbuf
 * @status: status of tx completion
 *
 * This is callback registered with TxRx for
 * Ack Complete.
 *
 * Return: none
 */
static void
wma_mgmt_tx_ack_comp_hdlr(void *wma_context, qdf_nbuf_t netbuf, int32_t status)
{
	tp_wma_handle wma_handle = (tp_wma_handle) wma_context;
	struct wlan_objmgr_pdev *pdev = (struct wlan_objmgr_pdev *)
					wma_handle->pdev;
	struct wmi_mgmt_params mgmt_params = {};
	uint16_t desc_id;
	uint8_t vdev_id;

	desc_id = QDF_NBUF_CB_MGMT_TXRX_DESC_ID(netbuf);
#ifdef FEATURE_FRAME_INJECTION_SUPPORT
	if (desc_id == WMA_MGMT_TX_INJECTION_DESC_ID) {
		qdf_nbuf_free(netbuf);
		return;
	}
#endif
	vdev_id = mgmt_txrx_get_vdev_id(pdev, desc_id);

	mgmt_params.vdev_id = vdev_id;
	mgmt_txrx_tx_completion_handler(pdev, desc_id, status, &mgmt_params);
}

/**
 * wma_mgmt_tx_dload_comp_hldr() - handles tx mgmt completion
 * @context: context with which the handler is registered
 * @netbuf: tx mgmt nbuf
 * @status: status of tx completion
 *
 * This function calls registered download callback while sending mgmt packet.
 *
 * Return: none
 */
static void
wma_mgmt_tx_dload_comp_hldr(void *wma_context, qdf_nbuf_t netbuf,
			    int32_t status)
{
	QDF_STATUS qdf_status = QDF_STATUS_SUCCESS;

	tp_wma_handle wma_handle = (tp_wma_handle) wma_context;
	void *mac_context = wma_handle->mac_context;

#ifdef FEATURE_FRAME_INJECTION_SUPPORT
	if (QDF_NBUF_CB_MGMT_TXRX_DESC_ID(netbuf) ==
	    WMA_MGMT_TX_INJECTION_DESC_ID)
		return;
#endif

	wma_debug("Tx Complete Status %d", status);

	if (!wma_handle->tx_frm_download_comp_cb) {
		wma_err("Tx Complete Cb not registered by umac");
		return;
	}

	/* Call Tx Mgmt Complete Callback registered by umac */
	wma_handle->tx_frm_download_comp_cb(mac_context, netbuf, 0);

	/* Reset Callback */
	wma_handle->tx_frm_download_comp_cb = NULL;

	/* Set the Tx Mgmt Complete Event */
	qdf_status = qdf_event_set(&wma_handle->tx_frm_download_comp_event);
	if (!QDF_IS_STATUS_SUCCESS(qdf_status))
		wma_alert("Event Set failed - tx_frm_comp_event");
}

/**
 * wma_tx_attach() - attach tx related callbacks
 * @pwmaCtx: wma context
 *
 * attaches tx fn with underlying layer.
 *
 * Return: QDF status
 */
QDF_STATUS wma_tx_attach(tp_wma_handle wma_handle)
{
	/* Get the Vos Context */
	struct cds_context *cds_handle =
		(struct cds_context *) (wma_handle->cds_context);

	/* Get the txRx Pdev ID */
	uint8_t pdev_id = WMI_PDEV_ID_SOC;
	void *soc = cds_get_context(QDF_MODULE_ID_SOC);

	/* Register for Tx Management Frames */
	cdp_mgmt_tx_cb_set(soc, pdev_id, 0,
			   wma_mgmt_tx_dload_comp_hldr,
			   wma_mgmt_tx_ack_comp_hdlr, wma_handle);

	/* Register callback to send PEER_UNMAP_RESPONSE cmd*/
	if (cdp_cfg_get_peer_unmap_conf_support(soc))
		cdp_peer_unmap_sync_cb_set(soc, pdev_id,
					   wma_peer_unmap_conf_cb);

	/* Store the Mac Context */
	wma_handle->mac_context = cds_handle->mac_context;

#ifdef FEATURE_FRAME_INJECTION_SUPPORT
	wma_injection_init(wma_handle);
#endif

	return QDF_STATUS_SUCCESS;
}

/**
 * wma_tx_detach() - detach tx related callbacks
 * @tp_wma_handle: wma context
 *
 * Deregister with TxRx for Tx Mgmt Download and Ack completion.
 *
 * Return: QDF status
 */
QDF_STATUS wma_tx_detach(tp_wma_handle wma_handle)
{
	void *soc = cds_get_context(QDF_MODULE_ID_SOC);

	/* Get the txRx Pdev ID */
	uint8_t pdev_id = WMI_PDEV_ID_SOC;

#ifdef FEATURE_FRAME_INJECTION_SUPPORT
	wma_injection_deinit(wma_handle);
#endif

	if (!soc)
		return QDF_STATUS_E_FAILURE;

	if (pdev_id != OL_TXRX_INVALID_PDEV_ID) {
		/* Deregister with TxRx for Tx Mgmt completion call back */
		cdp_mgmt_tx_cb_set(soc, pdev_id, 0, NULL, NULL, NULL);
	}

	/* Reset Tx Frm Callbacks */
	wma_handle->tx_frm_download_comp_cb = NULL;

	/* Reset Tx Data Frame Ack Cb */
	wma_handle->umac_data_ota_ack_cb = NULL;

	/* Reset last Tx Data Frame nbuf ptr */
	wma_handle->last_umac_data_nbuf = NULL;

	return QDF_STATUS_SUCCESS;
}

#if defined(QCA_LL_LEGACY_TX_FLOW_CONTROL) || \
	defined(QCA_LL_TX_FLOW_CONTROL_V2) || defined(CONFIG_HL_SUPPORT)
static void wma_process_vdev_tx_pause_evt(void *soc,
					  tp_wma_handle wma,
					  wmi_tx_pause_event_fixed_param *event,
					  uint8_t vdev_id)
{
	/* PAUSE action, add bitmap */
	if (event->action == ACTION_PAUSE) {
		/* Exclude TDLS_OFFCHAN_CHOP from vdev based pauses */
		if (event->pause_type == PAUSE_TYPE_CHOP_TDLS_OFFCHAN) {
			cdp_fc_vdev_pause(soc, vdev_id,
					  OL_TXQ_PAUSE_REASON_FW,
					  event->pause_type);
		} else {
			/*
			 * Now only support per-dev pause so it is not
			 * necessary to pause a paused queue again.
			 */
			if (!wma_vdev_get_pause_bitmap(vdev_id))
				cdp_fc_vdev_pause(soc, vdev_id,
						  OL_TXQ_PAUSE_REASON_FW,
						  event->pause_type);

			wma_vdev_set_pause_bit(vdev_id,
					       event->pause_type);
		}
	}
	/* UNPAUSE action, clean bitmap */
	else if (event->action == ACTION_UNPAUSE) {
		/* Exclude TDLS_OFFCHAN_CHOP from vdev based pauses */
		if (event->pause_type == PAUSE_TYPE_CHOP_TDLS_OFFCHAN) {
			cdp_fc_vdev_unpause(soc, vdev_id,
					    OL_TXQ_PAUSE_REASON_FW,
					    event->pause_type);
		} else {
		/* Handle unpause only if already paused */
			if (wma_vdev_get_pause_bitmap(vdev_id)) {
				wma_vdev_clear_pause_bit(vdev_id,
							 event->pause_type);

				if (wma->interfaces[vdev_id].pause_bitmap)
					return;

				/* PAUSE BIT MAP is cleared
				 * UNPAUSE VDEV
				 */
				cdp_fc_vdev_unpause(soc, vdev_id,
						    OL_TXQ_PAUSE_REASON_FW,
						    event->pause_type);
			}
		}
	} else {
		wma_err("Not Valid Action Type %d", event->action);
	}
}

int wma_mcc_vdev_tx_pause_evt_handler(void *handle, uint8_t *event,
				      uint32_t len)
{
	tp_wma_handle wma = (tp_wma_handle) handle;
	WMI_TX_PAUSE_EVENTID_param_tlvs *param_buf;
	wmi_tx_pause_event_fixed_param *wmi_event;
	uint8_t vdev_id;
	A_UINT32 vdev_map;
	void *soc = cds_get_context(QDF_MODULE_ID_SOC);

	param_buf = (WMI_TX_PAUSE_EVENTID_param_tlvs *) event;
	if (!param_buf) {
		wma_err("Invalid roam event buffer");
		return -EINVAL;
	}

	if (ucfg_pmo_get_wow_bus_suspend(wma->psoc)) {
		wma_debug("Suspend is in progress: Pause/Unpause Tx is NoOp");
		return 0;
	}

	if (!soc)
		return -EINVAL;

	wmi_event = param_buf->fixed_param;
	vdev_map = wmi_event->vdev_map;
	/* FW mapped vdev from ID
	 * vdev_map = (1 << vdev_id)
	 * So, host should unmap to ID
	 */
	for (vdev_id = 0; vdev_map != 0 && vdev_id < wma->max_bssid;
	     vdev_id++) {
		if (!(vdev_map & 0x1)) {
			/* No Vdev */
		} else {
			if (!wma->interfaces[vdev_id].vdev) {
				wma_err("vdev is NULL for %d", vdev_id);
				/* Test Next VDEV */
				vdev_map >>= 1;
				continue;
			}

			wma_process_vdev_tx_pause_evt(soc, wma,
						      wmi_event,
						      vdev_id);

			wma_debug
				("vdev_id %d, pause_map 0x%x, pause type %d, action %d",
				vdev_id, wma_vdev_get_pause_bitmap(vdev_id),
				wmi_event->pause_type, wmi_event->action);
		}
		/* Test Next VDEV */
		vdev_map >>= 1;
	}

	return 0;
}

#endif /* QCA_LL_LEGACY_TX_FLOW_CONTROL */

#ifdef FW_THERMAL_THROTTLE_SUPPORT
/**
 * wma_update_thermal_mitigation_to_fw - update thermal mitigation to fw
 * @wma: wma handle
 * @thermal_level: thermal level
 *
 * This function sends down thermal mitigation params to the fw
 *
 * Returns: QDF_STATUS_SUCCESS for success otherwise failure
 */
static QDF_STATUS wma_update_thermal_mitigation_to_fw(tp_wma_handle wma,
						      u_int8_t thermal_level)
{
	struct thermal_mitigation_params therm_data = {0};

	/* Check if vdev is in mcc, if in mcc set dc value as 10, else 100 */
	therm_data.dc = 100;
	therm_data.enable = 1;
	therm_data.levelconf[0].dcoffpercent =
		wma->thermal_mgmt_info.throttle_duty_cycle_tbl[thermal_level];
	therm_data.levelconf[0].priority = 0;
	therm_data.num_thermal_conf = 1;

	return wmi_unified_thermal_mitigation_param_cmd_send(wma->wmi_handle,
							     &therm_data);
}
#else /* FW_THERMAL_THROTTLE_SUPPORT */
/**
 * wma_update_thermal_mitigation_to_fw - update thermal mitigation to fw
 * @wma: wma handle
 * @thermal_level: thermal level
 *
 * This function sends down thermal mitigation params to the fw
 *
 * Returns: QDF_STATUS_SUCCESS for success otherwise failure
 */
static QDF_STATUS wma_update_thermal_mitigation_to_fw(tp_wma_handle wma,
						      u_int8_t thermal_level)
{
	return QDF_STATUS_SUCCESS;
}
#endif

/**
 * wma_update_thermal_cfg_to_fw() - update thermal configuration to FW
 * @wma: Pointer to WMA handle
 *
 * This function update thermal configuration to FW
 *
 * Returns: QDF_STATUS_SUCCESS for success otherwise failure
 */
static QDF_STATUS wma_update_thermal_cfg_to_fw(tp_wma_handle wma)
{
	t_thermal_cmd_params thermal_params = {0};

	/* Get the temperature thresholds to set in firmware */
	thermal_params.minTemp =
		wma->thermal_mgmt_info.thermalLevels[WLAN_WMA_THERMAL_LEVEL_0].
		minTempThreshold;
	thermal_params.maxTemp =
		wma->thermal_mgmt_info.thermalLevels[WLAN_WMA_THERMAL_LEVEL_0].
		maxTempThreshold;
	thermal_params.thermalEnable =
		wma->thermal_mgmt_info.thermalMgmtEnabled;
	thermal_params.thermal_action = wma->thermal_mgmt_info.thermal_action;

	wma_debug("TM sending to fw: min_temp %d max_temp %d enable %d act %d",
		  thermal_params.minTemp, thermal_params.maxTemp,
		  thermal_params.thermalEnable, thermal_params.thermal_action);

	return wma_set_thermal_mgmt(wma, thermal_params);
}

/**
 * wma_process_init_thermal_info() - initialize thermal info
 * @wma: Pointer to WMA handle
 * @pThermalParams: Pointer to thermal mitigation parameters
 *
 * This function initializes the thermal management table in WMA,
 * sends down the initial temperature thresholds to the firmware
 * and configures the throttle period in the tx rx module
 *
 * Returns: QDF_STATUS_SUCCESS for success otherwise failure
 */
QDF_STATUS wma_process_init_thermal_info(tp_wma_handle wma,
					 t_thermal_mgmt *pThermalParams)
{
	QDF_STATUS qdf_status = QDF_STATUS_SUCCESS;
#ifdef FW_THERMAL_THROTTLE_SUPPORT
	int i = 0;
#endif /* FW_THERMAL_THROTTLE_SUPPORT */

	if (!wma || !pThermalParams) {
		wma_err("TM Invalid input");
		return QDF_STATUS_E_FAILURE;
	}

	wma_debug("TM enable %d period %d action %d",
		  pThermalParams->thermalMgmtEnabled,
		  pThermalParams->throttlePeriod,
		  pThermalParams->thermal_action);

	wma_nofl_debug("Throttle Duty Cycle Level in percentage:\n"
		 "0 %d\n"
		 "1 %d\n"
		 "2 %d\n"
		 "3 %d\n"
		 "4 %d\n"
		 "5 %d",
		 pThermalParams->throttle_duty_cycle_tbl[0],
		 pThermalParams->throttle_duty_cycle_tbl[1],
		 pThermalParams->throttle_duty_cycle_tbl[2],
		 pThermalParams->throttle_duty_cycle_tbl[3],
		 pThermalParams->throttle_duty_cycle_tbl[4],
		 pThermalParams->throttle_duty_cycle_tbl[5]);

	wma->thermal_mgmt_info.thermalMgmtEnabled =
		pThermalParams->thermalMgmtEnabled;
	wma->thermal_mgmt_info.thermalLevels[0].minTempThreshold =
		pThermalParams->thermalLevels[0].minTempThreshold;
	wma->thermal_mgmt_info.thermalLevels[0].maxTempThreshold =
		pThermalParams->thermalLevels[0].maxTempThreshold;
	wma->thermal_mgmt_info.thermalLevels[1].minTempThreshold =
		pThermalParams->thermalLevels[1].minTempThreshold;
	wma->thermal_mgmt_info.thermalLevels[1].maxTempThreshold =
		pThermalParams->thermalLevels[1].maxTempThreshold;
	wma->thermal_mgmt_info.thermalLevels[2].minTempThreshold =
		pThermalParams->thermalLevels[2].minTempThreshold;
	wma->thermal_mgmt_info.thermalLevels[2].maxTempThreshold =
		pThermalParams->thermalLevels[2].maxTempThreshold;
	wma->thermal_mgmt_info.thermalLevels[3].minTempThreshold =
		pThermalParams->thermalLevels[3].minTempThreshold;
	wma->thermal_mgmt_info.thermalLevels[3].maxTempThreshold =
		pThermalParams->thermalLevels[3].maxTempThreshold;
	wma->thermal_mgmt_info.thermalLevels[4].minTempThreshold =
		pThermalParams->thermalLevels[4].minTempThreshold;
	wma->thermal_mgmt_info.thermalLevels[4].maxTempThreshold =
		pThermalParams->thermalLevels[4].maxTempThreshold;
	wma->thermal_mgmt_info.thermalLevels[5].minTempThreshold =
		pThermalParams->thermalLevels[5].minTempThreshold;
	wma->thermal_mgmt_info.thermalLevels[5].maxTempThreshold =
		pThermalParams->thermalLevels[5].maxTempThreshold;
	wma->thermal_mgmt_info.thermalCurrLevel = WLAN_WMA_THERMAL_LEVEL_0;
	wma->thermal_mgmt_info.thermal_action = pThermalParams->thermal_action;
	wma_nofl_debug("TM level min max:\n"
		 "0 %d   %d\n"
		 "1 %d   %d\n"
		 "2 %d   %d\n"
		 "3 %d   %d\n"
		 "4 %d   %d\n"
		 "5 %d   %d",
		 wma->thermal_mgmt_info.thermalLevels[0].minTempThreshold,
		 wma->thermal_mgmt_info.thermalLevels[0].maxTempThreshold,
		 wma->thermal_mgmt_info.thermalLevels[1].minTempThreshold,
		 wma->thermal_mgmt_info.thermalLevels[1].maxTempThreshold,
		 wma->thermal_mgmt_info.thermalLevels[2].minTempThreshold,
		 wma->thermal_mgmt_info.thermalLevels[2].maxTempThreshold,
		 wma->thermal_mgmt_info.thermalLevels[3].minTempThreshold,
		 wma->thermal_mgmt_info.thermalLevels[3].maxTempThreshold,
		 wma->thermal_mgmt_info.thermalLevels[4].minTempThreshold,
		 wma->thermal_mgmt_info.thermalLevels[4].maxTempThreshold,
		 wma->thermal_mgmt_info.thermalLevels[5].minTempThreshold,
		 wma->thermal_mgmt_info.thermalLevels[5].maxTempThreshold);

#ifdef FW_THERMAL_THROTTLE_SUPPORT
	for (i = 0; i < THROTTLE_LEVEL_MAX; i++)
		wma->thermal_mgmt_info.throttle_duty_cycle_tbl[i] =
				pThermalParams->throttle_duty_cycle_tbl[i];
#endif /* FW_THERMAL_THROTTLE_SUPPORT */

	if (wma->thermal_mgmt_info.thermalMgmtEnabled) {
		if (!wma->fw_therm_throt_support) {
			cdp_throttle_init_period(
				cds_get_context(QDF_MODULE_ID_SOC),
				WMI_PDEV_ID_SOC, pThermalParams->throttlePeriod,
				&pThermalParams->throttle_duty_cycle_tbl[0]);
		} else {
			qdf_status = wma_update_thermal_mitigation_to_fw(
					wma, WLAN_WMA_THERMAL_LEVEL_0);
			if (QDF_STATUS_SUCCESS != qdf_status)
				return qdf_status;
		}
		qdf_status = wma_update_thermal_cfg_to_fw(wma);
	}
	return qdf_status;
}

/**
 * wma_set_thermal_level_ind() - send SME set thermal level indication message
 * @level:  thermal level
 *
 * Send SME SET_THERMAL_LEVEL_IND message
 *
 * Returns: none
 */
static void wma_set_thermal_level_ind(u_int8_t level)
{
	QDF_STATUS qdf_status = QDF_STATUS_SUCCESS;
	struct scheduler_msg sme_msg = {0};

	wma_info("Thermal level: %d", level);

	sme_msg.type = eWNI_SME_SET_THERMAL_LEVEL_IND;
	sme_msg.bodyptr = NULL;
	sme_msg.bodyval = level;

	qdf_status = scheduler_post_message(QDF_MODULE_ID_WMA,
					    QDF_MODULE_ID_SME,
					    QDF_MODULE_ID_SME, &sme_msg);
	if (!QDF_IS_STATUS_SUCCESS(qdf_status))
		wma_err("Fail to post set thermal level ind msg");
}

/**
 * wma_process_set_thermal_level() - sets thermal level
 * @wma: Pointer to WMA handle
 * @thermal_level : Thermal level
 *
 * This function sets the new thermal throttle level in the
 * txrx module and sends down the corresponding temperature
 * thresholds to the firmware
 *
 * Returns: QDF_STATUS_SUCCESS for success otherwise failure
 */
QDF_STATUS wma_process_set_thermal_level(tp_wma_handle wma,
					 uint8_t thermal_level)
{
	if (!wma) {
		wma_err("TM Invalid input");
		return QDF_STATUS_E_FAILURE;
	}

	wma_debug("TM set level %d", thermal_level);

	/* Check if thermal mitigation is enabled */
	if (!wma->thermal_mgmt_info.thermalMgmtEnabled) {
		wma_err("Thermal mgmt is not enabled, ignoring set level command");
		return QDF_STATUS_E_FAILURE;
	}

	if (thermal_level >= WLAN_WMA_MAX_THERMAL_LEVELS) {
		wma_err("Invalid thermal level set %d", thermal_level);
		return QDF_STATUS_E_FAILURE;
	}

	if (thermal_level == wma->thermal_mgmt_info.thermalCurrLevel) {
		wma_debug("Current level %d is same as the set level, ignoring",
			 wma->thermal_mgmt_info.thermalCurrLevel);
		return QDF_STATUS_SUCCESS;
	}

	wma->thermal_mgmt_info.thermalCurrLevel = thermal_level;

	cdp_throttle_set_level(cds_get_context(QDF_MODULE_ID_SOC),
			       WMI_PDEV_ID_SOC, thermal_level);

	/* Send SME SET_THERMAL_LEVEL_IND message */
	wma_set_thermal_level_ind(thermal_level);

	return QDF_STATUS_SUCCESS;
}


/**
 * wma_set_thermal_mgmt() - set thermal mgmt command to fw
 * @wma_handle: Pointer to WMA handle
 * @thermal_info: Thermal command information
 *
 * This function sends the thermal management command
 * to the firmware
 *
 * Return: QDF_STATUS_SUCCESS for success otherwise failure
 */
QDF_STATUS wma_set_thermal_mgmt(tp_wma_handle wma_handle,
				t_thermal_cmd_params thermal_info)
{
	struct thermal_cmd_params mgmt_thermal_info = {0};

	if (!wma_handle) {
		wma_err("Invalid input");
		QDF_ASSERT(0);
		return QDF_STATUS_E_FAILURE;
	}

	mgmt_thermal_info.min_temp = thermal_info.minTemp;
	mgmt_thermal_info.max_temp = thermal_info.maxTemp;
	mgmt_thermal_info.thermal_enable = thermal_info.thermalEnable;
	mgmt_thermal_info.thermal_action = thermal_info.thermal_action;

	return wmi_unified_set_thermal_mgmt_cmd(wma_handle->wmi_handle,
						&mgmt_thermal_info);
}

/**
 * wma_thermal_mgmt_get_level() - returns throttle level
 * @handle: Pointer to WMA handle
 * @temp: temperature
 *
 * This function returns the thermal(throttle) level
 * given the temperature
 *
 * Return: thermal (throttle) level
 */
static uint8_t wma_thermal_mgmt_get_level(void *handle, uint32_t temp)
{
	tp_wma_handle wma = (tp_wma_handle) handle;
	int i;
	uint8_t level;

	level = i = wma->thermal_mgmt_info.thermalCurrLevel;
	while (temp < wma->thermal_mgmt_info.thermalLevels[i].minTempThreshold
	       && i > 0) {
		i--;
		level = i;
	}

	i = wma->thermal_mgmt_info.thermalCurrLevel;
	while (temp > wma->thermal_mgmt_info.thermalLevels[i].maxTempThreshold
	       && i < (WLAN_WMA_MAX_THERMAL_LEVELS - 1)) {
		i++;
		level = i;
	}

	wma_warn("Change thermal level from %d -> %d",
		 wma->thermal_mgmt_info.thermalCurrLevel, level);

	return level;
}

/**
 * wms_thermal_level_to_host() - Convert wma thermal level to host enum
 * @level: current thermal throttle level
 *
 * Return: host thermal throttle level
 */
static enum thermal_throttle_level
wma_thermal_level_to_host(uint8_t level)
{
	switch (level) {
	case WLAN_WMA_THERMAL_LEVEL_0:
		return THERMAL_FULLPERF;
	case WLAN_WMA_THERMAL_LEVEL_1:
	case WLAN_WMA_THERMAL_LEVEL_2:
	case WLAN_WMA_THERMAL_LEVEL_3:
		return THERMAL_MITIGATION;
	case WLAN_WMA_THERMAL_LEVEL_4:
		return THERMAL_SHUTOFF;
	case WLAN_WMA_THERMAL_LEVEL_5:
		return THERMAL_SHUTDOWN_TARGET;
	default:
		return THERMAL_UNKNOWN;
	}
}

/**
 * wma_thermal_mgmt_evt_handler() - thermal mgmt event handler
 * @wma_handle: Pointer to WMA handle
 * @event: Thermal event information
 * @len: length of the event
 *
 * This function handles the thermal mgmt event from the firmware
 *
 * Return: 0 for success otherwise failure
 */
int wma_thermal_mgmt_evt_handler(void *handle, uint8_t *event, uint32_t len)
{
	tp_wma_handle wma;
	wmi_thermal_mgmt_event_fixed_param *tm_event;
	uint8_t thermal_level;
	t_thermal_cmd_params thermal_params = {0};
	WMI_THERMAL_MGMT_EVENTID_param_tlvs *param_buf;
	struct wlan_objmgr_psoc *psoc;
	struct thermal_throttle_info info = {0};

	if (!event || !handle) {
		wma_err("Invalid thermal mitigation event buffer");
		return -EINVAL;
	}

	wma = (tp_wma_handle) handle;

	if (wma_validate_handle(wma))
		return -EINVAL;

	psoc = wma->psoc;
	if (!psoc) {
		wma_err("NULL psoc");
		return -EINVAL;
	}

	param_buf = (WMI_THERMAL_MGMT_EVENTID_param_tlvs *) event;

	/* Check if thermal mitigation is enabled */
	if (!wma->thermal_mgmt_info.thermalMgmtEnabled) {
		wma_err("Thermal mgmt is not enabled, ignoring event");
		return -EINVAL;
	}

	tm_event = param_buf->fixed_param;
	wma_debug("Thermal mgmt event received with temperature %d",
		 tm_event->temperature_degreeC);

	/* Get the thermal mitigation level for the reported temperature */
	thermal_level = wma_thermal_mgmt_get_level(handle,
					tm_event->temperature_degreeC);
	wma_debug("Thermal mgmt level  %d", thermal_level);

	if (thermal_level == wma->thermal_mgmt_info.thermalCurrLevel) {
		wma_debug("Current level %d is same as the set level, ignoring",
			 wma->thermal_mgmt_info.thermalCurrLevel);
		return 0;
	}

	wma->thermal_mgmt_info.thermalCurrLevel = thermal_level;
	info.level = wma_thermal_level_to_host(thermal_level);
	target_if_fwol_notify_thermal_throttle(psoc, &info);

	if (!wma->fw_therm_throt_support) {
		/* Inform txrx */
		cdp_throttle_set_level(cds_get_context(QDF_MODULE_ID_SOC),
				       WMI_PDEV_ID_SOC, thermal_level);
	}

	/* Send SME SET_THERMAL_LEVEL_IND message */
	wma_set_thermal_level_ind(thermal_level);

	if (wma->fw_therm_throt_support) {
		/* Send duty cycle info to firmware for fw to throttle */
		if (QDF_STATUS_SUCCESS !=
			wma_update_thermal_mitigation_to_fw(wma, thermal_level))
			return QDF_STATUS_E_FAILURE;
	}

	/* Get the temperature thresholds to set in firmware */
	thermal_params.minTemp =
		wma->thermal_mgmt_info.thermalLevels[thermal_level].
		minTempThreshold;
	thermal_params.maxTemp =
		wma->thermal_mgmt_info.thermalLevels[thermal_level].
		maxTempThreshold;
	thermal_params.thermalEnable =
		wma->thermal_mgmt_info.thermalMgmtEnabled;
	thermal_params.thermal_action = wma->thermal_mgmt_info.thermal_action;

	if (QDF_STATUS_SUCCESS != wma_set_thermal_mgmt(wma, thermal_params)) {
		wma_err("Could not send thermal mgmt command to the firmware!");
		return -EINVAL;
	}

	return 0;
}

/**
 * wma_decap_to_8023() - Decapsulate to 802.3 format
 * @msdu: skb buffer
 * @info: decapsulate info
 *
 * Return: none
 */
static void wma_decap_to_8023(qdf_nbuf_t msdu, struct wma_decap_info_t *info)
{
	struct llc_snap_hdr_t *llc_hdr;
	uint16_t ether_type;
	uint16_t l2_hdr_space;
	struct ieee80211_qosframe_addr4 *wh;
	uint8_t local_buf[ETHERNET_HDR_LEN];
	uint8_t *buf;
	struct ethernet_hdr_t *ethr_hdr;

	buf = (uint8_t *) qdf_nbuf_data(msdu);
	llc_hdr = (struct llc_snap_hdr_t *)buf;
	ether_type = (llc_hdr->ethertype[0] << 8) | llc_hdr->ethertype[1];
	/* do llc remove if needed */
	l2_hdr_space = 0;
	if (IS_SNAP(llc_hdr)) {
		if (IS_BTEP(llc_hdr)) {
			/* remove llc */
			l2_hdr_space += sizeof(struct llc_snap_hdr_t);
			llc_hdr = NULL;
		} else if (IS_RFC1042(llc_hdr)) {
			if (!(ether_type == ETHERTYPE_AARP ||
			      ether_type == ETHERTYPE_IPX)) {
				/* remove llc */
				l2_hdr_space += sizeof(struct llc_snap_hdr_t);
				llc_hdr = NULL;
			}
		}
	}
	if (l2_hdr_space > ETHERNET_HDR_LEN)
		buf = qdf_nbuf_pull_head(msdu, l2_hdr_space - ETHERNET_HDR_LEN);
	else if (l2_hdr_space < ETHERNET_HDR_LEN)
		buf = qdf_nbuf_push_head(msdu, ETHERNET_HDR_LEN - l2_hdr_space);

	/* mpdu hdr should be present in info,re-create ethr_hdr based on
	 * mpdu hdr
	 */
	wh = (struct ieee80211_qosframe_addr4 *)info->hdr;
	ethr_hdr = (struct ethernet_hdr_t *)local_buf;
	switch (wh->i_fc[1] & IEEE80211_FC1_DIR_MASK) {
	case IEEE80211_FC1_DIR_NODS:
		qdf_mem_copy(ethr_hdr->dest_addr, wh->i_addr1,
			     QDF_MAC_ADDR_SIZE);
		qdf_mem_copy(ethr_hdr->src_addr, wh->i_addr2,
			     QDF_MAC_ADDR_SIZE);
		break;
	case IEEE80211_FC1_DIR_TODS:
		qdf_mem_copy(ethr_hdr->dest_addr, wh->i_addr3,
			     QDF_MAC_ADDR_SIZE);
		qdf_mem_copy(ethr_hdr->src_addr, wh->i_addr2,
			     QDF_MAC_ADDR_SIZE);
		break;
	case IEEE80211_FC1_DIR_FROMDS:
		qdf_mem_copy(ethr_hdr->dest_addr, wh->i_addr1,
			     QDF_MAC_ADDR_SIZE);
		qdf_mem_copy(ethr_hdr->src_addr, wh->i_addr3,
			     QDF_MAC_ADDR_SIZE);
		break;
	case IEEE80211_FC1_DIR_DSTODS:
		qdf_mem_copy(ethr_hdr->dest_addr, wh->i_addr3,
			     QDF_MAC_ADDR_SIZE);
		qdf_mem_copy(ethr_hdr->src_addr, wh->i_addr4,
			     QDF_MAC_ADDR_SIZE);
		break;
	}

	if (!llc_hdr) {
		ethr_hdr->ethertype[0] = (ether_type >> 8) & 0xff;
		ethr_hdr->ethertype[1] = (ether_type) & 0xff;
	} else {
		uint32_t pktlen =
			qdf_nbuf_len(msdu) - sizeof(ethr_hdr->ethertype);
		ether_type = (uint16_t) pktlen;
		ether_type = qdf_nbuf_len(msdu) - sizeof(struct ethernet_hdr_t);
		ethr_hdr->ethertype[0] = (ether_type >> 8) & 0xff;
		ethr_hdr->ethertype[1] = (ether_type) & 0xff;
	}
	qdf_mem_copy(buf, ethr_hdr, ETHERNET_HDR_LEN);
}

/**
 * wma_ieee80211_hdrsize() - get 802.11 header size
 * @data: 80211 frame
 *
 * Return: size of header
 */
static int32_t wma_ieee80211_hdrsize(const void *data)
{
	const struct ieee80211_frame *wh = (const struct ieee80211_frame *)data;
	int32_t size = sizeof(struct ieee80211_frame);

	if ((wh->i_fc[1] & IEEE80211_FC1_DIR_MASK) == IEEE80211_FC1_DIR_DSTODS)
		size += QDF_MAC_ADDR_SIZE;
	if (IEEE80211_QOS_HAS_SEQ(wh))
		size += sizeof(uint16_t);
	return size;
}

/**
 * rate_pream: Mapping from data rates to preamble.
 */
static uint32_t rate_pream[] = {WMI_RATE_PREAMBLE_CCK, WMI_RATE_PREAMBLE_CCK,
				WMI_RATE_PREAMBLE_CCK, WMI_RATE_PREAMBLE_CCK,
				WMI_RATE_PREAMBLE_OFDM, WMI_RATE_PREAMBLE_OFDM,
				WMI_RATE_PREAMBLE_OFDM, WMI_RATE_PREAMBLE_OFDM,
				WMI_RATE_PREAMBLE_OFDM, WMI_RATE_PREAMBLE_OFDM,
				WMI_RATE_PREAMBLE_OFDM, WMI_RATE_PREAMBLE_OFDM};

/**
 * rate_mcs: Mapping from data rates to MCS (+4 for OFDM to keep the sequence).
 */
static uint32_t rate_mcs[] = {WMI_MAX_CCK_TX_RATE_1M, WMI_MAX_CCK_TX_RATE_2M,
			      WMI_MAX_CCK_TX_RATE_5_5M, WMI_MAX_CCK_TX_RATE_11M,
			      WMI_MAX_OFDM_TX_RATE_6M + 4,
			      WMI_MAX_OFDM_TX_RATE_9M + 4,
			      WMI_MAX_OFDM_TX_RATE_12M + 4,
			      WMI_MAX_OFDM_TX_RATE_18M + 4,
			      WMI_MAX_OFDM_TX_RATE_24M + 4,
			      WMI_MAX_OFDM_TX_RATE_36M + 4,
			      WMI_MAX_OFDM_TX_RATE_48M + 4,
			      WMI_MAX_OFDM_TX_RATE_54M + 4};

#define WMA_TX_SEND_MGMT_TYPE 0
#define WMA_TX_SEND_DATA_TYPE 1

/**
 * wma_update_tx_send_params() - Update tx_send_params TLV info
 * @tx_param: Pointer to tx_send_params
 * @rid: rate ID passed by PE
 *
 * Return: None
 */
static void wma_update_tx_send_params(struct tx_send_params *tx_param,
				      enum rateid rid)
{
	uint8_t  preamble = 0, nss = 0, rix = 0;

	preamble = rate_pream[rid];
	rix = rate_mcs[rid];

	tx_param->mcs_mask = (1 << rix);
	tx_param->nss_mask = (1 << nss);
	tx_param->preamble_type = (1 << preamble);
	tx_param->frame_type = WMA_TX_SEND_MGMT_TYPE;

	wma_debug("rate_id: %d, mcs: %0x, nss: %0x, preamble: %0x",
		 rid, tx_param->mcs_mask, tx_param->nss_mask,
		 tx_param->preamble_type);
}

/**
 * wma_is_mlo_link_agnostic(): get if agnostic support for pkt
 * if send as agnostic, FW will choose which link will be used
 * depends on link's active/inactive status.
 *
 * @vdev: objmgr of vdev
 * @dest_addr: dest mlo address
 * @frmType: type of frame
 * @subtype: subtype of frame
 * @action: type of action frame
 *
 * return: true if send as agnostic.
 */
static bool wma_is_mlo_link_agnostic(struct wlan_objmgr_vdev *vdev,
				     uint8_t *dest_addr, eFrameType frmType,
				     uint8_t subType,
				     uint16_t action)
{
	bool mlo_link_agnostic = false;

	if (!wlan_vdev_mlme_is_mlo_vdev(vdev))
		goto end;

	if (wlan_vdev_mlme_is_active(vdev) != QDF_STATUS_SUCCESS)
		goto end;

	if (wlan_vdev_mlme_get_opmode(vdev) == QDF_STA_MODE &&
	    wlan_get_mlo_link_agnostic_flag(vdev, dest_addr) &&
	    frmType == TXRX_FRM_802_11_MGMT &&
	    subType != SIR_MAC_MGMT_PROBE_REQ &&
	    subType != SIR_MAC_MGMT_AUTH &&
	    action != (ACTION_CATEGORY_PUBLIC << 8 | TDLS_DISCOVERY_RESPONSE) &&
	    action != (ACTION_CATEGORY_BACK << 8 | ADDBA_RESPONSE))
		mlo_link_agnostic = true;

	if (wlan_vdev_mlme_get_opmode(vdev) == QDF_SAP_MODE &&
	    wlan_get_mlo_link_agnostic_flag(vdev, dest_addr) &&
	    frmType == TXRX_FRM_802_11_MGMT &&
	    subType != SIR_MAC_MGMT_PROBE_RSP &&
	    subType != SIR_MAC_MGMT_AUTH &&
	    subType != SIR_MAC_MGMT_ASSOC_RSP &&
	    subType != SIR_MAC_MGMT_REASSOC_RSP &&
	    action != (ACTION_CATEGORY_BACK << 8 | ADDBA_RESPONSE) &&
	    action != (ACTION_CATEGORY_PUBLIC << 8 |
		       PUB_ACTION_EXT_CHANNEL_SWITCH_ID))
		mlo_link_agnostic = true;

end:
	return mlo_link_agnostic;
}

QDF_STATUS wma_tx_packet(void *wma_context, void *tx_frame, uint16_t frmLen,
			 eFrameType frmType, eFrameTxDir txDir, uint8_t tid,
			 wma_tx_dwnld_comp_callback tx_frm_download_comp_cb,
			 void *pData,
			 wma_tx_ota_comp_callback tx_frm_ota_comp_cb,
			 uint8_t tx_flag, uint8_t vdev_id, bool tdls_flag,
			 uint16_t channel_freq, enum rateid rid,
			 int8_t peer_rssi, uint16_t action)
{
	tp_wma_handle wma_handle = (tp_wma_handle) (wma_context);
	int32_t status;
	QDF_STATUS qdf_status = QDF_STATUS_SUCCESS;
	int32_t is_high_latency;
	bool is_wmi_mgmt_tx = false;
	enum frame_index tx_frm_index = GENERIC_NODOWNLD_NOACK_COMP_INDEX;
	tpSirMacFrameCtl pFc = (tpSirMacFrameCtl) (qdf_nbuf_data(tx_frame));
	uint8_t use_6mbps = 0;
	uint8_t downld_comp_required = 0;
	uint16_t chanfreq;
	uint8_t *pFrame = NULL;
	void *pPacket = NULL;
	uint16_t newFrmLen = 0;
	struct wma_txrx_node *iface;
	struct mac_context *mac;
	tpSirMacMgmtHdr mHdr;
	struct wmi_mgmt_params mgmt_param = {0};
	struct cdp_cfg *ctrl_pdev;
	void *soc = cds_get_context(QDF_MODULE_ID_SOC);
	struct ieee80211_frame *wh;
	struct wlan_objmgr_peer *peer = NULL;
	struct wlan_objmgr_psoc *psoc;
	struct wlan_objmgr_vdev *vdev = NULL;
	void *mac_addr;
	uint8_t *mld_addr = NULL;
	bool is_5g = false;
	uint8_t pdev_id;

	if (wma_validate_handle(wma_handle)) {
		cds_packet_free((void *)tx_frame);
		return QDF_STATUS_E_FAILURE;
	}

	if (vdev_id >= wma_handle->max_bssid) {
		wma_err("tx packet with invalid vdev_id :%d", vdev_id);
		return QDF_STATUS_E_FAILURE;
	}

	iface = &wma_handle->interfaces[vdev_id];

	if (!soc) {
		cds_packet_free((void *)tx_frame);
		return QDF_STATUS_E_FAILURE;
	}

	cdp_hl_tdls_flag_reset(soc, vdev_id, false);

	if (frmType >= TXRX_FRM_MAX) {
		wma_err("Invalid Frame Type Fail to send Frame");
		cds_packet_free((void *)tx_frame);
		return QDF_STATUS_E_FAILURE;
	}

	mac = cds_get_context(QDF_MODULE_ID_PE);
	if (!mac) {
		cds_packet_free((void *)tx_frame);
		return QDF_STATUS_E_FAILURE;
	}
	/*
	 * Currently only support to
	 * send 80211 Mgmt and 80211 Data are added.
	 */
	if (!((frmType == TXRX_FRM_802_11_MGMT) ||
	      (frmType == TXRX_FRM_802_11_DATA))) {
		wma_err("No Support to send other frames except 802.11 Mgmt/Data");
		cds_packet_free((void *)tx_frame);
		return QDF_STATUS_E_FAILURE;
	}

	if (((iface->rmfEnabled || tx_flag & HAL_USE_PMF)) &&
	    (frmType == TXRX_FRM_802_11_MGMT) &&
	    (pFc->subType == SIR_MAC_MGMT_DISASSOC ||
	     pFc->subType == SIR_MAC_MGMT_DEAUTH ||
	     pFc->subType == SIR_MAC_MGMT_ACTION)) {
		struct ieee80211_frame *wh =
			(struct ieee80211_frame *)qdf_nbuf_data(tx_frame);
		if (!QDF_IS_ADDR_BROADCAST(wh->i_addr1) &&
		    !IEEE80211_IS_MULTICAST(wh->i_addr1)) {
			if (pFc->wep) {
				uint8_t mic_len, hdr_len, pdev_id;

				/* Allocate extra bytes for privacy header and
				 * trailer
				 */
				if (iface->type == WMI_VDEV_TYPE_NDI &&
				    (tx_flag & HAL_USE_PMF)) {
					hdr_len = IEEE80211_CCMP_HEADERLEN;
					mic_len = IEEE80211_CCMP_MICLEN;
				} else {
					pdev_id = wlan_objmgr_pdev_get_pdev_id(
							wma_handle->pdev);
					qdf_status = mlme_get_peer_mic_len(
							wma_handle->psoc,
							pdev_id, wh->i_addr1,
							&mic_len, &hdr_len);

					if (QDF_IS_STATUS_ERROR(qdf_status)) {
						cds_packet_free(
							(void *)tx_frame);
						goto error;
					}
				}

				newFrmLen = frmLen + hdr_len + mic_len;
				qdf_status =
					cds_packet_alloc((uint16_t) newFrmLen,
							 (void **)&pFrame,
							 (void **)&pPacket);

				if (!QDF_IS_STATUS_SUCCESS(qdf_status)) {
					wma_alert("Failed to allocate %d bytes for RMF status code (%x)",
						newFrmLen,
						qdf_status);
					/* Free the original packet memory */
					cds_packet_free((void *)tx_frame);
					goto error;
				}

				/*
				 * Initialize the frame with 0's and only fill
				 * MAC header and data, Keep the CCMP header and
				 * trailer as 0's, firmware shall fill this
				 */
				qdf_mem_zero(pFrame, newFrmLen);
				qdf_mem_copy(pFrame, wh, sizeof(*wh));
				qdf_mem_copy(pFrame + sizeof(*wh) +
					     hdr_len,
					     pData + sizeof(*wh),
					     frmLen - sizeof(*wh));

				cds_packet_free((void *)tx_frame);
				tx_frame = pPacket;
				pData = pFrame;
				frmLen = newFrmLen;
				pFc = (tpSirMacFrameCtl)
						(qdf_nbuf_data(tx_frame));
			}
		} else {
			uint16_t mmie_size;
			int32_t mgmtcipherset;

			mgmtcipherset = wlan_crypto_get_param(iface->vdev,
						WLAN_CRYPTO_PARAM_MGMT_CIPHER);
			if (mgmtcipherset <= 0) {
				wma_err("Invalid key cipher %d", mgmtcipherset);
				cds_packet_free((void *)tx_frame);
				return -EINVAL;
			}

			if (mgmtcipherset & (1 << WLAN_CRYPTO_CIPHER_AES_CMAC))
				mmie_size = cds_get_mmie_size();
			else
				mmie_size = cds_get_gmac_mmie_size();

			/* Allocate extra bytes for MMIE */
			newFrmLen = frmLen + mmie_size;
			qdf_status = cds_packet_alloc((uint16_t) newFrmLen,
						      (void **)&pFrame,
						      (void **)&pPacket);

			if (!QDF_IS_STATUS_SUCCESS(qdf_status)) {
				wma_alert("Failed to allocate %d bytes for RMF status code (%x)",
					newFrmLen,
					qdf_status);
				/* Free the original packet memory */
				cds_packet_free((void *)tx_frame);
				goto error;
			}
			/*
			 * Initialize the frame with 0's and only fill
			 * MAC header and data. MMIE field will be
			 * filled by wlan_crypto_add_mmie API
			 */
			qdf_mem_zero(pFrame, newFrmLen);
			qdf_mem_copy(pFrame, wh, sizeof(*wh));
			qdf_mem_copy(pFrame + sizeof(*wh),
				     pData + sizeof(*wh), frmLen - sizeof(*wh));

			/* The API expect length without the mmie size */
			if (!wlan_crypto_add_mmie(iface->vdev, pFrame,
						  frmLen)) {
				wma_alert("Failed to attach MMIE");
				/* Free the original packet memory */
				cds_packet_free((void *)tx_frame);
				cds_packet_free((void *)pPacket);
				goto error;
			}
			cds_packet_free((void *)tx_frame);
			tx_frame = pPacket;
			pData = pFrame;
			frmLen = newFrmLen;
			pFc = (tpSirMacFrameCtl) (qdf_nbuf_data(tx_frame));
		}
		/*
		 * Some target which support sending mgmt frame based on htt
		 * would DMA write this PMF tx frame buffer, it may cause smmu
		 * check permission fault, set a flag to do bi-direction DMA
		 * map, normal tx unmap is enough for this case.
		 */
		QDF_NBUF_CB_TX_DMA_BI_MAP((qdf_nbuf_t)tx_frame) = 1;
	}
	mHdr = (tpSirMacMgmtHdr)qdf_nbuf_data(tx_frame);
	if ((frmType == TXRX_FRM_802_11_MGMT) &&
	    (pFc->subType == SIR_MAC_MGMT_PROBE_RSP)) {
		uint64_t adjusted_tsf_le;
		struct ieee80211_frame *wh =
			(struct ieee80211_frame *)qdf_nbuf_data(tx_frame);

		/* Make the TSF offset negative to match TSF in beacons */
		adjusted_tsf_le = cpu_to_le64(0ULL -
					      wma_handle->interfaces[vdev_id].
					      tsfadjust);
		A_MEMCPY(&wh[1], &adjusted_tsf_le, sizeof(adjusted_tsf_le));
	}
	if (frmType == TXRX_FRM_802_11_DATA) {
		qdf_nbuf_t ret;
		qdf_nbuf_t skb = (qdf_nbuf_t) tx_frame;

		struct wma_decap_info_t decap_info;
		struct ieee80211_frame *wh =
			(struct ieee80211_frame *)qdf_nbuf_data(skb);
		unsigned long curr_timestamp = qdf_mc_timer_get_system_ticks();

		/*
		 * 1) TxRx Module expects data input to be 802.3 format
		 * So Decapsulation has to be done.
		 * 2) Only one Outstanding Data pending for Ack is allowed
		 */
		if (tx_frm_ota_comp_cb) {
			if (wma_handle->umac_data_ota_ack_cb) {
				/*
				 * If last data frame was sent more than 2 secs
				 * ago and still we didn't receive ack/nack from
				 * fw then allow Tx of this data frame
				 */
				if (curr_timestamp >=
				    wma_handle->last_umac_data_ota_timestamp +
				    200) {
					wma_err("No Tx Ack for last data frame for more than 2 secs, allow Tx of current data frame");
				} else {
					wma_err("Already one Data pending for Ack, reject Tx of data frame");
					cds_packet_free((void *)tx_frame);
					return QDF_STATUS_E_FAILURE;
				}
			}
		} else {
			/*
			 * Data Frames are sent through TxRx Non Standard Data
			 * path so Ack Complete Cb is must
			 */
			wma_err("No Ack Complete Cb. Don't Allow");
			cds_packet_free((void *)tx_frame);
			return QDF_STATUS_E_FAILURE;
		}

		/* Take out 802.11 header from skb */
		decap_info.hdr_len = wma_ieee80211_hdrsize(wh);
		qdf_mem_copy(decap_info.hdr, wh, decap_info.hdr_len);
		qdf_nbuf_pull_head(skb, decap_info.hdr_len);

		/*  Decapsulate to 802.3 format */
		wma_decap_to_8023(skb, &decap_info);

		/* Zero out skb's context buffer for the driver to use */
		qdf_mem_zero(skb->cb, sizeof(skb->cb));

		/* Terminate the (single-element) list of tx frames */
		skb->next = NULL;

		/* Store the Ack Complete Cb */
		wma_handle->umac_data_ota_ack_cb = tx_frm_ota_comp_cb;

		/* Store the timestamp and nbuf for this data Tx */
		wma_handle->last_umac_data_ota_timestamp = curr_timestamp;
		wma_handle->last_umac_data_nbuf = skb;

		/* Send the Data frame to TxRx in Non Standard Path */
		cdp_hl_tdls_flag_reset(soc,
			vdev_id, tdls_flag);

		ret = cdp_tx_non_std(soc,
			vdev_id,
			OL_TX_SPEC_NO_FREE, skb);

		cdp_hl_tdls_flag_reset(soc,
			vdev_id, false);

		if (ret) {
			wma_err("TxRx Rejected. Fail to do Tx");
			/* Call Download Cb so that umac can free the buffer */
			if (tx_frm_download_comp_cb)
				tx_frm_download_comp_cb(wma_handle->mac_context,
						tx_frame,
						WMA_TX_FRAME_BUFFER_FREE);
			wma_handle->umac_data_ota_ack_cb = NULL;
			wma_handle->last_umac_data_nbuf = NULL;
			return QDF_STATUS_E_FAILURE;
		}

		/* Call Download Callback if passed */
		if (tx_frm_download_comp_cb)
			tx_frm_download_comp_cb(wma_handle->mac_context,
						tx_frame,
						WMA_TX_FRAME_BUFFER_NO_FREE);

		return QDF_STATUS_SUCCESS;
	}

	ctrl_pdev = cdp_get_ctrl_pdev_from_vdev(soc, vdev_id);
	if (!ctrl_pdev) {
		wma_err("ol_pdev_handle is NULL");
		cds_packet_free((void *)tx_frame);
		return QDF_STATUS_E_FAILURE;
	}
	is_high_latency = cdp_cfg_is_high_latency(soc, ctrl_pdev);
	is_wmi_mgmt_tx = wmi_service_enabled(wma_handle->wmi_handle,
					     wmi_service_mgmt_tx_wmi);

	downld_comp_required = tx_frm_download_comp_cb && is_high_latency &&
				(!is_wmi_mgmt_tx) && tx_frm_ota_comp_cb;

	/* Fill the frame index to send */
	if (pFc->type == WLAN_FC0_TYPE_MGMT) {
		if (tx_frm_ota_comp_cb) {
			if (downld_comp_required)
				tx_frm_index =
					GENERIC_DOWNLD_COMP_ACK_COMP_INDEX;
			else
				tx_frm_index = GENERIC_NODOWLOAD_ACK_COMP_INDEX;

		} else {
			tx_frm_index =
				GENERIC_NODOWNLD_NOACK_COMP_INDEX;
		}

	}

	/*
	 * If Download Complete is required
	 * Wait for download complete
	 */
	if (downld_comp_required) {
		/* Store Tx Comp Cb */
		wma_handle->tx_frm_download_comp_cb = tx_frm_download_comp_cb;

		/* Reset the Tx Frame Complete Event */
		qdf_status = qdf_event_reset(
				&wma_handle->tx_frm_download_comp_event);

		if (!QDF_IS_STATUS_SUCCESS(qdf_status)) {
			wma_alert("Event Reset failed tx comp event %x",
				 qdf_status);
			cds_packet_free((void *)tx_frame);
			goto error;
		}
	}

	/* If the frame has to be sent at BD Rate2 inform TxRx */
	if (tx_flag & HAL_USE_BD_RATE2_FOR_MANAGEMENT_FRAME)
		use_6mbps = 1;

	if (pFc->subType == SIR_MAC_MGMT_PROBE_RSP) {
		if (wma_is_vdev_in_ap_mode(wma_handle, vdev_id) &&
		    wma_handle->interfaces[vdev_id].ch_freq)
			chanfreq = wma_handle->interfaces[vdev_id].ch_freq;
		else
			chanfreq = channel_freq;
		wma_debug("Probe response frame on channel %d vdev:%d",
			 chanfreq, vdev_id);
		if (wma_is_vdev_in_ap_mode(wma_handle, vdev_id) && !chanfreq)
			wma_err("AP oper chan is zero");
	} else if (pFc->subType == SIR_MAC_MGMT_ACTION ||
			pFc->subType == SIR_MAC_MGMT_AUTH) {
		chanfreq = channel_freq;
	} else {
		chanfreq = 0;
	}

	if (pFc->type == WLAN_FC0_TYPE_MGMT) {
		if (((mac->mlme_cfg->gen.debug_packet_log &
		    DEBUG_PKTLOG_TYPE_MGMT) &&
		    (pFc->subType != SIR_MAC_MGMT_PROBE_REQ) &&
		    (pFc->subType != SIR_MAC_MGMT_PROBE_RSP) &&
		    (pFc->subType != SIR_MAC_MGMT_ACTION)) ||
		    ((mac->mlme_cfg->gen.debug_packet_log &
		      DEBUG_PKTLOG_TYPE_ACTION) &&
		     (pFc->subType == SIR_MAC_MGMT_ACTION)))
			mgmt_txrx_frame_hex_dump(pData, frmLen, true);
	}
	if (wlan_reg_is_5ghz_ch_freq(wma_handle->interfaces[vdev_id].ch_freq))
		is_5g = true;

	wh = (struct ieee80211_frame *)(qdf_nbuf_data(tx_frame));

	mgmt_param.tx_frame = tx_frame;
	mgmt_param.frm_len = frmLen;
	mgmt_param.vdev_id = vdev_id;
	mgmt_param.pdata = pData;
	mgmt_param.chanfreq = chanfreq;
	mgmt_param.qdf_ctx = cds_get_context(QDF_MODULE_ID_QDF_DEVICE);
	mgmt_param.use_6mbps = use_6mbps;
	mgmt_param.tx_type = tx_frm_index;
	mgmt_param.peer_rssi = peer_rssi;
	mgmt_param.mlo_link_agnostic =
		wma_is_mlo_link_agnostic(iface->vdev, wh->i_addr1,
					 frmType, pFc->subType, action);

	if (tx_flag & HAL_USE_INCORRECT_KEY_PMF)
		mgmt_param.tx_flags |= MGMT_TX_USE_INCORRECT_KEY;

	/*
	 * Update the tx_params TLV only for rates
	 * other than 1Mbps and 6 Mbps
	 */
	if (rid < RATEID_DEFAULT &&
	    (rid != RATEID_1MBPS && !(rid == RATEID_6MBPS && is_5g))) {
		wma_debug("using rate id: %d for Tx", rid);
		mgmt_param.tx_params_valid = true;
		wma_update_tx_send_params(&mgmt_param.tx_param, rid);
	}

	psoc = wma_handle->psoc;
	if (!psoc) {
		wma_err("psoc ctx is NULL");
		cds_packet_free((void *)tx_frame);
		goto error;
	}

	if (!wma_handle->pdev) {
		wma_err("pdev ctx is NULL");
		cds_packet_free((void *)tx_frame);
		goto error;
	}

	pdev_id = wlan_objmgr_pdev_get_pdev_id(wma_handle->pdev);
	mac_addr = wh->i_addr1;
	peer = wlan_objmgr_get_peer(psoc, pdev_id, mac_addr, WLAN_MGMT_NB_ID);
	if (!peer) {
		mac_addr = wh->i_addr2;
		peer = wlan_objmgr_get_peer(psoc, pdev_id, mac_addr,
					WLAN_MGMT_NB_ID);
		if (!peer) {
			vdev = wlan_objmgr_get_vdev_by_id_from_psoc(psoc,
								    vdev_id,
								    WLAN_MGMT_NB_ID);
			if (!vdev) {
				wma_err("vdev is null");
				cds_packet_free((void *)tx_frame);
				goto error;
			}
			mld_addr = wlan_vdev_mlme_get_mldaddr(vdev);
			wlan_objmgr_vdev_release_ref(vdev, WLAN_MGMT_NB_ID);
			if (!mld_addr) {
				wma_err("mld addr is null");
				cds_packet_free((void *)tx_frame);
				goto error;
			}
			wma_debug("mld mac addr " QDF_MAC_ADDR_FMT,
				  QDF_MAC_ADDR_REF(mld_addr));
			peer = wlan_objmgr_get_peer(psoc, pdev_id,
						    mld_addr,
						    WLAN_MGMT_NB_ID);
			if (!peer) {
				wma_err("peer is null");
				cds_packet_free((void *)tx_frame);
				goto error;
			}
		}
	}

	if (ucfg_pkt_capture_get_pktcap_mode(psoc) &
	    PKT_CAPTURE_MODE_MGMT_ONLY) {
		ucfg_pkt_capture_mgmt_tx(wma_handle->pdev,
					 tx_frame,
					 wma_handle->interfaces[vdev_id].ch_freq,
					 mgmt_param.tx_param.preamble_type);
	}

	if (!wlan_mlme_sta_mon_mgmt_tx_begin(psoc, vdev_id,
			pFc->type == WLAN_FC0_TYPE_MGMT &&
			(pFc->subType == SIR_MAC_MGMT_DEAUTH ||
			 pFc->subType == SIR_MAC_MGMT_DISASSOC))) {
		status = QDF_STATUS_E_BUSY;
	} else {
		status = wlan_mgmt_txrx_mgmt_frame_tx(peer, wma_handle->mac_context,
						      (qdf_nbuf_t)tx_frame, NULL,
						      tx_frm_ota_comp_cb,
						      WLAN_UMAC_COMP_MLME,
						      &mgmt_param);
		wlan_mlme_sta_mon_admission_end(psoc);
	}

	wlan_objmgr_peer_release_ref(peer, WLAN_MGMT_NB_ID);
	if (status != QDF_STATUS_SUCCESS) {
		wma_err_rl("mgmt tx failed");
		qdf_nbuf_free((qdf_nbuf_t)tx_frame);
		goto error;
	}

	/*
	 * Failed to send Tx Mgmt Frame
	 */
	if (status) {
	/* Call Download Cb so that umac can free the buffer */
		uint32_t rem;

		if (tx_frm_download_comp_cb)
			tx_frm_download_comp_cb(wma_handle->mac_context,
						tx_frame,
						WMA_TX_FRAME_BUFFER_FREE);
		rem = qdf_do_div_rem(wma_handle->tx_fail_cnt,
				     MAX_PRINT_FAILURE_CNT);
		if (!rem)
			wma_err("Failed to send Mgmt Frame");
		else
			wma_debug("Failed to send Mgmt Frame");
		wma_handle->tx_fail_cnt++;
		goto error;
	}

	if (!tx_frm_download_comp_cb)
		return QDF_STATUS_SUCCESS;

	/*
	 * Wait for Download Complete
	 * if required
	 */
	if (downld_comp_required) {
		/*
		 * Wait for Download Complete
		 * @ Integrated : Dxe Complete
		 * @ Discrete : Target Download Complete
		 */
		qdf_status =
			qdf_wait_for_event_completion(&wma_handle->
					      tx_frm_download_comp_event,
					      WMA_TX_FRAME_COMPLETE_TIMEOUT);

		if (!QDF_IS_STATUS_SUCCESS(qdf_status)) {
			wma_nofl_alert("Wait Event failed txfrm_comp_event");
			/*
			 * @Integrated: Something Wrong with Dxe
			 *   TODO: Some Debug Code
			 * Here We need to trigger SSR since
			 * since system went into a bad state where
			 * we didn't get Download Complete for almost
			 * WMA_TX_FRAME_COMPLETE_TIMEOUT (1 sec)
			 */
			/* display scheduler stats */
			return cdp_display_stats(soc, CDP_SCHEDULER_STATS,
						QDF_STATS_VERBOSITY_LEVEL_HIGH);
		}
	}

	return QDF_STATUS_SUCCESS;

error:
	wma_handle->tx_frm_download_comp_cb = NULL;
	wma_handle->umac_data_ota_ack_cb = NULL;
	return QDF_STATUS_E_FAILURE;
}

QDF_STATUS wma_ds_peek_rx_packet_info(cds_pkt_t *pkt, void **pkt_meta)
{
	if (!pkt) {
		wma_err("wma:Invalid parameter sent on wma_peek_rx_pkt_info");
		return QDF_STATUS_E_FAULT;
	}

	*pkt_meta = &(pkt->pkt_meta);

	return QDF_STATUS_SUCCESS;
}

#ifdef HL_RX_AGGREGATION_HOLE_DETECTION
void ol_rx_aggregation_hole(uint32_t hole_info)
{
	struct sir_sme_rx_aggr_hole_ind *rx_aggr_hole_event;
	uint32_t alloc_len;
	cds_msg_t cds_msg = { 0 };
	QDF_STATUS status;

	alloc_len = sizeof(*rx_aggr_hole_event) +
		sizeof(rx_aggr_hole_event->hole_info_array[0]);
	rx_aggr_hole_event = qdf_mem_malloc(alloc_len);
	if (!rx_aggr_hole_event)
		return;

	rx_aggr_hole_event->hole_cnt = 1;
	rx_aggr_hole_event->hole_info_array[0] = hole_info;

	cds_msg.type = eWNI_SME_RX_AGGR_HOLE_IND;
	cds_msg.bodyptr = rx_aggr_hole_event;
	cds_msg.bodyval = 0;

	status = cds_mq_post_message(CDS_MQ_ID_SME, &cds_msg);
	if (status != QDF_STATUS_SUCCESS) {
		qdf_mem_free(rx_aggr_hole_event);
		return;
	}
}
#endif

/**
 * ol_rx_err() - ol rx err handler
 * @pdev: ol pdev
 * @vdev_id: vdev id
 * @peer_mac_addr: peer mac address
 * @tid: TID
 * @tsf32: TSF
 * @err_type: error type
 * @rx_frame: rx frame
 * @pn: PN Number
 * @key_id: key id
 *
 * This function handles rx error and send MIC error failure to LIM
 *
 * Return: none
 */
/*
 * Local prototype added to temporarily address warning caused by
 * -Wmissing-prototypes. A more correct solution will come later
 * as a solution to IR-196435 at which point this prototype will
 * be removed.
 */
void ol_rx_err(void *pdev, uint8_t vdev_id,
	       uint8_t *peer_mac_addr, int tid, uint32_t tsf32,
	       enum ol_rx_err_type err_type, qdf_nbuf_t rx_frame,
	       uint64_t *pn, uint8_t key_id);
void ol_rx_err(void *pdev, uint8_t vdev_id,
	       uint8_t *peer_mac_addr, int tid, uint32_t tsf32,
	       enum ol_rx_err_type err_type, qdf_nbuf_t rx_frame,
	       uint64_t *pn, uint8_t key_id)
{
	tp_wma_handle wma = cds_get_context(QDF_MODULE_ID_WMA);
	struct mic_failure_ind *mic_err_ind;
	qdf_ether_header_t *eth_hdr;
	uint8_t *bssid;
	struct scheduler_msg cds_msg = {0};

	if (!wma)
		return;

	if (err_type != OL_RX_ERR_TKIP_MIC)
		return;

	if (qdf_nbuf_len(rx_frame) < sizeof(*eth_hdr))
		return;
	eth_hdr = (qdf_ether_header_t *)qdf_nbuf_data(rx_frame);
	mic_err_ind = qdf_mem_malloc(sizeof(*mic_err_ind));
	if (!mic_err_ind)
		return;

	mic_err_ind->messageType = eWNI_SME_MIC_FAILURE_IND;
	mic_err_ind->length = sizeof(*mic_err_ind);
	mic_err_ind->sessionId = vdev_id;
	bssid = wma_get_vdev_bssid(wma->interfaces[vdev_id].vdev);
	if (!bssid) {
		wma_err("Failed to get bssid for vdev_%d", vdev_id);
		qdf_mem_free((void *)mic_err_ind);
		return;
	}
	qdf_copy_macaddr(&mic_err_ind->bssId,
		     (struct qdf_mac_addr *)bssid);
	qdf_mem_copy(mic_err_ind->info.taMacAddr,
		     (struct qdf_mac_addr *) peer_mac_addr,
			sizeof(tSirMacAddr));
	qdf_mem_copy(mic_err_ind->info.srcMacAddr,
		     (struct qdf_mac_addr *) eth_hdr->ether_shost,
			sizeof(tSirMacAddr));
	qdf_mem_copy(mic_err_ind->info.dstMacAddr,
		     (struct qdf_mac_addr *) eth_hdr->ether_dhost,
			sizeof(tSirMacAddr));
	mic_err_ind->info.keyId = key_id;
	mic_err_ind->info.multicast =
		IEEE80211_IS_MULTICAST(eth_hdr->ether_dhost);
	qdf_mem_copy(mic_err_ind->info.TSC, pn, SIR_CIPHER_SEQ_CTR_SIZE);

	qdf_mem_zero(&cds_msg, sizeof(struct scheduler_msg));
	cds_msg.type = eWNI_SME_MIC_FAILURE_IND;
	cds_msg.bodyptr = (void *) mic_err_ind;

	if (QDF_STATUS_SUCCESS !=
		scheduler_post_message(QDF_MODULE_ID_TXRX,
				       QDF_MODULE_ID_SME,
				       QDF_MODULE_ID_SME,
				       &cds_msg)) {
		wma_err("could not post mic failure indication to SME");
		qdf_mem_free((void *)mic_err_ind);
	}
}

void wma_tx_abort(uint8_t vdev_id)
{
#define PEER_ALL_TID_BITMASK 0xffffffff
	tp_wma_handle wma;
	uint32_t peer_tid_bitmap = PEER_ALL_TID_BITMASK;
	struct wma_txrx_node *iface;
	uint8_t *bssid;
	struct peer_flush_params param = {0};

	wma = cds_get_context(QDF_MODULE_ID_WMA);
	if (!wma)
		return;

	iface = &wma->interfaces[vdev_id];
	if (!iface->vdev) {
		wma_err("iface->vdev is NULL");
		return;
	}

	bssid = wma_get_vdev_bssid(iface->vdev);
	if (!bssid) {
		wma_err("Failed to get bssid for vdev_%d", vdev_id);
		return;
	}

	wma_debug("vdevid %d bssid "QDF_MAC_ADDR_FMT, vdev_id,
		  QDF_MAC_ADDR_REF(bssid));
	wma_vdev_set_pause_bit(vdev_id, PAUSE_TYPE_HOST);
	cdp_fc_vdev_pause(cds_get_context(QDF_MODULE_ID_SOC), vdev_id,
			  OL_TXQ_PAUSE_REASON_TX_ABORT, 0);

	/* Flush all TIDs except MGMT TID for this peer in Target */
	peer_tid_bitmap &= ~(0x1 << WMI_MGMT_TID);
	param.peer_tid_bitmap = peer_tid_bitmap;
	param.vdev_id = vdev_id;
	wmi_unified_peer_flush_tids_send(wma->wmi_handle, bssid,
					 &param);
}

void wma_delete_invalid_peer_entries(uint8_t vdev_id, uint8_t *peer_mac_addr)
{
	tp_wma_handle wma = cds_get_context(QDF_MODULE_ID_WMA);
	uint8_t i;
	struct wma_txrx_node *iface;

	if (!wma)
		return;

	iface = &wma->interfaces[vdev_id];

	if (peer_mac_addr) {
		for (i = 0; i < INVALID_PEER_MAX_NUM; i++) {
			if (qdf_mem_cmp
				      (iface->invalid_peers[i].rx_macaddr,
				      peer_mac_addr,
				      QDF_MAC_ADDR_SIZE) == 0) {
				qdf_mem_zero(iface->invalid_peers[i].rx_macaddr,
					     sizeof(QDF_MAC_ADDR_SIZE));
				break;
			}
		}
		if (i == INVALID_PEER_MAX_NUM)
			wma_debug("peer_mac_addr "QDF_MAC_ADDR_FMT" is not found",
				  QDF_MAC_ADDR_REF(peer_mac_addr));
	} else {
		qdf_mem_zero(iface->invalid_peers,
			     sizeof(iface->invalid_peers));
	}
}

uint8_t wma_rx_invalid_peer_ind(uint8_t vdev_id, void *wh)
{
	struct ol_rx_inv_peer_params *rx_inv_msg;
	struct ieee80211_frame *wh_l = (struct ieee80211_frame *)wh;
	tp_wma_handle wma = cds_get_context(QDF_MODULE_ID_WMA);
	uint8_t i, index;
	bool invalid_peer_found = false;
	struct wma_txrx_node *iface;

	if (!wma)
		return -EINVAL;

	iface = &wma->interfaces[vdev_id];
	rx_inv_msg = qdf_mem_malloc(sizeof(struct ol_rx_inv_peer_params));
	if (!rx_inv_msg)
		return -ENOMEM;

	index = iface->invalid_peer_idx;
	rx_inv_msg->vdev_id = vdev_id;
	qdf_mem_copy(rx_inv_msg->ra, wh_l->i_addr1, QDF_MAC_ADDR_SIZE);
	qdf_mem_copy(rx_inv_msg->ta, wh_l->i_addr2, QDF_MAC_ADDR_SIZE);


	for (i = 0; i < INVALID_PEER_MAX_NUM; i++) {
		if (qdf_mem_cmp
			      (iface->invalid_peers[i].rx_macaddr,
			      rx_inv_msg->ta,
			      QDF_MAC_ADDR_SIZE) == 0) {
			invalid_peer_found = true;
			break;
		}
	}

	if (!invalid_peer_found) {
		qdf_mem_copy(iface->invalid_peers[index].rx_macaddr,
			     rx_inv_msg->ta,
			    QDF_MAC_ADDR_SIZE);

		/* reset count if reached max */
		iface->invalid_peer_idx =
			(index + 1) % INVALID_PEER_MAX_NUM;

		/* send deauth */
		wma_debug("vdev_id: %d RA: "QDF_MAC_ADDR_FMT" TA: "QDF_MAC_ADDR_FMT,
			  vdev_id, QDF_MAC_ADDR_REF(rx_inv_msg->ra),
			  QDF_MAC_ADDR_REF(rx_inv_msg->ta));

		wma_send_msg(wma,
			     SIR_LIM_RX_INVALID_PEER,
			     (void *)rx_inv_msg, 0);
	} else {
		wma_debug_rl("Ignore invalid peer indication as received more than once "
			QDF_MAC_ADDR_FMT,
			QDF_MAC_ADDR_REF(rx_inv_msg->ta));
		qdf_mem_free(rx_inv_msg);
	}

	return 0;
}

static bool
wma_drop_delba(tp_wma_handle wma, uint8_t vdev_id,
	       enum cdp_delba_rcode cdp_reason_code)
{
	struct wlan_objmgr_vdev *vdev;
	qdf_time_t last_ts, ts = qdf_mc_timer_get_system_time();
	bool drop = false;
	uint32_t interval;

	vdev = wlan_objmgr_get_vdev_by_id_from_psoc(wma->psoc, vdev_id,
						    WLAN_MLME_CM_ID);
	if (!vdev) {
		wma_err("vdev is NULL");
		return drop;
	}
	if (wlan_mlme_is_ba_2k_jump_iot_ap(vdev))
		interval = CDP_DELBA_INTERVAL_MS;
	else
		interval = CDP_DELBA_INTERVAL_MS / 10;

	last_ts = wlan_mlme_get_last_delba_sent_time(vdev);
	if ((last_ts && cdp_reason_code == CDP_DELBA_2K_JUMP) &&
	    (ts - last_ts) < interval) {
		wma_debug("Drop DELBA, last sent ts: %lu current ts: %lu",
			  last_ts, ts);
		drop = true;
	}

	wlan_mlme_set_last_delba_sent_time(vdev, ts);

	wlan_objmgr_vdev_release_ref(vdev, WLAN_MLME_CM_ID);

	return drop;
}

int wma_dp_send_delba_ind(uint8_t vdev_id, uint8_t *peer_macaddr,
			  uint8_t tid, uint8_t reason_code,
			  enum cdp_delba_rcode cdp_reason_code)
{
	tp_wma_handle wma = cds_get_context(QDF_MODULE_ID_WMA);
	struct lim_delba_req_info *req;

	if (!wma || !peer_macaddr) {
		wma_err("wma handle or mac addr is NULL");
		return -EINVAL;
	}

	if (wma_drop_delba(wma, vdev_id, cdp_reason_code))
		return 0;

	req = qdf_mem_malloc(sizeof(*req));
	if (!req)
		return -ENOMEM;
	req->vdev_id = vdev_id;
	qdf_mem_copy(req->peer_macaddr, peer_macaddr, QDF_MAC_ADDR_SIZE);
	req->tid = tid;
	req->reason_code = reason_code;
	wma_debug("req delba_ind vdev %d "QDF_MAC_ADDR_FMT" tid %d reason %d",
		 vdev_id, QDF_MAC_ADDR_REF(peer_macaddr), tid, reason_code);
	wma_send_msg_high_priority(wma, SIR_HAL_REQ_SEND_DELBA_REQ_IND,
				   (void *)req, 0);

	return 0;
}

bool wma_is_roam_in_progress(uint32_t vdev_id)
{
	tp_wma_handle wma = cds_get_context(QDF_MODULE_ID_WMA);
	enum QDF_OPMODE opmode;

	if (!wma_is_vdev_valid(vdev_id))
		return false;

	if (!wma || !wma->interfaces[vdev_id].vdev)
		return false;

	opmode = wlan_vdev_mlme_get_opmode(wma->interfaces[vdev_id].vdev);
	if (opmode != QDF_STA_MODE && opmode != QDF_P2P_CLIENT_MODE)
		return false;

	return wlan_cm_is_vdev_roam_started(wma->interfaces[vdev_id].vdev);
}
