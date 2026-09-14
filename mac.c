// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */
/*
 *     MAC80211 support module
 */
#include <net/cfg80211.h>
#include <net/mac80211.h>
#include <linux/etherdevice.h>
#include <linux/acpi.h>
#include <linux/of.h>
#include <linux/bitfield.h>
#include <linux/module.h>
#include <linux/list.h>

#include "core.h"
#include "wow.h"
#include "debug.h"
//#include "testmode.h"
#include "trans.h"
#include "mac.h"
#include "compat.h"
#include <linux/hrtimer.h>

int8_t init_rssi = 0;

/*
 * 5GHz band channel number lookup table
 * This table is used to map 5GHz actual channel numbers to 8-bit logical IDs (0x10-0x2A)
 * Contains all supported 5GHz channels: 36-48, 52-64, 100-144, 149-173
 * Total 27 channels, corresponding to logical ID range 0x10-0x2A
 */
const uint8_t espwl_ch5g_table[] = {
	36,  40,  44,  48,  52,	 56,  60,  64,	100, 104, 108, 112, 116, 120,
	124, 128, 132, 136, 140, 144, 149, 153, 157, 161, 165, 169, 173,
};
static int s_key_cipher = 0;

extern bool ps_enable;

static enum hrtimer_restart tx_rx_idle_callback(struct hrtimer *t)
{
	struct espwl_vif *evif =
		container_of(t, struct espwl_vif, tx_rx_idle_timer);
	struct espwl *wpub = evif->wpub;

	if (!ps_enable) {
		return HRTIMER_NORESTART;
	}

	if (wpub->esp_sip &&
	    (atomic_read(&wpub->esp_sip->tx_queue_fw) < tx_buff_num_record)) {
		//pr_warn("tx busy: tx_queue_fw=%d\n", atomic_read(&wpub->esp_sip->tx_queue_fw));
	} else {
		// notify fw that tx and rx are idle
		wpub->trans_ops->active_timer_fw_msg(wpub);
	}
	hrtimer_forward_now(t, ms_to_ktime(ESPWL_TX_RX_IDLE_INTERVAL_MS));
	return HRTIMER_RESTART;
}

static void espwl_init_tx_rx_timer(struct ieee80211_vif *vif)
{
	struct espwl_vif *evif = (struct espwl_vif *)vif->drv_priv;

	if (WARN_ON(!evif->wpub)) {
		return;
	}

	pr_info("power save: tx / rx idle detecting timer\n");
	/* init hrtimer */
	hrtimer_setup(&evif->tx_rx_idle_timer, tx_rx_idle_callback,
		      CLOCK_MONOTONIC, HRTIMER_MODE_REL);
	/* first start is triggered when PS is enabled */
}

static void espwl_ops_tx(struct ieee80211_hw *hw,
			 struct ieee80211_tx_control *control,
			 struct sk_buff *skb)
{
	struct espwl *wpub = hw->priv;

	{
		struct ieee80211_tx_info *tx_info = IEEE80211_SKB_CB(skb);
		struct ieee80211_hdr *hdr = (struct ieee80211_hdr *)skb->data;
		struct ieee80211_sta *sta = control->sta;
		struct espwl_sta *node = (struct espwl_sta *)sta->drv_priv;

		if (ieee80211_is_data_qos(hdr->frame_control)) {
			if (!(tx_info->flags & IEEE80211_TX_CTL_AMPDU)) {
				u8 tidno = ieee80211_get_qos_ctl(hdr)[0] &
					   IEEE80211_QOS_CTL_TID_MASK;

				if (STA_HT_CAP(sta).ht_supported) {
					struct espwl_tx_tid *tid =
						&node->tid[tidno];

					/* record ssn */
					spin_lock_bh(&wpub->tx_ampdu_lock);
					tid->ssn = GET_NEXT_SEQ(
						le16_to_cpu(hdr->seq_ctrl) >>
						4);
					spin_unlock_bh(&wpub->tx_ampdu_lock);
					espwl_dbg(wpub, ESPWL_DBG_TX,
						  "tidno: %u, ssn: %u\n", tidno,
						  tid->ssn);
				}
			} else {
				espwl_dbg(wpub, ESPWL_DBG_TX,
					  "tx ampdu pkt, sn:%u, %u\n",
					  le16_to_cpu(hdr->seq_ctrl) >> 4,
					  skb->len);
			}

			if (STA_HE_CAP(sta).has_he)
				hdr->frame_control |=
					cpu_to_le16(IEEE80211_FCTL_ORDER);
		}
	}

	wpub->trans_ops->tx_pkt_enqueue(wpub, skb);
}

/* driver can fetch WAKE_TX_QUEUE_LIMIT packages at most */
#define WAKE_TX_QUEUE_LIMIT (1024)
/* driver stop to fetch packages when qlen >= WAKE_TX_QUEUE_THRES */
#define WAKE_TX_QUEUE_THRES (32)

/* Structure to track txq wake calls and processing */
struct pending_txq_t {
	struct list_head list;
	struct ieee80211_txq *txq;
	bool in_list; /* Whether this txq is in the pending list */
};

typedef struct pending_txq_t pending_txq_t;

/* Lock for protecting s_pending_txq_list */
static DEFINE_SPINLOCK(s_pending_txq_list_lock);
/* Lock for protecting espwl_ops_wake_tx_queue function */
static DEFINE_SPINLOCK(s_wake_tx_queue_lock);
static LIST_HEAD(s_pending_txq_list);

void espwl_clear_wake_tx_queues(void)
{
	struct pending_txq_t *entry, *tmp;

	spin_lock_bh(&s_pending_txq_list_lock);
	list_for_each_entry_safe(entry, tmp, &s_pending_txq_list, list) {
		list_del(&entry->list);
		entry->in_list = false;
		kfree(entry);
	}
	spin_unlock_bh(&s_pending_txq_list_lock);
	pr_info("espwl: Cleared wake_tx_queues for all TIDs\n");
}
EXPORT_SYMBOL(espwl_clear_wake_tx_queues);

static void espwl_ops_wake_tx_queue(struct ieee80211_hw *hw,
				    struct ieee80211_txq *txq, bool post,
				    struct pending_txq_t *known_entry)
{
	struct sk_buff *skb;
	struct espwl *wpub = hw->priv;
	int processed = 0;
	int remain;
	bool null = false;
	bool queue_stopped = false;
	struct pending_txq_t *entry = known_entry;
	bool found = (known_entry != NULL);

	/* Lock for protecting this function */
	spin_lock_bh(&s_wake_tx_queue_lock);

	remain = (wpub->txq.qlen >= WAKE_TX_QUEUE_LIMIT) ?
			 0 :
			 (WAKE_TX_QUEUE_LIMIT - wpub->txq.qlen);

	while (remain > 0 && !atomic_read(&wpub->txq_stopped)) {
		skb = ieee80211_tx_dequeue_ni(hw, txq);
		remain--;
		if (!skb) {
			null = true;
			queue_stopped = atomic_read(&wpub->txq_stopped);
			break;
		}
		skb_queue_tail(&wpub->txq, skb);
		processed++;
	}

	/* Only hold lock when accessing the pending_txq_list */
	spin_lock_bh(&s_pending_txq_list_lock);

	/* Find the pending_txq_t entry for this txq in the list */
	if (!found) {
		/* No known entry, search in the list */
		list_for_each_entry(entry, &s_pending_txq_list, list) {
			if (entry->txq == txq) {
				found = true;
				break;
			}
		}
	}

	if (found && entry && entry->in_list) {
		/* Entry found in list */
		/* If got null skb and queue not stopped, remove from list */
		if (null && !queue_stopped) {
			list_del(&entry->list);
			entry->in_list = false;
			kfree(entry);
			entry = NULL;
		}
		/* Otherwise keep in list for further processing */
	} else {
		/* Entry not found in list, or entry was removed from list */
		/* If got null skb and queue not stopped, process complete, no need to add to list */
		if (!null || queue_stopped) {
			/* Need to add to list for further processing */
			if (entry && !entry->in_list) {
				/* Reuse the entry that was removed from list */
				entry->in_list = true;
				list_add_tail(&entry->list,
					      &s_pending_txq_list);
			} else {
				/* Create new entry */
				entry = kmalloc(sizeof(*entry), GFP_ATOMIC);
				if (entry) {
					INIT_LIST_HEAD(&entry->list);
					entry->txq = txq;
					entry->in_list = true;
					list_add_tail(&entry->list,
						      &s_pending_txq_list);
				}
			}
		} else if (known_entry && entry == known_entry &&
			   !entry->in_list) {
			/*
			It is necessary to include the known_entry check;
			otherwise, when entering from flow control, the node might not be in the list,
			found will be false, but upon exiting the loop,
			entry will point to the list head rather than a valid node, making it a dangling pointer.
			At this point, the condition entry && !entry->list could mistakenly be satisfied.
			*/

			kfree(entry);
			entry = NULL;
		}
	}

	spin_unlock_bh(&s_pending_txq_list_lock);

	if (processed != 0 && post) {
		queue_work(wpub->espwl_wq, &wpub->tx_work);
	}

	/* Unlock function protection lock */
	spin_unlock_bh(&s_wake_tx_queue_lock);
}

static void espwl_ops_wake_tx_queue_flow_control(struct ieee80211_hw *hw,
						 struct ieee80211_txq *txq)
{
	struct espwl *wpub = hw->priv;
	bool delay;

	delay = wpub->txq.qlen >= WAKE_TX_QUEUE_THRES;

	if (delay) {
		/* If delay, create entry and add to list immediately */
		struct pending_txq_t *entry = NULL;
		bool found = false;

		spin_lock_bh(&s_pending_txq_list_lock);

		/* Find existing entry for this txq */
		list_for_each_entry(entry, &s_pending_txq_list, list) {
			if (entry->txq == txq) {
				found = true;
				break;
			}
		}

		if (!found) {
			/* Create new entry and add to list */
			entry = kmalloc(sizeof(*entry), GFP_ATOMIC);
			if (entry) {
				INIT_LIST_HEAD(&entry->list);
				entry->txq = txq;
				entry->in_list = true;
				list_add_tail(&entry->list,
					      &s_pending_txq_list);
			}
		}

		spin_unlock_bh(&s_pending_txq_list_lock);
	} else {
		/* If no delay, process first */
		/* espwl_ops_wake_tx_queue will check if entry exists in list */
		/* If not found and needs further processing, it will add to list */
		espwl_ops_wake_tx_queue(hw, txq, true, NULL);
	}
}

void espwl_ops_fetch_wake_tx_queue(struct espwl *wpub)
{
	struct pending_txq_t *entry;
	struct ieee80211_hw *hw = wpub->hw;
	struct ieee80211_txq *txq;

	while (wpub->txq.qlen < WAKE_TX_QUEUE_THRES &&
	       !atomic_read(&wpub->txq_stopped)) {
		spin_lock_bh(&s_pending_txq_list_lock);

		if (list_empty(&s_pending_txq_list)) {
			spin_unlock_bh(&s_pending_txq_list_lock);
			break;
		}

		entry = list_first_entry(&s_pending_txq_list,
					 struct pending_txq_t, list);
		list_del(&entry->list);
		entry->in_list = false;
		spin_unlock_bh(&s_pending_txq_list_lock);

		txq = entry->txq;

		espwl_ops_wake_tx_queue(hw, txq, false, entry);
	}
}

static int espwl_ops_start(struct ieee80211_hw *hw)
{
	struct espwl *wpub = hw->priv;

	atomic_set(&wpub->wl.off, 0);
	wiphy_rfkill_start_polling(hw->wiphy);

	espwl_reset_last_seq_record();
	espwl_clear_wake_tx_queues();

	/* send chip init cmd to fw */
	espwl_sip_send_chip_init(wpub->esp_sip);

	if (wpub->trans_ops->poll_bootup_evt(wpub->esp_sip->sctrl)) {
		espwl_dbg(wpub, ESPWL_DBG_FW,
			  "espwl_pcie_poll_bootup_evt err\n");
	}
	wpub->esp_sip->sctrl->gl_bootup_cplx = NULL;

	return 0;
}

static void hw_scan_done(struct espwl *wpub, bool aborted)
{
	cancel_delayed_work_sync(&wpub->scan_timeout_work);

	WARN_ON(wpub->wl.scan_req != NULL);

	ieee80211_scan_completed(wpub->hw, NULL);

	if (test_and_clear_bit(ESPWL_FLAG_STOP_TXQ, &wpub->wl.flags)) {
		espwl_sip_trigger_txq_process(wpub->esp_sip);
	}
}

void espwl_ops_stop_impl(struct ieee80211_hw *hw, bool suspend)
{
	struct espwl *wpub = hw->priv;

	atomic_set(&wpub->wl.off, 1);

	if (wpub->wl.scan_req) {
		hw_scan_done(wpub, true);
		wpub->wl.scan_req = NULL;
	}
	espwl_reset_last_seq_record();
	espwl_clear_wake_tx_queues();
}

static atomic_t ch_num_curr = ATOMIC_INIT(1);
struct ieee80211_channel cur_chan = { 0 };

uint8_t get_current_ch_num(void)
{
	return atomic_read(&ch_num_curr);
}

/*
 * Map actual channel number and band to 8-bit logical ID (channel_band_map)
 *
 * Mapping rules:
 * - 2.4GHz: Channels 1-14 directly map to logical IDs 0x01-0x0E
 * - 5GHz: Mapped via espwl_ch5g_table lookup table, logical ID range 0x10-0x2A
 * - 6GHz: Calculated by formula, channel number must satisfy (channel-1)%4==0,
 *   logical ID range 0x40-0x7A
 *   Formula: idx = (channel - 1) / 4, logical ID = 0x40 + idx
 *
 * band: Band type (2.4GHz/5GHz/6GHz)
 * channel: Actual channel number
 * Returns: 8-bit logical ID, returns 0 if channel is invalid
 */
uint8_t espwl_map_ch_to_band(enum nl80211_band band, uint8_t channel)
{
	int i;

	switch (band) {
	case NL80211_BAND_2GHZ:
		/* 2.4GHz band: Channels 1-14 directly map to 0x01-0x0E */
		if (channel >= 1 && channel <= 14)
			return channel;
		break;

	case NL80211_BAND_5GHZ: {
		/* 5GHz band: Map actual channel number to logical ID 0x10-0x2A via lookup table */
		for (i = 0; i < ARRAY_SIZE(espwl_ch5g_table); i++) {
			if (espwl_ch5g_table[i] == channel)
				return 0x10 + i;
		}
		break;
	}

	case NL80211_BAND_6GHZ:
		/* 6GHz band: Channel number must satisfy (channel-1)%4==0, map to logical ID 0x40-0x7A */
		if (channel >= 1 && ((channel - 1) % 4 == 0)) {
			int idx = (channel - 1) / 4;
			if (idx <= (0x7A - 0x40))
				return 0x40 + idx;
		}
		break;

	default:
		break;
	}

	return 0;
}

static int espwl_sip_send_config(struct espwl *wpub,
				 struct ieee80211_conf *conf, bool scan_flag)
{
	struct sk_buff *skb;
	struct sip_cmd_config *configcmd;
	uint8_t ch_num;
	enum nl80211_chan_width nl_chan_width;
	enum nl80211_channel_type nl_chan_type;
	uint16_t freq;
	enum nl80211_band nl_band;
	uint16_t center_freq;
	int8_t snd_ch_cfg;
	//enum nl80211_channel_type channel_type;

	BUG_ON(!wpub->trans_ops->alloc_ctrl_skb);

	skb = wpub->trans_ops->alloc_ctrl_skb(
		wpub, sizeof(struct sip_cmd_config) + sizeof(struct sip_hdr),
		SIP_CMD_CONFIG);
	if (!skb)
		return -EINVAL;

	//espwl_dbg(wpub, ESPWL_DBG_TX, "%s config center freq %d\n", __func__, conf->chandef.chan->center_freq);
	ch_num = conf->chandef.chan->hw_value;
	nl_chan_width = conf->chandef.width;
	nl_chan_type = nl_chan_width <= NL80211_CHAN_WIDTH_40 ?
			       cfg80211_get_chandef_type(&conf->chandef) :
			       NL80211_CHAN_NO_HT;
	freq = conf->chandef.center_freq1;
	nl_band = conf->chandef.chan->band;
	center_freq = conf->chandef.chan->center_freq;

	snd_ch_cfg = (center_freq - freq) / 10;

	configcmd =
		(struct sip_cmd_config *)(skb->data + sizeof(struct sip_hdr));
	configcmd->center_freq = center_freq;
	configcmd->ch_num = ch_num;
	atomic_set(&ch_num_curr, ch_num);
	configcmd->bw = nl2wl_bandwidth(nl_chan_width);
	configcmd->snd_ch = nl2wl_snd_chan(nl_chan_type);
	configcmd->band = nl2wl_band(nl_band);
	configcmd->snd_ch_cfg = snd_ch_cfg;
	//configcmd->pri20_offset = pri20_offset;
	configcmd->pri20_offset = 0;
	configcmd->freq = freq;

	// All 2.4 GHz, 5 GHz, and 6 GHz Wi‑Fi channels are mapped into a single 8‑bit logical ID (channel_band_map), which is then translated via a table or formula to the corresponding band and actual channel number.
	/**
	 * Map actual channel number and band to 8-bit logical ID (channel_band_map)
	 *
	 * All 2.4GHz, 5GHz, and 6GHz Wi-Fi channels are mapped into a single 8-bit
	 * logical ID, which is then translated via a lookup table or formula to the
	 * corresponding band and actual channel number.
	 *
	 * channel_band_map mapping rules:
	 * - 0x01 – 0x0E: 2.4GHz band, channels 1-14
	 * - 0x10 – 0x2A: 5GHz band, mapped via espwl_ch5g_table lookup table
	 * - 0x40 – 0x7A: 6GHz band, actual channel = 1 + 4*(id - 0x40)
	 */

	configcmd->channel_band_map = espwl_map_ch_to_band(nl_band, ch_num);
	if (configcmd->channel_band_map == 0) {
		espwl_warn(wpub, "mac: unknown_channel ch=%u band=%d\n", ch_num,
			   nl_band);
		return -EINVAL;
	}
	configcmd->duration = 0;
	configcmd->scan_flag = scan_flag;
	memcpy(&cur_chan, conf->chandef.chan, sizeof(struct ieee80211_channel));

	BUG_ON(!wpub->trans_ops->cmd_enqueue);
	return wpub->trans_ops->cmd_enqueue(wpub, skb, ENQUEUE_PRIOR_TAIL,
					    false);
}

/* state: see struct espwl_sip_cmd_sw_scan_notification — 1 start, 0 complete */
static int espwl_sip_send_sw_scan_notification(struct espwl *wpub, u8 state)
{
	struct sk_buff *skb;
	struct espwl_sip_cmd_sw_scan_notification *cmd;

	if (!wpub->trans_ops || !wpub->trans_ops->alloc_ctrl_skb ||
	    !wpub->trans_ops->cmd_enqueue)
		return -EINVAL;

	skb = wpub->trans_ops->alloc_ctrl_skb(
		wpub,
		(u16)(sizeof(struct espwl_sip_cmd_sw_scan_notification) +
		      sizeof(struct sip_hdr)),
		SIP_CMD_SW_SCAN_NOTIFICATION);
	if (!skb)
		return -EINVAL;

	cmd = (struct espwl_sip_cmd_sw_scan_notification
		       *)(skb->data + sizeof(struct sip_hdr));
	cmd->state = state;

	espwl_dbg(wpub, ESPWL_DBG_MAC, "%s: state=%u\n", __func__, state);
	return wpub->trans_ops->cmd_enqueue(wpub, skb, ENQUEUE_PRIOR_TAIL,
					    false);
}

static int espwl_ops_config(ESPWL_OPS_CONFIG_ARGS)
{
	struct espwl *wpub = hw->priv;
	int ret = 0;

	static int config_count = 0;
	static int last_scan_channel = 0;

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 17, 0)
	(void)radio_idx;
#endif

	espwl_dbg(wpub, ESPWL_DBG_MAC,
		  "hw_value = %d last_scan_channel = %d config_count %d\n",
		  hw->conf.chandef.chan->hw_value, last_scan_channel,
		  config_count);

	if (changed & IEEE80211_CONF_CHANGE_CHANNEL) {
		ret = espwl_sip_send_config(wpub, &hw->conf, 1);

		/* Notify CAC completion for DFS channels */
		/* Trigger CAC for any interface that might use this channel (AP or P2P_GO) */
		if (hw->conf.chandef.chan &&
		    (hw->conf.chandef.chan->flags & IEEE80211_CHAN_RADAR)) {
			struct net_device *netdev = NULL;
			struct wireless_dev *wdev;

			/* Try to get netdev from vif first */
			if (wpub->vif) {
				wdev = ieee80211_vif_to_wdev(wpub->vif);
				if (wdev && wdev->netdev &&
				    (wpub->vif->type == NL80211_IFTYPE_AP ||
				     wpub->vif->type == NL80211_IFTYPE_P2P_GO))
					netdev = wdev->netdev;
			}

			/* Fallback: try to get netdev from wiphy's AP interfaces */
			if (!netdev) {
				rcu_read_lock();
				list_for_each_entry_rcu(
					wdev, &hw->wiphy->wdev_list, list) {
					if (wdev->netdev &&
					    (wdev->iftype ==
						     NL80211_IFTYPE_AP ||
					     wdev->iftype ==
						     NL80211_IFTYPE_P2P_GO)) {
						netdev = wdev->netdev;
						break;
					}
				}
				rcu_read_unlock();
			}

			if (netdev) {
				/* First notify kernel that CAC is started */
				cfg80211_cac_event_compat(
					netdev, &hw->conf.chandef,
					NL80211_RADAR_CAC_STARTED, GFP_KERNEL,
					0);
				/* Then immediately notify that CAC is finished and channel is available */
				cfg80211_cac_event_compat(
					netdev, &hw->conf.chandef,
					NL80211_RADAR_CAC_FINISHED, GFP_KERNEL,
					0);
				espwl_dbg(
					wpub, ESPWL_DBG_MAC,
					"%s: Notified CAC started and finished for DFS channel %d\n",
					__func__,
					hw->conf.chandef.chan->hw_value);
			}
		}
	}

	last_scan_channel = hw->conf.chandef.chan->hw_value;
	return ret;
}

static int espwl_ops_add_interface(struct ieee80211_hw *hw,
				   struct ieee80211_vif *vif)
{
	struct espwl *wpub = hw->priv;
	struct espwl_vif *evif = (struct espwl_vif *)vif->drv_priv;
	struct sip_cmd_setvif svif;
	int ret;

	espwl_dbg(wpub, ESPWL_DBG_MAC, "%s enter: type %d, addr %pM\n",
		  __func__, vif->type, vif->addr);
	if (vif->type == NL80211_IFTYPE_MONITOR) {
		uint8_t mac[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
		memcpy(vif->addr, mac, ETH_ALEN);
	}

	memset(&svif, 0, sizeof(struct sip_cmd_setvif));

	memcpy(svif.mac, vif->addr, ETH_ALEN);

	evif->wpub = wpub;
#ifdef ESPWL_HE_OPER_BEACON_SYNC
	spin_lock_init(&evif->he_oper_lock);
	evif->last_sent_he_oper_valid = false;
#endif /* ESPWL_HE_OPER_BEACON_SYNC */
	wpub->vif = vif;
	svif.set = 1;

	if ((1 << svif.index) & wpub->vif_slot) {
		espwl_warn(wpub, "%s interface %d already used\n", __func__,
			   svif.index);
		return -EOPNOTSUPP;
	}

	wpub->vif_slot |= 1 << svif.index;

	if (svif.index == ESPWL_MAX_VIF) {
		espwl_warn(wpub, "%s only support MAX %d interface\n", __func__,
			   ESPWL_MAX_VIF);
		return -EOPNOTSUPP;
	}

	switch (vif->type) {
	case NL80211_IFTYPE_STATION:
		espwl_dbg(wpub, ESPWL_DBG_MAC, "%s STA \n", __func__);
		svif.op_mode = 0;
		svif.is_p2p = 0;
		evif->index = svif.index = 0;
		espwl_init_tx_rx_timer(vif);
		break;
	case NL80211_IFTYPE_AP:
		espwl_dbg(wpub, ESPWL_DBG_MAC, "%s AP \n", __func__);
		svif.op_mode = 1;
		svif.is_p2p = 0;
		evif->index = svif.index = 1;
		break;
	case NL80211_IFTYPE_P2P_CLIENT:
		espwl_dbg(wpub, ESPWL_DBG_MAC, "%s P2P_CLIENT \n", __func__);
		svif.op_mode = 0;
		svif.is_p2p = 1;
		// TODO :evif->index = svif.index =?
		break;
	case NL80211_IFTYPE_P2P_GO:
		espwl_dbg(wpub, ESPWL_DBG_MAC, "%s P2P_GO \n", __func__);
		svif.op_mode = 1;
		svif.is_p2p = 1;
		// TODO :evif->index = svif.index =?
		break;
	case NL80211_IFTYPE_MONITOR:
		espwl_dbg(wpub, ESPWL_DBG_MAC, "%s MONITOR \n", __func__);
		svif.op_mode = 4; // WIFI_MODE_MONITOR
		svif.is_p2p = 0;
		evif->index = svif.index = 2;
		break;
	case NL80211_IFTYPE_UNSPECIFIED:
	case NL80211_IFTYPE_ADHOC:
	case NL80211_IFTYPE_AP_VLAN:
	case NL80211_IFTYPE_WDS:
	default:
		espwl_err(wpub, "%s does NOT support type %d\n", __func__,
			  vif->type);
		return -EOPNOTSUPP;
	}

	BUG_ON(!wpub->trans_ops->send_sip_cmd);
	ret = wpub->trans_ops->send_sip_cmd(wpub, SIP_CMD_SETVIF, (u8 *)&svif,
					    sizeof(struct sip_cmd_setvif));
	if (ret) {
		return ret;
	}

	/* For monitor interface, send config after SETVIF */
	if (vif->type == NL80211_IFTYPE_MONITOR) {
		ret = espwl_sip_send_config(wpub, &hw->conf, 1);
		if (ret) {
			espwl_err(
				wpub,
				"%s failed to send config for monitor interface: %d\n",
				__func__, ret);
			return ret;
		}
	}

	return ret;
}

static int espwl_ops_change_interface(struct ieee80211_hw *hw,
				      struct ieee80211_vif *vif,
				      enum nl80211_iftype new_type, bool p2p)
{
	struct espwl *wpub = hw->priv;
	struct espwl_vif *evif = (struct espwl_vif *)vif->drv_priv;
	struct sip_cmd_setvif svif;

	espwl_dbg(wpub, ESPWL_DBG_MAC, "%s enter,change to if:%d \n", __func__,
		  new_type);

	if (new_type == NL80211_IFTYPE_AP) {
		espwl_dbg(wpub, ESPWL_DBG_MAC, "%s enter,change to AP \n",
			  __func__);
	}

	if (vif->type != new_type) {
		espwl_dbg(wpub, ESPWL_DBG_MAC, "%s type from %d to %d\n",
			  __func__, vif->type, new_type);
	}

	if (new_type == NL80211_IFTYPE_MONITOR) {
		uint8_t mac[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
		memcpy(vif->addr, mac, ETH_ALEN);
	}

	memset(&svif, 0, sizeof(struct sip_cmd_setvif));
	memcpy(svif.mac, vif->addr, ETH_ALEN);
	svif.set = 2;

	switch (new_type) {
	case NL80211_IFTYPE_STATION:
		svif.op_mode = 0;
		svif.is_p2p = p2p;
		evif->index = 0;
		espwl_init_tx_rx_timer(vif);
		break;
	case NL80211_IFTYPE_AP:
		svif.op_mode = 1;
		svif.is_p2p = p2p;
		evif->index = 1;
		break;
	case NL80211_IFTYPE_P2P_CLIENT:
		svif.op_mode = 0;
		svif.is_p2p = 1;
		// TODO : evif->index =?;
		break;
	case NL80211_IFTYPE_P2P_GO:
		svif.op_mode = 1;
		svif.is_p2p = 1;
		// TODO : evif->index =?;
		break;
	case NL80211_IFTYPE_MONITOR:
		espwl_dbg(wpub, ESPWL_DBG_MAC, "%s MONITOR \n", __func__);
		svif.op_mode = 4; // WIFI_MODE_MONITOR
		svif.is_p2p = 0;
		evif->index = 2;
		break;
	case NL80211_IFTYPE_UNSPECIFIED:
	case NL80211_IFTYPE_ADHOC:
	case NL80211_IFTYPE_AP_VLAN:
	case NL80211_IFTYPE_WDS:
	default:
		espwl_err(wpub, "%s does NOT support type %d\n", __func__,
			  vif->type);
		return -EOPNOTSUPP;
	}
	svif.index = evif->index;

	BUG_ON(!wpub->trans_ops->send_sip_cmd);
	return wpub->trans_ops->send_sip_cmd(wpub, SIP_CMD_SETVIF, (u8 *)&svif,
					     sizeof(struct sip_cmd_setvif));
}

static void espwl_sta_gc_conn_monitor_close(struct espwl *wpub,
					    struct espwl_vif *evif)
{
	if (wpub == NULL || evif == NULL)
		return;

	espwl_dbg(wpub, ESPWL_DBG_MAC, "%s: enter\n", __func__);

	timer_delete_sync(&evif->nulldata_timer);
	memset(wpub->master_addr, 0x00, ETH_ALEN);
	wpub->master_ifidx = ESPWL_MAX_VIF;
}

static void espwl_ops_remove_interface(struct ieee80211_hw *hw,
				       struct ieee80211_vif *vif)
{
	struct espwl *wpub = hw->priv;
	struct espwl_vif *evif = (struct espwl_vif *)vif->drv_priv;
	struct sip_cmd_setvif svif;

	espwl_dbg(wpub, ESPWL_DBG_MAC,
		  "%s enter, vif addr %pM, beacon enable %x\n", __func__,
		  vif->addr, vif->bss_conf.enable_beacon);

	memset(&svif, 0, sizeof(struct sip_cmd_setvif));
	svif.index = evif->index;
	wpub->vif_slot &= ~(1 << svif.index);

	if (evif->ap_up) {
		evif->beacon_interval = 0;
		timer_delete_sync(&evif->beacon_timer);
		evif->ap_up = false;
		espwl_sta_gc_conn_monitor_close(wpub, evif);
	}
	if (vif->type == NL80211_IFTYPE_STATION && !vif->p2p)
		hrtimer_cancel(&evif->tx_rx_idle_timer);
	wpub->vif = NULL;
	evif->wpub = NULL;

	BUG_ON(!wpub->trans_ops->send_sip_cmd);
	wpub->trans_ops->send_sip_cmd(wpub, SIP_CMD_SETVIF, (u8 *)&svif,
				      sizeof(struct sip_cmd_setvif));
}

struct espwl_sta *espwl_get_node_by_addr(struct espwl *wpub, const u8 *addr)
{
	struct espwl_sta *node = NULL;
	int idx;
	u32 map;

	if (WARN_ON(!addr))
		return NULL;

	spin_lock_bh(&wpub->tx_ampdu_lock);
	map = wpub->enodes_map;
	if (map == 0) {
		spin_unlock_bh(&wpub->tx_ampdu_lock);
		return NULL;
	}
	while (map != 0) {
		idx = ffs(map) - 1;
		if (idx < 0) {
			spin_unlock_bh(&wpub->tx_ampdu_lock);
			return NULL;
		}
		map &= ~(1 << idx);
		if (memcmp(wpub->enodes[idx]->sta->addr, addr, ETH_ALEN) == 0) {
			node = wpub->enodes[idx];
			break;
		}
	}

	spin_unlock_bh(&wpub->tx_ampdu_lock);
	return node;
}
EXPORT_SYMBOL(espwl_get_node_by_addr);

static struct sk_buff *espwl_build_disasso(const u8 *sta_addr,
					   const u8 *ap_addr)
{
	struct sk_buff *skb;
	struct espwl_80211_disasso *disasso;
	u32 skb_len = sizeof(struct espwl_80211_disasso);

	skb = dev_alloc_skb(skb_len);
	if (!skb)
		return NULL;

	skb_put(skb, skb_len);
	disasso = (struct espwl_80211_disasso *)skb->data;
	memset(disasso, 0x00, skb_len);

	disasso->hdr.frame_control = cpu_to_le16(
		IEEE80211_STYPE_DISASSOC | IEEE80211_FTYPE_MGMT); /* TO DS 1 */
	disasso->hdr.duration_id = cpu_to_le16(0x13a); /* 60ms */

	memcpy(disasso->hdr.addr1, ap_addr, ETH_ALEN); /* bssid */
	memcpy(disasso->hdr.addr2, sta_addr, ETH_ALEN); /* sa */
	memcpy(disasso->hdr.addr3, ap_addr, ETH_ALEN); /* da */

	disasso->hdr.seq_ctrl = cpu_to_le16(0x0000);
	disasso->reason_code = cpu_to_le16(0x0008); /* sta leaving */

	return skb;
}

static void espwl_sta_send_out_disasso(struct espwl *wpub,
				       struct espwl_sta *enode, u8 tid,
				       const u8 *ap_addr)
{
	struct sk_buff *skb;

	if (ap_addr) {
		espwl_dbg(wpub, ESPWL_DBG_MAC,
			  "%s enter, sta tid  %d addr %pM\n", __func__, tid,
			  ap_addr);
		skb = espwl_build_disasso(wpub->mac_addr, ap_addr);
	} else if (enode) {
		skb = espwl_build_disasso(wpub->mac_addr, enode->sta->addr);
	} else {
		espwl_err(wpub, "%s ap_addr and enode is NULL\n", __func__);
		return;
	}

	if (WARN_ON(!skb))
		return;

	IEEE80211_SKB_CB(skb)->control.vif = wpub->vif;

	BUG_ON(!wpub->trans_ops->tx_pkt_enqueue);
	wpub->trans_ops->tx_pkt_enqueue(wpub, skb);
}

int espwl_sip_send_bss_info_update(struct espwl *wpub, struct espwl_vif *evif,
				   struct ieee80211_bss_conf *info, int assoc,
				   u16 aid, u32 he_operation, u8 nontransmitted,
				   u8 transmitter_bssid_5, u8 bssid_index,
				   u8 bssid_indicator)
{
	struct sk_buff *skb;
	struct sip_cmd_bss_info_update *bsscmd;

	BUG_ON(!wpub->trans_ops->alloc_ctrl_skb);
	skb = wpub->trans_ops->alloc_ctrl_skb(
		wpub,
		sizeof(struct sip_cmd_bss_info_update) + sizeof(struct sip_hdr),
		SIP_CMD_BSS_INFO_UPDATE);
	if (!skb)
		return -EINVAL;

	bsscmd = (struct sip_cmd_bss_info_update *)(skb->data +
						    sizeof(struct sip_hdr));
	if (assoc == 2) { //hack for softAP mode
		//bsscmd->beacon_int = evif->beacon_interval;
	} else if (assoc == 1) {
		set_bit(ESPWL_FLAG_CONNECT, &wpub->wl.flags);
	} else {
		clear_bit(ESPWL_FLAG_CONNECT, &wpub->wl.flags);
	}
	bsscmd->ifidx = evif->index;
	bsscmd->aid = aid;
	bsscmd->isassoc = assoc;
	bsscmd->beacon_int = info->beacon_int;

	bsscmd->he_operation = he_operation;
	bsscmd->nontransmitted = nontransmitted;
	bsscmd->transmitted_bssid_5 = transmitter_bssid_5;
	bsscmd->bssid_index = bssid_index;
	bsscmd->bssid_indicator = bssid_indicator;

	memcpy(bsscmd->bssid, (u8 *)info->bssid, ETH_ALEN);

	return wpub->trans_ops->cmd_enqueue(wpub, skb, ENQUEUE_PRIOR_TAIL,
					    false);
}

#ifdef ESPWL_HE_OPER_BEACON_SYNC
/**
 * espwl_beacon_he_oper_sync - If HE operation params (TXOP/RTS) changed after beacon RX, sync to firmware.
 * @wpub: driver public context
 * @he_oper_params: HE Operation params (host order) parsed from the beacon by the caller.
 * @from_beacon_ie: true if HE Operation IE was found in the beacon (use @he_oper_params); false to skip sync.
 * Called from RX path after ieee80211_rx() when the frame was our associated BSS beacon.
 * mac80211 does not update bss_conf from beacon for TXOP/RTS; caller parses the beacon and passes the value.
 */
void espwl_beacon_he_oper_sync(struct espwl *wpub, u32 he_oper_params,
			       bool from_beacon_ie)
{
	struct ieee80211_vif *vif;
	struct espwl_vif *evif;
	struct ieee80211_bss_conf *bss_conf;

	if (!wpub || !wpub->vif)
		return;
	vif = wpub->vif;
	if (vif->type != NL80211_IFTYPE_STATION || !VIF_CFG_ASSOC(vif) ||
	    !vif->bss_conf.he_support)
		return;
	/* No HE Operation IE in beacon: skip sync (do not use bss_conf->he_oper.params). */
	if (!from_beacon_ie)
		return;

	evif = (struct espwl_vif *)vif->drv_priv;
	bss_conf = &vif->bss_conf;

	/* MBSSID: same as bss_info_changed — only pass nontransmitted/transmitter_bssid/etc. when set */
	{
		u8 nontransmitted = 0;
		u8 transmitter_bssid_5 = 0;
		u8 bssid_index = 0;
		u8 bssid_indicator = 0;
		if (bss_conf->nontransmitted) {
			nontransmitted = bss_conf->nontransmitted;
			transmitter_bssid_5 = bss_conf->transmitter_bssid[5];
			bssid_index = bss_conf->bssid_index;
			bssid_indicator = bss_conf->bssid_indicator;
		}

		/* Only skip if txop_duration_rts_threshold (BIT4-13) unchanged, same as firmware field */
		spin_lock_bh(&evif->he_oper_lock);
		if (evif->last_sent_he_oper_valid &&
		    ((evif->last_sent_he_oper_params >> 4) & 0x3FF) ==
			    ((he_oper_params >> 4) & 0x3FF)) {
			spin_unlock_bh(&evif->he_oper_lock);
			return;
		}
		espwl_dbg(
			wpub, ESPWL_DBG_MAC,
			"%s send bss info update, last oper params %d, new oper params %d\n",
			__func__, (evif->last_sent_he_oper_params >> 4) & 0x3FF,
			(he_oper_params >> 4) & 0x3FF);
		espwl_sip_send_bss_info_update(wpub, evif, bss_conf, 1,
					       VIF_CFG_AID(vif), he_oper_params,
					       nontransmitted,
					       transmitter_bssid_5, bssid_index,
					       bssid_indicator);
		evif->last_sent_he_oper_params = he_oper_params;
		evif->last_sent_he_oper_valid = true;
		spin_unlock_bh(&evif->he_oper_lock);
	}
}
#endif /* ESPWL_HE_OPER_BEACON_SYNC */

/* beacon timer */
static void espwl_beacon_tim_init(struct espwl *wpub)
{
	memset(&wpub->beacon_tim_saved[0], 0, sizeof(wpub->beacon_tim_saved));
	wpub->beacon_tim_count = 0;
	spin_lock_init(&wpub->tim_lock);
}

static u8 espwl_beacon_tim_save(struct espwl *wpub, u8 this_tim)
{
	u8 all_tim = 0, idx;

	spin_lock(&wpub->tim_lock);
	wpub->beacon_tim_saved[wpub->beacon_tim_count] = this_tim;

	if (++wpub->beacon_tim_count >= ESPWL_BEACON_TIM_SAVE_MAX)
		wpub->beacon_tim_count = 0;

	for (idx = 0; idx < ESPWL_BEACON_TIM_SAVE_MAX; idx++)
		all_tim |= wpub->beacon_tim_saved[idx];

	spin_unlock(&wpub->tim_lock);

	return all_tim;
}

static bool espwl_beacon_tim_alter(struct espwl *wpub, struct sk_buff *beacon)
{
	struct ieee80211_mgmt *mgmt;
	u8 *p, *tim_end;
	u8 tim_count;
	int len, remain_len;

	if (WARN_ON(!beacon))
		return false;

	mgmt = (struct ieee80211_mgmt *)((u8 *)beacon->data);

	remain_len =
		beacon->len - ((u8 *)mgmt->u.beacon.variable - (u8 *)mgmt + 12);
	p = mgmt->u.beacon.variable;

	while (remain_len > 0) {
		if (*p == WLAN_EID_TIM) { // tim field
			len = *(++p);
			tim_end = p + len;
			tim_count = *(++p);
			p += 2;

			if (tim_count == 0) // multicast
				*p |= 0x1;

			if ((*p & 0xfe) == 0 &&
			    tim_end >=
				    p + 1) { // we only support 8 sta in this case
				p++;
				*p = espwl_beacon_tim_save(wpub, *p);
			}
			return tim_count == 0;
		} else {
			len = *(++p);
			p += (len + 1);
		}
		remain_len -= (2 + len);
	}

	return false;
}

static void espwl_drv_handle_beacon(struct timer_list *data)
{
	struct espwl_vif *evif =
		container_of(data, struct espwl_vif, beacon_timer);
	struct ieee80211_vif *vif = evif->wpub->vif;
	struct sk_buff *beacon, *skb;
	static int dbgcnt = 0;
	bool tim_reach = false;

	if (WARN_ON(!evif->wpub))
		return;

	mdelay(2400 * (evif->wpub->cycle_beacon_count % 25) % 10000 / 1000);

	beacon = ieee80211_beacon_get_compat(evif->wpub->hw, vif, 0);
	tim_reach = espwl_beacon_tim_alter(evif->wpub, beacon);

	if (beacon && !(dbgcnt++ % 600)) {
		espwl_dbg(evif->wpub, ESPWL_DBG_MAC,
			  " beacon length:%d,fc:0x%x\n", beacon->len,
			  ((struct ieee80211_mgmt *)(beacon->data))
				  ->frame_control);
	}

	if (beacon) {
		BUG_ON(!evif->wpub->trans_ops->tx_pkt_enqueue);
		evif->wpub->trans_ops->tx_pkt_enqueue(evif->wpub, beacon);
	}

	if (evif->wpub->cycle_beacon_count++ == 100) {
		evif->wpub->init_jiffies = jiffies;
		evif->wpub->cycle_beacon_count -= 100;
	}

	mod_timer(&evif->beacon_timer,
		  evif->wpub->init_jiffies +
			  msecs_to_jiffies(evif->wpub->cycle_beacon_count *
					   vif->bss_conf.beacon_int * 1024 /
					   1000));

	//FIXME:the packets must be sent at home channel
	//send buffer mcast frames
	if (tim_reach) {
		skb = ieee80211_get_buffered_bc(evif->wpub->hw, vif);
		while (skb) {
			evif->wpub->trans_ops->tx_pkt_enqueue(evif->wpub, skb);
			skb = ieee80211_get_buffered_bc(evif->wpub->hw, vif);
		}
	}
}

static void espwl_init_beacon_timer(struct ieee80211_vif *vif)
{
	struct espwl_vif *evif = (struct espwl_vif *)vif->drv_priv;

	if (WARN_ON(!evif->wpub))
		return;

	espwl_dbg(evif->wpub, ESPWL_DBG_MAC, "%s enter: beacon interval %x\n",
		  __func__, evif->beacon_interval);

	espwl_beacon_tim_init(evif->wpub);
	timer_setup(&evif->beacon_timer, espwl_drv_handle_beacon, 0);
	evif->wpub->cycle_beacon_count = 1;
	evif->wpub->init_jiffies = jiffies;

	evif->beacon_timer.expires =
		evif->wpub->init_jiffies +
		msecs_to_jiffies(evif->wpub->cycle_beacon_count *
				 vif->bss_conf.beacon_int * 1024 / 1000);

	evif->beacon_timer.function = espwl_drv_handle_beacon;
	add_timer(&evif->beacon_timer);
}

struct espwl_sta *espwl_get_node_by_index(struct espwl *wpub, u8 index)
{
	struct espwl_sta *node = NULL;
	u32 map;

	BUG_ON(!wpub);

	spin_lock_bh(&wpub->tx_ampdu_lock);
	map = wpub->enodes_map;
	if (map & BIT(index)) {
		node = wpub->enodes[index];
	} else {
		spin_unlock_bh(&wpub->tx_ampdu_lock);
		return NULL;
	}

	spin_unlock_bh(&wpub->tx_ampdu_lock);
	return node;
}
EXPORT_SYMBOL(espwl_get_node_by_index);

static int espwl_sip_send_ps(struct espwl *wpub, bool ps_on)
{
	struct sip_cmd_ps *pscmd;
	struct sk_buff *skb;
	struct espwl_sip *sip = wpub->esp_sip;

	if (!sip) {
		espwl_err(wpub, "%s: sip is NULL\n", __func__);
		return -EINVAL;
	}

	if (!wpub->trans_ops || !wpub->trans_ops->alloc_ctrl_skb) {
		espwl_err(wpub, "%s: trans_ops or alloc_ctrl_skb is NULL\n",
			  __func__);
		return -EINVAL;
	}

	skb = wpub->trans_ops->alloc_ctrl_skb(
		wpub, sizeof(struct sip_cmd_ps) + sizeof(struct sip_hdr),
		SIP_CMD_PS);
	if (!skb) {
		espwl_err(wpub, "%s: failed to alloc ctrl skb\n", __func__);
		return -EINVAL;
	}

	pscmd = (struct sip_cmd_ps *)(skb->data + sizeof(struct sip_hdr));

	pscmd->ps_on = ps_on ? 1 : 0;

	espwl_dbg(wpub, ESPWL_DBG_MAC, "%s: ps_on=%d\n", __func__, ps_on);

	return wpub->trans_ops->cmd_enqueue(wpub, skb, ENQUEUE_PRIOR_TAIL,
					    false);
}

void espwl_bss_info_changed_impl(struct ieee80211_hw *hw,
				 struct ieee80211_vif *vif,
				 struct ieee80211_bss_conf *info, u64 changed)
{
	struct espwl *wpub = (struct espwl *)hw->priv;
	struct espwl_vif *evif = (struct espwl_vif *)vif->drv_priv;
	struct espwl_sta *node;
	u32 he_operation = 0;
	u8 nontransmitted = 0;
	u8 transmitter_bssid_5 = 0;
	u8 bssid_index = 0;
	u8 bssid_indicator = 0;

	static struct espwl_save_ap_addr ap_addr;

	espwl_dbg(wpub, ESPWL_DBG_MAC,
		  "1%s enter: changed %llx, assoc %x, bssid %pM\n", __func__,
		  changed, VIF_CFG_ASSOC(vif), info->bssid);

	if ((VIF_CFG_ASSOC(vif) == 0) && (info->bssid[0] != 0) &&
	    (changed == 0xe0)) {
		if (memcmp(info->bssid, ap_addr.addr, ETH_ALEN) == 0) {
			ap_addr.count++;
		} else {
			memcpy(ap_addr.addr, info->bssid, ETH_ALEN);
			ap_addr.count = 0;
		}

		node = espwl_get_node_by_addr(wpub, info->bssid);
		espwl_dbg(wpub, ESPWL_DBG_MAC,
			  "2%s enter: ap_addr.count:%d  bssid:%pM node:%p\n",
			  __func__, ap_addr.count, info->bssid, node);

		if ((node || info->bssid) && (ap_addr.count++ >= 2)) {
			espwl_dbg(wpub, ESPWL_DBG_MAC,
				  "3%s enter: ap_addr.count %d  bssid %pM\n",
				  __func__, ap_addr.count, info->bssid);
			espwl_sta_send_out_disasso(wpub, node, 0, info->bssid);
			ap_addr.count = 0;
		}
	}

	if (vif->type == NL80211_IFTYPE_STATION) {
		/*
		 * MBSSID support:
		 * If we associate to a non-transmitted BSSID, mac80211 will populate
		 * info->nontransmitted/transmitter_bssid/bssid_index/bssid_indicator.
		 * These must be sent to firmware at association/BSSID change time,
		 * and also on subsequent BSS info updates (e.g. QoS), otherwise firmware may keep filtering
		 * based on the transmitted BSSID and break connectivity.
		 */
		if (VIF_CFG_ASSOC(vif)) {
			if (vif->bss_conf.he_support)
				he_operation = HE_OPER_PARAMS(info);

			if (info->nontransmitted) {
				nontransmitted = info->nontransmitted;
				transmitter_bssid_5 =
					info->transmitter_bssid[5];
				bssid_index = info->bssid_index;
				bssid_indicator = info->bssid_indicator;
			}
		}

		if ((changed & BSS_CHANGED_BSSID) ||
		    ((changed & BSS_CHANGED_ASSOC) && (VIF_CFG_ASSOC(vif)))) {
			espwl_dbg(wpub, ESPWL_DBG_MAC,
				  "%s: STA change bssid or assoc\n", __func__);
			//evif->beacon_interval = VIF_CFG_AID(vif);
			memcpy(wpub->wl.bssid, (u8 *)info->bssid, ETH_ALEN);
			espwl_reset_last_seq_record();
			espwl_clear_wake_tx_queues();
			espwl_sip_send_bss_info_update(
				wpub, evif, info, VIF_CFG_ASSOC(vif),
				VIF_CFG_AID(vif), he_operation, nontransmitted,
				transmitter_bssid_5, bssid_index,
				bssid_indicator);
#ifdef ESPWL_HE_OPER_BEACON_SYNC
			spin_lock_bh(&evif->he_oper_lock);
			evif->last_sent_he_oper_params = he_operation;
			evif->last_sent_he_oper_valid = true;
			spin_unlock_bh(&evif->he_oper_lock);
#endif /* ESPWL_HE_OPER_BEACON_SYNC */
		} else if ((changed & BSS_CHANGED_ASSOC) &&
			   (!VIF_CFG_ASSOC(vif))) {
			espwl_dbg(wpub, ESPWL_DBG_MAC,
				  "%s: STA change disassoc\n", __func__);
			evif->beacon_interval = 0;
			memset(wpub->wl.bssid, 0, ETH_ALEN);
			espwl_reset_last_seq_record();
			espwl_clear_wake_tx_queues();
			espwl_sip_send_bss_info_update(wpub, evif, info,
						       VIF_CFG_ASSOC(vif),
						       VIF_CFG_AID(vif), 0, 0,
						       0, 0, 0);
#ifdef ESPWL_HE_OPER_BEACON_SYNC
			spin_lock_bh(&evif->he_oper_lock);
			evif->last_sent_he_oper_valid = false;
			spin_unlock_bh(&evif->he_oper_lock);
#endif /* ESPWL_HE_OPER_BEACON_SYNC */
		} else {
			//espwl_err(wpub, "%s: wrong mode of STA mode\n", __func__);
		}
		if ((changed & BSS_CHANGED_QOS) && VIF_CFG_ASSOC(vif) &&
		    vif->bss_conf.he_support) {
			espwl_err(wpub, "%s:STA change he mode\n", __func__);
			espwl_sip_send_bss_info_update(
				wpub, evif, info, VIF_CFG_ASSOC(vif),
				VIF_CFG_AID(vif), HE_OPER_PARAMS(info),
				info->nontransmitted,
				info->transmitter_bssid[5], info->bssid_index,
				info->bssid_indicator);
#ifdef ESPWL_HE_OPER_BEACON_SYNC
			spin_lock_bh(&evif->he_oper_lock);
			evif->last_sent_he_oper_params = HE_OPER_PARAMS(info);
			evif->last_sent_he_oper_valid = true;
			spin_unlock_bh(&evif->he_oper_lock);
#endif /* ESPWL_HE_OPER_BEACON_SYNC */
		}
		if (changed & BSS_CHANGED_PS) {
			if (ps_enable != VIF_CFG_PS(vif)) {
				ps_enable = VIF_CFG_PS(vif);
				espwl_dbg(wpub, ESPWL_DBG_MAC,
					  "%s: PS changed, ps_enable=%d\n",
					  __func__, ps_enable);
				if (espwl_sip_send_ps(wpub, ps_enable) < 0) {
					espwl_err(
						wpub,
						"%s: failed to send PS command\n",
						__func__);
				}
				if (ps_enable) {
					hrtimer_start(
						&evif->tx_rx_idle_timer,
						ms_to_ktime(
							ESPWL_TX_RX_IDLE_INTERVAL_MS),
						HRTIMER_MODE_REL);
				} else {
					hrtimer_cancel(&evif->tx_rx_idle_timer);
				}
			}
		}
	} else if (vif->type == NL80211_IFTYPE_AP) {
		if ((changed & BSS_CHANGED_BEACON_ENABLED) ||
		    (changed & BSS_CHANGED_BEACON_INT)) {
			espwl_dbg(
				wpub, ESPWL_DBG_MAC,
				"%s AP change enable %d, interval is %d, bssid %pM\n",
				__func__, info->enable_beacon, info->beacon_int,
				info->bssid);
			if (info->enable_beacon && evif->ap_up != true) {
				//evif->beacon_interval = info->beacon_int;
				espwl_init_beacon_timer(vif);
				//espwl_sta_gc_conn_monitor_open(wpub, evif);
				espwl_sip_send_bss_info_update(
					wpub, evif, info, 2, 0, 0,
					info->nontransmitted,
					info->transmitter_bssid[5],
					info->bssid_index,
					info->bssid_indicator);
				evif->ap_up = true;

				/* Notify CAC for DFS channels when AP starts */
				if (hw->conf.chandef.chan &&
				    (hw->conf.chandef.chan->flags &
				     IEEE80211_CHAN_RADAR)) {
					struct net_device *netdev = NULL;
					struct wireless_dev *wdev =
						ieee80211_vif_to_wdev(vif);
					if (wdev && wdev->netdev)
						netdev = wdev->netdev;

					if (netdev) {
						/* First notify kernel that CAC is started */
						cfg80211_cac_event_compat(
							netdev,
							&hw->conf.chandef,
							NL80211_RADAR_CAC_STARTED,
							GFP_KERNEL, 0);
						/* Then immediately notify that CAC is finished and channel is available */
						cfg80211_cac_event_compat(
							netdev,
							&hw->conf.chandef,
							NL80211_RADAR_CAC_FINISHED,
							GFP_KERNEL, 0);
						espwl_dbg(
							wpub, ESPWL_DBG_MAC,
							"%s: Notified CAC started and finished for DFS channel %d (AP starting)\n",
							__func__,
							hw->conf.chandef.chan
								->hw_value);
					}
				}
			} else if (!info->enable_beacon && evif->ap_up) {
				espwl_dbg(
					wpub, ESPWL_DBG_MAC,
					"%s AP disable beacon, interval is %d\n",
					__func__, info->beacon_int);
				evif->beacon_interval = 0;
				timer_delete_sync(&evif->beacon_timer);
				//espwl_sta_gc_conn_monitor_close(wpub, evif);
				espwl_sip_send_bss_info_update(
					wpub, evif, info, 2, 0, 0,
					info->nontransmitted,
					info->transmitter_bssid[5],
					info->bssid_index,
					info->bssid_indicator);
				evif->ap_up = false;
			}
		}
	} else {
		espwl_err(wpub, "%s op mode unspecified\n", __func__);
	}
}

static void espwl_ops_configure_filter(struct ieee80211_hw *hw,
				       unsigned int changed_flags,
				       unsigned int *total_flags, u64 multicast)
{
	struct espwl *wpub = hw->priv;

	BUG_ON(!wpub);
	wpub->rx_filter = 0;

	if (*total_flags & FIF_ALLMULTI)
		wpub->rx_filter |= FIF_ALLMULTI;

	*total_flags = wpub->rx_filter;
}

int espwl_cipher2alg(int cipher)
{
	switch (cipher) {
	case WLAN_CIPHER_SUITE_WEP40:
		return WIFI_WPA_ALG_WEP40;
	case WLAN_CIPHER_SUITE_WEP104:
		return WIFI_WPA_ALG_WEP104;
	case WLAN_CIPHER_SUITE_CCMP:
		return WIFI_WPA_ALG_CCMP;
	case WLAN_CIPHER_SUITE_TKIP:
		return WIFI_WPA_ALG_TKIP;
	case WLAN_CIPHER_SUITE_GCMP:
	case WLAN_CIPHER_SUITE_GCMP_256:
		return WIFI_WPA_ALG_GCMP;
	case WLAN_CIPHER_SUITE_SMS4:
		return WIFI_WAPI_ALG_SMS4;
	default:
		return -1;
	}
}

static void espwl_save_key_cipher(int cipher)
{
	s_key_cipher = cipher;
}

int espwl_get_encrypt_tail_len(void)
{
	int len;
	switch (s_key_cipher) {
	case WLAN_CIPHER_SUITE_WEP40:
	case WLAN_CIPHER_SUITE_WEP104:
		len = 4;
		break;
	case WLAN_CIPHER_SUITE_TKIP:
		len = 12;
		break;
	case WLAN_CIPHER_SUITE_CCMP:
	case WLAN_CIPHER_SUITE_GCMP:
		len = 8;
		break;
	case WLAN_CIPHER_SUITE_GCMP_256:
	case WLAN_CIPHER_SUITE_SMS4:
		len = 16;
		break;
	default:
		len = 0;
		break;
	}
	return len;
}

static int espwl_sip_send_setkey(struct espwl *wpub, u8 bssid_no, u8 *peer_addr,
				 struct ieee80211_key_conf *key, u8 isvalid)
{
	struct sip_cmd_setkey *setkeycmd;
	struct sk_buff *skb;

	skb = wpub->trans_ops->alloc_ctrl_skb(
		wpub, sizeof(struct sip_cmd_setkey) + sizeof(struct sip_hdr),
		SIP_CMD_SETKEY);
	if (!skb)
		return -EINVAL;

	setkeycmd =
		(struct sip_cmd_setkey *)(skb->data + sizeof(struct sip_hdr));

	if (peer_addr) {
		memcpy(setkeycmd->addr, peer_addr, ETH_ALEN);
	} else {
		memset(setkeycmd->addr, 0, ETH_ALEN);
	}

	setkeycmd->bssid_no = bssid_no;

	setkeycmd->hw_key_idx = key->hw_key_idx - 2;
	setkeycmd->en_pmf = 1;
	setkeycmd->en_amsdu = 0;
	//setkeycmd->hw_key_idx= key->hw_key_idx;

	if (isvalid) {
		setkeycmd->alg = espwl_cipher2alg(key->cipher);
		setkeycmd->keyidx = key->keyidx;
		setkeycmd->keylen = key->keylen;

		if (key->cipher == WLAN_CIPHER_SUITE_TKIP) {
			memcpy(setkeycmd->key, key->key, 16);
			memcpy(setkeycmd->key + 16, key->key + 24, 8);
			memcpy(setkeycmd->key + 24, key->key + 16, 8);
		} else {
			memcpy(setkeycmd->key, key->key, key->keylen);
		}
		setkeycmd->flags = 1;
	} else {
		setkeycmd->flags = 0;
	}

	if (key->flags & IEEE80211_KEY_FLAG_PAIRWISE) {
		espwl_save_key_cipher(key->cipher);
	}

	return wpub->trans_ops->cmd_enqueue(wpub, skb, ENQUEUE_PRIOR_TAIL,
					    false);
}

static int espwl_ops_set_key(struct ieee80211_hw *hw, enum set_key_cmd cmd,
			     struct ieee80211_vif *vif,
			     struct ieee80211_sta *sta,
			     struct ieee80211_key_conf *key)
{
	int ret;
	struct espwl *wpub = (struct espwl *)hw->priv;
	struct espwl_vif *evif = (struct espwl_vif *)vif->drv_priv;
	u8 ifidx = evif->index;
	u8 *peer_addr, isvalid;
	bool overlap = false;
	u8 idx, idy;

	espwl_dbg(
		wpub, ESPWL_DBG_MAC,
		"%s: enter, flags = %x keyindx = %x cmd = %x mac = %pM cipher = %x\n",
		__func__, key->flags, key->keyidx, cmd, vif->addr, key->cipher);

	/* Software ciphers, these need not be sent to firmware */
	if (key->cipher == WLAN_CIPHER_SUITE_AES_CMAC ||
	    key->cipher == WLAN_CIPHER_SUITE_BIP_GMAC_128 ||
	    key->cipher == WLAN_CIPHER_SUITE_BIP_GMAC_256 ||
	    key->cipher == WLAN_CIPHER_SUITE_BIP_CMAC_256)
		return 1;

	key->flags = key->flags | IEEE80211_KEY_FLAG_GENERATE_IV;
	if (likely(sta)) {
		if (memcmp(sta->addr, wpub->wl.bssid, ETH_ALEN))
			peer_addr = sta->addr;
		else
			peer_addr = wpub->wl.bssid;
	} else {
		peer_addr = wpub->wl.bssid;
	}

	isvalid = (cmd == SET_KEY) ? 1 : 0;

	if ((key->flags & IEEE80211_KEY_FLAG_PAIRWISE) ||
	    (key->cipher == WLAN_CIPHER_SUITE_WEP40 ||
	     key->cipher == WLAN_CIPHER_SUITE_WEP104)) {
		if (isvalid) {
			idx = key->hw_key_idx - 6;
			if (idx < 19 && wpub->hi_map[idx].flag != 0) {
				memcpy(wpub->hi_map[idx].mac, peer_addr,
				       ETH_ALEN);
				overlap = true;
				espwl_dbg(wpub, ESPWL_DBG_MAC,
					  "key 1 overlap %d\n", idx);
			} else {
				for (idy = 0; idy < 19; idy++) {
					if (wpub->hi_map[idy].flag == 0) {
						wpub->hi_map[idy].flag = 1;
						key->hw_key_idx = idy + 6;
						memcpy(wpub->hi_map[idy].mac,
						       peer_addr, ETH_ALEN);
						break;
					}
				}
			}
		} else {
			u8 index = key->hw_key_idx - 6;
			wpub->hi_map[index].flag = 0;
			memset(wpub->hi_map[index].mac, 0, ETH_ALEN);
		}
	} else {
		if (isvalid) {
			idx = key->hw_key_idx - 2 - ifidx * 2;
			if (idx < 2 && wpub->hi_map[idx].flag != 0) {
				memcpy(wpub->low_map[ifidx][idx].mac, peer_addr,
				       ETH_ALEN);
				overlap = true;
				espwl_dbg(wpub, ESPWL_DBG_MAC,
					  "key 2 overlap %d\n", idx);
			} else {
				for (idy = 0; idy < 2; idy++) {
					if (wpub->low_map[ifidx][idy].flag ==
					    0) {
						wpub->low_map[ifidx][idy].flag =
							1;
						key->hw_key_idx =
							idy + ifidx * 2 + 2;
						memcpy(wpub->low_map[ifidx][idy]
							       .mac,
						       peer_addr, ETH_ALEN);
						break;
					}
				}
			}
		} else {
			u8 index = key->hw_key_idx - 2 - ifidx * 2;
			wpub->low_map[ifidx][index].flag = 0;
			memset(wpub->low_map[ifidx][index].mac, 0, ETH_ALEN);
		}
		//key->hw_key_idx = key->keyidx + ifidx * 2 + 1;
	}

	if (!overlap) {
		if (key->hw_key_idx >= 6) {
			/* send sub_scan task to target */
			//wpub->wl.ptk = (cmd == SET_KEY) ? key : NULL;
			if (isvalid)
				atomic_inc(&wpub->wl.ptk_cnt);
			else
				atomic_dec(&wpub->wl.ptk_cnt);

			if (key->cipher == WLAN_CIPHER_SUITE_WEP40 ||
			    key->cipher == WLAN_CIPHER_SUITE_WEP104) {
				if (isvalid)
					atomic_inc(&wpub->wl.gtk_cnt);
				else
					atomic_dec(&wpub->wl.gtk_cnt);
			}
		} else {
			/* send sub_scan task to target */
			if (isvalid)
				atomic_inc(&wpub->wl.gtk_cnt);
			else
				atomic_dec(&wpub->wl.gtk_cnt);

			if ((key->cipher == WLAN_CIPHER_SUITE_WEP40 ||
			     key->cipher == WLAN_CIPHER_SUITE_WEP104)) {
				if (isvalid)
					atomic_inc(&wpub->wl.ptk_cnt);
				else
					atomic_dec(&wpub->wl.ptk_cnt);
			}
		}
	}

	ret = espwl_sip_send_setkey(wpub, ifidx, peer_addr, key, isvalid);
	if (likely(ret == 0) && (key->cipher == WLAN_CIPHER_SUITE_TKIP)) {
		atomic_set(&wpub->wl.tkip_key_set, 1);
	}

	espwl_dbg(wpub, ESPWL_DBG_MAC, "%s: exit\n", __func__);
	return ret;
}

static void espwl_ops_update_tkip_key(struct ieee80211_hw *hw,
				      struct ieee80211_vif *vif,
				      struct ieee80211_key_conf *conf,
				      struct ieee80211_sta *sta, u32 iv32,
				      u16 *phase1key)
{
	struct espwl *wpub = (struct espwl *)hw->priv;

	espwl_info(wpub, "%s: enter\n", __func__);
}

static int espwl_ops_set_rts_threshold(ESPWL_OPS_SET_RTS_THRESHOLD_ARGS)
{
	struct espwl *wpub = (struct espwl *)hw->priv;

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 17, 0)
	(void)radio_idx;
#endif
	(void)value;

	espwl_info(wpub, "%s: enter\n", __func__);

	return 0;
}

void espwl_ops_flush(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
		     u32 queues, bool drop)
{
	struct espwl *wpub = (struct espwl *)hw->priv;

	do {
		unsigned long time = jiffies + msecs_to_jiffies(15);
		while (atomic_read(&wpub->esp_sip->tx_data_pkt_queued)) {
			if (!time_before(jiffies, time)) {
				break;
			}

			if (wpub->own_wq_disable) {
				ieee80211_queue_work(wpub->hw, &wpub->tx_work);
			} else {
				queue_work(wpub->espwl_wq, &wpub->tx_work);
			}
			//sip_txq_process(wpub);
		}
		mdelay(10);
	} while (0);
}

static u64 espwl_ops_prepare_multicast(struct ieee80211_hw *hw,
				       struct netdev_hw_addr_list *mc_list)
{
	struct espwl *wpub = (struct espwl *)hw->priv;
	(void)wpub;
	//espwl_info(wpub, "%s: enter\n", __func__);

	return 0;
}

static void espwl_ops_sta_notify(struct ieee80211_hw *hw,
				 struct ieee80211_vif *vif,
				 enum sta_notify_cmd cmd,
				 struct ieee80211_sta *sta)
{
	struct espwl *wpub = (struct espwl *)hw->priv;

	espwl_info(wpub, "%s: enter\n", __func__);

	switch (cmd) {
	case STA_NOTIFY_SLEEP:
		break;

	case STA_NOTIFY_AWAKE:
		break;

	default:
		break;
	}
}

static int
espwl_sip_send_wmm_params(struct espwl *wpub, u8 aci,
			  const struct ieee80211_tx_queue_params *params)
{
	struct sk_buff *skb;
	struct sip_cmd_set_wmm_params *bsscmd;

	BUG_ON(!wpub->trans_ops->alloc_ctrl_skb);
	skb = wpub->trans_ops->alloc_ctrl_skb(
		wpub,
		sizeof(struct sip_cmd_set_wmm_params) + sizeof(struct sip_hdr),
		SIP_CMD_SET_WMM_PARAM);
	if (!skb)
		return -EINVAL;

	bsscmd = (struct sip_cmd_set_wmm_params *)(skb->data +
						   sizeof(struct sip_hdr));
	bsscmd->aci = aci;
	bsscmd->aifs = params->aifs;
	bsscmd->txop_us = params->txop * 32;
	bsscmd->ecw_min = 32 - __builtin_clz(params->cw_min);
	bsscmd->ecw_max = 32 - __builtin_clz(params->cw_max);

	bsscmd->mu_edca = params->mu_edca;
	bsscmd->aifsn = params->mu_edca_param_rec.aifsn;
	bsscmd->ecw_min_max = params->mu_edca_param_rec.ecw_min_max;
	bsscmd->mu_edca_timer = params->mu_edca_param_rec.mu_edca_timer;

	return wpub->trans_ops->cmd_enqueue(wpub, skb, ENQUEUE_PRIOR_TAIL,
					    false);
}

int espwl_conf_tx_impl(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
		       unsigned int link_id, u16 queue,
		       const struct ieee80211_tx_queue_params *params)
{
	struct espwl *wpub = (struct espwl *)hw->priv;

	espwl_dbg(wpub, ESPWL_DBG_MAC, "%s: enter\n", __func__);

	return espwl_sip_send_wmm_params(wpub, queue, params);
}

static u64 espwl_ops_get_tsf(struct ieee80211_hw *hw, struct ieee80211_vif *vif)
{
	struct espwl *wpub = (struct espwl *)hw->priv;

	espwl_info(wpub, "%s: enter \n", __func__);

	return 0;
}

static void espwl_ops_set_tsf(struct ieee80211_hw *hw,
			      struct ieee80211_vif *vif, u64 tsf)
{
	struct espwl *wpub = (struct espwl *)hw->priv;

	espwl_info(wpub, "%s: enter \n", __func__);
}

static void espwl_ops_reset_tsf(struct ieee80211_hw *hw,
				struct ieee80211_vif *vif)
{
	struct espwl *wpub = (struct espwl *)hw->priv;

	espwl_info(wpub, "%s: enter \n", __func__);
}

static void espwl_ops_rfkill_poll(struct ieee80211_hw *hw)
{
	struct espwl *wpub = (struct espwl *)hw->priv;

	espwl_dbg(wpub, ESPWL_DBG_MAC, "%s: enter \n", __func__);

	wiphy_rfkill_set_hw_state(
		hw->wiphy,
		test_bit(ESPWL_FLAG_RFKILL, &wpub->wl.flags) ? true : false);
}

static int espwl_get_empty_rxampdu(struct espwl *wpub, const u8 *addr, u8 tid)
{
	int index = -1;

	if (WARN_ON(!addr))
		return index;

	spin_lock_bh(&wpub->rx_ampdu_lock);
	if ((index = ffz(wpub->rxampdu_map)) < ESPWL_MAX_RXAMPDU) {
		wpub->rxampdu_map |= BIT(index);
		wpub->rxampdu_node[index] = espwl_get_node_by_addr(wpub, addr);
		wpub->rxampdu_tid[index] = tid;
	} else {
		index = -1;
	}
	spin_unlock_bh(&wpub->rx_ampdu_lock);
	return index;
}

static int espwl_get_exist_rxampdu(struct espwl *wpub, const u8 *addr, u8 tid)
{
	u8 map;
	int index = -1, i;

	if (WARN_ON(!addr))
		return index;

	spin_lock_bh(&wpub->rx_ampdu_lock);
	map = wpub->rxampdu_map;
	while (map != 0) {
		i = ffs(map) - 1;
		if (i < 0) {
			spin_unlock_bh(&wpub->rx_ampdu_lock);
			return index;
		}

		map &= ~BIT(i);
		if (wpub->rxampdu_tid[i] == tid &&
		    memcmp(wpub->rxampdu_node[i]->sta->addr, addr, ETH_ALEN) ==
			    0) {
			index = i;
			break;
		}
	}

	wpub->rxampdu_map &= ~BIT(index);
	spin_unlock_bh(&wpub->rx_ampdu_lock);
	return index;
}

int espwl_sip_send_ampdu_action(struct espwl *wpub, u8 action_num,
				const u8 *addr, u16 tid, u16 ssn, u8 buf_size,
				u8 ifidx, u8 index, u8 band)
{
	struct sk_buff *skb;
	struct sip_cmd_ampdu_action *action;
	int rx_addba_index = 0;

	if (action_num == SIP_AMPDU_RX_START) {
		rx_addba_index = espwl_get_empty_rxampdu(wpub, addr, tid);
	} else if (action_num == SIP_AMPDU_RX_STOP) {
		rx_addba_index = espwl_get_exist_rxampdu(wpub, addr, tid);
	}

	if (unlikely(rx_addba_index < 0))
		return -EACCES;

	skb = wpub->trans_ops->alloc_ctrl_skb(
		wpub,
		sizeof(struct sip_cmd_ampdu_action) + sizeof(struct sip_hdr),
		SIP_CMD_AMPDU_ACTION);
	if (!skb)
		return -EINVAL;

	action = (struct sip_cmd_ampdu_action *)(skb->data +
						 sizeof(struct sip_hdr));
	action->action = action_num;

	action->rx_addba_index = rx_addba_index;

	action->ifx = ifidx;
	action->index = index;
	action->band = band;

	switch (action_num) {
	case SIP_AMPDU_RX_START:
		action->ssn = ssn;
		fallthrough;
	case SIP_AMPDU_RX_STOP:
		fallthrough;
	case SIP_AMPDU_TX_OPERATIONAL:
	case SIP_AMPDU_TX_STOP:
		action->win_size = buf_size;
		action->tid = tid;
		memcpy(action->addr, addr, ETH_ALEN);
		break;
	}

	return wpub->trans_ops->cmd_enqueue(wpub, skb, ENQUEUE_PRIOR_TAIL,
					    false);
}
EXPORT_SYMBOL(espwl_sip_send_ampdu_action);

static int espwl_ops_ampdu_action(struct ieee80211_hw *hw,
				  struct ieee80211_vif *vif,
				  struct ieee80211_ampdu_params *params)
{
	enum ieee80211_ampdu_mlme_action action = params->action;
	struct ieee80211_sta *sta = params->sta;
	u16 tid = params->tid;
	u16 *ssn = &params->ssn;
	u16 buf_size = params->buf_size;
	//bool amsdu = params->amsdu;
	//u16 timeout = params->timeout;
	struct espwl *wpub = (struct espwl *)hw->priv;
	struct espwl_sta *node = (struct espwl_sta *)sta->drv_priv;
	struct espwl_tx_tid *tid_info = &node->tid[tid];
	int ret = -EOPNOTSUPP;
	enum espwl_band wl_band;

	/* Get band information from vif or hw */
	wl_band = espwl_get_band_from_vif(vif, hw);

	espwl_dbg(wpub, ESPWL_DBG_MAC, "%s: enter action %d, band %d\n",
		  __func__, action, wl_band);

	switch (action) {
	case IEEE80211_AMPDU_TX_START:
		if (mod_support_no_txampdu() ||
		    (!STA_HT_CAP(sta).ht_supported &&
		     hw->conf.chandef.chan->band != NL80211_BAND_6GHZ))
			return ret;

		//if (vif->p2p || vif->type != NL80211_IFTYPE_STATION)
		//	return ret;

		espwl_dbg(wpub, ESPWL_DBG_MAC,
			  "%s TX START, addr:%pM, tid:%u, state:%d\n", __func__,
			  sta->addr, tid, tid_info->state);

		spin_lock_bh(&wpub->tx_ampdu_lock);
		//ESSERT(tid_info->state == ESPWL_TID_STATE_TRIGGER);
		*ssn = tid_info->ssn;
		tid_info->state = ESPWL_TID_STATE_PROGRESS;

		ieee80211_start_tx_ba_cb_irqsafe(vif, sta->addr, tid);

		spin_unlock_bh(&wpub->tx_ampdu_lock);
		ret = 0;
		break;
	case IEEE80211_AMPDU_TX_STOP_CONT:
		espwl_dbg(wpub, ESPWL_DBG_MAC,
			  "%s TX STOP, addr:%pM, tid:%u, state:%d\n", __func__,
			  sta->addr, tid, tid_info->state);

		spin_lock_bh(&wpub->tx_ampdu_lock);
		if (tid_info->state == ESPWL_TID_STATE_WAIT_STOP)
			tid_info->state = ESPWL_TID_STATE_STOP;
		else
			tid_info->state = ESPWL_TID_STATE_INIT;

		ieee80211_stop_tx_ba_cb_irqsafe(vif, sta->addr, tid);
		spin_unlock_bh(&wpub->tx_ampdu_lock);

		ret = espwl_sip_send_ampdu_action(wpub, SIP_AMPDU_TX_STOP,
						  sta->addr, tid, 0, 0,
						  node->ifidx, node->index,
						  wl_band);
		break;
	case IEEE80211_AMPDU_TX_STOP_FLUSH:
	case IEEE80211_AMPDU_TX_STOP_FLUSH_CONT:
		if (tid_info->state == ESPWL_TID_STATE_WAIT_STOP)
			tid_info->state = ESPWL_TID_STATE_STOP;
		else
			tid_info->state = ESPWL_TID_STATE_INIT;

		ret = espwl_sip_send_ampdu_action(wpub, SIP_AMPDU_TX_STOP,
						  sta->addr, tid, 0, 0,
						  node->ifidx, node->index,
						  wl_band);
		break;
	case IEEE80211_AMPDU_TX_OPERATIONAL:
		espwl_dbg(wpub, ESPWL_DBG_MAC,
			  "%s TX OPERATION, addr:%pM, tid:%u, state:%d\n",
			  __func__, sta->addr, tid, tid_info->state);

		spin_lock_bh(&wpub->tx_ampdu_lock);
		if (tid_info->state != ESPWL_TID_STATE_PROGRESS) {
			if (tid_info->state == ESPWL_TID_STATE_INIT) {
				pr_err("%s WIFI RESET, IGNORE\n", __func__);
				spin_unlock_bh(&wpub->tx_ampdu_lock);
				return -ENETRESET;
			}
		}
		tid_info->state = ESPWL_TID_STATE_OPERATIONAL;
		spin_unlock_bh(&wpub->tx_ampdu_lock);

		ret = espwl_sip_send_ampdu_action(
			wpub, SIP_AMPDU_TX_OPERATIONAL, sta->addr, tid, 0,
			buf_size, node->ifidx, node->index, wl_band);
		break;
	case IEEE80211_AMPDU_RX_START:
		if (mod_support_no_rxampdu() ||
		    (!STA_HT_CAP(sta).ht_supported &&
		     hw->conf.chandef.chan->band != NL80211_BAND_6GHZ)) {
			return ret;
		}

		if ((vif->p2p && false) ||
		    (vif->type != NL80211_IFTYPE_STATION && false)) {
			return ret;
		}

		espwl_dbg(wpub, ESPWL_DBG_MAC,
			  "%s RX START %pM tid: %u ssn: %u\n", __func__,
			  sta->addr, tid, *ssn);

		ret = espwl_sip_send_ampdu_action(wpub, SIP_AMPDU_RX_START,
						  sta->addr, tid, *ssn, 64,
						  node->ifidx, node->index,
						  wl_band);
		break;
	case IEEE80211_AMPDU_RX_STOP:
		espwl_dbg(wpub, ESPWL_DBG_MAC, "%s RX STOP %pM tid: %u\n",
			  __func__, sta->addr, tid);

		ret = espwl_sip_send_ampdu_action(wpub, SIP_AMPDU_RX_STOP,
						  sta->addr, tid, 0, 0,
						  node->ifidx, node->index,
						  wl_band);
		break;
	default:
		break;
	}
	return ret;
}

/*
 * Get espwl_band from vif and hw context
 *
 * This function retrieves the band information through multiple methods:
 * 1. First tries to get from vif's channel context (most accurate)
 * 2. Falls back to hw->conf.chandef.chan->band (hardware current configuration)
 *
 * vif: Pointer to ieee80211_vif structure (can be NULL)
 * hw: Pointer to ieee80211_hw structure (can be NULL)
 * Returns: enum espwl_band value, or WIFI_BAND_UNSUPPORTED if unable to determine
 */
enum espwl_band espwl_get_band_from_vif(struct ieee80211_vif *vif,
					struct ieee80211_hw *hw)
{
	enum nl80211_band nl_band = NUM_NL80211_BANDS;
	struct ieee80211_chanctx_conf *conf;

	/* Method 1: Try to get band from vif's channel context (most accurate) */
	if (vif) {
		rcu_read_lock();
		conf = VIF_CHANCTX_CONF(vif);
		if (conf && conf->def.chan) {
			nl_band = conf->def.chan->band;
			rcu_read_unlock();
			return nl2wl_band(nl_band);
		}
		rcu_read_unlock();
	}

	/* Method 2: Fall back to hardware current channel configuration */
	if (hw && hw->conf.chandef.chan) {
		nl_band = hw->conf.chandef.chan->band;
	}

	/* Convert to espwl_band */
	return nl2wl_band(nl_band);
}
EXPORT_SYMBOL(espwl_get_band_from_vif);

static int espwl_mac_vif_chan(struct ieee80211_vif *vif,
			      struct cfg80211_chan_def *def)
{
	struct ieee80211_chanctx_conf *conf;

	rcu_read_lock();
	conf = VIF_CHANCTX_CONF(vif);
	if (!conf) {
		rcu_read_unlock();
		return -ENOENT;
	}

	*def = conf->def;
	rcu_read_unlock();

	return 0;
}

u16 espwl_bitrate_to_wifi_phy(int bitrate_01Mbps)
{
	u16 rate = IEEE80211_MAX_11B_RATE;

	switch (bitrate_01Mbps) {
	case 10:
	case 20:
	case 55:
		//pr_warn("INCOMPLETE RATE TABLE WITH 11b!\n");
		/* fall through */
	case 110:
		rate = IEEE80211_MAX_11B_RATE;
		break;
	case 60:
	case 90:
	case 120:
	case 180:
	case 240:
	case 360:
	case 480:
		//pr_warn("INCOMPLETE RATE TABLE WITH 11G!\n");
		/* fall through */
	case 540:
		rate = IEEE80211_MAX_11G_RATE;
		break;
	default:
		pr_warn("UNKNOWN RATE!\n");
		rate = IEEE80211_MAX_11B_RATE;
		break;
	}
	return rate;
}

u16 espwl_legacy_max_rate(struct espwl *wpub, struct ieee80211_sta *sta,
			  struct ieee80211_vif *vif)
{
	u16 max_rate = 0;
	struct cfg80211_chan_def def;
	enum nl80211_band band;
	const struct ieee80211_supported_band *sband;
	u32 ratemask;
	const struct ieee80211_rate *rates;
	u16 rate;
	int i;

	if (WARN_ON(espwl_mac_vif_chan(vif, &def)))
		return max_rate;
	band = def.chan->band;
	sband = wpub->hw->wiphy->bands[band];
	ratemask = STA_SUPP_RATES(sta)[band]; // The rates supported by the peer
	// all rates supported in the current band are enabled by MIMO
	rates = sband->bitrates;

	for (i = 0; i < 32 && i < sband->n_bitrates && ratemask;
	     i++, ratemask >>= 1, rates++) {
		if (!(ratemask & 1))
			continue;

		rate = espwl_bitrate_to_wifi_phy(rates->bitrate);
		if (rate > max_rate)
			max_rate = rate;
	}
	return max_rate;
}

static int espwl_sip_send_set_sta(struct espwl *wpub, u8 ifidx, u8 set,
				  struct ieee80211_sta *sta,
				  struct ieee80211_vif *vif, u8 index)
{
	struct sk_buff *skb;
	struct sip_cmd_setsta *setstacmd;
	uint8_t ampdu_factor_tx;
	struct cfg80211_chan_def def;
	enum nl80211_band band;
	int i;
	u8 mcs;
	u16 rx_mcs_80, rx_mcs_map;
	const struct ieee80211_mcs_info *ht_mcs;

	espwl_mac_vif_chan(vif, &def);
	band = def.chan->band;

	skb = wpub->trans_ops->alloc_ctrl_skb(
		wpub, sizeof(struct sip_cmd_setsta) + sizeof(struct sip_hdr),
		SIP_CMD_SETSTA);
	if (!skb) {
		espwl_err(wpub, "%s alloc skb failed\n", __func__);
		return -EINVAL;
	}

	setstacmd =
		(struct sip_cmd_setsta *)(skb->data + sizeof(struct sip_hdr));
	setstacmd->ifidx = ifidx;
	setstacmd->index = index;
	setstacmd->ldpc = 0;
	setstacmd->set = set;
	setstacmd->ht_rx_nss = 0;
	setstacmd->vht_rx_nss = 0;
	setstacmd->he_rx_nss = 0;
	setstacmd->max_rate = 0;
	setstacmd->gi_type = 0; // default long gi

	if (sta->aid == 0)
		setstacmd->aid = VIF_CFG_AID(vif);
	else
		setstacmd->aid = sta->aid;

	memcpy(setstacmd->mac, sta->addr, ETH_ALEN);
	if (set) {
		if (STA_HE_CAP(sta).has_he) {
			espwl_dbg(wpub, ESPWL_DBG_MAC,
				  "mac: set_sta phy=HE he_cap=0x%08x\n",
				  STA_HE_CAP(sta).he_cap_elem.phy_cap_info[0]);
			setstacmd->phymode = IEEE80211_MODE_11AX;
			switch (STA_BANDWIDTH(sta)) {
			case IEEE80211_STA_RX_BW_160:
				setstacmd->phytype =
					IEEE80211_T_VHT160_S; // only indicate bw 160
				break;
			case IEEE80211_STA_RX_BW_80:
				setstacmd->phytype = IEEE80211_T_VHT80_S;
				break;
			case IEEE80211_STA_RX_BW_40:
				setstacmd->phytype = IEEE80211_T_HT40_S;
				break;
			case IEEE80211_STA_RX_BW_20:
				setstacmd->phytype = IEEE80211_T_HT20_S;
				break;
			default:
				espwl_warn(
					wpub,
					"mac: unknown_bandwidth default_ht20\n");
				setstacmd->phytype = IEEE80211_T_HT20_S;
				break;
			}
			// parse the HE LDPC capability (bit 2)
			if (STA_HE_CAP(sta).he_cap_elem.phy_cap_info[1] &
			    IEEE80211_HE_PHY_CAP1_LDPC_CODING_IN_PAYLOAD) {
				setstacmd->ldpc |= 0x4; // bit 2
			}
			// parse the HE max RX spatial streams
			rx_mcs_80 = le16_to_cpu(
				STA_HE_CAP(sta).he_mcs_nss_supp.rx_mcs_80);
			for (i = 0; i < 8; i++) {
				mcs = (rx_mcs_80 >> (i * 2)) & 0x3;
				if (mcs != 3)
					setstacmd->he_rx_nss++;
				if (i == 0) {
					/* parsing max_rate */
					switch (mcs) {
					case IEEE80211_HE_MCS_SUPPORT_0_7:
						setstacmd->max_rate =
							IEEE80211_MAX_11AX_MCS7_RATE; // TODO: SGI or LGI
						break;
					case IEEE80211_HE_MCS_SUPPORT_0_9:
						setstacmd->max_rate =
							IEEE80211_MAX_11AX_MCS9_RATE; // TODO: SGI or LGI
						break;
					case IEEE80211_HE_MCS_SUPPORT_0_11:
						setstacmd->max_rate =
							IEEE80211_MAX_11AX_MCS11_RATE;
						break;
					default:
						setstacmd->max_rate =
							IEEE80211_MAX_11AX_MCS7_RATE;
					}
				}
			}
			ampdu_factor_tx = u8_get_bits(
				STA_HE_CAP(sta).he_cap_elem.mac_cap_info[3],
				IEEE80211_HE_MAC_CAP3_MAX_AMPDU_LEN_EXP_MASK);
			espwl_dbg(wpub, ESPWL_DBG_MAC,
				  "mac: ampdu_factor_tx=%d\n", ampdu_factor_tx);
			if (band == NL80211_BAND_6GHZ &&
			    STA_HE_6GHZ_CAPA(sta).capa) {
				u8 he_6ghz_ampdu_exp = u16_get_bits(
					STA_HE_6GHZ_CAPA(sta).capa,
					ESPWL_HE_6GHZ_CAP_MAX_AMPDU_LEN_EXP);
				if (he_6ghz_ampdu_exp != 0) {
					setstacmd->ampdu_factor_tx =
						he_6ghz_ampdu_exp +
						IEEE80211_HE_6G_MAX_AMPDU_EXP;
				}
			} else {
				if (STA_VHT_CAP(sta).vht_supported)
					setstacmd->ampdu_factor_tx =
						(ampdu_factor_tx +
						 IEEE80211_HE_VHT_MAX_AMPDU_EXP);
				else if (STA_HT_CAP(sta).ht_supported)
					setstacmd->ampdu_factor_tx =
						(ampdu_factor_tx +
						 IEEE80211_HE_HT_MAX_AMPDU_EXP);
			}
			setstacmd->ampdu_factor = STA_HT_CAP(sta).ampdu_factor;
			setstacmd->ampdu_density =
				STA_HT_CAP(sta).ampdu_density;
		} else if (STA_VHT_CAP(sta).vht_supported) {
			espwl_dbg(wpub, ESPWL_DBG_MAC,
				  "mac: set_sta phy=VHT\n");
			setstacmd->phymode = IEEE80211_MODE_11AC;
			switch (STA_BANDWIDTH(sta)) {
			case IEEE80211_STA_RX_BW_160:
				setstacmd->phytype = IEEE80211_T_VHT160_S;
				setstacmd->gi_type =
					(STA_VHT_CAP(sta).cap &
					 IEEE80211_VHT_CAP_SHORT_GI_160) ?
						1 :
						0;
				break;
			case IEEE80211_STA_RX_BW_80:
				setstacmd->phytype = IEEE80211_T_VHT80_S;
				setstacmd->gi_type =
					(STA_VHT_CAP(sta).cap &
					 IEEE80211_VHT_CAP_SHORT_GI_80) ?
						1 :
						0;
				break;
			case IEEE80211_STA_RX_BW_40:
				setstacmd->phytype = IEEE80211_T_HT40_S;
				setstacmd->gi_type = (STA_HT_CAP(sta).cap &
						      IEEE80211_HT_CAP_SGI_40) ?
							     1 :
							     0;
				break;
			case IEEE80211_STA_RX_BW_20:
				setstacmd->phytype = IEEE80211_T_HT20_S;
				setstacmd->gi_type = (STA_HT_CAP(sta).cap &
						      IEEE80211_HT_CAP_SGI_20) ?
							     1 :
							     0;
				break;
			default:
				espwl_warn(
					wpub,
					"mac: unknown_bandwidth vht_default_ht20\n");
				setstacmd->phytype = IEEE80211_T_HT20_S;
				setstacmd->gi_type = (STA_HT_CAP(sta).cap &
						      IEEE80211_HT_CAP_SGI_20) ?
							     1 :
							     0;
				break;
			}
			ampdu_factor_tx =
				(STA_VHT_CAP(sta).cap &
				 IEEE80211_VHT_CAP_MAX_A_MPDU_LENGTH_EXPONENT_MASK) >>
				IEEE80211_VHT_CAP_MAX_A_MPDU_LENGTH_EXPONENT_SHIFT;

			/* Workaround: Some Netgear/Linksys 11ac APs set Rx A-MPDU factor to
			* zero in VHT IE. Using it would result in degraded throughput.
			*/
			ampdu_factor_tx = max(ampdu_factor_tx,
					      STA_HT_CAP(sta).ampdu_factor);
			setstacmd->ampdu_factor_tx = ampdu_factor_tx;
			setstacmd->ampdu_factor = STA_HT_CAP(sta).ampdu_factor;
			setstacmd->ampdu_density =
				STA_HT_CAP(sta).ampdu_density;

			// parse the VHT LDPC capability (bit 1)
			if (STA_VHT_CAP(sta).cap & IEEE80211_VHT_CAP_RXLDPC) {
				setstacmd->ldpc |= 0x2; // bit 1
			}
			// parse the VHT max RX spatial streams
			rx_mcs_map = le16_to_cpu(
				STA_VHT_CAP(sta).vht_mcs.rx_mcs_map);
			for (i = 0; i < 8; i++) {
				mcs = (rx_mcs_map >> (i * 2)) & 0x3;
				if (mcs != 3)
					setstacmd->vht_rx_nss++;
				if (i == 0) {
					/* parsing max_rate */
					switch (mcs) {
					case IEEE80211_VHT_MCS_SUPPORT_0_7:
						setstacmd->max_rate =
							IEEE80211_MAX_11AC_MCS7_RATE; // TODO: SGI or LGI
						break;
					case IEEE80211_VHT_MCS_SUPPORT_0_8:
						setstacmd->max_rate =
							IEEE80211_MAX_11AC_MCS8_RATE; // TODO: SGI or LGI
						break;
					case IEEE80211_VHT_MCS_SUPPORT_0_9:
						if (STA_BANDWIDTH(sta) ==
						    IEEE80211_STA_RX_BW_20)
							setstacmd->max_rate =
								IEEE80211_MAX_11AC_MCS8_RATE;
						else
							setstacmd->max_rate =
								IEEE80211_MAX_11AC_MCS9_RATE;
						break;
					default:
						setstacmd->max_rate =
							IEEE80211_MAX_11AC_MCS7_RATE;
					}
					espwl_dbg(
						wpub, ESPWL_DBG_MAC,
						"mac: parsing max_rate mcs=%d max_rate=%d\n",
						mcs, setstacmd->max_rate);
				}
			}
		} else if (STA_HT_CAP(sta).ht_supported) {
			espwl_dbg(wpub, ESPWL_DBG_MAC, "mac: set_sta phy=HT\n");
			setstacmd->phymode = IEEE80211_MODE_11N;
			espwl_dbg(wpub, ESPWL_DBG_MAC, "%s ht cap: 0x%08x\n",
				  __func__, STA_HT_CAP(sta).cap);
			setstacmd->max_rate =
				IEEE80211_MAX_11N_MCS7L_RATE; // TODO: more MCS
			if (STA_HT_CAP(sta).cap &
			    IEEE80211_HT_CAP_SUP_WIDTH_20_40) {
				setstacmd->phytype = IEEE80211_T_HT40_S;
				if (STA_HT_CAP(sta).cap &
				    IEEE80211_HT_CAP_SGI_40) {
					setstacmd->gi_type = 1;
					setstacmd->max_rate =
						IEEE80211_MAX_11AC_MCS7_RATE; // the same as IEEE80211_MAX_11N_MCS7_RATE
				}
			} else {
				setstacmd->phytype = IEEE80211_T_HT20_S;
				if (STA_HT_CAP(sta).cap &
				    IEEE80211_HT_CAP_SGI_20) {
					setstacmd->gi_type = 1;
					setstacmd->max_rate =
						IEEE80211_MAX_11AC_MCS7_RATE;
				}
			}
			setstacmd->ampdu_factor_tx =
				STA_HT_CAP(sta).ampdu_factor;
			setstacmd->ampdu_factor = STA_HT_CAP(sta).ampdu_factor;
			setstacmd->ampdu_density =
				STA_HT_CAP(sta).ampdu_density;
			// parse the HT LDPC capability (bit 0)
			if (STA_HT_CAP(sta).cap &
			    IEEE80211_HT_CAP_LDPC_CODING) {
				setstacmd->ldpc |= 0x1; // bit 0
			}
			// parse the HT max RX spatial streams
			ht_mcs = &STA_HT_CAP(sta).mcs;
			for (i = 0; i < 4; i++) {
				if (ht_mcs->rx_mask[i])
					setstacmd->ht_rx_nss++;
			}
		} else {
			espwl_dbg(wpub, ESPWL_DBG_MAC,
				  "mac: set_sta phy=legacy\n");
			if (STA_SUPP_RATES(sta)[NL80211_BAND_2GHZ] &
			    (~(u32)CONF_HW_BIT_RATE_11B_MASK)) {
				setstacmd->phymode = IEEE80211_MODE_11A;
				setstacmd->phytype = IEEE80211_T_OFDM;
			} else {
				setstacmd->phymode = IEEE80211_MODE_11B;
				setstacmd->phytype = IEEE80211_T_CCK;
			}
			// parse max_rate:
			setstacmd->max_rate =
				espwl_legacy_max_rate(wpub, sta, vif);
		}
	}

	setstacmd->rssi = init_rssi;
	//setstacmd->is_sig_test = false;

	return wpub->trans_ops->cmd_enqueue(wpub, skb, ENQUEUE_PRIOR_TAIL,
					    false);
}

static int espwl_node_attach(struct ieee80211_hw *hw, u8 ifidx,
			     struct ieee80211_sta *sta)
{
	struct espwl *wpub = (struct espwl *)hw->priv;
	struct espwl_sta *node;
	u8 tidno;
	struct espwl_tx_tid *tid;
	int i;

	spin_lock_bh(&wpub->tx_ampdu_lock);

	/* Assign index based on interface type */
	if (ifidx == 0) {
		/* Station mode: always use index 0 */
		i = 0;
	} else {
		/* AP mode: use AID as index */
		if (sta->aid == 0) {
			/* If AID is not assigned yet, fallback to bit allocation */
			i = ffz(wpub->enodes_map);
			if (i >= ESPWL_MAX_STA + 1) {
				i = -1;
			}
		} else {
			/* Use AID as index, but limit to array size */
			i = sta->aid;
			if (i > ESPWL_MAX_STA) {
				/* AID exceeds array size, fallback to bit allocation */
				i = ffz(wpub->enodes_map);
				if (i >= ESPWL_MAX_STA + 1) {
					i = -1;
				}
			}
		}
	}

	/* Check if index is valid */
	if (i >= 0 && i < ESPWL_MAX_STA + 1) {
		/* Check if index is already used */
		if (wpub->enodes_map & (1 << i)) {
			if (ifidx == 0) {
				/* Station mode: clear index 0 if already used (cleanup previous connection) */
				struct espwl_sta *old_node = wpub->enodes[i];
				if (old_node) {
					/* Clear old node from interface map */
					wpub->enodes_maps[old_node->ifidx] &=
						~(1 << i);
				}
				/* Clear from global map */
				wpub->enodes_map &= ~(1 << i);
				wpub->enodes[i] = NULL;
			} else {
				/* AP mode: index (AID) already in use, return error */
				i = -1;
				spin_unlock_bh(&wpub->tx_ampdu_lock);
				return i;
			}
		}

		/* Check interface capacity (after cleanup for station mode) */
		if (hweight32(wpub->enodes_maps[ifidx]) < ESPWL_MAX_STA) {
			/* Assign the index */
			wpub->enodes_map |= (1 << i);
			wpub->enodes_maps[ifidx] |= (1 << i);
			node = (struct espwl_sta *)sta->drv_priv;
			wpub->enodes[i] = node;
			node->sta = sta;
			node->ifidx = ifidx;
			node->index = i;
			atomic_set(&node->loss_count, 0);
			atomic_set(&node->time_remain,
				   ESPWL_ND_TIME_REMAIN_MAX);
			atomic_set(&node->sta_state, ESPWL_STA_STATE_NORM);

			for (tidno = 0, tid = &node->tid[tidno];
			     tidno < ESPWL_WME_NUM_TID; tidno++) {
				tid->ssn = 0;
				tid->cnt = 0;
				tid->state = ESPWL_TID_STATE_INIT;
			}
		} else {
			/* Interface at capacity */
			i = -1;
		}
	}

	spin_unlock_bh(&wpub->tx_ampdu_lock);
	return i;
}

static int espwl_node_detach(struct ieee80211_hw *hw, u8 ifidx,
			     struct ieee80211_sta *sta)
{
	struct espwl *wpub = (struct espwl *)hw->priv;
	u32 map;
	int idx;

	spin_lock_bh(&wpub->tx_ampdu_lock);
	map = wpub->enodes_maps[ifidx];
	while (map != 0) {
		idx = ffs(map) - 1;
		if (wpub->enodes[idx]->sta == sta) {
			wpub->enodes[idx]->sta = NULL;
			wpub->enodes[idx] = NULL;
			wpub->enodes_map &= ~(1 << idx);
			wpub->enodes_maps[ifidx] &= ~(1 << idx);

			spin_unlock_bh(&wpub->tx_ampdu_lock);
			return idx;
		}
		map &= ~(1 << idx);
	}
	spin_unlock_bh(&wpub->tx_ampdu_lock);

	return -1;
}

/* Map mac80211 RX bandwidth to firmware txset cbw (3-bit field, valid if < 7). */
static u8 espwl_sta_rx_bw_to_txset_cbw(enum ieee80211_sta_rx_bandwidth bw)
{
	switch (bw) {
	case IEEE80211_STA_RX_BW_20:
		return 0;
	case IEEE80211_STA_RX_BW_40:
		return 1;
	case IEEE80211_STA_RX_BW_80:
		return 2;
	case IEEE80211_STA_RX_BW_160:
		return 3;
#ifdef IEEE80211_STA_RX_BW_320
	case IEEE80211_STA_RX_BW_320:
		return 4;
#endif
	default:
		return 0;
	}
}

/*
 * txset nsts: 2 bits (0..2). Map rx_nss spatial streams (1..8) to firmware;
 * values >3 clamp to encoding for 3 streams (field value 2).
 */
static u8 espwl_rx_nss_to_txset_nsts(u8 rx_nss)
{
	unsigned int n = rx_nss;

	if (n < 1)
		n = 1;
	if (n > 3)
		n = 3;
	return (u8)(n - 1);
}

void espwl_rc_txset_work(struct work_struct *work)
{
	struct espwl *wpub = container_of(work, struct espwl, rc_txset_work);
	struct sk_buff *skb;
	struct sip_cmd_debug *dbgcmd;
	struct txset_params *tp = (struct txset_params *)wpub->rc_txset_buf;

	if (!wpub->trans_ops || !wpub->trans_ops->alloc_ctrl_skb ||
	    !wpub->trans_ops->cmd_enqueue)
		return;

	skb = wpub->trans_ops->alloc_ctrl_skb(
		wpub,
		sizeof(struct sip_cmd_debug) + sizeof(struct txset_params) +
			sizeof(struct sip_hdr),
		SIP_CMD_DEBUG);
	if (!skb)
		return;

	dbgcmd = (struct sip_cmd_debug *)(skb->data + sizeof(struct sip_hdr));
	dbgcmd->cmd = ESPWL_SIP_DEBUG_CMD_TXSET;
	dbgcmd->len = sizeof(struct txset_params);
	memcpy(dbgcmd->data, tp, sizeof(struct txset_params));

	wpub->trans_ops->cmd_enqueue(wpub, skb, ENQUEUE_PRIOR_TAIL, false);

	espwl_dbg(wpub, ESPWL_DBG_MAC,
		  "%s: txset peer_id=%u cbw=%u nsts=%u (from sta_rc_update)\n",
		  __func__, tp->peer_id, (unsigned int)tp->cbw,
		  (unsigned int)tp->nsts);
}

static void espwl_queue_rc_txset(struct ieee80211_hw *hw, struct espwl *wpub,
				 struct espwl_sta *node,
				 enum ieee80211_sta_rx_bandwidth bw, u8 rx_nss)
{
	struct txset_params txset_cmd;

	BUILD_BUG_ON(sizeof(struct txset_params) > sizeof(wpub->rc_txset_buf));

	memset(&txset_cmd, 0xff, sizeof(txset_cmd));
	txset_cmd.ersu = 2; /* do not override ERSU in sta_rc_update path */
	txset_cmd.peer_id = node->index;
	txset_cmd.mcs = 255;

	txset_cmd.cbw = espwl_sta_rx_bw_to_txset_cbw(bw);
	txset_cmd.nsts = espwl_rx_nss_to_txset_nsts(rx_nss);

	espwl_dbg(wpub, ESPWL_DBG_MAC,
		  "sta_rc_update: cbw=%u nsts=%u (rx_nss=%u bw=%u)\n",
		  (unsigned int)txset_cmd.cbw, (unsigned int)txset_cmd.nsts,
		  rx_nss, bw);

	memcpy(wpub->rc_txset_buf, &txset_cmd, sizeof(txset_cmd));
	ieee80211_queue_work(hw, &wpub->rc_txset_work);
}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 17, 0)
static void espwl_ops_link_sta_rc_update(struct ieee80211_hw *hw,
					 struct ieee80211_vif *vif,
					 struct ieee80211_link_sta *link_sta,
					 u32 changed)
{
	struct espwl *wpub = hw->priv;
	struct ieee80211_sta *sta = link_sta->sta;
	struct espwl_sta *node = sta ? (struct espwl_sta *)sta->drv_priv : NULL;

	if (!(changed & (IEEE80211_RC_NSS_CHANGED | IEEE80211_RC_BW_CHANGED)))
		return;
	if (vif->type != NL80211_IFTYPE_STATION)
		return;
	if (!node)
		return;

	espwl_queue_rc_txset(hw, wpub, node, link_sta->bandwidth,
			     link_sta->rx_nss);
}
#else
static void espwl_ops_sta_rc_update(struct ieee80211_hw *hw,
				    struct ieee80211_vif *vif,
				    struct ieee80211_sta *sta, u32 changed)
{
	struct espwl *wpub = hw->priv;
	struct espwl_sta *node = (struct espwl_sta *)sta->drv_priv;

	if (!(changed & (IEEE80211_RC_NSS_CHANGED | IEEE80211_RC_BW_CHANGED)))
		return;
	if (vif->type != NL80211_IFTYPE_STATION)
		return;
	if (!node)
		return;

	espwl_queue_rc_txset(hw, wpub, node, STA_BANDWIDTH(sta),
			     STA_RX_NSS(sta));
}
#endif

static int espwl_ops_sta_add(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
			     struct ieee80211_sta *sta)
{
	struct espwl *wpub = (struct espwl *)hw->priv;
	struct espwl_vif *evif = (struct espwl_vif *)vif->drv_priv;
	int index;

	if (vif->type == NL80211_IFTYPE_STATION) {
		wpub->signal_count = 0;
	}

	espwl_dbg(wpub, ESPWL_DBG_MAC, "%s enter, vif addr %pM, sta addr %pM\n",
		  __func__, vif->addr, sta->addr);
	espwl_reset_last_seq_record();
	espwl_clear_wake_tx_queues();
	index = espwl_node_attach(hw, evif->index, sta);
	if (index < 0)
		return -1;

	if (ieee80211_hw_check(hw, HAS_RATE_CONTROL)) {
		if (STA_HE_CAP(sta).has_he || STA_VHT_CAP(sta).vht_supported) {
			STA_AGG(sta)->max_rc_amsdu_len = 0;
		}
	}

	return espwl_sip_send_set_sta(wpub, evif->index, 1, sta, vif,
				      (u8)index);
}

static int espwl_ops_sta_remove(struct ieee80211_hw *hw,
				struct ieee80211_vif *vif,
				struct ieee80211_sta *sta)
{
	struct espwl *wpub = (struct espwl *)hw->priv;
	struct espwl_vif *evif = (struct espwl_vif *)vif->drv_priv;
	int index;

	espwl_dbg(wpub, ESPWL_DBG_MAC, "%s enter, vif addr %pM, sta addr %pM\n",
		  __func__, vif->addr, sta->addr);
	espwl_reset_last_seq_record();
	espwl_clear_wake_tx_queues();
	//remove a connect in target
	index = espwl_node_detach(hw, evif->index, sta);

	return espwl_sip_send_set_sta(wpub, evif->index, 0, sta, vif,
				      (u8)index);
}

static int espwl_ops_set_bitrate_mask(struct ieee80211_hw *hw,
				      struct ieee80211_vif *vif,
				      const struct cfg80211_bitrate_mask *mask)
{
	struct espwl *wpub = (struct espwl *)hw->priv;

	espwl_info(wpub, "%s vif->macaddr[%pM], mask[%d]\n", __func__,
		   vif->addr, mask->control[0].legacy);

	return 0;
}

#ifdef CONFIG_PM
/*
 * Convert a 802.3 format to a 802.11 format.
 *         +------------+-----------+--------+----------------+
 * 802.3:  |dest mac(6B)|src mac(6B)|type(2B)|     body...    |
 *         +------------+-----------+--------+----------------+
 *                |__         |_______    |____________  |________
 *                   |                |                |          |
 *         +--+------------+----+-----------+---------------+-----------+
 * 802.11: |4B|dest mac(6B)| 6B |src mac(6B)|  8B  |type(2B)|  body...  |
 *         +--+------------+----+-----------+---------------+-----------+
 */
static void
espwl_wow_convert_8023_to_80211(struct cfg80211_pkt_pattern *new,
				const struct cfg80211_pkt_pattern *old)
{
	u8 hdr_8023_pattern[ETH_HLEN] = {};
	u8 hdr_8023_bit_mask[ETH_HLEN] = {};
	u8 hdr_80211_pattern[ESPWL_WOW_HDR_LEN] = {};
	u8 hdr_80211_bit_mask[ESPWL_WOW_HDR_LEN] = {};

	int total_len = old->pkt_offset + old->pattern_len;
	int hdr_80211_end_offset;

	struct ieee80211_hdr_3addr *new_hdr_pattern =
		(struct ieee80211_hdr_3addr *)hdr_80211_pattern;
	struct ieee80211_hdr_3addr *new_hdr_mask =
		(struct ieee80211_hdr_3addr *)hdr_80211_bit_mask;
	struct ethhdr *old_hdr_pattern = (struct ethhdr *)hdr_8023_pattern;
	struct ethhdr *old_hdr_mask = (struct ethhdr *)hdr_8023_bit_mask;
	int hdr_len = sizeof(*new_hdr_pattern);
	struct rfc1042_hdr *new_rfc_pattern =
		(struct rfc1042_hdr *)(hdr_80211_pattern + hdr_len);
	struct rfc1042_hdr *new_rfc_mask =
		(struct rfc1042_hdr *)(hdr_80211_bit_mask + hdr_len);
	int rfc_len = sizeof(*new_rfc_pattern);

	memcpy(hdr_8023_pattern + old->pkt_offset, old->pattern,
	       ETH_HLEN - old->pkt_offset);
	memcpy(hdr_8023_bit_mask + old->pkt_offset, old->mask,
	       ETH_HLEN - old->pkt_offset);

	/* Copy destination address */
	memcpy(new_hdr_pattern->addr1, old_hdr_pattern->h_dest, ETH_ALEN);
	memcpy(new_hdr_mask->addr1, old_hdr_mask->h_dest, ETH_ALEN);

	/* Copy source address */
	memcpy(new_hdr_pattern->addr3, old_hdr_pattern->h_source, ETH_ALEN);
	memcpy(new_hdr_mask->addr3, old_hdr_mask->h_source, ETH_ALEN);

	/* Copy logic link type */
	memcpy(&new_rfc_pattern->snap_type, &old_hdr_pattern->h_proto,
	       sizeof(old_hdr_pattern->h_proto));
	memcpy(&new_rfc_mask->snap_type, &old_hdr_mask->h_proto,
	       sizeof(old_hdr_mask->h_proto));

	/* Calculate new pkt_offset */
	if (old->pkt_offset < ETH_ALEN)
		new->pkt_offset = old->pkt_offset +
				  offsetof(struct ieee80211_hdr_3addr, addr1);
	else if (old->pkt_offset < offsetof(struct ethhdr, h_proto))
		new->pkt_offset = old->pkt_offset +
				  offsetof(struct ieee80211_hdr_3addr, addr3) -
				  offsetof(struct ethhdr, h_source);
	else
		new->pkt_offset =
			old->pkt_offset + hdr_len + rfc_len - ETH_HLEN;

	/* Calculate new hdr end offset */
	if (total_len > ETH_HLEN)
		hdr_80211_end_offset = hdr_len + rfc_len;
	else if (total_len > offsetof(struct ethhdr, h_proto))
		hdr_80211_end_offset = hdr_len + rfc_len + total_len - ETH_HLEN;
	else if (total_len > ETH_ALEN)
		hdr_80211_end_offset =
			total_len - ETH_ALEN +
			offsetof(struct ieee80211_hdr_3addr, addr3);
	else
		hdr_80211_end_offset =
			total_len + offsetof(struct ieee80211_hdr_3addr, addr1);

	new->pattern_len = hdr_80211_end_offset - new->pkt_offset;

	memcpy((u8 *)new->pattern, hdr_80211_pattern + new->pkt_offset,
	       new->pattern_len);
	memcpy((u8 *)new->mask, hdr_80211_bit_mask + new->pkt_offset,
	       new->pattern_len);

	if (total_len > ETH_HLEN) {
		/* Copy frame body */
		memcpy((u8 *)new->pattern + new->pattern_len,
		       (void *)old->pattern + ETH_HLEN - old->pkt_offset,
		       total_len - ETH_HLEN);
		memcpy((u8 *)new->mask + new->pattern_len,
		       (void *)old->mask + ETH_HLEN - old->pkt_offset,
		       total_len - ETH_HLEN);

		new->pattern_len += total_len - ETH_HLEN;
	}
}

static int espwl_sip_send_wow(struct espwl *wpub, unsigned long wow_mask)
{
	struct sk_buff *skb;
	struct sip_cmd_set_wow *cmd;

	skb = wpub->trans_ops->alloc_ctrl_skb(
		wpub, sizeof(struct sip_cmd_set_wow) + sizeof(struct sip_hdr),
		SIP_CMD_SET_WOW);
	if (!skb) {
		espwl_err(wpub, "%s alloc skb failed\n", __func__);
		return -ENOMEM;
	}
	cmd = (struct sip_cmd_set_wow *)(skb->data + sizeof(struct sip_hdr));
	cmd->wow_mask = cpu_to_le32((u32)wow_mask);

	return wpub->trans_ops->cmd_enqueue(wpub, skb, ENQUEUE_PRIOR_TAIL,
					    true);
}

/* Like setsta: send parsed WOW pattern parameters to firmware */
static int espwl_sip_send_set_wow_pattern(struct espwl *wpub, u16 pkt_offset,
					  u8 pattern_len, const u8 *pattern,
					  const u8 *mask)
{
	struct sk_buff *skb;
	struct sip_cmd_set_wow_pattern *cmd;

	if (pattern_len > ESPWL_WOW_MAX_PATTERN_SIZE)
		return -EINVAL;

	skb = wpub->trans_ops->alloc_ctrl_skb(
		wpub,
		sizeof(struct sip_cmd_set_wow_pattern) + sizeof(struct sip_hdr),
		SIP_CMD_SET_WOW_PATTERN);
	if (!skb) {
		espwl_err(wpub, "%s alloc skb failed\n", __func__);
		return -ENOMEM;
	}
	cmd = (struct sip_cmd_set_wow_pattern *)(skb->data +
						 sizeof(struct sip_hdr));
	cmd->pattern_len = pattern_len;
	cmd->pkt_offset = cpu_to_le16(pkt_offset);
	memcpy(cmd->pattern, pattern, pattern_len);
	memcpy(cmd->mask, mask, pattern_len);

	return wpub->trans_ops->cmd_enqueue(wpub, skb, ENQUEUE_PRIOR_TAIL,
					    true);
}

/* Clear previous wowlan parameters in firmware (no payload) */
static int espwl_sip_send_clear_wow(struct espwl *wpub)
{
	struct sk_buff *skb;

	skb = wpub->trans_ops->alloc_ctrl_skb(wpub, sizeof(struct sip_hdr),
					      SIP_CMD_CLEAR_WOW);
	if (!skb) {
		espwl_err(wpub, "%s alloc skb failed\n", __func__);
		return -ENOMEM;
	}
	return wpub->trans_ops->cmd_enqueue(wpub, skb, ENQUEUE_PRIOR_TAIL,
					    true);
}

/* Tell firmware to exit low-power / WOW path after host resume (no payload) */
static int espwl_sip_send_wow_fw_wakeup(struct espwl *wpub)
{
	struct sk_buff *skb;

	skb = wpub->trans_ops->alloc_ctrl_skb(wpub, sizeof(struct sip_hdr),
					      SIP_CMD_WOW_FW_WAKEUP);
	if (!skb) {
		espwl_err(wpub, "%s alloc skb failed\n", __func__);
		return -ENOMEM;
	}
	return wpub->trans_ops->cmd_enqueue(wpub, skb, ENQUEUE_PRIOR_TAIL,
					    true);
}

static int espwl_ops_suspend(struct ieee80211_hw *hw,
			     struct cfg80211_wowlan *wowlan)
{
	struct espwl *wpub = (struct espwl *)hw->priv;
	struct ieee80211_vif *vif = wpub->vif;
	const struct cfg80211_pkt_pattern *patterns = wowlan->patterns;
	unsigned long wow_mask = 0;
	int ret, i;

	ret = espwl_sip_send_clear_wow(wpub);
	if (ret) {
		espwl_err(wpub, "%s send clear WOW cmd failed, ret=%d\n",
			  __func__, ret);
		return ret;
	}

	/* Setup requested WOW features */
	switch (vif->type) {
	case NL80211_IFTYPE_STATION:
		if (wowlan->disconnect) {
			__set_bit(WOW_DEAUTH_RECVD_EVENT, &wow_mask);
			__set_bit(WOW_DISASSOC_RECVD_EVENT, &wow_mask);
			__set_bit(WOW_BMISS_EVENT, &wow_mask);
			__set_bit(WOW_CSA_IE_EVENT, &wow_mask);
		}

		if (wowlan->magic_pkt)
			__set_bit(WOW_MAGIC_PKT_RECVD_EVENT, &wow_mask);

		if (wowlan->nd_config) {
		}

		if (wowlan->four_way_handshake) {
			__set_bit(WOW_FOURWAY_HSHAKE_EVENT, &wow_mask);
		}
		break;
	default:
		break;
	}

	for (i = 0; i < wowlan->n_patterns; i++) {
		u8 bitmask[ESPWL_WOW_MAX_PATTERN_SIZE] = {};
		u8 espwl_pattern[ESPWL_WOW_MAX_PATTERN_SIZE] = {};
		u8 espwl_bitmask[ESPWL_WOW_MAX_PATTERN_SIZE] = {};
		struct cfg80211_pkt_pattern new_pattern = {};
		struct cfg80211_pkt_pattern old_pattern = patterns[i];
		int j;

		new_pattern.pattern = espwl_pattern;
		new_pattern.mask = espwl_bitmask;
		if (patterns[i].pattern_len > ESPWL_WOW_MAX_PATTERN_SIZE)
			continue;
		/* convert bytemask to bitmask */
		for (j = 0; j < patterns[i].pattern_len; j++)
			if (patterns[i].mask[j / 8] & BIT(j % 8))
				bitmask[j] = 0xff;
		old_pattern.mask = bitmask;

		// os pattern is 802.3 ethernet type, but received pkt is 802.11, so we need to convert it
		/* translate mask from os to mask for hw
		* pattern from OS uses 'ethernet frame', like this:
		* |    6   |    6   |   2  |     20    |  Variable  |  4  |
		* |--------+--------+------+-----------+------------+-----|
		* |    802.3 Mac Header    | IP Header | TCP Packet | FCS |
		* |   DA   |   SA   | Type |
		*
		* BUT, packet caught by our HW is in '802.11 frame', begin from LLC
		* |     24 or 30      |    6   |   2  |     20    |  Variable  |  4  |
		* |-------------------+--------+------+-----------+------------+-----|
		* | 802.11 MAC Header |       LLC     | IP Header | TCP Packet | FCS |
		*		       | Others | Type |
		*/
		if (patterns[i].pkt_offset < ETH_HLEN) {
			// DA, SA, Type in eth header need to match, therefore we need to translate the matching requirements for the ethernet header into corresponding matching requirements for the 802.11 header and LLC
			espwl_wow_convert_8023_to_80211(&new_pattern,
							&old_pattern);
		} else {
			// pattern match from IP header at least
			// From the IP header onward, the formats of 802.3 and 802.11 are identical; therefore, we only need to align the matching offsets
			new_pattern = old_pattern;
			new_pattern.pkt_offset += ESPWL_WOW_HDR_LEN - ETH_HLEN;
		}
		if (WARN_ON(new_pattern.pattern_len >
			    ESPWL_WOW_MAX_PATTERN_SIZE))
			return -EINVAL;
		__set_bit(WOW_PATTERN_MATCH_EVENT, &wow_mask);
		/* Send parsed pattern to firmware, same as setsta flow */
		ret = espwl_sip_send_set_wow_pattern(
			wpub, (u16)new_pattern.pkt_offset,
			(u8)new_pattern.pattern_len, new_pattern.pattern,
			new_pattern.mask);
		if (ret) {
			espwl_err(
				wpub,
				"%s send WOW pattern cmd failed, pattern_idx=%d, ret=%d\n",
				__func__, i, ret);
			return ret;
		}
	}

	wpub->wow_set_done_complete = false;
	ret = espwl_sip_send_wow(wpub, wow_mask);
	if (ret) {
		espwl_err(wpub, "%s send set WOW cmd failed, ret=%d\n",
			  __func__, ret);
		return ret;
	}

	if (wpub->hif.bus == ESPWL_BUS_PCI) {
		ret = wait_event_timeout(wpub->wow_set_done_waitq,
					 wpub->wow_set_done_complete, 8 * HZ);
		if (!ret) {
			espwl_err(
				wpub,
				"%s timeout waiting for WOW set-done from firmware\n",
				__func__);
			return -ETIMEDOUT;
		}
		if (!espwl_sip_rxfifo_ring1_rptr_wptr_equal_timeout(
			    wpub->esp_sip, 200)) {
			espwl_err(
				wpub,
				"%s RX FIFO ring1 read/write pointers mismatch after WOW set-done\n",
				__func__);
			return -EIO;
		}
	}

	return 0;
}

static int espwl_ops_resume(struct ieee80211_hw *hw)
{
	struct espwl *wpub = (struct espwl *)hw->priv;
	int ret;

	wpub->wakeup_completed = false;
	ret = espwl_sip_send_wow_fw_wakeup(wpub);
	if (ret) {
		espwl_err(wpub, "%s fw wakeup cmd failed, ret=%d\n", __func__,
			  ret);
		return ret;
	}

	if (wpub->hif.bus == ESPWL_BUS_PCI) {
		ret = wait_event_timeout(wpub->wakeup_completed_waitq,
					 wpub->wakeup_completed, 8 * HZ);
		if (!ret) {
			espwl_err(
				wpub,
				"%s timeout waiting for wakeup completed from firmware\n",
				__func__);
			return -ETIMEDOUT;
		}
	}

	return 0;
}

static void espwl_ops_set_wakeup(struct ieee80211_hw *hw, bool enabled)
{
}
#endif

void espwl_rocdone_process(struct ieee80211_hw *hw, struct sip_evt_roc *report)
{
	struct espwl *wpub = (struct espwl *)hw->priv;

	espwl_dbg(wpub, ESPWL_DBG_MAC, "%s enter, state = %d is_ok = %d\n",
		  __func__, report->state, report->is_ok);

	//roc process begin
	if ((report->state == 1) && (report->is_ok == 1)) {
		wpub->roc_flags =
			1; //flags in roc state, to fix channel, not change
		ieee80211_ready_on_channel(hw);
	} else if ((report->state == 0) &&
		   (report->is_ok == 1)) { //roc process timeout
		wpub->roc_flags = 0; // to disable roc state
		ieee80211_remain_on_channel_expired(hw);
	}
}
EXPORT_SYMBOL(espwl_rocdone_process);

#ifdef CONFIG_ESPWL_HW_SCAN
static int espwl_ops_hw_scan(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
			     struct ieee80211_scan_request *scan_req)
{
	struct espwl *wpub = hw->priv;
	//struct espwl_vif *evif = (struct espwl_vif *)vif->drv_priv;
	struct cfg80211_scan_request *sreq = &scan_req->req;
	struct espwl_hw_scan_req *req;
	struct sk_buff *skb = NULL;
	int i;

	BUG_ON(!wpub->trans_ops->alloc_ctrl_skb);

	skb = wpub->trans_ops->alloc_ctrl_skb(
		wpub, sizeof(struct espwl_hw_scan_req) + sizeof(struct sip_hdr),
		SIP_CMD_START_HW_SCAN);
	if (!skb)
		return -EINVAL;

	req = (struct espwl_hw_scan_req *)(skb->data + sizeof(struct sip_hdr));
	memset(req, 0, sizeof(struct espwl_hw_scan_req));

	req->scan_type = sreq->n_ssids ? WIFI_SCAN_TYPE_ACTIVE :
					 WIFI_SCAN_TYPE_PASSIVE;

	for (i = 0; i < sreq->n_ssids; i++) {
		if (!sreq->ssids[i].ssid_len) {
			continue;
		}
		memcpy(req->ssid, sreq->ssids[i].ssid, sreq->ssids[i].ssid_len);
		req->ssid_len = sreq->ssids[i].ssid_len;
		break;
	}

	if (sreq->bssid) {
		memcpy(req->bssid, sreq->bssid, ETH_ALEN);
	}

	if (sreq->n_channels == 0) {
		req->channel.channel = 0;
	} else if (sreq->n_channels == 1) {
		req->channel.channel = sreq->channels[0]->hw_value;
		req->channel.band = nl2wl_band(sreq->channels[0]->band);
		req->n_channels = 1;
		memcpy(&cur_chan, sreq->channels[0],
		       sizeof(struct ieee80211_channel));
	} else {
		req->channel.channel = 0;
		req->channel.band = nl2wl_band(sreq->channels[0]->band);
		cur_chan.band = sreq->channels[0]->band;
		for (i = 0; i < sreq->n_channels; i++) {
			req->channels[i].channel = sreq->channels[i]->hw_value;
			req->channels[i].band =
				nl2wl_band(sreq->channels[i]->band);
		}
		req->n_channels = sreq->n_channels;
	}

	BUG_ON(!wpub->trans_ops->cmd_enqueue);
	espwl_dbg(wpub, ESPWL_DBG_MAC,
		  "mac: hw_scan req_ch=%u req_band=%d cur_band=%d n_ch=%u\n",
		  req->channel.channel, req->channel.band, cur_chan.band,
		  req->n_channels);
	espwl_info(wpub, "%s: send to cmd q, id = %d\n", __func__,
		   SIP_CMD_START_HW_SCAN);
	return wpub->trans_ops->cmd_enqueue(wpub, skb, ENQUEUE_PRIOR_TAIL,
					    false);
}

static void espwl_ops_cancel_hw_scan(struct ieee80211_hw *hw,
				     struct ieee80211_vif *vif)
{
	struct espwl *wpub = hw->priv;
	struct sk_buff *skb;
	int ret;

	if (!wpub->trans_ops || !wpub->trans_ops->alloc_ctrl_skb ||
	    !wpub->trans_ops->cmd_enqueue)
		return;

	skb = wpub->trans_ops->alloc_ctrl_skb(wpub, sizeof(struct sip_hdr),
					      SIP_CMD_CANCEL_HW_SCAN);
	if (!skb) {
		espwl_warn(wpub, "%s: alloc skb failed\n", __func__);
		return;
	}

	espwl_dbg(wpub, ESPWL_DBG_MAC, "%s: cmd %d\n", __func__,
		  SIP_CMD_CANCEL_HW_SCAN);
	ret = wpub->trans_ops->cmd_enqueue(wpub, skb, ENQUEUE_PRIOR_TAIL,
					   false);
	if (ret < 0) {
		espwl_warn(wpub, "%s: cmd enqueue failed\n", __func__);
		kfree_skb(skb);
	}
}
#endif

static void espwl_ops_sw_scan_start(struct ieee80211_hw *hw,
				    struct ieee80211_vif *vif,
				    const u8 *mac_addr)
{
	struct espwl *wpub = hw->priv;

	if (espwl_sip_send_sw_scan_notification(wpub, 1) < 0)
		espwl_warn(wpub, "%s: failed to send SW scan start notify\n",
			   __func__);
}

static void espwl_ops_sw_scan_complete(struct ieee80211_hw *hw,
				       struct ieee80211_vif *vif)
{
	struct espwl *wpub = hw->priv;

	if (espwl_sip_send_sw_scan_notification(wpub, 0) < 0)
		espwl_warn(wpub, "%s: failed to send SW scan complete notify\n",
			   __func__);
}

static const struct ieee80211_ops espwl_ops = {
	.tx = espwl_ops_tx,
	.wake_tx_queue = espwl_ops_wake_tx_queue_flow_control,
	.start = espwl_ops_start,
	.stop = espwl_ops_stop,
	.config = espwl_ops_config,
	.bss_info_changed = espwl_ops_bss_info_changed,
	.add_interface = espwl_ops_add_interface,
	.remove_interface = espwl_ops_remove_interface,
	.change_interface = espwl_ops_change_interface,
	.prepare_multicast = espwl_ops_prepare_multicast,
	.configure_filter = espwl_ops_configure_filter,
	.set_key = espwl_ops_set_key,
	.update_tkip_key = espwl_ops_update_tkip_key,
	.set_rts_threshold = espwl_ops_set_rts_threshold,
	.sta_notify = espwl_ops_sta_notify,
	.conf_tx = espwl_ops_conf_tx,
	.get_tsf = espwl_ops_get_tsf,
	.set_tsf = espwl_ops_set_tsf,
	.reset_tsf = espwl_ops_reset_tsf,
	.rfkill_poll = espwl_ops_rfkill_poll,
	.ampdu_action = espwl_ops_ampdu_action,
	.sta_add = espwl_ops_sta_add,
	.sta_remove = espwl_ops_sta_remove,
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 17, 0)
	.link_sta_rc_update = espwl_ops_link_sta_rc_update,
#else
	.sta_rc_update = espwl_ops_sta_rc_update,
#endif
	.set_bitrate_mask = espwl_ops_set_bitrate_mask,
	.flush = espwl_ops_flush,
#ifdef CONFIG_ESPWL_HW_SCAN
	.hw_scan = espwl_ops_hw_scan,
	.cancel_hw_scan = espwl_ops_cancel_hw_scan,
#endif

#ifdef CONFIG_PM
	.suspend = espwl_ops_suspend,
	.resume = espwl_ops_resume,
	.set_wakeup = espwl_ops_set_wakeup,
#endif
	.sw_scan_start = espwl_ops_sw_scan_start,
	.sw_scan_complete = espwl_ops_sw_scan_complete,
#ifdef CONFIG_NL80211_TESTMODE
//CFG80211_TESTMODE_CMD(espwl_tm_cmd)
#endif
};

struct espwl *espwl_mac_create(size_t priv_size)
{
	struct ieee80211_hw *hw;
	struct ieee80211_ops *ops;
	struct espwl *wpub;
	u32 drv_priv_size;

	ops = kmemdup(&espwl_ops, sizeof(espwl_ops), GFP_KERNEL);
	if (!ops)
		return NULL;

	/* Allocating and configure HW data */
	/* +-------------------------+
     * | struct wiphy	         |
     * +-------------------------+
     * | struct ieee80211_local  |
     * +-------------------------+
     * | driver's private data   |
     * |  \______|   espwl       |
     * |   \_____|   espwl_pci   |
     * +-------------------------+
     */
	drv_priv_size = sizeof(struct espwl) + priv_size;
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 9, 0)
	ops->add_chanctx = ieee80211_emulate_add_chanctx;
	ops->remove_chanctx = ieee80211_emulate_remove_chanctx;
	ops->change_chanctx = ieee80211_emulate_change_chanctx;
	ops->switch_vif_chanctx = ieee80211_emulate_switch_vif_chanctx;
	ops->assign_vif_chanctx = NULL;
	ops->unassign_vif_chanctx = NULL;
	ops->remain_on_channel = NULL;
	ops->cancel_remain_on_channel = NULL;
#endif
	hw = ieee80211_alloc_hw(drv_priv_size, ops);
	if (!hw) {
		kfree(ops);
		return NULL;
	}

	wpub = hw->priv;
	wpub->hw = hw;
	wpub->ops = ops;
	set_bit(ESPWL_FLAG_HW_REGISTERED, &wpub->wl.flags);

	return wpub;
}

void espwl_mac_destroy(struct espwl *wpub)
{
	struct ieee80211_ops *ops = wpub->ops;

	ieee80211_free_hw(wpub->hw);
	kfree(ops);
}
