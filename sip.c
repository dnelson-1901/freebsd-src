// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */

#include "sdio.h"
#include "sip.h"
#include "mac.h"
#include "hw.h"
#include "debug.h"
#include <linux/pci.h>
#include <linux/dma-mapping.h>
#include "pci.h"
#include "compat.h"

#include <linux/printk.h>
#ifndef pr_fmt
#define pr_fmt(fmt) KBUILD_MODNAME ": sip: " fmt
#endif

bool ps_enable = false;
EXPORT_SYMBOL(ps_enable);

extern struct ieee80211_channel cur_chan;
static uint32_t ampdu_ref = 1; // a distinct number for each A-MPDU
static uint32_t last_timestamp = 0; // timestamp of the last A-MPDU

// restore group id management
static espwl_group_id_mgmt_frame_t s_group_id_mgmt = {
	0,
};
static uint8_t s_user_position[MAX_MU_GROUP_ID + 1] = {
	0,
};

struct wifi_rx_stats_ctxt g_rx_stats_ctxt = { 0 };
wifi_rx_stats_t *gp_rx_stats = &g_rx_stats_ctxt.rx_stats;

/* Verbose RX/TX statistics for testmode; gated by ESPWL_DBG_TESTMODE (module debug= / debugfs). */
#define wifi_stats_dbg(wpub, fmt, args...) \
	espwl_dbg((wpub), ESPWL_DBG_TESTMODE, fmt, ##args)

/*
 * Channel information structure
 * Used to store actual channel number and band information parsed from logical ID
 *
 * band: Band type
 *   - NL80211_BAND_2GHZ (1): 2.4GHz band
 *   - NL80211_BAND_5GHZ (2): 5GHz band
 *   - NL80211_BAND_6GHZ (4): 6GHz band
 * channel: Actual channel number
 */
struct espwl_channel {
	enum nl80211_band band; // 1: 2.4GHz, 2: 5.0GHz, 4: 6GHz
	uint8_t channel;
};

struct espwl_mac_prefix espwl_mac_prefix_table[] = {
	{ 0, { 0x18, 0xfe, 0x34 } },
	{ 1, { 0xac, 0xd0, 0x74 } },
	{ 255, { 0x18, 0xfe, 0x34 } },
};

static int espwl_sip_recalc_credit_claim(struct espwl_sip *sip, int force)
{
	//using credits window ,nothing to do,
	return 0;
}

static void espwl_sip_recalc_credit_timeout(struct timer_list *data)
{
	struct espwl_sip *sip = (struct espwl_sip *)data;

	espwl_dbg(sip->wpub, ESPWL_DBG_SIP, "rct\n");

	espwl_sip_recalc_credit_claim(sip, 1); /* recalc again */
}

static void espwl_sip_recalc_credit_init(struct espwl_sip *sip)
{
	atomic_set(&sip->credit_status, RECALC_CREDIT_DISABLE); //set it disable

	//init_timer(&sip->credit_timer);
	//sip->credit_timer.data = (unsigned long)sip;
	sip->credit_timer.function = espwl_sip_recalc_credit_timeout;
}

static void espwl_sip_scandone_process(struct espwl_sip *sip,
				       struct sip_evt_scan_report *scan_report)
{
	struct espwl *wpub = sip->wpub;

	//espwl_dbg(wpub, ESPWL_DBG_SIP, "eagle hw scan report\n");

	if (wpub->wl.scan_req) {
		//hw_scan_done(wpub, scan_report->aborted);
		wpub->wl.scan_req = NULL;
	}
}

static void espwl_sip_txdoneq_process(struct espwl_sip *sip)
{
	struct espwl *wpub = sip->wpub;
	struct sk_buff *skb;

	while ((skb = skb_dequeue(&wpub->txdoneq))) {
		ieee80211_tx_status_compat(wpub->hw, skb);
	}
}

void espwl_sip_post_init(struct espwl_sip *sip, struct sip_evt_bootup *bevt)
{
	if (WARN_ON(!sip))
		return;

	sip->tx_aggr_write_ptr = sip->tx_aggr_buf;
	sip->tx_blksz = bevt->tx_blksz;
	sip->rx_blksz = bevt->rx_blksz;
	sip->tx_desc_num_limit =
		((sip->tx_blksz - roundup(sizeof(struct sip_hdr), 4)) /
		 roundup(sizeof(struct esp_mpdu_txdesc_info), 4));
	pr_warn("tx_desc_num_limit: %d\n", sip->tx_desc_num_limit);
	sip->credit_to_reserve = bevt->credit_to_reserve;
	sip->dump_rpbm_err = (bevt->options & SIP_DUMP_RPBM_ERR);
	sip->rxabort_fixed = (bevt->options & SIP_RXABORT_FIXED);
	sip->support_bgscan = (bevt->options & SIP_SUPPORT_BGSCAN);
	sip->sendup_rpbm_pkt = sip->dump_rpbm_err && false;

	/* print out MAC addr... */
	memcpy(sip->wifi_addr, bevt->mac_addr, ETH_ALEN);
	atomic_set(&sip->noise_floor, bevt->noise_floor);
	espwl_sip_recalc_credit_init(sip);

	espwl_dbg(sip->wpub, ESPWL_DBG_SIP,
		  "%s: tx_blksz %d rx_blksz %d mac addr %pM\n", __func__,
		  sip->tx_blksz, sip->rx_blksz, sip->wifi_addr);
}
EXPORT_SYMBOL(espwl_sip_post_init);

#define SIP_TX_QUEUE_RESUME_THRESHOLD_DEFAULT 64

void espwl_sip_set_tx_queue_resume_threshold(struct espwl_sip *sip,
					     u32 tx_desc_nums)
{
	u32 th;

	if (WARN_ON(!sip))
		return;

	th = max(1U, tx_desc_nums / 2);
	if (th > 0xfffU)
		th = 0xfffU;
	sip->tx_queue_resume_threshold = th;
	espwl_dbg(sip->wpub, ESPWL_DBG_SIP,
		  "%s: threshold=%u (fw tx_desc_nums=%u)\n", __func__, th,
		  tx_desc_nums);
}
EXPORT_SYMBOL(espwl_sip_set_tx_queue_resume_threshold);

static void espwl_tx_ba_session_op(struct espwl_sip *sip,
				   struct espwl_sta *node,
				   trc_ampdu_state_t state, u8 tid)
{
	struct espwl_tx_tid *txtid;
	enum espwl_band wl_band;

	/* Get band information from vif/hw context */
	wl_band = espwl_get_band_from_vif(sip->wpub->vif, sip->wpub->hw);

	txtid = &node->tid[tid];
	if (state == TRC_TX_AMPDU_STOPPED) {
		if (txtid->state == ESPWL_TID_STATE_OPERATIONAL) {
			espwl_dbg(sip->wpub, ESPWL_DBG_SIP,
				  "%s tid %d TXAMPDU GOT STOP EVT, band %d\n",
				  __func__, tid, wl_band);

			spin_lock_bh(&sip->wpub->tx_ampdu_lock);
			txtid->state = ESPWL_TID_STATE_WAIT_STOP;
			spin_unlock_bh(&sip->wpub->tx_ampdu_lock);

			ieee80211_stop_tx_ba_session(node->sta, (u16)tid);
		} else {
			espwl_dbg(
				sip->wpub, ESPWL_DBG_SIP,
				"%s tid %d TXAMPDU GOT STOP EVT IN WRONG STATE %d\n",
				__func__, tid, txtid->state);
		}
	} else if (state == TRC_TX_AMPDU_OPERATIONAL) {
		if (txtid->state == ESPWL_TID_STATE_STOP) {
			espwl_dbg(
				sip->wpub, ESPWL_DBG_SIP,
				"%s tid %d TXAMPDU GOT OPERATIONAL, band %d\n",
				__func__, tid, wl_band);

			spin_lock_bh(&sip->wpub->tx_ampdu_lock);
			txtid->state = ESPWL_TID_STATE_TRIGGER;
			spin_unlock_bh(&sip->wpub->tx_ampdu_lock);

			ieee80211_start_tx_ba_session(node->sta, (u16)tid, 0);
		} else if (txtid->state == ESPWL_TID_STATE_OPERATIONAL) {
			espwl_sip_send_ampdu_action(sip->wpub,
						    SIP_AMPDU_TX_OPERATIONAL,
						    node->sta->addr, tid, 0, 0,
						    node->ifidx, node->index,
						    wl_band);
		} else {
			espwl_dbg(
				sip->wpub, ESPWL_DBG_SIP,
				"%s tid %d TXAMPDU GOT OPERATIONAL EVT IN WRONG STATE %d\n",
				__func__, tid, txtid->state);
		}
	}
}

static int espwl_sip_parse_events(struct espwl_sip *sip, u8 *buf)
{
	struct sip_hdr *hdr = (struct sip_hdr *)buf;

	BUG_ON(!sip->wpub);

	switch (hdr->c_evtid) {
	case SIP_EVT_TARGET_ON: {
		struct sip_evt_target_on *target_on_evt =
			(struct sip_evt_target_on *)(buf + SIP_CTRL_HDR_LEN);

		espwl_sip_set_tx_queue_resume_threshold(
			sip, target_on_evt->tx_desc_nums);
		/* use rx work queue to send... */
		if (atomic_read(&sip->state) == SIP_PREPARE_BOOT ||
		    atomic_read(&sip->state) == SIP_BOOT) {
			espwl_dbg(sip->wpub, ESPWL_DBG_BOOT, "target on\n");
			atomic_set(&sip->state, SIP_SEND_INIT);
			queue_work(sip->wpub->espwl_wq, &sip->rx_process_work);
		} else {
			espwl_err(sip->wpub, "%s boot during wrong state %d\n",
				  __func__, atomic_read(&sip->state));
		}
		break;
	}
	case SIP_EVT_BOOTUP: {
		struct sip_evt_bootup *bootup_evt =
			(struct sip_evt_bootup *)(buf + SIP_CTRL_HDR_LEN);
		if (sip->rawbuf)
			kfree(sip->rawbuf);

		espwl_sip_post_init(sip, bootup_evt);

		if (sip->sctrl->gl_bootup_cplx)
			complete(sip->sctrl->gl_bootup_cplx);

		break;
	}
	case SIP_EVT_RESETTING: {
		sip->wait_reset = 1;
		if (sip->sctrl->gl_bootup_cplx)
			complete(sip->sctrl->gl_bootup_cplx);

		break;
	}
	case SIP_EVT_SLEEP: {
		//atomic_set(&sip->wpub->ps.state, ESPWL_PM_ON);
		break;
	}
	case SIP_EVT_TXIDLE: {
		//struct sip_evt_txidle *txidle = (struct sip_evt_txidle *)(buf + SIP_CTRL_HDR_LEN);
		//sip_txdone_clear(sip, txidle->last_seq);
		break;
	}
	case SIP_EVT_SCAN_RESULT: {
		struct sip_evt_scan_report *report =
			(struct sip_evt_scan_report *)(buf + SIP_CTRL_HDR_LEN);
		if (atomic_read(&sip->wpub->wl.off)) {
			espwl_dbg(sip->wpub, ESPWL_DBG_SIP_EVT,
				  "%s scan result while wlan off\n", __func__);
			return 0;
		}
		espwl_sip_scandone_process(sip, report);
		break;
	}
	case SIP_EVT_ROC: {
		struct sip_evt_roc *report =
			(struct sip_evt_roc *)(buf + SIP_CTRL_HDR_LEN);
		espwl_rocdone_process(sip->wpub->hw, report);
		break;
	}
	case SIP_EVT_CREDIT_RPT:
		break;

	case SIP_EVT_SNPRINTF_TO_HOST: {
		pr_info("SIP_EVT_SNPRINTF_TO_HOST\n");
		break;
	}
	case SIP_EVT_TRC_AMPDU: {
		struct sip_evt_trc_ampdu *ep =
			(struct sip_evt_trc_ampdu *)(buf + SIP_CTRL_HDR_LEN);
		struct espwl_sta *node = NULL;
		int i = 0;

		if (atomic_read(&sip->wpub->wl.off)) {
			espwl_dbg(sip->wpub, ESPWL_DBG_SIP_EVT,
				  "%s scan result while wlan off\n", __func__);
			return 0;
		}
		node = espwl_get_node_by_addr(sip->wpub, ep->addr);
		if (node == NULL)
			break;
		for (i = 0; i < 8; i++) {
			if (ep->tid & (1 << i)) {
				espwl_tx_ba_session_op(sip, node, ep->state, i);
			}
		}
		break;
	}

	case SIP_EVT_EP: {
		char *ep = (char *)(buf + SIP_CTRL_HDR_LEN);
		static int counter = 0;

		//espwl_dbg(sip->wpub, ESPWL_DBG_SIP_EVT, "%s EVT_EP \n\n", __func__);
		if (counter++ < 2) {
			pr_info("ATE: %s \n", ep);
		}
		break;
	}
	case SIP_EVT_INIT_EP: {
		char *ep = (char *)(buf + SIP_CTRL_HDR_LEN);
		pr_info("Phy Init: %s \n", ep);
		break;
	}

	case SIP_EVT_NOISEFLOOR: {
		struct sip_evt_noisefloor *ep =
			(struct sip_evt_noisefloor *)(buf + SIP_CTRL_HDR_LEN);
		atomic_set(&sip->noise_floor, ep->noise_floor);
		break;
	}

	case SIP_EVT_NULLFUNC_REPORT: {
		struct sip_evt_nullfunc_report *nr =
			(struct sip_evt_nullfunc_report *)(buf +
							   SIP_CTRL_HDR_LEN);
		struct espwl_sta *enode = NULL;
		u8 ifidx = nr->ifidx;
		u8 index = nr->index;
		u8 status = nr->status;

		if (index < 0 && index > ESPWL_MAX_STA)
			break;

		if (sip->wpub->master_ifidx != ifidx)
			break;

		enode = espwl_get_node_by_index(sip->wpub, index);
		if (!enode)
			break;

		if (atomic_read(&enode->sta_state) == ESPWL_STA_STATE_LOST)
			break;

		/* assert status equals 0 , else ignore */
		if (status != 0) {
			espwl_err(sip->wpub, "nulldata status strange\n");
		}

		atomic_set(&enode->loss_count, 0);
		atomic_set(&enode->time_remain, ESPWL_ND_TIME_REMAIN_MAX);
		atomic_set(&enode->sta_state, ESPWL_STA_STATE_NORM);

		espwl_dbg(sip->wpub, ESPWL_DBG_SIP_EVT,
			  "index %d, status %d, loss %d, tremain %d\n", index,
			  status, atomic_read(&enode->loss_count),
			  atomic_read(&enode->time_remain));
	}
	default:
		break;
	}

	return 0;
}

static bool espwl_ampdu_check(struct espwl_mac_rx_ctrl *mac_ctrl)
{
	bool isampdu = false;
	if (mac_ctrl->sig_mode == HAL_SIG_MODE_HE ||
	    mac_ctrl->sig_mode == HAL_SIG_MODE_VHT) {
		isampdu = true;
	} else if (mac_ctrl->sig_mode == HAL_SIG_MODE_HT) {
		esp_wifi_htsig_t *htsig =
			(esp_wifi_htsig_t *)&mac_ctrl->he_siga1;
		mac_ctrl->legacy_length = htsig->ht_length;
		isampdu = htsig->aggregation ? true : false;
	} else {
		isampdu = false;
	}

	return isampdu;
}

static struct espwl_mac_rx_ctrl *
espwl_sip_parse_normal_mac_ctrl(struct espwl_sip *sip, struct sk_buff *skb,
				int *pkt_len_enc, int *buf_len, int *pulled_len,
				espwl_rx_mpdu_info_t **rx_mpdu_info)
{
	struct espwl_mac_rx_ctrl *mac_ctrl = NULL;
	struct sip_hdr *hdr = (struct sip_hdr *)skb->data;
	int len_in_hdr = hdr->len;
	struct ieee80211_hdr_3addr *ampdu_mac = NULL;
	bool isampdu = false;

	ESSERT(skb != NULL);
	ESSERT(skb->len > SIP_MIN_DATA_PKT_LEN);

	skb_pull(skb, sizeof(struct sip_hdr));
	*pulled_len += sizeof(struct sip_hdr);

	if (rx_mpdu_info)
		*rx_mpdu_info = (espwl_rx_mpdu_info_t *)skb->data;

	skb_pull(skb, sizeof(espwl_rx_mpdu_info_t)); /*rx mpdu info */
	*pulled_len += sizeof(espwl_rx_mpdu_info_t);

	mac_ctrl = (struct espwl_mac_rx_ctrl *)skb->data;
	//mac_ctrl->dump_len = mac_ctrl->sig_len;

	isampdu = espwl_ampdu_check(mac_ctrl);

	if (!isampdu) {
		ESSERT(pkt_len_enc != NULL);
		ESSERT(buf_len != NULL);
		*pkt_len_enc = (mac_ctrl->sig_mode ? mac_ctrl->legacy_length :
						     mac_ctrl->legacy_length) -
			       FCS_LEN;
		*buf_len = len_in_hdr - sizeof(struct sip_hdr) -
			   sizeof(struct espwl_mac_rx_ctrl) -
			   roundup(mac_ctrl->rx_channel_estimate_len, 4) - 16;
	}

	skb_pull(skb, sizeof(struct espwl_mac_rx_ctrl)); /* 56B for 11.2 */
	*pulled_len += sizeof(struct espwl_mac_rx_ctrl);

	/* 11.2: RX_CTRL + RX_MPDU_INFO + MSDU */
	ampdu_mac =
		(struct ieee80211_hdr_3addr *)((u8 *)mac_ctrl +
					       sizeof(struct espwl_mac_rx_ctrl));
	if (isampdu) {
		espwl_dbg(sip->wpub, ESPWL_DBG_SIP_PKT, "now pkt is ampdu.\n");
		if (memcmp(ampdu_mac->addr1, sip->wifi_addr, 6) == 0) {
			mac_ctrl->rx_channel_estimate_len = 0;
		}
	}

	if (mac_ctrl->rx_channel_estimate_len != 0) {
		mac_ctrl->rx_channel_estimate_len =
			roundup(mac_ctrl->rx_channel_estimate_len, 4);
		skb_pull(skb, mac_ctrl->rx_channel_estimate_len);
		*pulled_len += mac_ctrl->rx_channel_estimate_len;
	}

	return mac_ctrl;
}

/* RXDMA */
static struct espwl_mac_rx_ctrl *espwl_sip_parse_normal_mac_ctrl_rx_dma(
	struct espwl_sip *sip, struct sk_buff *skb, int *pkt_len_enc,
	int *buf_len, int *pulled_len, espwl_rx_mpdu_info_t **rx_mpdu_info)
{
	struct espwl_mac_rx_ctrl *mac_ctrl = NULL;
	int len_in_hdr = skb->len;
	struct ieee80211_hdr_3addr *ampdu_mac = NULL;
	bool isampdu = false;

	ESSERT(skb != NULL);
	ESSERT(skb->len > SIP_MIN_DATA_PKT_LEN);

	if (rx_mpdu_info)
		*rx_mpdu_info = (espwl_rx_mpdu_info_t *)skb->data;

	skb_pull(skb, sizeof(espwl_rx_mpdu_info_t)); /*rx mpdu info */
	*pulled_len += sizeof(espwl_rx_mpdu_info_t);

	mac_ctrl = (struct espwl_mac_rx_ctrl *)skb->data;
	//mac_ctrl->dump_len = mac_ctrl->sig_len;

	isampdu = espwl_ampdu_check(mac_ctrl);

	if (!isampdu) {
		ESSERT(pkt_len_enc != NULL);
		ESSERT(buf_len != NULL);
		*pkt_len_enc = (mac_ctrl->sig_mode ? mac_ctrl->legacy_length :
						     mac_ctrl->legacy_length) -
			       FCS_LEN;
		//*pkt_len_enc = (mac_ctrl->legacy_length - 0x400) - FCS_LEN; //Workaround for 11.2 chip hardware bug
		*buf_len = len_in_hdr - sizeof(struct espwl_mac_rx_ctrl) -
			   roundup(mac_ctrl->rx_channel_estimate_len, 4) -
			   sizeof(espwl_rx_mpdu_info_t);
	}

	skb_pull(skb, sizeof(struct espwl_mac_rx_ctrl)); /* 56B for 11.2 */
	*pulled_len += sizeof(struct espwl_mac_rx_ctrl);

	/* 11.2: RX_CTRL + RX_MPDU_INFO + MSDU */
	ampdu_mac =
		(struct ieee80211_hdr_3addr *)((u8 *)mac_ctrl +
					       sizeof(struct espwl_mac_rx_ctrl));

	if (isampdu) {
		espwl_dbg(sip->wpub, ESPWL_DBG_SIP_PKT, "now pkt is ampdu.\n");
		if (memcmp(ampdu_mac->addr1, sip->wifi_addr, 6) == 0) {
			mac_ctrl->rx_channel_estimate_len = 0;
		}
	}

	if (mac_ctrl->rx_channel_estimate_len != 0) {
		mac_ctrl->rx_channel_estimate_len =
			roundup(mac_ctrl->rx_channel_estimate_len, 4);
		skb_pull(skb, mac_ctrl->rx_channel_estimate_len);
		*pulled_len += mac_ctrl->rx_channel_estimate_len;
	}

	return mac_ctrl;
}
/*
 * for one MPDU (including subframe in AMPDU)
 *
 */
static struct espwl_80211_wmm_param_element espwl_wmm_param = {
	.oui = {0x00, 0x50, 0xf2},
	.oui_type = 0x02,
	.oui_subtype = 0x01,
	.version = 0x01,
	.qos_info = 0x00,
	.reserved = 0x00,
	.ac = {
		{
			.aci_aifsn = 0x03,
			.cw = 0xa4,
			.txop_limit = 0x0000,
		},
		{
			.aci_aifsn = 0x27,
			.cw = 0xa4,
			.txop_limit = 0x0000,
		},
		{
			.aci_aifsn = 0x42,
			.cw = 0x43,
			.txop_limit = 0x005e,
		},
		{
			.aci_aifsn = 0x62,
			.cw = 0x32,
			.txop_limit = 0x002f,
		},
	},
};

static int espwl_add_wmm(struct sk_buff *skb)
{
	u8 *p;
	int flag = 0;
	int remain_len, base_len, len;
	struct ieee80211_mgmt *mgmt;
	struct ieee80211_hdr *wh;

	if (WARN_ON(!skb))
		return -1;

	wh = (struct ieee80211_hdr *)skb->data;
	mgmt = (struct ieee80211_mgmt *)((u8 *)skb->data);

	if (ieee80211_is_assoc_resp(wh->frame_control)) {
		p = mgmt->u.assoc_resp.variable;
		base_len = (u8 *)mgmt->u.assoc_resp.variable - (u8 *)mgmt;
	} else if (ieee80211_is_reassoc_resp(wh->frame_control)) {
		p = mgmt->u.reassoc_resp.variable;
		base_len = (u8 *)mgmt->u.reassoc_resp.variable - (u8 *)mgmt;
	} else if (ieee80211_is_probe_resp(wh->frame_control)) {
		p = mgmt->u.probe_resp.variable;
		base_len = (u8 *)mgmt->u.probe_resp.variable - (u8 *)mgmt;
	} else if (ieee80211_is_beacon(wh->frame_control)) {
		p = mgmt->u.beacon.variable;
		base_len = (u8 *)mgmt->u.beacon.variable - (u8 *)mgmt;
	} else
		return 1;

	remain_len = skb->len - base_len;
	while (remain_len > 0) {
		if (*p == 0xdd && *(p + 5) == 0x02) //wmm type
			return 0;
		else if (*p == 0x2d) //has ht cap
			flag = 1;

		len = *(++p);
		p += (len + 1);
		remain_len -= (len + 2);
	}

	if (remain_len < 0) {
		//pr_info("%s remain_len %d, skb->len %d, base_len %d, flag %d", __func__, remain_len, skb->len, base_len, flag);
		return -2;
	}

	if (flag == 1) {
		skb_put(skb, 2 + sizeof(espwl_wmm_param));

		memset(p, 0xdd, sizeof(u8));
		memset(p + 1, sizeof(espwl_wmm_param), sizeof(u8));
		memcpy(p + 2, &espwl_wmm_param, sizeof(espwl_wmm_param));
	}
	return 0;
}

/*
 * Convert IEEE channel number to MHz frequency.
 */
static __maybe_unused u32 espwl_ieee2mhz(u8 chan)
{
	if (chan == 14)
		return 2484;
	if (chan < 14)
		return 2407 + chan * 5;
	if (chan >= 36)
		return 5000 + chan * 5;
	else
		return 2512 + ((chan - 15) * 20);
}

enum espwl_rate {
	ESPWL_RATE_1_LONG = 0x0,
	ESPWL_RATE_2_LONG = 0x1,
	ESPWL_RATE_2_SHORT = 0x5,
	ESPWL_RATE_5_SHORT = 0x6,
	ESPWL_RATE_5_LONG = 0x2,
	ESPWL_RATE_11_SHORT = 0x7,
	ESPWL_RATE_11_LONG = 0x3,
	ESPWL_RATE_6 = 0xb,
	ESPWL_RATE_9 = 0xf,
	ESPWL_RATE_12 = 0xa,
	ESPWL_RATE_18 = 0xe,
	ESPWL_RATE_24 = 0x9,
	ESPWL_RATE_36 = 0xd,
	ESPWL_RATE_48 = 0x8,
	ESPWL_RATE_54 = 0xc,

	ESPWL_RATE_MCS0 = 0x10,
	ESPWL_RATE_MCS1 = 0x11,
	ESPWL_RATE_MCS2 = 0x12,
	ESPWL_RATE_MCS3 = 0x13,
	ESPWL_RATE_MCS4 = 0x14,
	ESPWL_RATE_MCS5 = 0x15,
	ESPWL_RATE_MCS6 = 0x16,
	ESPWL_RATE_MCS7 = 0x17,
};

static u8 espwl_rate_table[20] = {
	ESPWL_RATE_1_LONG,   ESPWL_RATE_2_SHORT, ESPWL_RATE_5_SHORT,
	ESPWL_RATE_11_SHORT, ESPWL_RATE_6,	 ESPWL_RATE_9,
	ESPWL_RATE_12,	     ESPWL_RATE_18,	 ESPWL_RATE_24,
	ESPWL_RATE_36,	     ESPWL_RATE_48,	 ESPWL_RATE_54,
	/*
	ESPWL_RATE_MCS0,
	ESPWL_RATE_MCS1,
	ESPWL_RATE_MCS2,
	ESPWL_RATE_MCS3,
	ESPWL_RATE_MCS4,
	ESPWL_RATE_MCS5,
	ESPWL_RATE_MCS6,
	ESPWL_RATE_MCS7,
*/
};

static __maybe_unused s8 espwl_wmac_rate2idx(u8 rate)
{
	int i;

	if (rate == ESPWL_RATE_2_LONG) {
		return 1;
	}
	if (rate == ESPWL_RATE_5_LONG) {
		return 2;
	}
	if (rate == ESPWL_RATE_11_LONG) {
		return 3;
	}

	for (i = 0; i < 20; i++) {
		if (rate == espwl_rate_table[i]) {
			return i;
		}
	}

	//pr_err("%s unknown rate 0x%02x \n", __func__, rate);
	return 0;
}

static int espwl_update_sta_time_remain(struct espwl *wpub, struct sk_buff *skb)
{
	struct ieee80211_hdr *wh;
	struct espwl_sta *enode;

	if (!wpub || !skb)
		return -EINVAL;

	if (wpub->master_ifidx == ESPWL_MAX_VIF) /* no vif in ap mode */
		return 0;

	wh = (struct ieee80211_hdr *)skb->data;
	enode = espwl_get_node_by_addr(wpub, wh->addr2); /* src addr */

	if (enode && enode->ifidx == wpub->master_ifidx) {
		atomic_set(&enode->time_remain, ESPWL_ND_TIME_REMAIN_MAX);
		atomic_set(&enode->sta_state, ESPWL_STA_STATE_NORM);
		atomic_set(&enode->loss_count, 0);
		espwl_dbg(wpub, ESPWL_DBG_SIP_PKT, "update %d\n", enode->index);
	}

	return 0;
}

static u8 espwl_mac_hw_rate_to_idx(enum nl80211_band band, u8 rx_rate)
{
	u8 idx = 0;
	switch (rx_rate) {
	case WIFI_PHY_RATE_1M_L:
		idx = 0;
		break;
	case WIFI_PHY_RATE_2M_L:
	case WIFI_PHY_RATE_2M_S:
		idx = 1;
		break;
	case WIFI_PHY_RATE_5M_L:
	case WIFI_PHY_RATE_5M_S:
		idx = 2;
		break;
	case WIFI_PHY_RATE_11M_L:
	case WIFI_PHY_RATE_11M_S:
		idx = 3;
		break;
	case WIFI_PHY_RATE_6M:
		idx = 4;
		break;
	case WIFI_PHY_RATE_9M:
		idx = 5;
		break;
	case WIFI_PHY_RATE_12M:
		idx = 6;
		break;
	case WIFI_PHY_RATE_18M:
		idx = 7;
		break;
	case WIFI_PHY_RATE_24M:
		idx = 8;
		break;
	case WIFI_PHY_RATE_36M:
		idx = 9;
		break;
	case WIFI_PHY_RATE_48M:
		idx = 10;
		break;
	case WIFI_PHY_RATE_54M:
		idx = 11;
		break;
	default:
		pr_warn("invalid_hw_rate rate=0x%x\n", rx_rate);
		break;
	}

	if (band != NL80211_BAND_2GHZ) {
		if (idx < 4) {
			pr_warn("invalid_rate_idx band=%d idx=%u\n", band, idx);
		} else {
			idx -= 4;
		}
	}

	return idx;
}

struct he_gi_ltf {
	enum nl80211_he_gi gi;
	u8 ltf; // LTF size
};

void espwl_2_nl80211_he_gi_ltf(u8 he_su_gi_and_ltf, struct he_gi_ltf *gi_ltf)
{
	if (!gi_ltf)
		return; // avoid null pointer dereference

	// default value
	gi_ltf->gi = NL80211_RATE_INFO_HE_GI_0_8;
	gi_ltf->ltf = 1;

	switch (he_su_gi_and_ltf) {
	case HE_SU_1_LTF_0_8US_GI:
		gi_ltf->gi = NL80211_RATE_INFO_HE_GI_0_8;
		gi_ltf->ltf = 1;
		break;
	case HE_SU_2_LTF_0_8US_GI:
		gi_ltf->gi = NL80211_RATE_INFO_HE_GI_0_8;
		gi_ltf->ltf = 2;
		break;
	case HE_SU_2_LTF_1_6US_GI:
		gi_ltf->gi = NL80211_RATE_INFO_HE_GI_1_6;
		gi_ltf->ltf = 2;
		break;
	case HE_SU_4_LTF_3_2US_GI:
		gi_ltf->gi = NL80211_RATE_INFO_HE_GI_3_2;
		gi_ltf->ltf = 4;
		break;
	default:
		pr_warn("he_gi_ltf_unknown value=%d\n", he_su_gi_and_ltf);
		break;
	}
}

void espwl_update_he_radiotap(struct ieee80211_rx_status *rx_status,
			      struct sk_buff *skb, u8 phytype,
			      esp_wifi_su_siga1_t *he_su_siga1,
			      esp_wifi_su_siga2_t *he_su_siga2,
			      struct he_gi_ltf gi_ltf)
{
	rx_status->flag |= RX_FLAG_RADIOTAP_HE;
	static struct ieee80211_radiotap_he known = {
		.data1 = (IEEE80211_RADIOTAP_HE_DATA1_BSS_COLOR_KNOWN |
			  IEEE80211_RADIOTAP_HE_DATA1_BEAM_CHANGE_KNOWN |
			  IEEE80211_RADIOTAP_HE_DATA1_UL_DL_KNOWN |
			  IEEE80211_RADIOTAP_HE_DATA1_DATA_MCS_KNOWN |
			  IEEE80211_RADIOTAP_HE_DATA1_DATA_DCM_KNOWN |
			  IEEE80211_RADIOTAP_HE_DATA1_SPTL_REUSE_KNOWN |
			  IEEE80211_RADIOTAP_HE_DATA1_CODING_KNOWN |
			  IEEE80211_RADIOTAP_HE_DATA1_LDPC_XSYMSEG_KNOWN |
			  IEEE80211_RADIOTAP_HE_DATA1_STBC_KNOWN |
			  IEEE80211_RADIOTAP_HE_DATA1_BW_RU_ALLOC_KNOWN |
			  IEEE80211_RADIOTAP_HE_DATA1_DOPPLER_KNOWN),

		.data2 = (IEEE80211_RADIOTAP_HE_DATA2_GI_KNOWN |
			  IEEE80211_RADIOTAP_HE_DATA2_TXBF_KNOWN |
			  IEEE80211_RADIOTAP_HE_DATA2_PE_DISAMBIG_KNOWN |
			  IEEE80211_RADIOTAP_HE_DATA2_NUM_LTF_SYMS_KNOWN |
			  IEEE80211_RADIOTAP_HE_DATA2_TXOP_KNOWN |
			  IEEE80211_RADIOTAP_HE_DATA2_PRE_FEC_PAD_KNOWN),
	};

	struct ieee80211_radiotap_he *he_radiotap = NULL;
	he_radiotap = skb_push(skb, sizeof(known));
	memcpy(he_radiotap, &known, sizeof(known));

	switch (phytype) {
	case RX_BB_FORMAT_HE_SU:
		he_radiotap->data1 |= (IEEE80211_RADIOTAP_HE_DATA1_FORMAT_SU);
		break;
	case RX_BB_FORMAT_HE_ERSU:
		he_radiotap->data1 |=
			(IEEE80211_RADIOTAP_HE_DATA1_FORMAT_EXT_SU);
		break;
	}

	// If the Doppler field is 1, then B25 indicates the midamble periodicity.
	// he_data3
	he_radiotap->data3 |= FIELD_PREP(IEEE80211_RADIOTAP_HE_DATA3_BSS_COLOR,
					 he_su_siga1->bss_color);
	he_radiotap->data3 |=
		FIELD_PREP(IEEE80211_RADIOTAP_HE_DATA3_BEAM_CHANGE,
			   he_su_siga1->beam_change);
	he_radiotap->data3 |= FIELD_PREP(IEEE80211_RADIOTAP_HE_DATA3_UL_DL,
					 he_su_siga1->ul_dl);
	he_radiotap->data3 |= FIELD_PREP(IEEE80211_RADIOTAP_HE_DATA3_DATA_MCS,
					 he_su_siga1->he_mcs);
	he_radiotap->data3 |= FIELD_PREP(IEEE80211_RADIOTAP_HE_DATA3_DATA_DCM,
					 he_su_siga1->dcm);
	he_radiotap->data3 |= FIELD_PREP(IEEE80211_RADIOTAP_HE_DATA3_CODING,
					 he_su_siga2->coding);
	he_radiotap->data3 |=
		FIELD_PREP(IEEE80211_RADIOTAP_HE_DATA3_LDPC_XSYMSEG,
			   he_su_siga2->ldpc_extra_symbol_segment);
	he_radiotap->data3 |=
		FIELD_PREP(IEEE80211_RADIOTAP_HE_DATA3_STBC, he_su_siga2->stbc);

	// he_data4
	he_radiotap->data4 |=
		FIELD_PREP(IEEE80211_RADIOTAP_HE_DATA4_SU_MU_SPTL_REUSE,
			   he_su_siga1->spatial_reuse);

	// he_data5
	// he_radiotap->data5 |= FIELD_PREP(IEEE80211_RADIOTAP_HE_DATA5_DATA_BW_RU_ALLOC, rx_status->bw);// to do for RU, need map the bandwidth : eg RATE_INFO_BW_80 to IEEE80211_RADIOTAP_HE_DATA5_DATA_BW_RU_ALLOC_80MHZ
	he_radiotap->data5 |=
		FIELD_PREP(IEEE80211_RADIOTAP_HE_DATA5_GI, gi_ltf.gi);
	u8 ltf = (gi_ltf.ltf == 4 ? 3 : gi_ltf.ltf);
	he_radiotap->data5 |=
		FIELD_PREP(IEEE80211_RADIOTAP_HE_DATA5_LTF_SIZE, ltf);
	he_radiotap->data5 |= FIELD_PREP(
		IEEE80211_RADIOTAP_HE_DATA5_NUM_LTF_SYMS, rx_status->nss - 1);
	he_radiotap->data5 |=
		FIELD_PREP(IEEE80211_RADIOTAP_HE_DATA5_PRE_FEC_PAD,
			   he_su_siga2->pre_fec_padding_factor);
	he_radiotap->data5 |= FIELD_PREP(IEEE80211_RADIOTAP_HE_DATA5_TXBF,
					 he_su_siga2->beamformed);
	he_radiotap->data5 |=
		FIELD_PREP(IEEE80211_RADIOTAP_HE_DATA5_PE_DISAMBIG,
			   he_su_siga2->pe_disambiguity);

	// he_data6
	he_radiotap->data6 |=
		FIELD_PREP(IEEE80211_RADIOTAP_HE_DATA6_NSTS, rx_status->nss);
	he_radiotap->data6 |= FIELD_PREP(IEEE80211_RADIOTAP_HE_DATA6_DOPPLER,
					 he_su_siga2->doppler);
	he_radiotap->data6 |=
		FIELD_PREP(IEEE80211_RADIOTAP_HE_DATA6_TXOP, he_su_siga2->txop);
	if (he_su_siga2->doppler) {
		he_radiotap->data2 |=
			IEEE80211_RADIOTAP_HE_DATA2_MIDAMBLE_KNOWN;
		he_radiotap->data6 |= FIELD_PREP(
			IEEE80211_RADIOTAP_HE_DATA6_MIDAMBLE_PDCTY,
			(he_su_siga1->nsts_and_midamble_periodicity >> 2) & 1);
	}
	// convert byte order
	he_radiotap->data1 = cpu_to_le16(he_radiotap->data1);
	he_radiotap->data2 = cpu_to_le16(he_radiotap->data2);
	he_radiotap->data3 = cpu_to_le16(he_radiotap->data3);
	he_radiotap->data4 = cpu_to_le16(he_radiotap->data4);
	he_radiotap->data5 = cpu_to_le16(he_radiotap->data5);
	he_radiotap->data6 = cpu_to_le16(he_radiotap->data6);
}

/* Fill HE + HE_MU radiotap for HE-MU. mac80211 pulls HE then HE_MU, so push HE_MU first then HE. */
void espwl_update_he_mu_radiotap(struct ieee80211_rx_status *rx_status,
				 struct sk_buff *skb,
				 esp_wifi_mu_siga1_t *he_mu_siga1,
				 esp_wifi_mu_siga2_t *he_mu_siga2,
				 struct he_gi_ltf *mu_gi_ltf)
{
	rx_status->flag |= RX_FLAG_RADIOTAP_HE;

	/* HE_MU radiotap (12 bytes): push first so layout is [HE][HE_MU][payload] for mac80211. */
	{
		static const struct ieee80211_radiotap_he_mu mu_known = {
			.flags1 = cpu_to_le16(
				IEEE80211_RADIOTAP_HE_MU_FLAGS1_SIG_B_MCS_KNOWN |
				IEEE80211_RADIOTAP_HE_MU_FLAGS1_SIG_B_DCM_KNOWN |
				IEEE80211_RADIOTAP_HE_MU_FLAGS1_SIG_B_COMP_KNOWN |
				IEEE80211_RADIOTAP_HE_MU_FLAGS1_SIG_B_SYMS_USERS_KNOWN),
			.flags2 = cpu_to_le16(
				IEEE80211_RADIOTAP_HE_MU_FLAGS2_BW_FROM_SIG_A_BW_KNOWN),
		};
		struct ieee80211_radiotap_he_mu *he_mu;

		he_mu = skb_push(skb, sizeof(mu_known));
		memcpy(he_mu, &mu_known, sizeof(mu_known));
		/* TODO: he_mu->ru_ch1[], ru_ch2[] (RU allocation per channel; set CH1_RU_KNOWN/CH2_RU_KNOWN in flags1 when filled). */
		he_mu->flags1 |= cpu_to_le16(
			FIELD_PREP(IEEE80211_RADIOTAP_HE_MU_FLAGS1_SIG_B_MCS,
				   rx_status->rate_idx));
		if (he_mu_siga1->sigb_dcm)
			he_mu->flags1 |= cpu_to_le16(
				IEEE80211_RADIOTAP_HE_MU_FLAGS1_SIG_B_DCM);
		he_mu->flags2 |= cpu_to_le16(FIELD_PREP(
			IEEE80211_RADIOTAP_HE_MU_FLAGS2_BW_FROM_SIG_A_BW,
			he_mu_siga1->bw <= 3 ? he_mu_siga1->bw : 0));
		he_mu->flags2 |= cpu_to_le16(FIELD_PREP(
			IEEE80211_RADIOTAP_HE_MU_FLAGS2_SIG_B_SYMS_USERS,
			he_mu_siga1->sigb_sym_num_or_mu_mimo_users));
		if (he_mu_siga1->sigb_compression)
			he_mu->flags2 |= cpu_to_le16(
				IEEE80211_RADIOTAP_HE_MU_FLAGS2_SIG_B_COMP);
	}

	static struct ieee80211_radiotap_he known = {
		.data1 = (IEEE80211_RADIOTAP_HE_DATA1_BSS_COLOR_KNOWN |
			  IEEE80211_RADIOTAP_HE_DATA1_UL_DL_KNOWN |
			  IEEE80211_RADIOTAP_HE_DATA1_DATA_MCS_KNOWN |
			  IEEE80211_RADIOTAP_HE_DATA1_DATA_DCM_KNOWN |
			  IEEE80211_RADIOTAP_HE_DATA1_SPTL_REUSE_KNOWN |
			  IEEE80211_RADIOTAP_HE_DATA1_LDPC_XSYMSEG_KNOWN |
			  IEEE80211_RADIOTAP_HE_DATA1_STBC_KNOWN |
			  IEEE80211_RADIOTAP_HE_DATA1_BW_RU_ALLOC_KNOWN |
			  IEEE80211_RADIOTAP_HE_DATA1_DOPPLER_KNOWN),
		.data2 = (IEEE80211_RADIOTAP_HE_DATA2_GI_KNOWN |
			  IEEE80211_RADIOTAP_HE_DATA2_NUM_LTF_SYMS_KNOWN |
			  IEEE80211_RADIOTAP_HE_DATA2_PRE_FEC_PAD_KNOWN |
			  IEEE80211_RADIOTAP_HE_DATA2_PE_DISAMBIG_KNOWN |
			  IEEE80211_RADIOTAP_HE_DATA2_TXOP_KNOWN),
	};

	struct ieee80211_radiotap_he *he_radiotap = NULL;
	he_radiotap = skb_push(skb, sizeof(known));
	memcpy(he_radiotap, &known, sizeof(known));

	he_radiotap->data1 |= IEEE80211_RADIOTAP_HE_DATA1_FORMAT_MU;

	he_radiotap->data3 |= FIELD_PREP(IEEE80211_RADIOTAP_HE_DATA3_BSS_COLOR,
					 he_mu_siga1->bss_color);
	he_radiotap->data3 |= FIELD_PREP(IEEE80211_RADIOTAP_HE_DATA3_UL_DL,
					 he_mu_siga1->ul_dl);
	he_radiotap->data3 |= FIELD_PREP(IEEE80211_RADIOTAP_HE_DATA3_DATA_MCS,
					 rx_status->rate_idx);
	he_radiotap->data3 |= FIELD_PREP(IEEE80211_RADIOTAP_HE_DATA3_DATA_DCM,
					 he_mu_siga1->sigb_dcm);
	he_radiotap->data3 |=
		FIELD_PREP(IEEE80211_RADIOTAP_HE_DATA3_LDPC_XSYMSEG,
			   he_mu_siga2->ldpc_extra_symbol_segment);
	he_radiotap->data3 |=
		FIELD_PREP(IEEE80211_RADIOTAP_HE_DATA3_STBC, he_mu_siga2->stbc);

	he_radiotap->data4 |=
		FIELD_PREP(IEEE80211_RADIOTAP_HE_DATA4_SU_MU_SPTL_REUSE,
			   he_mu_siga1->spatial_reuse);

	/* TODO: HE_DATA5_DATA_BW_RU_ALLOC (data1 has BW_RU_ALLOC_KNOWN but value not set; may derive from he_mu_siga1->bw and/or SIG-B RU). */
	he_radiotap->data5 |=
		FIELD_PREP(IEEE80211_RADIOTAP_HE_DATA5_GI, mu_gi_ltf->gi);
	u8 ltf = (mu_gi_ltf->ltf == 4 ? 3 : mu_gi_ltf->ltf);
	he_radiotap->data5 |=
		FIELD_PREP(IEEE80211_RADIOTAP_HE_DATA5_LTF_SIZE, ltf);
	/* NUM_LTF_SYMS: use HE-SIG-A LTF count (ltf-1) for MU common; per-user NSS may differ. */
	he_radiotap->data5 |= FIELD_PREP(
		IEEE80211_RADIOTAP_HE_DATA5_NUM_LTF_SYMS, mu_gi_ltf->ltf - 1);
	he_radiotap->data5 |=
		FIELD_PREP(IEEE80211_RADIOTAP_HE_DATA5_PRE_FEC_PAD,
			   he_mu_siga2->pre_fec_padding_factor);
	he_radiotap->data5 |=
		FIELD_PREP(IEEE80211_RADIOTAP_HE_DATA5_PE_DISAMBIG,
			   he_mu_siga2->pe_disambiguation);

	he_radiotap->data6 |=
		FIELD_PREP(IEEE80211_RADIOTAP_HE_DATA6_NSTS, rx_status->nss);
	he_radiotap->data6 |= FIELD_PREP(IEEE80211_RADIOTAP_HE_DATA6_DOPPLER,
					 he_mu_siga1->doppler);
	he_radiotap->data6 |=
		FIELD_PREP(IEEE80211_RADIOTAP_HE_DATA6_TXOP, he_mu_siga2->txop);
	if (he_mu_siga1->doppler) {
		he_radiotap->data2 |=
			IEEE80211_RADIOTAP_HE_DATA2_MIDAMBLE_KNOWN;
		he_radiotap->data6 |= FIELD_PREP(
			IEEE80211_RADIOTAP_HE_DATA6_MIDAMBLE_PDCTY,
			(he_mu_siga2->nltf_and_midamble_periodicity >> 2) & 1);
	}

	he_radiotap->data1 = cpu_to_le16(he_radiotap->data1);
	he_radiotap->data2 = cpu_to_le16(he_radiotap->data2);
	he_radiotap->data3 = cpu_to_le16(he_radiotap->data3);
	he_radiotap->data4 = cpu_to_le16(he_radiotap->data4);
	he_radiotap->data5 = cpu_to_le16(he_radiotap->data5);
	he_radiotap->data6 = cpu_to_le16(he_radiotap->data6);
}

enum rate_info_bw espwl_bw_to_rate_info_bw(u8 espwl_bw)
{
	u8 ret = RATE_INFO_BW_20;
	switch (espwl_bw) {
	case ESPWL_BW_20:
		ret = RATE_INFO_BW_20;
		break;
	case ESPWL_BW_40:
		ret = RATE_INFO_BW_40;
		break;
	case ESPWL_BW_80:
		ret = RATE_INFO_BW_80;
		break;
	case ESPWL_BW_160:
		ret = RATE_INFO_BW_160;
		break;
	}

	return ret;
}

/*
 * Reverse map 8-bit logical ID (channel_band_map) to actual channel number and band
 *
 * This is the inverse operation of espwl_map_ch_to_band function, used to parse
 * actual channel number and band information from the logical ID received from
 * MAC layer, so as to correctly set the receive status.
 *
 * Mapping rules (corresponding to espwl_map_ch_to_band):
 * - 0x01-0x0E: 2.4GHz band, channel number = idx
 * - 0x10-0x2A: 5GHz band, get actual channel number via espwl_ch5g_table lookup table
 * - 0x40-0x7A: 6GHz band, actual channel number = 1 + 4*(idx - 0x40)
 *
 * idx: 8-bit logical ID (channel_band_map)
 * ch: Output parameter, stores parsed band and channel number
 *     If idx is invalid, band will be set to NUM_NL80211_BANDS, channel to 0
 */
static inline void espwl_channel_map(uint8_t idx, struct espwl_channel *ch)
{
	if (!ch)
		return;

	/* Default: unsupported band */
	ch->band = NUM_NL80211_BANDS;
	ch->channel = 0;

	/* 2.4GHz band: Logical IDs 0x01-0x0E correspond to channels 1-14 */
	if (idx >= 1 && idx <= 14) {
		ch->band = NL80211_BAND_2GHZ;
		ch->channel = idx;
		return;
	}

	/* 5GHz band: Logical IDs 0x10-0x2A, get actual channel number via lookup table */
	if (idx >= 0x10 && idx <= 0x2A) {
		uint8_t ch_num = idx - 0x10;
		if (ch_num < ARRAY_SIZE(espwl_ch5g_table)) {
			ch->band = NL80211_BAND_5GHZ;
			ch->channel = espwl_ch5g_table[ch_num];
		}
		return;
	}

	/* 6GHz band: Logical IDs 0x40-0x7A, calculate actual channel number by formula */
	if (idx >= 0x40 && idx <= 0x7A) {
		ch->band = NL80211_BAND_6GHZ;
		ch->channel = 1 + 4 * (idx - 0x40);
		return;
	}
}

extern int8_t init_rssi;

/* RX MCS rate statistics array: MCS0 - MCS11 */
static atomic_t rx_mcs_stats[12] = {
	ATOMIC_INIT(0), ATOMIC_INIT(0), ATOMIC_INIT(0), ATOMIC_INIT(0),
	ATOMIC_INIT(0), ATOMIC_INIT(0), ATOMIC_INIT(0), ATOMIC_INIT(0),
	ATOMIC_INIT(0), ATOMIC_INIT(0), ATOMIC_INIT(0), ATOMIC_INIT(0)
};

/* Print RX MCS rate statistics array */
void espwl_sip_print_rx_mcs_stats(struct espwl *wpub)
{
	int i;

	if (!wpub)
		return;
	for (i = 0; i < 12; i++)
		espwl_dbg(wpub, ESPWL_DBG_TESTMODE,
			  "sip: rx_mcs_stats mcs=%d count=%d\n", i,
			  atomic_read(&rx_mcs_stats[i]));
}
EXPORT_SYMBOL(espwl_sip_print_rx_mcs_stats);

/* Get formatted RX MCS rate statistics string */
void espwl_sip_get_rx_mcs_stats_str(char *buf, size_t buf_size)
{
	int i;
	int len = 0;

	len = snprintf(buf, buf_size, "RX MCS Statistics: ");
	for (i = 0; i < 12 && len < (int)buf_size - 20; i++) {
		len += snprintf(buf + len, buf_size - len, "MCS[%d]=%d ", i,
				atomic_read(&rx_mcs_stats[i]));
	}
}
EXPORT_SYMBOL(espwl_sip_get_rx_mcs_stats_str);

/* Clear RX MCS rate statistics array */
void espwl_sip_clear_rx_mcs_stats(void)
{
	int i;
	for (i = 0; i < 12; i++) {
		atomic_set(&rx_mcs_stats[i], 0);
	}
}
EXPORT_SYMBOL(espwl_sip_clear_rx_mcs_stats);

static __maybe_unused int32_t cfo2hz(u16 cfo)
{
	int32_t cfo_tmp = (cfo < (1u << 15)) ? (int32_t)cfo :
					       (int32_t)cfo - (1u << 16);
	int64_t v = (int64_t)cfo_tmp * 10000000LL; /* numerator */

	/* rounding toward nearest (optional) */
	if (v >= 0)
		v = (v + (1LL << 19)) >> 20; /* divide by 2^20 */
	else
		v = -(((-v + (1LL << 19)) >> 20));

	return (int32_t)v; /* Hz (signed) */
}

static __maybe_unused int32_t ppm2f(u16 ppm)
{
	int16_t ppm_tmp = 0;
	if (ppm < (1u << 15)) {
		ppm_tmp = ppm;
	} else {
		ppm_tmp = ppm - (1 << 16);
	}
	// return (float)ppm_tmp * 1000000.0f / (1u << 27);
	return (int32_t)(((int64_t)ppm_tmp * 1000000LL) >> 27);
}

static __maybe_unused char *rxforamt2str(int format)
{
	switch (format) {
	case RX_BB_FORMAT_11B:
		return "11b";
	case RX_BB_FORMAT_11G:
		return "11a/g";
	case RX_BB_FORMAT_HT:
		return "ht";
	case RX_BB_FORMAT_VHT:
		return "vht-su";
	case RX_BB_FORMAT_HE_SU:
		return "he-su";
	case RX_BB_FORMAT_HE_MU:
		return "he-mu";
	case RX_BB_FORMAT_HE_ERSU:
		return "he-mu";
	case RX_BB_FORMAT_HE_TB:
		return "he-tb";
	case RX_BB_FORMAT_VHT_MU:
		return "vht-mu";
	case RX_BB_FORMAT_LR:
		return "11b-lr";
	default:
		break;
	}
	return "unknown";
}

void wifi_enable_rx_stats(bool enable)
{
	g_rx_stats_ctxt.rx_stats_enable = enable;
}
EXPORT_SYMBOL(wifi_enable_rx_stats);

void wifi_show_rx_cfo(u32 max_cnt)
{
	g_rx_stats_ctxt.show_rx_cfo_cnt = max_cnt;
}
static __maybe_unused bool get_show_rx_cfo_flag(void)
{
	return g_rx_stats_ctxt.show_rx_cfo_cnt > 0 ? true : false;
}
EXPORT_SYMBOL(wifi_show_rx_cfo);

static bool ieee80211_is_ndpa(uint16_t fc)
{
#define IEEE80211_STYPE_NDPA 0x50
	return (fc &
		cpu_to_le16(IEEE80211_FCTL_FTYPE | IEEE80211_FCTL_STYPE)) ==
	       cpu_to_le16(IEEE80211_FTYPE_CTL | IEEE80211_STYPE_NDPA);
}
void wifi_print_rx_cfo(struct espwl_mac_rx_ctrl *mac_ctrl,
		       espwl_rx_mpdu_info_t *mpdu_info);

void wifi_parse_trigger_frame(uint16_t aid, struct ieee80211_hdr *hdr,
			      void *mpdu_info)
{
#ifdef ESPWL_HAVE_TRIGGER
	espwl_rx_mpdu_info_t *rx_mpdu_info = (espwl_rx_mpdu_info_t *)mpdu_info;
	wifi_rx_trig_sounding_stats_t *rx_trig_sounding_stats =
		&gp_rx_stats->rx_trig_sounding_stats;

	bool aid0_counted = false;
	bool aid2045_counted = false;
	bool aid2046_counted = false;
	bool aid_other_counted = false;

	rx_trig_sounding_stats->trig++;

	struct ieee80211_trigger *tf = (struct ieee80211_trigger *)hdr;
	uint8_t *user_info = (uint8_t *)tf->variable;
	uint8_t *frm = user_info;
	uint16_t user_info_len = rx_mpdu_info->curr_submpdu_dump_len - 2 - 2 -
				 6 - 6 - 8; /* mac header + common info */
	he_trigger_user_info_t *user_info_ptr = NULL;
	uint8_t trig_type =
		le64_get_bits(tf->common_info, IEEE80211_TRIGGER_TYPE_MASK);

	while (frm < user_info + user_info_len) {
		if (trig_type == IEEE80211_TRIGGER_TYPE_NFRP) {
			rx_trig_sounding_stats->nfrp++;
			break;
		}

		user_info_ptr = (he_trigger_user_info_t *)frm;
		frm += sizeof(he_trigger_user_info_t);
		if (user_info_ptr->mcs == 0xf &&
		    user_info_ptr->ru_alloc == 0x7f) {
			continue;
		}

		switch (trig_type) {
		case IEEE80211_TRIGGER_TYPE_BASIC:
			if (user_info_ptr->aid12 == aid) {
				rx_trig_sounding_stats->basic++;
				uint8_t ru = user_info_ptr->ru_alloc;
				/* 0: RU26
					 * 1: RU52
					 * 2: RU106
					 * 3: RU242
					 * 4: RU484
					 * 5: RU996_pri
					 * 6: RU996_sec
					 * 7: RU2x996
					 */
				if (ru <= 36) {
					rx_trig_sounding_stats
						->basic_ru_size[0]++;
				} else if (ru <= 52) {
					rx_trig_sounding_stats
						->basic_ru_size[1]++;
				} else if (ru <= 60) {
					rx_trig_sounding_stats
						->basic_ru_size[2]++;
				} else if (ru <= 64) {
					rx_trig_sounding_stats
						->basic_ru_size[3]++;
				} else if (ru <= 66) {
					rx_trig_sounding_stats
						->basic_ru_size[4]++;
				} else if (ru <= 67) {
					if (user_info_ptr->ru_alloc_region) {
						/* secondary 80MHz */
						rx_trig_sounding_stats
							->basic_ru_size[6]++;
					} else {
						/* primary 80MHz */
						rx_trig_sounding_stats
							->basic_ru_size[5]++;
					}
				} else if (ru <= 68) {
					rx_trig_sounding_stats
						->basic_ru_size[7]++;
				}
			} else if (user_info_ptr->aid12 == 0) {
				if (!aid0_counted) {
					aid0_counted = true;
					rx_trig_sounding_stats
						->trigger_basic_id_0_cnt++;
				}
			} else if (user_info_ptr->aid12 == 2045) {
				if (!aid2045_counted) {
					aid2045_counted = true;
					rx_trig_sounding_stats
						->trigger_basic_id_2045_cnt++;
				}
			} else if (user_info_ptr->aid12 == 2046) {
				if (!aid2046_counted) {
					aid2046_counted = true;
					rx_trig_sounding_stats
						->trigger_basic_id_2046_cnt++;
				}
			} else {
				if (!aid_other_counted) {
					aid_other_counted = true;
					rx_trig_sounding_stats
						->trigger_basic_id_other_cnt++;
				}
			}
			frm += 1; // basic_trigger_user_dependent_info length
			break;
		case IEEE80211_TRIGGER_TYPE_BFRP:
			if (user_info_ptr->aid12 == aid) {
				rx_trig_sounding_stats->bfrp++;
			}
			frm += 1; // bfrp_trigger_user_dependent_info length
			break;
		case IEEE80211_TRIGGER_TYPE_BSRP:
			if (user_info_ptr->aid12 == aid) {
				rx_trig_sounding_stats->bsrp++;
			}
			break;
		case IEEE80211_TRIGGER_TYPE_MU_BAR:
			if (user_info_ptr->aid12 == aid) {
				rx_trig_sounding_stats->mubar++;
			}
			frm += 2; // mubar_trigger_user_dependent_info length
			break;
		case IEEE80211_TRIGGER_TYPE_MU_RTS:
			rx_trig_sounding_stats->murts++;
			break;
		case IEEE80211_TRIGGER_TYPE_BQRP:
			rx_trig_sounding_stats->bqrp++;
			break;
		default:
			break;
		}
	}
#endif
}

void wifi_parse_ndpa_frame(uint16_t aid, struct espwl_mac_rx_ctrl *mac_ctrl,
			   struct ieee80211_hdr *hdr,
			   espwl_rx_mpdu_info_t *mpdu_info)
{
	wifi_rx_trig_sounding_stats_t *rx_trig_sounding_stats =
		&gp_rx_stats->rx_trig_sounding_stats;

	struct espwl_80211_ndpa *ndpa_frm = (struct espwl_80211_ndpa *)hdr;
	ndpa_body_t *ndpa = (ndpa_body_t *)&ndpa_frm->ndpa;
	uint16_t len = mpdu_info->curr_submpdu_dump_len - 2 - 2 - 6 - 6 - 1;
	uint8_t sta_cnt = 0;
	uint8_t bw = mac_ctrl->bb_cw;

	if (ndpa->he) {
		sta_cnt = len / sizeof(he_ndpa_sta_t);
	} else {
		sta_cnt = len / sizeof(vht_ndpa_sta_t);
	}

	rx_trig_sounding_stats->ndpa_tot++;

	if (ndpa->he) {
		he_ndpa_sta_t *sta_list = (he_ndpa_sta_t *)&ndpa->sta_list;
		sta_cnt = len / sizeof(he_ndpa_sta_t);
		int i;
		for (i = 0; i < sta_cnt; i++) {
			sta_list += i;
			if (sta_list->aid11 == aid || sta_list->aid11 == 0) {
				rx_trig_sounding_stats->ndpa++;
				if (sta_list->feedback_type_ng == 0) {
					rx_trig_sounding_stats->ndpa_su[bw]++;
					if (is_multicast_ether_addr(
						    ndpa_frm->addr1)) {
						rx_trig_sounding_stats
							->ndpa_su_bcast++;
					} else {
						rx_trig_sounding_stats
							->ndpa_su_ucast++;
					}
				} else if (sta_list->feedback_type_ng == 1) {
					rx_trig_sounding_stats->ndpa_mu++;
				} else if (sta_list->feedback_type_ng == 3) {
					rx_trig_sounding_stats->ndpa_cqi++;
				}
			}
		}
	} else {
		/* vht ndpa frame */
		vht_ndpa_sta_t *sta_list = (vht_ndpa_sta_t *)&ndpa->sta_list;
		sta_cnt = len / sizeof(vht_ndpa_sta_t);
		int i;
		for (i = 0; i < sta_cnt; i++) {
			sta_list += i;
			if (sta_list->aid12 == aid || sta_list->aid12 == 0) {
				rx_trig_sounding_stats->ndpa++;
				if (sta_list->feedback_type == 0) {
					rx_trig_sounding_stats->ndpa_su[bw]++;
					if (is_multicast_ether_addr(
						    ndpa_frm->addr1)) {
						rx_trig_sounding_stats
							->ndpa_su_bcast++;
					} else {
						rx_trig_sounding_stats
							->ndpa_su_ucast++;
					}
				} else if (sta_list->feedback_type == 1) {
					rx_trig_sounding_stats->ndpa_mu++;
				}
			}
		}
	}
}

void wifi_print_rx_trig_sounding_stats(void)
{
	wifi_rx_trig_sounding_stats_t *stats =
		&gp_rx_stats->rx_trig_sounding_stats;

	if (stats->trig) {
		pr_warn("(ctrl)trig, tot:%u, basic(id_0:%u, id_2045:%u, id_2046:%u, id_other:%u), to-dut(tot:%u, basic:%u, "
			"bsrp:%u, bqrp:%u, bfrp:%u, nfrp:%u, mu-bar:%u, mu-rts:%u)\n",
			stats->trig, stats->trigger_basic_id_0_cnt,
			stats->trigger_basic_id_2045_cnt,
			stats->trigger_basic_id_2046_cnt,
			stats->trigger_basic_id_other_cnt,
			stats->basic + stats->bsrp + stats->bqrp + stats->bfrp +
				stats->nfrp + stats->mubar + stats->murts,
			stats->basic, stats->bsrp, stats->bqrp, stats->bfrp,
			stats->nfrp, stats->mubar, stats->murts);
	}
	if (stats->basic) {
		pr_warn("(ctrl)trig, basic_ru_size, ru_26:%d,%d%%, ru_52:%d,%d%%, ru_106:%d,%d%%, ru_242:%d,%d%%, ru_484:%d,%d%%, ru_996_pri:%d,%d%%, ru_996_snd:%d,%d%%, ru_996*2:%d,%d%%)\n",
			stats->basic_ru_size[0],
			stats->basic_ru_size[0] / stats->basic,
			stats->basic_ru_size[1],
			stats->basic_ru_size[1] / stats->basic,
			stats->basic_ru_size[2],
			stats->basic_ru_size[2] / stats->basic,
			stats->basic_ru_size[3],
			stats->basic_ru_size[3] / stats->basic,
			stats->basic_ru_size[4],
			stats->basic_ru_size[4] / stats->basic,
			stats->basic_ru_size[5],
			stats->basic_ru_size[5] / stats->basic,
			stats->basic_ru_size[6],
			stats->basic_ru_size[6] / stats->basic,
			stats->basic_ru_size[7],
			stats->basic_ru_size[7] / stats->basic);
	}
	if (stats->ndpa_tot) {
		pr_warn("(ctrl)ndpa, tot:%u, to-dut(tot:%u, ra_bcast:%u, ra_ucast:%u, "
			"su_feedback(bw20/40/80/160:he-%u,%u,%u,%u, vht-%u,%u,%u,%u), mu_feedback:%u, cqi:%u)\n",
			stats->ndpa_tot, stats->ndpa, stats->ndpa_su_bcast,
			stats->ndpa_su_ucast, stats->ndpa_su[0],
			stats->ndpa_su[1], stats->ndpa_su[2], stats->ndpa_su[3],
			stats->ndpa_vht_su[0], stats->ndpa_vht_su[1],
			stats->ndpa_vht_su[2], stats->ndpa_vht_su[3],
			stats->ndpa_mu, stats->ndpa_cqi);
	}
}

void wifi_print_hw_tb_stats(wifi_hw_tb_stats_t *hw_tb_stats)
{
	pr_warn("(test)rx_trig:%d, tx_bfrpt:%d, tb_times:%d, tb_qos_null:%d, tb_qos_data:%d,"
		"tb_cca_cancel:%d, tb_sifs_abort:%d, tb_pwr_outof_range:%d\n",
		hw_tb_stats->rx_trig, hw_tb_stats->tx_bfrpt,
		hw_tb_stats->tb_times, hw_tb_stats->tb_qos_null,
		hw_tb_stats->tb_times - hw_tb_stats->tb_qos_null,
		hw_tb_stats->tb_cca_cancel, hw_tb_stats->tb_sifs_abort,
		hw_tb_stats->tb_pwr_outof_range);
}

void wifi_print_hw_bfmee_stats(wifi_hw_bfmee_sounding_stats_t *hw_bfmee_stats)
{
	uint32_t tot_cbf_tx_cnt =
		hw_bfmee_stats->he_tb_cbf_tx_cnt +
		hw_bfmee_stats->he_non_tb_cbf_tx_cnt +
		hw_bfmee_stats->vht_su_cbf_tx_cnt +
		hw_bfmee_stats->vht_mu_sound_no_poll_cbf_tx_cnt +
		hw_bfmee_stats->vht_mu_sound_poll_cbf_tx_cnt;
	pr_warn("(bfmee)"
		"he_tb(rx_sounding:%d, tx_cbf:%d), "
		"he_nontb(rx_sounding:%d, tx_cbf:%d), "
		"vht_su(rx_sounding:%d, tx_cbf:%d), "
		"vht_brp_rx:%d, "
		"vht_mu_nopull(rx_sounding:%d, tx_cbf:%d), "
		"vht_mu_pull(rx_sounding:%d, tx_cbf:%d)\n"
		"(bfmee)cbf_tx:%d, "
		"cbf_tx_bb_err:%d, "
		"cbf_tx_poll_timeout:%d, "
		"cbf_tx_he_tb_no_matrix:%d(only tx he-mimo-control field), "
		"cbf_tx_hw_force_format_cnt:%d\n",
		hw_bfmee_stats->he_tb_sound_rx_cnt,
		hw_bfmee_stats->he_tb_cbf_tx_cnt,
		hw_bfmee_stats->he_non_tb_sound_rx_cnt,
		hw_bfmee_stats->he_non_tb_cbf_tx_cnt,
		hw_bfmee_stats->vht_su_sound_rx_cnt,
		hw_bfmee_stats->vht_su_cbf_tx_cnt,
		hw_bfmee_stats->vht_brp_rx_cnt,
		hw_bfmee_stats->vht_mu_sound_no_poll_rx_cnt,
		hw_bfmee_stats->vht_mu_sound_no_poll_cbf_tx_cnt,
		hw_bfmee_stats->vht_mu_sound_poll_rx_cnt,
		hw_bfmee_stats->vht_mu_sound_poll_cbf_tx_cnt, tot_cbf_tx_cnt,
		hw_bfmee_stats->cbf_tx_bb_err_cnt,
		hw_bfmee_stats->cbf_tx_poll_timeout_cnt,
		hw_bfmee_stats->cbf_tx_he_tb_wo_matrix_cnt,
		hw_bfmee_stats->cbf_tx_hw_force_format_cnt);
}

void wifi_print_hw_rx_stats(wifi_hw_rx_stats_t *hw_rx_stats)
{
	// enum nl80211_band band = sip->wpub->hw->conf.chandef.chan->band;

	/* hw rx stast */
	pr_warn("WDEVRX_FCS_ERR          :%d\n"
		"WDEVRX_ABORT            :%d\n"
		"WDEVRX_ABORT_FCS_PASS   :%d\n"
		"WDEVRX_LASTUNMATCH_ERR  :%d\n"
		"WDEVRX_BUF_FULLCNT      :%d\n"
		"WDEVRX_SAMEBM_ERRCNT    :%d\n"
		"WDEVRX_MPDU             :%d\n"
		"WDEVRX_END_CNT          :%d\n"
		"WDEVRX_DATASUC          :%d\n"
		"RXHUNG_STATIS           :%d, %d\n"
		"TXHUNG_STATIS(MAC)      :%d\n" //MP: same as BB_TXHUNG
		"DMA_MISMATCH/DMA_STOP   :%d, %d\n"
		"CCAHUNG                 :%d\n"
		"BB_TXHUNG               :%d\n"
		"BB_RXHUNG               :%d\n"
		"WDEVRX_SF               :%d\n"
		"WDEVRX_ACK_INT_CNT      :%d\n"
		"WDEVRX_RTS_INT_CNT      :%d\n",
		hw_rx_stats->rx_fcs_err, hw_rx_stats->rx_abort,
		hw_rx_stats->rx_abort_fcs_pass, hw_rx_stats->rx_lastunmatch_err,
		hw_rx_stats->rx_buf_fullcnt, hw_rx_stats->rx_samebm_errcnt,
		hw_rx_stats->rx_mpdu, hw_rx_stats->rx_end_cnt,
		hw_rx_stats->rx_datasuc, hw_rx_stats->rxhung_statis, 0,
		hw_rx_stats->txhung_statis, 0, 0, hw_rx_stats->ccahung,
		hw_rx_stats->bb_txhung, hw_rx_stats->bb_rxhung,
		hw_rx_stats->rx_sf, hw_rx_stats->rx_ack_int_cnt,
		hw_rx_stats->rx_rts_int_cnt);
	pr_warn("MIMO_RX_LTF_ERR_CNT           :%8d/%d\n"
		"MIMO_RX_LSIG_ERR_CNT          :%8d/%d\n"
		"MIMO_RX_SIGA_ERR_CNT          :%8d/%d\n"
		"MIMO_RX_SIGB_ERR_CNT          :%8d/%d\n"
		"MIMO_RX_SIGA_PARAM_ERR_CNT    :%8d/%d\n"
		"MIMO_RX_OTHER_ERR_CNT         :%8d/%d\n",
		hw_rx_stats->mimo_rx_ltf_err, 0, //rxctl_only_rx_bb_err[0],
		hw_rx_stats->mimo_rx_lsig_err, 0, //rxctl_only_rx_bb_err[1],
		hw_rx_stats->mimo_rx_siga_err, 0, //rxctl_only_rx_bb_err[2],
		hw_rx_stats->mimo_rx_sigb_err, 0, //rxctl_only_rx_bb_err[3],
		hw_rx_stats->mimo_rx_siga_param_err,
		0, //rxctl_only_rx_bb_err[4],
		hw_rx_stats->mimo_rx_other_err, 0); //rxctl_only_rx_bb_err[5]);
	// if (band == NL80211_BAND_2GHZ) {
	// 	/* TODO: print 11b hw rx stats*/
	// }
}
void wifi_update_rx_mu_stats(struct espwl_sip *sip,
			     struct espwl_mac_rx_ctrl *mac_ctrl,
			     espwl_rx_mpdu_info_t *mpdu_info,
			     struct ieee80211_hdr *hdr)
{
	if (!mac_ctrl || !mpdu_info || !hdr) {
		return;
	}
	/* TODO */
}
void wifi_update_rx_trig_sounding_stats(struct espwl_sip *sip,
					struct espwl_mac_rx_ctrl *mac_ctrl,
					espwl_rx_mpdu_info_t *mpdu_info,
					struct ieee80211_hdr *hdr)
{
	if (!mac_ctrl || !mpdu_info || !hdr) {
		return;
	}

	uint16_t fc = hdr->frame_control;
	uint16_t aid = VIF_CFG_AID(sip->wpub->vif);

	if (ieee80211_is_trigger_compat(fc)) {
		wifi_parse_trigger_frame_compat(aid, hdr, mpdu_info);
		return;
	}
	if (ieee80211_is_ndpa(fc)) {
		wifi_parse_ndpa_frame(aid, mac_ctrl, hdr, mpdu_info);
		return;
	}
}

void wifi_print_rx_cfo(struct espwl_mac_rx_ctrl *mac_ctrl,
		       espwl_rx_mpdu_info_t *mpdu_info)
{
	(void)mac_ctrl;
	(void)mpdu_info;
}

void wifi_update_rx_stats(struct espwl_sip *sip,
			  struct espwl_mac_rx_ctrl *mac_ctrl,
			  espwl_rx_mpdu_info_t *mpdu_info,
			  struct ieee80211_hdr *hdr)
{
	/*
     * Update g_rx_stats counters based on current BB format, and
     * also update the appropriate rx_stats members (legacy/ht/su/etc)
     * according to cur_bb_format.
     */

	if (!mac_ctrl || !mpdu_info) {
		return;
	}

	bool is_new_ppdu = false;
	if (gp_rx_stats->cur_ppdu_tsf != mpdu_info->rx_tsf_timer_lo) {
		gp_rx_stats->cur_ppdu_tsf = mpdu_info->rx_tsf_timer_lo;
		is_new_ppdu = true;
		wifi_print_rx_cfo(mac_ctrl, mpdu_info);
	}

	if (!g_rx_stats_ctxt.rx_stats_enable) {
		return;
	}

	bool retry = ieee80211_has_retry(hdr->frame_control);
	uint8_t ant_status = mac_ctrl->ant_status;
	uint8_t amsdu_subframe_cnt = 1;
	if (mpdu_info->rx_qos_amsdu) {
		/* TODO: count the number of subframes in the AMSDU */
	}

	wifi_update_rx_trig_sounding_stats(sip, mac_ctrl, mpdu_info, hdr);
	/*TODO: update rx_mu_stats*/
	wifi_update_rx_mu_stats(sip, mac_ctrl, mpdu_info, hdr);

	/* Update rx_stats (for debug) for format type */
	switch (mac_ctrl->cur_bb_format) {
	case RX_BB_FORMAT_11B:
		gp_rx_stats->dotb++;
		if (ant_status & BIT(0))
			gp_rx_stats->dotb_ant0++;
		if (ant_status & BIT(1))
			gp_rx_stats->dotb_ant1++;

		gp_rx_stats->rx_dotb_rate[mac_ctrl->rate & 0x3]++;
		gp_rx_stats->dotb_retry += retry ? amsdu_subframe_cnt : 0;
		break;
	case RX_BB_FORMAT_11G:
		gp_rx_stats->legacy++;
		if (ant_status & BIT(0))
			gp_rx_stats->legacy_ant0++;
		if (ant_status & BIT(1))
			gp_rx_stats->legacy_ant1++;

		gp_rx_stats->legacy_retry += retry ? amsdu_subframe_cnt : 0;
		gp_rx_stats
			->rx_legacy_rate[mac_ctrl->rate - WIFI_PHY_RATE_48M]++;
		break;
	case RX_BB_FORMAT_HT: {
		esp_wifi_htsig_t *htsig =
			(esp_wifi_htsig_t *)(&mac_ctrl->he_siga1);
		if (is_new_ppdu) {
			gp_rx_stats->ht_ppdu_cnt++;
		}
		gp_rx_stats->ht += amsdu_subframe_cnt;
		gp_rx_stats->ht_stbc += htsig->stbc ? amsdu_subframe_cnt : 0;
		gp_rx_stats->ht_bw[htsig->cbw] += amsdu_subframe_cnt;
		gp_rx_stats->rx_mcs[htsig->mcs & 0x7] += amsdu_subframe_cnt;
		gp_rx_stats->ht_2sts += (htsig->mcs > 7 && htsig->mcs < 15) ?
						amsdu_subframe_cnt :
						0;
		gp_rx_stats->ht_retry += retry ? amsdu_subframe_cnt : 0;
		break;
	}
	case RX_BB_FORMAT_VHT: {
		esp_wifi_vht_siga1_t *vht_siga1 =
			(esp_wifi_vht_siga1_t *)(&mac_ctrl->he_siga1);
		uint8_t vht_siga2_beamformed = mac_ctrl->he_sigb_dump_match;
		if (is_new_ppdu) {
			gp_rx_stats->vht_ppdu_cnt++;
		}
		gp_rx_stats->vht += amsdu_subframe_cnt;
		gp_rx_stats->vht_stbc += vht_siga1->stbc ? amsdu_subframe_cnt :
							   0;
		gp_rx_stats->vht_bw[vht_siga1->cbw] += amsdu_subframe_cnt;
		gp_rx_stats->rx_mcs[vht_siga1->su_mcs] += amsdu_subframe_cnt;
		gp_rx_stats->vht_2sts +=
			(vht_siga1->su_nsts == 1) ? amsdu_subframe_cnt : 0;
		gp_rx_stats->vht_txbf +=
			vht_siga2_beamformed ? amsdu_subframe_cnt : 0;
		gp_rx_stats->vht_retry += retry ? amsdu_subframe_cnt : 0;
		break;
	}
	case RX_BB_FORMAT_HE_SU: {
		esp_wifi_su_siga1_t *su_siga1 =
			(esp_wifi_su_siga1_t *)(&mac_ctrl->he_siga1);
		esp_wifi_su_siga2_t *su_siga2 =
			(esp_wifi_su_siga2_t *)(&mac_ctrl->he_siga2);
		if (is_new_ppdu) {
			gp_rx_stats->su_ppdu_cnt++;
		}
		gp_rx_stats->su += amsdu_subframe_cnt;
		gp_rx_stats->su_bw[su_siga1->bw] += amsdu_subframe_cnt;
		gp_rx_stats->rx_mcs[su_siga1->he_mcs] += amsdu_subframe_cnt;
		gp_rx_stats->su_2sts +=
			(su_siga1->nsts_and_midamble_periodicity) ?
				amsdu_subframe_cnt :
				0;
		gp_rx_stats->su_txbf +=
			su_siga2->beamformed ? amsdu_subframe_cnt : 0;
		if (su_siga2->stbc && su_siga1->dcm &&
		    su_siga1->gi_and_he_ltf_size == HE_SU_4_LTF_3_2US_GI) {
			gp_rx_stats->su_4_ltf_0_8_gi += amsdu_subframe_cnt;
		} else {
			gp_rx_stats->su_stbc +=
				(su_siga2->stbc) ? amsdu_subframe_cnt : 0;
		}
		gp_rx_stats->su_retry += retry ? amsdu_subframe_cnt : 0;
		break;
	}
	case RX_BB_FORMAT_HE_MU: {
		esp_wifi_mu_siga1_t *mu_siga1 =
			(esp_wifi_mu_siga1_t *)(&mac_ctrl->he_siga1);
		esp_wifi_mu_siga2_t *mu_siga2 =
			(esp_wifi_mu_siga2_t *)(&mac_ctrl->he_siga2);
		if (is_new_ppdu) {
			gp_rx_stats->rx_mu_ppdu_cnt++;
		}
		gp_rx_stats->mu += amsdu_subframe_cnt;
		gp_rx_stats->mu_bw[mu_siga1->bw] += amsdu_subframe_cnt;
		gp_rx_stats->mu_stbc += (mu_siga2->stbc) ? amsdu_subframe_cnt :
							   0;
		if (mu_siga1->sigb_compression) {
			gp_rx_stats->mu_mimo += amsdu_subframe_cnt;
		} else {
			gp_rx_stats->mu_ofdma += amsdu_subframe_cnt;
		}
		gp_rx_stats->mu_retry += retry ? amsdu_subframe_cnt : 0;
		break;
	}
	case RX_BB_FORMAT_HE_ERSU: {
		esp_wifi_su_siga1_t *ersu_siga1 =
			(esp_wifi_su_siga1_t *)(&mac_ctrl->he_siga1);
		esp_wifi_su_siga2_t *ersu_siga2 =
			(esp_wifi_su_siga2_t *)(&mac_ctrl->he_siga2);
		gp_rx_stats->ersu += amsdu_subframe_cnt;
		gp_rx_stats->rx_mcs[ersu_siga1->he_mcs] += amsdu_subframe_cnt;
		gp_rx_stats->ersu_2sts +=
			(ersu_siga1->nsts_and_midamble_periodicity) ?
				amsdu_subframe_cnt :
				0;
		gp_rx_stats->ersu_dcm_txbf +=
			(ersu_siga1->dcm && ersu_siga2->beamformed) ?
				amsdu_subframe_cnt :
				0;
		gp_rx_stats->ersu_txbf +=
			(ersu_siga2->beamformed) ? amsdu_subframe_cnt : 0;
		gp_rx_stats->ersu_dcm +=
			(ersu_siga1->dcm) ? amsdu_subframe_cnt : 0;
		gp_rx_stats->ersu_retry += retry ? amsdu_subframe_cnt : 0;
		break;
	}
	case RX_BB_FORMAT_HE_TB:
		// gp_rx_stats->tb++;
		break;
	case RX_BB_FORMAT_VHT_MU:
		gp_rx_stats->vht_mu
			[0]
			[0]++; // TODO: increment a suitable vht_mu counter if more info available
		break;
	case RX_BB_FORMAT_LR:
		// Optionally track a specific field if present in g_rx_stats
		break;
	default:
		// Unknown format, do nothing
		break;
	}
}

void wifi_clear_rx_stats(void)
{
	pr_warn("================== clear rx statistics ==================\n");
	memset(gp_rx_stats, 0, sizeof(wifi_rx_stats_t));
}
EXPORT_SYMBOL(wifi_clear_rx_stats);

void wifi_get_rx_stats(struct espwl_sip *sip)
{
	int i = 0;
	uint32_t tot_mcs_cnt = 0;
	uint32_t retry_pct = 0;

	const char *dotb_rate_str[] = { "1M", "2M", "5.5M", "11M" };
	/* Order based on sip.h comment: 48M/24M/12M/6M/54M/36M/18M/9M */
	const char *legacy_rate_str[] = { "48M", "24M", "12M", "6M",
					  "54M", "36M", "18M", "9M" };

	if (!sip || !sip->wpub)
		return;

	wifi_stats_dbg(
		sip->wpub,
		"================== get rx statistics ==================\n");

	struct espwl_pci *wpub_pci = espwl_pci_priv(sip->wpub);

	uint8_t *stats_buffer = (uint8_t *)espwl_pci_get_txstats_addr(wpub_pci);

	/* hw stats are collected by target firmware.
	 * need to wait until feedback event is received, so this function is called in feedback event handler */
	wifi_hw_bfmee_sounding_stats_t *hw_bfmee_stats =
		(wifi_hw_bfmee_sounding_stats_t *)stats_buffer;
	wifi_hw_tb_stats_t *hw_tb_stats =
		(wifi_hw_tb_stats_t *)(stats_buffer +
				       sizeof(wifi_hw_bfmee_sounding_stats_t));
	wifi_hw_rx_stats_t *hw_rx_stats =
		(wifi_hw_rx_stats_t *)(stats_buffer +
				       sizeof(wifi_hw_bfmee_sounding_stats_t) +
				       sizeof(wifi_hw_tb_stats_t));

	wifi_print_hw_tb_stats(hw_tb_stats);
	wifi_print_rx_trig_sounding_stats();
	wifi_print_hw_bfmee_stats(hw_bfmee_stats);

	/* RX_BB_FORMAT_11B */
	if (gp_rx_stats->dotb) {
		retry_pct = (uint64_t)gp_rx_stats->dotb_retry * 10000LL /
			    gp_rx_stats->dotb;
		wifi_stats_dbg(
			sip->wpub,
			"11b(%u, ant0:%u, ant1:%u, retry:%u(%u.%02u%%))\n",
			gp_rx_stats->dotb, gp_rx_stats->dotb_ant0,
			gp_rx_stats->dotb_ant1, gp_rx_stats->dotb_retry,
			retry_pct / 100, retry_pct % 100);
	}

	/* RX_BB_FORMAT_11G (legacy) */
	if (gp_rx_stats->legacy) {
		retry_pct = (uint64_t)gp_rx_stats->legacy_retry * 10000LL /
			    gp_rx_stats->legacy;
		wifi_stats_dbg(
			sip->wpub,
			"legacy(%u, ant0:%u, ant1:%u, retry:%u(%u.%02u%%))\n",
			gp_rx_stats->legacy, gp_rx_stats->legacy_ant0,
			gp_rx_stats->legacy_ant1, gp_rx_stats->legacy_retry,
			retry_pct / 100, retry_pct % 100);
	}

	/* RX_BB_FORMAT_HT */
	if (gp_rx_stats->ht) {
		retry_pct = (uint64_t)gp_rx_stats->ht_retry * 10000LL /
			    gp_rx_stats->ht;
		tot_mcs_cnt += gp_rx_stats->ht;
		wifi_stats_dbg(
			sip->wpub,
			"ht(%u, ppdu:%u, stbc:%u, 2sts:%u, retry:%u(%u.%02u%%))\n",
			gp_rx_stats->ht, gp_rx_stats->ht_ppdu_cnt,
			gp_rx_stats->ht_stbc, gp_rx_stats->ht_2sts,
			gp_rx_stats->ht_retry, retry_pct / 100,
			retry_pct % 100);
		wifi_stats_dbg(sip->wpub, "ht_bw(20:%u, 40:%u)\n",
			       gp_rx_stats->ht_bw[0], gp_rx_stats->ht_bw[1]);
	}

	/* RX_BB_FORMAT_VHT */
	if (gp_rx_stats->vht) {
		retry_pct = (uint64_t)gp_rx_stats->vht_retry * 10000LL /
			    gp_rx_stats->vht;
		tot_mcs_cnt += gp_rx_stats->vht;
		wifi_stats_dbg(
			sip->wpub,
			"vht(%u, ppdu:%u, txbf:%u, stbc:%u, 2sts:%u, retry:%u(%u.%02u%%))\n",
			gp_rx_stats->vht, gp_rx_stats->vht_ppdu_cnt,
			gp_rx_stats->vht_txbf, gp_rx_stats->vht_stbc,
			gp_rx_stats->vht_2sts, gp_rx_stats->vht_retry,
			retry_pct / 100, retry_pct % 100);
		wifi_stats_dbg(sip->wpub,
			       "vht_bw(20:%u, 40:%u, 80:%u, 160:%u)\n",
			       gp_rx_stats->vht_bw[0], gp_rx_stats->vht_bw[1],
			       gp_rx_stats->vht_bw[2], gp_rx_stats->vht_bw[3]);
	}

	/* RX_BB_FORMAT_HE_SU */
	if (gp_rx_stats->su) {
		retry_pct = (uint64_t)gp_rx_stats->su_retry * 10000LL /
			    gp_rx_stats->su;
		tot_mcs_cnt += gp_rx_stats->su;
		wifi_stats_dbg(
			sip->wpub,
			"su(%u, ppdu:%u, txbf:%u, stbc:%u, 4ltf_0.8gi:%u, 2sts:%u, retry:%u(%u.%02u%%))\n",
			gp_rx_stats->su, gp_rx_stats->su_ppdu_cnt,
			gp_rx_stats->su_txbf, gp_rx_stats->su_stbc,
			gp_rx_stats->su_4_ltf_0_8_gi, gp_rx_stats->su_2sts,
			gp_rx_stats->su_retry, retry_pct / 100,
			retry_pct % 100);
		wifi_stats_dbg(sip->wpub,
			       "su_bw(20:%u, 40:%u, 80:%u, 160:%u)\n",
			       gp_rx_stats->su_bw[0], gp_rx_stats->su_bw[1],
			       gp_rx_stats->su_bw[2], gp_rx_stats->su_bw[3]);
	}

	/* RX_BB_FORMAT_HE_MU */
	if (gp_rx_stats->mu) {
		retry_pct = (uint64_t)gp_rx_stats->mu_retry * 10000LL /
			    gp_rx_stats->mu;
		wifi_stats_dbg(
			sip->wpub,
			"mu(%u, ppdu:%u, stbc:%u, mimo:%u, ofdma:%u, retry:%u(%u.%02u%%))\n",
			gp_rx_stats->mu, gp_rx_stats->rx_mu_ppdu_cnt,
			gp_rx_stats->mu_stbc, gp_rx_stats->mu_mimo,
			gp_rx_stats->mu_ofdma, gp_rx_stats->mu_retry,
			retry_pct / 100, retry_pct % 100);
		wifi_stats_dbg(sip->wpub,
			       "mu_bw(20:%u, 40:%u, 80:%u, 160:%u)\n",
			       gp_rx_stats->mu_bw[0], gp_rx_stats->mu_bw[1],
			       gp_rx_stats->mu_bw[2], gp_rx_stats->mu_bw[3]);
	}

	/* RX_BB_FORMAT_HE_ERSU */
	if (gp_rx_stats->ersu) {
		retry_pct = (uint64_t)gp_rx_stats->ersu_retry * 10000LL /
			    gp_rx_stats->ersu;
		tot_mcs_cnt += gp_rx_stats->ersu;
		wifi_stats_dbg(
			sip->wpub,
			"ersu(%u, txbf:%u, dcm:%u, dcm_txbf:%u, 2sts:%u, retry:%u(%u.%02u%%))\n",
			gp_rx_stats->ersu, gp_rx_stats->ersu_txbf,
			gp_rx_stats->ersu_dcm, gp_rx_stats->ersu_dcm_txbf,
			gp_rx_stats->ersu_2sts, gp_rx_stats->ersu_retry,
			retry_pct / 100, retry_pct % 100);
	}

	/* RX_BB_FORMAT_HE_TB */
	// if (gp_rx_stats->tb) {
	// 	wifi_stats_dbg(sip->wpub, "tb(%u)\n", gp_rx_stats->tb);
	// }

	/* RX_BB_FORMAT_VHT_MU */
	if (gp_rx_stats->vht_mu[0][0]) {
		wifi_stats_dbg(sip->wpub, "vht_mu(%u)\n",
			       gp_rx_stats->vht_mu[0][0]);
	}

	for (i = 0; i < sizeof(dotb_rate_str) / sizeof(dotb_rate_str[0]); i++) {
		if (!gp_rx_stats->rx_dotb_rate[i]) {
			continue;
		}
		uint32_t pct = (uint64_t)gp_rx_stats->rx_dotb_rate[i] *
			       10000LL / gp_rx_stats->dotb;
		wifi_stats_dbg(sip->wpub, "  %5s:%12u(%u.%02u%%)\n",
			       dotb_rate_str[i], gp_rx_stats->rx_dotb_rate[i],
			       pct / 100, pct % 100);
	}
	for (i = 0; i < sizeof(legacy_rate_str) / sizeof(legacy_rate_str[0]);
	     i++) {
		if (!gp_rx_stats->rx_legacy_rate[i]) {
			continue;
		}
		uint32_t pct = (uint64_t)gp_rx_stats->rx_legacy_rate[i] *
			       10000LL / gp_rx_stats->legacy;
		wifi_stats_dbg(sip->wpub, "  %5s:%12u(%u.%02u%%)\n",
			       legacy_rate_str[i],
			       gp_rx_stats->rx_legacy_rate[i], pct / 100,
			       pct % 100);
	}

	/* Print MCS distribution (common across HT/VHT/HE_SU/HE_ERSU) */
	if (tot_mcs_cnt > 0) {
		for (i = 0; i < 12; i++) {
			if (!gp_rx_stats->rx_mcs[i]) {
				continue;
			}
			uint32_t pct = (uint64_t)gp_rx_stats->rx_mcs[i] *
				       10000LL / tot_mcs_cnt;
			wifi_stats_dbg(sip->wpub, "  MCS%2d:%12u(%u.%02u%%)\n",
				       i, gp_rx_stats->rx_mcs[i], pct / 100,
				       pct % 100);
		}
	}

	/* print hw rx stats */
	wifi_print_hw_rx_stats(hw_rx_stats);
}
EXPORT_SYMBOL(wifi_get_rx_stats);

const char *wifi_tx_fail_error2str(bool tx_data_err, wifi_tx_fail_error_t error)
{
	const uint8_t error_type[7] = {
		0x00, 0x10, 0x20, 0x40, 0xa0, 0xb0, 0xc0
	};
	static char error_str[5] = {
		0,
	};
	uint8_t idx = (error & 0xf0) >> 4;
	if (tx_data_err) {
		memset(error_str, 0, 5);
		if (error == 0xf) {
			return "???";
		} else {
			sprintf(error_str, "0x%02x",
				error_type[idx] |
					(error & 0xf)); //map to the real code
		}
		return error_str;
	}

	switch (error) {
	case TEST_TX_FAIL_ERROR_H00:
		return "0x00";
	case TEST_TX_FAIL_ERROR_H80:
		return "ABORT";
	case TEST_TX_FAIL_ERROR_H81:
		return "ABORT_BCN";
	case TEST_TX_FAIL_ERROR_H82:
		return "FCS";
	case TEST_TX_FAIL_ERROR_H83:
		return "SF";
	case TEST_TX_FAIL_ERROR_H4X:
		return "0x4x_BB";
	case TEST_TX_FAIL_ERROR_H5X:
		return "0x5x_BB";
	case TEST_TX_FAIL_ERROR_HCX:
		return "0xCx_MAC";
	case TEST_TX_FAIL_ERROR_HEX:
		return "0xEx_MAC_SEC";
	case TEST_TX_FAIL_ERROR_HFX:
		return "0xFx_MAC_SEC";
	case TEST_TX_FAIL_ERROR_HXX:
		return "Others";
	default:
		return "Undefined";
	}
}

const char *wifi_tx_fail_match2str(wifi_tx_fail_match_t match)
{
	switch (match) {
	case TEST_RX_SUCCESS:
		return "MATCH";
	case TEST_RX_DA_UNMATCH:
		return "DA_UNMATCH";
	case TEST_RX_TYPE_UNMATCH:
		return "TYPE_UNMATCH";
	case TEST_RX_TIMEOUT:
		return "TIMEOUT";
	case TEST_RX_MATRIX_ABNORMAL:
		return "MATRIX_ABNORMAL";
	case TEST_RX_MAX:
		return "MAX";
	}
	return "Undefined";
}

const char *wifi_tx_fail_state2str(wifi_tx_fail_state_t state)
{
	switch (state) {
	case TEST_TX_SUCCESS:
		return "TX Success";
	case TEST_TX_FAIL_RTS:
		return "TX RTS";
	case TEST_TX_WAIT_CTS: //RX
		return "Wait CTS";
	case TEST_TX_FAIL_CTS:
		return "TX RTS";
	case TEST_TX_FAIL_DATA:
		return "TX DATA";
	case TEST_TX_WAIT_ACK: //RX
		return "Wait ACK/BA";
	case TEST_TX_NDP_ERR:
		return "NDP ERR";
	case TEST_TX_NDPA_ERR:
		return "NDPA ERR";
	case TEST_TX_BAR_ERR:
		return "BAR ERR";
	case TEST_TX_ADDBA_ERR:
		return "ADDBA ERR";
	case TEST_TX_FAIL_MAX:
		return "Undefined";
	}
	return "Undefined";
}

/* DDR stats memory layout
 * +------------------+
 * | wifi_hw_bfmee_sounding_stats_t |
 * | wifi_hw_tb_stats_t |
 * | wifi_hw_rx_stats_t |

 * | wifi_tx_stats_t[0] |
 * | wifi_tx_fail_stats_t[0][TEST_TX_FAIL_MAX] |
 * | wifi_tx_tb_stats_t[0] |
 * | ... |
 * | wifi_tx_stats_t[N] |
 * | wifi_tx_fail_stats_t[N][TEST_TX_FAIL_MAX] |
 * | wifi_tx_tb_stats_t[N] |
 * +------------------+
 */
void wifi_get_tx_stats(struct espwl_sip *sip)
{
	if (!sip || !sip->wpub)
		return;

	enum nl80211_band band = sip->wpub->hw->conf.chandef.chan->band;

	struct espwl_pci *wpub_pci = espwl_pci_priv(sip->wpub);

	uint8_t *stats_buffer = (uint8_t *)espwl_pci_get_txstats_addr(wpub_pci);

	/* hw stats are collected by target firmware.
	 * need to wait until feedback event is received, so this function is called in feedback event handler */
	wifi_hw_bfmee_sounding_stats_t *hw_bfmee_stats =
		(wifi_hw_bfmee_sounding_stats_t *)stats_buffer;
	wifi_hw_tb_stats_t *hw_tb_stats =
		(wifi_hw_tb_stats_t *)(stats_buffer +
				       sizeof(wifi_hw_bfmee_sounding_stats_t));
	wifi_hw_rx_stats_t *hw_rx_stats =
		(wifi_hw_rx_stats_t *)(stats_buffer +
				       sizeof(wifi_hw_bfmee_sounding_stats_t) +
				       sizeof(wifi_hw_tb_stats_t));

	/* tx stats are collected by host driver */
	uint32_t hw_stats_size = sizeof(wifi_hw_bfmee_sounding_stats_t) +
				 sizeof(wifi_hw_tb_stats_t) +
				 sizeof(wifi_hw_rx_stats_t);
	uint8_t *tx_stats_start = stats_buffer + hw_stats_size;
	uint32_t tx_stats_size =
		sizeof(wifi_tx_stats_t) +
		TEST_TX_FAIL_MAX * sizeof(wifi_tx_fail_stats_t) +
		sizeof(wifi_tx_tb_stats_t);

	wifi_stats_dbg(
		sip->wpub,
		"================== get tx statistics ==================\n");
	// wifi_stats_dbg(sip->wpub, "hw_stats_size:%d, tx_stats_size:%d\n", hw_stats_size, tx_stats_size);

	wifi_print_hw_tb_stats(hw_tb_stats);
	wifi_print_rx_trig_sounding_stats();
	wifi_print_hw_bfmee_stats(hw_bfmee_stats);

	/* tx stats */
	int8_t txq;
	int8_t i, k, ii, h, j, k_err;
	int8_t i_ofdm, i_mcs, i_cbw;
	for (txq = 0; txq < WIFI_ACI_MAX; txq++) {
		uint8_t tx_level =
			2; /* default to 2, currently no way to get txq level yet */
		uint32_t tot_tx_times = 0;
		uint32_t tot_tx_edca = 0;
		uint32_t tot_fail = 0;
		uint32_t tot_no_ack = 0;
		uint8_t tx_rts_per = 0;
		bool evt_txq = false;

		wifi_tx_stats_t *tx_stats =
			(wifi_tx_stats_t *)(tx_stats_start +
					    txq * tx_stats_size);
		wifi_tx_fail_stats_t *tx_fail[TEST_TX_FAIL_MAX] = { 0 };
		for (i = 0; i < TEST_TX_FAIL_MAX; i++) {
			tx_fail[i] =
				(wifi_tx_fail_stats_t
					 *)((uint8_t *)tx_stats +
					    sizeof(wifi_tx_stats_t) +
					    i * sizeof(wifi_tx_fail_stats_t));
		}
		wifi_tx_tb_stats_t *tx_tb =
			(wifi_tx_tb_stats_t
				 *)((uint8_t *)tx_fail +
				    TEST_TX_FAIL_MAX *
					    sizeof(wifi_tx_fail_stats_t));

		evt_txq = (txq >= 9);
		tot_tx_times =
			tx_level ? tx_stats->tot_tx_times :
				   (tx_stats->tb_times + tx_stats->tx_enable -
				    tx_stats->tb_last); //TB + EDCA
		if (tot_tx_times == 0) {
			continue;
		}

		if (!tx_level) {
			/* TB */
			wifi_stats_dbg(
				sip->wpub,
				"aci:%u, tb(suc:%d, ack:%d, err:%d), "
				"count(suc:%d, ack:%d, err:%d, tot:%d, max_sent:%d)\n",
				txq, tx_tb->complete_suc_tb,
				tx_tb->complete_ack_tb, tx_tb->complete_err_tb,
				tx_tb->complete_tb_suc_count,
				tx_tb->complete_tb_ack_count,
				tx_tb->complete_tb_err_count,
				tx_tb->complete_tb_tot_count,
				tx_tb->complete_tb_pack_sent);
		}

		tot_fail = 0;
		for (k = 0; k < TEST_TX_FAIL_MAX; k++) {
			tot_fail += tx_fail[k]->count;
		}
		tot_tx_edca = tx_level ?
				      (tot_tx_times - tx_stats->tb_times) :
				      (tx_stats->tx_enable - tx_stats->tb_last);
		tx_rts_per =
			tot_tx_edca ?
				(tx_stats->tx_rts_cnt * 100 / tot_tx_edca) :
				0;
		wifi_stats_dbg(
			sip->wpub,
			"(test)aci:%u, enable:%d, complete:%d, tb_times:%d, tb_last:%d, "
			"edca:%d(data:%d/%d%%, rts:%d/%d%%, cts:%d/%d%%), "
			"succ:%d, fail(%d,%d,%d, cts:%d/%d%%, ack:%d/%d%%, tot:%d, %d%%), "
			"edca(ack:%d, ba:%d), tb(hw-ba:%d), bar:%d\n",
			txq, tx_level ? tot_tx_times : tx_stats->tx_enable,
			tx_stats->tx_complete, tx_stats->tb_times,
			tx_stats->tb_last,
			tot_tx_edca, //edca
			(tot_tx_edca - tx_stats->tx_rts_cnt),
			100 - tx_rts_per, //lv2: tx data
			tx_stats->tx_rts_cnt, tx_rts_per, //lv2: tx rts
			tx_stats->tx_cts_cnt,
			tot_tx_edca ?
				(tx_stats->tx_cts_cnt * 100 / tot_tx_edca) :
				0, //lv2: tx cts2self
			tx_fail[0]->count, //suc
			tx_fail[1]->count, //tx rts fail
			tx_fail[3]->count, //tx cts fail
			tx_fail[4]->count, //tx data fail
			tx_fail[2]->count,
			tx_stats->tx_rts_cnt ?
				(tx_fail[2]->count * 100 /
				 (tx_level ? tx_stats->tx_rts_cnt :
					     tot_tx_edca)) :
				0, //rx cts
			tx_fail[5]->count,
			tx_fail[5]->count * 100 /
				(tx_level ? (tot_tx_times - tx_fail[2]->count) :
					    tot_tx_times), //rx ack
			tot_fail, tot_fail * 100 / tot_tx_times,
			tx_stats->rx_ack, tx_stats->rx_ba,
			tx_stats->tb_rx_ba, //including ACKs
			tx_stats->tx_bar);

		//ul-len utilization
		if (tx_stats->tb_times) {
			wifi_stats_dbg(
				sip->wpub,
				"(test)tb_ullen_utilization(max:%d%%, min:%d%%, avg:%d%%)\n",
				0, //(int)(tx_stats->max_tb_ullen_util * 100),
				0, //(int)(tx_stats->min_tb_ullen_util * 100),
				0); //tx_stats->tb_times ? (int)(tx_stats->tot_tb_ullen_util * 100 / tx_stats->tb_times) : 0);
		}

		//only lv2
		if (tx_level && !evt_txq) {
			tot_no_ack = tx_fail[0]->count - tx_stats->rx_ack -
				     tx_stats->rx_ba - tx_stats->tb_rx_ba;
			wifi_stats_dbg(
				sip->wpub,
				"(test)tot_tx_mpdu:%d, tx_succ:%d, tot_no_ack:%d, max_tx_mpdu:%d(winFull:%d, %d%%), min_tx_mpdu:%d, "
				"fifo_cnt(max:%d, min:%d, avg:%d), "
				"backoff(max:%d, avg:%d), "
				"backoff_thr:%d(cnt:%d, %d%%), "
				"max_ecw:%d(cnt:%d, %d%%), succ:%d%%\n",
				tx_stats->tot_tx_mpdu, tx_stats->tx_succ,
				tot_no_ack, tx_stats->max_tx_mpdu,
				tx_stats->max_tx_mpdu_64_occurences,
				tx_stats->max_tx_mpdu_64_occurences * 100 /
					tot_tx_times,
				tx_stats->min_tx_mpdu, tx_stats->max_fifo_cnt,
				tx_stats->min_fifo_cnt,
				(int)(tx_stats->tot_fifo_cnt / tot_tx_times),
				tx_stats->max_backoff,
				(int)(tx_stats->tot_backoff / tot_tx_times), 0,
				tx_stats->bad_backoff_occurences,
				tx_stats->bad_backoff_occurences * 100 /
					(tot_tx_times - tx_stats->tb_times),
				tx_stats->max_ecw, tx_stats->max_ecw_occurences,
				tx_stats->max_ecw_occurences * 100 /
					(tot_tx_times - tx_stats->tb_times),
				tx_stats->tot_tx_mpdu ?
					(tx_stats->tx_succ * 100 /
					 tx_stats->tot_tx_mpdu) :
					0);

			if (tot_no_ack !=
			    tx_stats->tot_tx_mpdu -
				    tx_stats->tot_tx_mpdu_need_ack) {
				wifi_stats_dbg(
					sip->wpub,
					"(stats)unexpected, tot_tx_mpdu:%d, tot_tx_mpdu_need_ack:%d, tot_no_ack:%d/%d\n",
					tx_stats->tot_tx_mpdu,
					tx_stats->tot_tx_mpdu_need_ack,
					tot_no_ack,
					(int)(tx_stats->tot_tx_mpdu -
					      tx_stats->tot_tx_mpdu_need_ack));
			}
			if (tx_stats->max_ecw >= 10) {
				// dbg_dump_all_backup_ppdu_logger();
			}
		} //lv2 end

		/* tx format and rate stats */
		uint32_t tot_tx_format_cnt = 0;
		uint32_t tot_tx_rate_cnt[4] = {
			0,
		};
		uint32_t tot_tx_format_cnt_he = 0;
		const char *format_str[RX_BB_FORMAT_MAX] = {
			"11b",	"11a/g", "ht",	 "vht",	  "hesu",
			"hemu", "ersu",	 "hetb", "vhtmu", "lr"
		};

		for (ii = 0; ii < RX_BB_FORMAT_MAX; ii++) {
			if (ii == RX_BB_FORMAT_HE_MU ||
			    ii == RX_BB_FORMAT_VHT_MU) {
				//ignore HE-MU
				continue;
			}
			tot_tx_format_cnt = tx_stats->tx_format_cnt[ii] +
					    tx_stats->tx_format_fail_cnt[ii];
			if (!tot_tx_format_cnt) {
				continue;
			}
			wifi_stats_dbg(sip->wpub,
				       "(format)%5s:%8d(%d%%, succ:%d%%)\n",
				       format_str[ii], tot_tx_format_cnt,
				       tot_tx_format_cnt * 100 / tot_tx_times,
				       tot_tx_format_cnt ?
					       (tx_stats->tx_format_cnt[ii] *
						100 / tot_tx_format_cnt) :
					       0);
		}

		/* 11b */
		tot_tx_format_cnt =
			tx_stats->tx_format_cnt[RX_BB_FORMAT_11B] +
			tx_stats->tx_format_fail_cnt[RX_BB_FORMAT_11B];
		if (band == NL80211_BAND_2GHZ && tot_tx_format_cnt > 0) {
			tot_tx_rate_cnt[0] = tx_stats->tx_rate[0] +
					     tx_stats->tx_fail_rate[0]; //1M
			tot_tx_rate_cnt[1] = tx_stats->tx_rate[1] +
					     tx_stats->tx_fail_rate[1] +
					     tx_stats->tx_rate[5] +
					     tx_stats->tx_fail_rate[5]; //2M
			tot_tx_rate_cnt[2] = tx_stats->tx_rate[2] +
					     tx_stats->tx_fail_rate[2] +
					     tx_stats->tx_rate[6] +
					     tx_stats->tx_fail_rate[6]; //5.5M
			tot_tx_rate_cnt[3] = tx_stats->tx_rate[3] +
					     tx_stats->tx_fail_rate[3] +
					     tx_stats->tx_rate[7] +
					     tx_stats->tx_fail_rate[7]; //11M

			wifi_stats_dbg(
				sip->wpub,
				"(11b)1M:%d(%d%%, succ:%d%%), 2M:%d(%d%%, succ:%d%%), "
				"5.5M:%d(%d%%, succ:%d%%), 11M:%d(%d%%, succ:%d%%)\n",
				tot_tx_rate_cnt[0],
				tot_tx_format_cnt ? (tot_tx_rate_cnt[0] * 100 /
						     tot_tx_format_cnt) :
						    0,
				tot_tx_rate_cnt[0] ?
					(tx_stats->tx_rate[0] * 100 /
					 tot_tx_rate_cnt[0]) :
					0,
				//2M
				tot_tx_rate_cnt[1],
				tot_tx_format_cnt ? (tot_tx_rate_cnt[1] * 100 /
						     tot_tx_format_cnt) :
						    0,
				tot_tx_rate_cnt[1] ?
					((tx_stats->tx_rate[1] +
					  tx_stats->tx_rate[5]) *
					 100 / tot_tx_rate_cnt[1]) :
					0,
				//5.5M
				tot_tx_rate_cnt[2],
				tot_tx_format_cnt ? (tot_tx_rate_cnt[2] * 100 /
						     tot_tx_format_cnt) :
						    0,
				tot_tx_rate_cnt[2] ?
					((tx_stats->tx_rate[2] +
					  tx_stats->tx_rate[6]) *
					 100 / tot_tx_rate_cnt[2]) :
					0,
				//11M
				tot_tx_rate_cnt[3],
				tot_tx_format_cnt ? (tot_tx_rate_cnt[3] * 100 /
						     tot_tx_format_cnt) :
						    0,
				tot_tx_rate_cnt[3] ?
					((tx_stats->tx_rate[3] +
					  tx_stats->tx_rate[7]) *
					 100 / tot_tx_rate_cnt[3]) :
					0);
		}
		/* 11a, 11g */
		tot_tx_format_cnt =
			tx_stats->tx_format_cnt[RX_BB_FORMAT_11G] +
			tx_stats->tx_format_fail_cnt[RX_BB_FORMAT_11G];
		if (tot_tx_format_cnt > 0) {
			int ofdm_rate[8] = { 6, 9, 12, 18, 24, 36, 48, 54 };
			int ofdm_rate_idx[8] = {
				WIFI_PHY_RATE_6M,  WIFI_PHY_RATE_9M,
				WIFI_PHY_RATE_12M, WIFI_PHY_RATE_18M,
				WIFI_PHY_RATE_24M, WIFI_PHY_RATE_36M,
				WIFI_PHY_RATE_48M, WIFI_PHY_RATE_54M
			};
			for (i_ofdm = 0; i_ofdm < 8; i_ofdm++) {
				tot_tx_rate_cnt[0] =
					tx_stats->tx_rate[ofdm_rate_idx[i_ofdm]] +
					tx_stats->tx_fail_rate
						[ofdm_rate_idx[i_ofdm]];
				if (!tot_tx_rate_cnt[0]) {
					continue;
				}
				wifi_stats_dbg(
					sip->wpub,
					"(11a/11g)%3dM:%8d(%d%%, succ:%d%%)\n",
					ofdm_rate[i_ofdm], tot_tx_rate_cnt[0],
					tot_tx_format_cnt ?
						(tot_tx_rate_cnt[0] * 100 /
						 tot_tx_format_cnt) :
						0,
					tot_tx_rate_cnt[0] ?
						(tx_stats->tx_rate
							 [ofdm_rate_idx[i_ofdm]] *
						 100 / tot_tx_rate_cnt[0]) :
						0);
			}
		}
		/* ht or vht */
		tot_tx_format_cnt = MAX(
			tx_stats->tx_format_cnt[RX_BB_FORMAT_HT] +
				tx_stats->tx_format_fail_cnt[RX_BB_FORMAT_HT],
			tx_stats->tx_format_cnt[RX_BB_FORMAT_VHT] +
				tx_stats->tx_format_fail_cnt[RX_BB_FORMAT_VHT]);
		//lr
		tot_tx_format_cnt = MAX(
			tot_tx_format_cnt,
			tx_stats->tx_format_cnt[RX_BB_FORMAT_LR] +
				tx_stats->tx_format_fail_cnt[RX_BB_FORMAT_LR]);
		/* he */
		tot_tx_format_cnt_he =
			tx_stats->tx_format_cnt[RX_BB_FORMAT_HE_SU] +
			tx_stats->tx_format_fail_cnt[RX_BB_FORMAT_HE_SU];
		tot_tx_format_cnt_he +=
			tx_stats->tx_format_cnt[RX_BB_FORMAT_HE_ERSU] +
			tx_stats->tx_format_fail_cnt[RX_BB_FORMAT_HE_ERSU];
		tot_tx_format_cnt_he +=
			tx_stats->tx_format_cnt[RX_BB_FORMAT_HE_TB] +
			tx_stats->tx_format_fail_cnt[RX_BB_FORMAT_HE_TB];
		tot_tx_format_cnt =
			MAX(tot_tx_format_cnt, tot_tx_format_cnt_he);
		if (tot_tx_format_cnt > 0) {
			for (i_mcs = 0; i_mcs < 12; i_mcs++) {
				tot_tx_rate_cnt[0] =
					tx_stats->tx_rate[i_mcs +
							  WIFI_PHY_RATE_MCS0_LGI] +
					tx_stats->tx_fail_rate
						[i_mcs + WIFI_PHY_RATE_MCS0_LGI];
				if (!tot_tx_rate_cnt[0]) {
					continue;
				}
				wifi_stats_dbg(
					sip->wpub,
					"MCS%d:%12d(%d%%, succ:%d%%)\n", i_mcs,
					tot_tx_rate_cnt[0],
					tot_tx_format_cnt ?
						(tot_tx_rate_cnt[0] * 100 /
						 tot_tx_format_cnt) :
						0,
					tot_tx_rate_cnt[0] ?
						(tx_stats->tx_rate
							 [i_mcs +
							  WIFI_PHY_RATE_MCS0_LGI] *
						 100 / tot_tx_rate_cnt[0]) :
						0);
			}
			/* LDPC */
			tot_tx_rate_cnt[0] = tx_stats->tx_ldpc_cnt +
					     tx_stats->tx_ldpc_fail_cnt;
			if (tot_tx_rate_cnt[0]) {
				wifi_stats_dbg(
					sip->wpub,
					"LDPC:%12d(%d%%, succ:%d%%, succ:%d, fail:%d)\n",
					tot_tx_rate_cnt[0],
					tot_tx_format_cnt ?
						(tot_tx_rate_cnt[0] * 100 /
						 tot_tx_format_cnt) :
						0,
					tot_tx_rate_cnt[0] ?
						(tx_stats->tx_ldpc_cnt * 100 /
						 tot_tx_rate_cnt[0]) :
						0,
					tx_stats->tx_ldpc_cnt,
					tx_stats->tx_ldpc_fail_cnt);
			}
			/* STBC */
			tot_tx_rate_cnt[1] = tx_stats->tx_stbc_cnt +
					     tx_stats->tx_stbc_fail_cnt;
			if (tot_tx_rate_cnt[1]) {
				wifi_stats_dbg(
					sip->wpub,
					"STBC:%12d(%d%%, succ:%d%%)\n",
					tot_tx_rate_cnt[1],
					tot_tx_format_cnt ?
						(tot_tx_rate_cnt[1] * 100 /
						 tot_tx_format_cnt) :
						0,
					tot_tx_rate_cnt[1] ?
						(tx_stats->tx_stbc_cnt * 100 /
						 tot_tx_rate_cnt[1]) :
						0);
			}
			/* TXBF */
			tot_tx_rate_cnt[2] =
				tx_stats->txbf_cnt + tx_stats->txbf_fail_cnt;
			if (tot_tx_rate_cnt[2]) {
				wifi_stats_dbg(
					sip->wpub,
					"TXBF:%12d(%d%%, succ:%d%%)\n",
					tot_tx_rate_cnt[2],
					tot_tx_format_cnt ?
						(tot_tx_rate_cnt[2] * 100 /
						 tot_tx_format_cnt) :
						0,
					tot_tx_rate_cnt[2] ?
						(tx_stats->txbf_cnt * 100 /
						 tot_tx_rate_cnt[2]) :
						0);
			}
			/* CBW */
			for (i_cbw = 0; i_cbw < 4; i_cbw++) {
				tot_tx_rate_cnt[2] =
					tx_stats->tx_cbw_cnt[i_cbw] +
					tx_stats->tx_cbw_fail_cnt[i_cbw];
				wifi_stats_dbg(
					sip->wpub,
					"CBW[%d]:%12d(%d%%, succ:%d%%)\n",
					i_cbw, tot_tx_rate_cnt[2],
					tot_tx_format_cnt ?
						(tot_tx_rate_cnt[2] * 100 /
						 tot_tx_format_cnt) :
						0,
					tot_tx_rate_cnt[2] ?
						(tx_stats->tx_cbw_cnt[i_cbw] *
						 100 / tot_tx_rate_cnt[2]) :
						0);
			}
		}

		wifi_stats_dbg(
			sip->wpub,
			"(test)aci:%u, txFrames:%d, s-mpdu:%d(%d%%), "
			"bitmap(max:%d, min:%d, tot:%d, avg:%d), "
			"retry(edca:%d, tb:%d, %d%%, logger_retry:%d, %d%%), collision:%d, timeout:%d\n",
			txq, tx_stats->tx_succ, tx_stats->rx_ack,
			tot_tx_times ? (tx_stats->rx_ack * 100 / tot_tx_times) :
				       0,
			tx_stats->rx_max_bitmap, tx_stats->rx_min_bitmap,
			tx_stats->rx_tot_bitmap,
			tx_stats->rx_tot_bitmap ?
				(int)(tx_stats->rx_tot_bitmap /
				      (tx_stats->tb_rx_ba + tx_stats->rx_ba)) :
				0,
			tx_stats->retry_edca, tx_stats->retry_tb,
			tx_stats->tx_succ ?
				((tx_stats->retry_edca + tx_stats->retry_tb) *
				 100 / tx_stats->tx_succ) :
				0, //sw retry
			tx_stats->tot_tx_mpdu_retry,
			tx_level ? (tx_stats->tot_tx_mpdu_retry * 100 /
				    tx_stats->tot_tx_mpdu) :
				   0, //logger retry
			tx_stats->collision, tx_stats->timeout);

		if (!tx_level) {
			int tot_rtt_ms = tx_stats->tx_tot_rtt / 1000;
			wifi_stats_dbg(
				sip->wpub,
				"(test)aci:%u, seqno_rtt[%d,%d], hw_rtt[%d, %d], muedca[enable:%d, times:%d, %d, %d, tot:%d], avg:%d ms, tot:%d secs\n",
				txq, tx_stats->tx_seq_min_rtt,
				tx_stats->tx_seq_max_rtt, tx_stats->tx_min_rtt,
				tx_stats->tx_max_rtt,
				tx_stats->tx_muedca_enable,
				tx_stats->muedca_times,
				(int)(tx_stats->tx_min_muedca_time / 1000),
				(int)(tx_stats->tx_max_muedca_time / 1000),
				(int)(tx_stats->tx_tot_muedca_time / 1000), //ms
				tot_rtt_ms / tot_tx_times, //ms
				tot_rtt_ms / 1000); //seconds
		}
		/* fail state */
		for (h = 1; h < TEST_TX_FAIL_MAX; h++) { //state
			for (j = 0; j < TEST_RX_MAX; j++) { //match
				for (k_err = 0; k_err < TEST_TX_FAIL_ERROR_MAX;
				     k_err++) { //error
					if (tx_fail[h]->match[j][k_err]) {
						wifi_stats_dbg(
							sip->wpub,
							"(test)[%d][%d][%2d](%16s + %16s + %16s)%3d/%3d(%d%%)\n",
							h, j, k_err,
							wifi_tx_fail_state2str(
								h),
							wifi_tx_fail_match2str(
								j),
							wifi_tx_fail_error2str(
								(h == TEST_TX_FAIL_DATA ||
								 h == TEST_TX_FAIL_RTS),
								k_err),
							tx_fail[h]->match[j]
									 [k_err],
							tx_fail[h]->count,
							tx_fail[h]->count ?
								(tx_fail[h]->match
									 [j]
									 [k_err] *
								 100 /
								 tx_fail[h]
									 ->count) :
								0);
					}
				}
			}
		}

		if (tx_level && !evt_txq) {
			/*
			* discard due to lifetime expired or RTS TX times reach the limit;
			* discard_eb_tid[0]: count primary TID[7, 5, 0, 1]
			* discard_eb_tid[1]: count second  TID[6, 4, 3, 2][8]
			*/
			wifi_stats_dbg(
				sip->wpub,
				"(test)aci:%u, discard_eb_tid(0):%d/%d%%, discard_eb_tid(1):%d/%d%%, discard_causedby_rtslimit:%d/%d%%\n",
				txq, tx_stats->discard_eb_tid[0],
				(tx_stats->discard_eb_tid[0] * 100 /
				 (tx_stats->discard_eb_tid[0] +
				  tx_stats->tx_succ)),
				tx_stats->discard_eb_tid[1],
				(tx_stats->discard_eb_tid[1] * 100 /
				 (tx_stats->discard_eb_tid[1] +
				  tx_stats->tx_succ)),
				tx_stats->rts_discard_cnt,
				(tx_stats->discard_eb_tid[0] +
				 tx_stats->discard_eb_tid[1]) ?
					(tx_stats->rts_discard_cnt * 100 /
					 (tx_stats->discard_eb_tid[0] +
					  tx_stats->discard_eb_tid[1])) :
					0);
		}
		if (tx_fail[TEST_TX_FAIL_RTS]->count ||
		    tx_fail[TEST_TX_FAIL_CTS]->count ||
		    tx_fail[TEST_TX_FAIL_DATA]->count) {
			wifi_stats_dbg(
				sip->wpub,
				"(stats)unexpected, TX_FAIL_RTS:%d, TX_FAIL_CTS:%d, TX_FAIL_DATA:%d\n",
				tx_fail[TEST_TX_FAIL_RTS]->count,
				tx_fail[TEST_TX_FAIL_CTS]->count,
				tx_fail[TEST_TX_FAIL_DATA]->count);
		}
		if (tx_fail[TEST_TX_NDP_ERR]->count ||
		    tx_fail[TEST_TX_NDPA_ERR]->count ||
		    tx_fail[TEST_TX_BAR_ERR]->count ||
		    tx_fail[TEST_TX_ADDBA_ERR]->count) {
			wifi_stats_dbg(
				sip->wpub,
				"(stats)unexpected, TX_NDP_ERR:%d, TX_NDPA_ERR:%d, TX_BAR_ERR:%d, TX_ADDBA_ERR:%d\n",
				tx_fail[TEST_TX_NDP_ERR]->count,
				tx_fail[TEST_TX_NDPA_ERR]->count,
				tx_fail[TEST_TX_BAR_ERR]->count,
				tx_fail[TEST_TX_ADDBA_ERR]->count);
		}

		//count sw trace full
		if (!evt_txq) {
			// wifi_stats_dbg(sip->wpub, "(trace)aci:%u, trace_full_count:%d(%.2f%%)\n", txq, g_sw_trace_full_count[txq], tx_stats->tx_succ ? ((float) g_sw_trace_full_count[txq] / (float) tx_stats->tx_succ * 100): 0);
		}
		if (!tx_level || evt_txq) {
			if (!tx_level) {
				//LV0
				wifi_stats_dbg(
					sip->wpub,
					"(test)aci:%u, complete_txbf:%d(%d%%)\n",
					txq, tx_stats->tx_complete_txbf,
					(tx_stats->tx_complete_txbf * 100 /
					 tx_stats->tx_complete));
			}
			//tx_sounding: VO and lv0
			//both sta and softap use ifx0-ndpa
			if ((txq & 0x3) == WIFI_ACI_VO ||
			    (evt_txq && txq == 9)) {
				wifi_stats_dbg(sip->wpub, "\n");
				// print_tx_sounding(WIFI_IF_STA, 0, &tx_stats);
				// for (int8_t peer_id = 1; peer_id < ESP_WIFI_MAX_CONN_NUM; peer_id ++) {
				//     print_tx_sounding(WIFI_IF_AP, peer_id, NULL);
				// }
			}
			if (txq == 9) {
				// STA interface
				wifi_stats_dbg(sip->wpub,
					       "(test)rx_bcn_miss_isr:%d\n",
					       tx_stats->rx_bcn_miss_isr);
			}
		}
		wifi_stats_dbg(sip->wpub, "\n");
	}

	wifi_print_hw_rx_stats(hw_rx_stats);
}
EXPORT_SYMBOL(wifi_get_tx_stats);

void wifi_enable_tx_stats(bool enable)
{
	if (enable) {
		pr_warn("================== enable tx statistics ==================\n");
	} else {
		pr_warn("================== disable tx statistics ==================\n");
	}
}
EXPORT_SYMBOL(wifi_enable_tx_stats);

void wifi_clear_tx_stats(struct espwl_sip *sip)
{
	pr_warn("================== clear tx statistics ==================\n");
	struct espwl_pci *wpub_pci = espwl_pci_priv(sip->wpub);

	uint8_t *stats_buffer = (uint8_t *)espwl_pci_get_txstats_addr(wpub_pci);
	memset(stats_buffer, 0, PCIE_TX_STATS_SIZE);
}
EXPORT_SYMBOL(wifi_clear_tx_stats);

void wifi_print_tx_stats(wifi_tx_stats_t *tx_stats)
{
}

#ifdef ESPWL_HE_OPER_BEACON_SYNC
/* Set in espwl_sip_rx_dma_pkt_process when skb is our beacon; read after ieee80211_rx. */
static bool s_rx_was_our_beacon;
/* Parsed HE oper params from last our-beacon; valid only when s_rx_was_our_beacon was true. */
static u32 s_beacon_he_oper_params;
static bool s_beacon_he_oper_found;

/* HE Operation IE: Extension ID 36 (WLAN_EID_EXT_HE_OPERATION), payload has he_oper_params (__le32) at offset 1. */
#define ESPWL_EID_EXTENSION 255
#define ESPWL_EID_EXT_HE_OPERATION 36
#define BEACON_FIXED_LEN \
	36 /* 802.11 mgmt header 24 + beacon timestamp(8) + interval(2) + capab(2) */

/**
 * espwl_parse_beacon_he_oper - Parse HE Operation element from beacon variable part.
 * @frame: pointer to 802.11 beacon frame (management header + beacon fixed part + variable)
 * @frame_len: total length of frame from @frame to end of skb.
 * @out_params: on success, he_oper_params (host byte order) is written here.
 * Return: true if HE Operation IE was found and @out_params is valid, false otherwise.
 */
static bool espwl_parse_beacon_he_oper(const u8 *frame, size_t frame_len,
				       u32 *out_params)
{
	const u8 *var_part;
	size_t var_len;
	const u8 *pos, *end;

	if (frame_len <= BEACON_FIXED_LEN || !out_params)
		return false;
	var_part = frame + BEACON_FIXED_LEN;
	var_len = frame_len - BEACON_FIXED_LEN;

	pos = var_part;
	end = var_part + var_len;
	while (pos + 2 <= end) {
		u8 id = pos[0];
		u8 len = pos[1];

		if (pos + 2 + len > end)
			break;
		if (id == ESPWL_EID_EXTENSION && len >= 1 + 4 &&
		    pos[2] == ESPWL_EID_EXT_HE_OPERATION) {
			/* he_oper_params: 4 bytes little-endian at pos+3 (no unaligned header dependency) */
			*out_params = (u32)pos[3] | ((u32)pos[4] << 8) |
				      ((u32)pos[5] << 16) | ((u32)pos[6] << 24);
			return true;
		}
		pos += 2 + len;
	}
	return false;
}
#endif /* ESPWL_HE_OPER_BEACON_SYNC */

/*	parse mac_rx_ctrl and return length */
static int espwl_sip_parse_mac_rx_info(struct espwl_sip *sip,
				       struct espwl_mac_rx_ctrl *mac_ctrl,
				       struct sk_buff *skb,
				       espwl_rx_mpdu_info_t *rx_mpdu_info)
{
	struct ieee80211_rx_status *rx_status = NULL;
	struct ieee80211_hdr *hdr;
	int avg_signal;
	struct espwl_channel ch;

	rx_status = IEEE80211_SKB_RXCB(skb);

	/**
	 * Parse actual channel number and band from channel field (8-bit logical ID) received from MAC layer
	 *
	 * mac_ctrl->channel is an 8-bit logical ID (channel_band_map) that needs to be
	 * reverse mapped to actual channel number:
	 * - 0x01 – 0x0E: 2.4GHz band, channels 1-14
	 * - 0x10 – 0x2A: 5GHz band, mapped via espwl_ch5g_table lookup table
	 * - 0x40 – 0x7A: 6GHz band, actual channel = 1 + 4*(id - 0x40)
	 */
	espwl_channel_map(mac_ctrl->channel, &ch);
	if (ch.band == NUM_NL80211_BANDS) {
		pr_warn("unknown channel %u, use current channel %u\n",
			mac_ctrl->channel, cur_chan.hw_value);
		rx_status->band =
			cur_chan.band; // Prevent receiving packets during initialization before the *set channel* command has completed, which could result in mac_ctrl->channel not being populated yet.
		rx_status->freq = ieee80211_channel_to_frequency(
			cur_chan.hw_value, rx_status->band);
	} else {
		rx_status->band = ch.band;
		rx_status->freq = ieee80211_channel_to_frequency(
			ch.channel, rx_status->band);
	}

	hdr = (struct ieee80211_hdr *)skb->data;

	rx_status->antenna = 0; /* one antenna for now */
	/* Only set `RX_FLAG_DECRYPTED` when packet was decrypted by hardware
	 * So that unencrypted frame will be dropped in ieee80211_drop_unencrypted_mgmt/ieee80211_drop_unencrypted
	 * rx ctrl should have a bit available for this?
	 */
	if (ieee80211_has_protected(hdr->frame_control)) {
		rx_status->flag = RX_FLAG_DECRYPTED | RX_FLAG_MMIC_STRIPPED;
	}

	int8_t rssi0 = (int8_t)(rx_mpdu_info->legacy_rssi0);
	int8_t rssi1 = (int8_t)(rx_mpdu_info->legacy_rssi1);

	if (rx_mpdu_info->legacy_ant_sel == 1) {
		rx_status->signal = rssi0;
		rx_status->chains |= BIT(0);
		rx_status->chain_signal[0] = rssi0;
	} else if (rx_mpdu_info->legacy_ant_sel == 2) {
		rx_status->signal = rssi1;
		rx_status->chains |= BIT(1);
		rx_status->chain_signal[1] = rssi1;
	} else if (rx_mpdu_info->legacy_ant_sel == 3) {
		rx_status->signal = (rssi0 + rssi1) / 2;
		rx_status->chains |= (BIT(0) | BIT(1));
		rx_status->chain_signal[0] = rssi0;
		rx_status->chain_signal[1] = rssi1;
	} else {
		espwl_warn(sip->wpub, "sip: unknown_ant_sel sel=%u\n",
			   rx_mpdu_info->legacy_ant_sel);
	}

	if (mac_ctrl->rxmatch0 ==
		    1 /*match bssid and da, but beacon package contain other bssid*/
	    && memcmp(hdr->addr2, sip->wpub->wl.bssid, ETH_ALEN) ==
		       0) { /* force match addr2 */
		if (ieee80211_is_data(hdr->frame_control)) {
			if (sip->wpub->signal_count >= SIGNAL_COUNT_LIMIT) {
				avg_signal = sip->wpub->avg_signal;
				if (rx_status->signal < avg_signal)
					avg_signal =
						(((avg_signal
						   << SIGNAL_TOTAL_W_SHIFT) -
						  (avg_signal
						   << SIGNAL_DOWN_NEW_W_SHIFT)) +
						 (rx_status->signal
						  << SIGNAL_DOWN_NEW_W_SHIFT)) >>
						SIGNAL_TOTAL_W_SHIFT;
				else
					avg_signal =
						(((avg_signal
						   << SIGNAL_TOTAL_W_SHIFT) -
						  (avg_signal
						   << SIGNAL_UP_NEW_W_SHIFT)) +
						 (rx_status->signal
						  << SIGNAL_UP_NEW_W_SHIFT)) >>
						SIGNAL_TOTAL_W_SHIFT;
			} else {
				sip->wpub->signal_count++;
				avg_signal =
					(avg_signal *
						 (sip->wpub->signal_count - 1) +
					 rx_status->signal) /
					sip->wpub->signal_count;
			}
			sip->wpub->avg_signal = avg_signal;
			rx_status->signal = avg_signal + SIGNAL_OPT;
		}
	}

	/* Record signal for association response */
	if (ieee80211_is_assoc_resp(hdr->frame_control)) {
		init_rssi = rx_status->signal;
	}

	do {
		struct ieee80211_hdr *wh =
			(struct ieee80211_hdr *)((u8 *)skb->data);

		espwl_update_sta_time_remain(sip->wpub, skb);

#ifndef NO_WMM_DUMMY
		if (ieee80211_is_mgmt(wh->frame_control))
			espwl_add_wmm(skb);
#endif
		/* some kernel e.g. 3.0.8 wrongly handles non-encrypted pkt like eapol */
		if (ieee80211_is_data(wh->frame_control)) {
			if (!ieee80211_has_protected(wh->frame_control)) {
				espwl_dbg(sip->wpub, ESPWL_DBG_SIP_PKT,
					  "%s kiv_war, add iv_stripped flag \n",
					  __func__);
				rx_status->flag |= RX_FLAG_IV_STRIPPED;
			} else {
				if ((atomic_read(&sip->wpub->wl.ptk_cnt) == 0 &&
				     !(wh->addr1[0] & 0x1)) ||
				    (atomic_read(&sip->wpub->wl.gtk_cnt) == 0 &&
				     (wh->addr1[0] & 0x1))) {
					espwl_dbg(
						sip->wpub, ESPWL_DBG_SIP_PKT,
						"%s ==kiv_war, got bogus enc pkt==\n",
						__func__);
					rx_status->flag |= RX_FLAG_IV_STRIPPED;
				}
				espwl_dbg(sip->wpub, ESPWL_DBG_SIP_PKT,
					  "%s kiv_war, got enc pkt \n",
					  __func__);
			}
		}
	} while (0);

	// according to phytype
	u8 rx_phytype = mac_ctrl->cur_bb_format;

	if (rx_phytype != RX_BB_FORMAT_11B) // 11B without lsig
	{
		// L-SIG
		rx_status->flag |= RX_FLAG_RADIOTAP_LSIG;
		struct ieee80211_radiotap_lsig *lsig;
		lsig = skb_push(skb, sizeof(*lsig));
		lsig->data1 =
			cpu_to_le16(IEEE80211_RADIOTAP_LSIG_DATA1_LENGTH_KNOWN |
				    IEEE80211_RADIOTAP_LSIG_DATA1_RATE_KNOWN);
		lsig->data2 = FIELD_PREP(IEEE80211_RADIOTAP_LSIG_DATA2_RATE,
					 mac_ctrl->rate);
		lsig->data2 |= FIELD_PREP(IEEE80211_RADIOTAP_LSIG_DATA2_LENGTH,
					  mac_ctrl->legacy_length);
		lsig->data2 = cpu_to_le16(lsig->data2);
	}

	if (rx_phytype == RX_BB_FORMAT_11B ||
	    rx_phytype ==
		    RX_BB_FORMAT_11G) { // RX_BB_FORMAT_11G for 11g and 11a
		rx_status->encoding = RX_ENC_LEGACY;
		rx_status->bw = espwl_bw_to_rate_info_bw(mac_ctrl->bb_cw);
		rx_status->rate_idx = espwl_mac_hw_rate_to_idx(rx_status->band,
							       mac_ctrl->rate);
		if (mac_ctrl->rate == WIFI_PHY_RATE_2M_S ||
		    mac_ctrl->rate == WIFI_PHY_RATE_5M_S ||
		    mac_ctrl->rate == WIFI_PHY_RATE_11M_S) {
			rx_status->enc_flags |= RX_ENC_FLAG_SHORTPRE;
		}
	} else if (rx_phytype == RX_BB_FORMAT_HT) {
		rx_status->encoding = RX_ENC_HT;
		esp_wifi_htsig_t *htsig =
			(esp_wifi_htsig_t *)&mac_ctrl->he_siga1;
		rx_status->bw = espwl_bw_to_rate_info_bw(htsig->cbw);
		rx_status->rate_idx = htsig->mcs;
		/* Update MCS statistics */
		if (htsig->mcs < 12) {
			atomic_inc(&rx_mcs_stats[htsig->mcs]);
		}
		if (htsig->sgi) {
			rx_status->enc_flags |= RX_ENC_FLAG_SHORT_GI;
		}
	} else if (rx_phytype == RX_BB_FORMAT_VHT ||
		   rx_phytype == RX_BB_FORMAT_VHT_MU) {
		rx_status->encoding = RX_ENC_VHT;
		u8 vht_siga2_beamformed =
			mac_ctrl->he_sigb_dump_match; // reuse he_sigb_dump_match to indicate TXBF
		if (vht_siga2_beamformed) {
			rx_status->enc_flags |= RX_ENC_FLAG_BF;
		}
		if (rx_phytype == RX_BB_FORMAT_VHT) // SU
		{
			esp_wifi_vht_siga1_t *vht_siga1 =
				(esp_wifi_vht_siga1_t *)&mac_ctrl->vht_siga1;
			rx_status->bw =
				espwl_bw_to_rate_info_bw(vht_siga1->cbw);
			u8 nsts = vht_siga1->su_nsts;
			if (vht_siga1->stbc && nsts > 0) {
				nsts = ((nsts + 1) >> 1) - 1;
			}
			rx_status->nss = (nsts & 0x7) + 1; // nss is in 1-8
			rx_status->rate_idx = vht_siga1->su_mcs;
			/* Update MCS statistics */
			if (vht_siga1->su_mcs < 12) {
				atomic_inc(&rx_mcs_stats[vht_siga1->su_mcs]);
			}
			if (vht_siga1->sgi) {
				rx_status->enc_flags |= RX_ENC_FLAG_SHORT_GI;
			}
			if (vht_siga1->su_coding) // For a VHT SU PPDU, B2 is set to 0 for BCC, 1 for LDPC
			{
				rx_status->enc_flags |= RX_ENC_FLAG_LDPC;
			}
			rx_status->enc_flags |= FIELD_PREP(
				RX_ENC_FLAG_STBC_MASK,
				vht_siga1->stbc); // vht stbc is binary
		} else // MU TODO
		{
			esp_wifi_vht_siga1_mu_t *vht_siga1_mu =
				(esp_wifi_vht_siga1_mu_t *)&mac_ctrl->he_siga1;
			uint32_t vht_sigb = mac_ctrl->vht_sigb;
			esp_wifi_vht_sigb_mu_20mhz_t *vht_sigb_mu_20mhz =
				(esp_wifi_vht_sigb_mu_20mhz_t *)&vht_sigb;
			esp_wifi_vht_sigb_mu_40mhz_t *vht_sigb_mu_40mhz =
				(esp_wifi_vht_sigb_mu_40mhz_t *)&vht_sigb;
			esp_wifi_vht_sigb_mu_80mhz_t *vht_sigb_mu_80mhz =
				(esp_wifi_vht_sigb_mu_80mhz_t *)&vht_sigb;

			rx_status->bw =
				espwl_bw_to_rate_info_bw(vht_siga1_mu->cbw);
			if (vht_siga1_mu->cbw == 0) {
				rx_status->rate_idx = vht_sigb_mu_20mhz->mcs;
				atomic_inc(
					&rx_mcs_stats[vht_sigb_mu_20mhz->mcs]);

			} else if (vht_siga1_mu->cbw == 1) {
				rx_status->rate_idx = vht_sigb_mu_40mhz->mcs;
				atomic_inc(
					&rx_mcs_stats[vht_sigb_mu_40mhz->mcs]);
			} else if (vht_siga1_mu->cbw == 2) {
				rx_status->rate_idx = vht_sigb_mu_80mhz->mcs;
				atomic_inc(
					&rx_mcs_stats[vht_sigb_mu_80mhz->mcs]);
			} else {
				rx_status->rate_idx = 0;
				espwl_warn(sip->wpub,
					   "sip: vht_mu_cbw_unknown cbw=%u\n",
					   vht_siga1_mu->cbw);
			}

			if (vht_siga1_mu->sgi) {
				rx_status->enc_flags |= RX_ENC_FLAG_SHORT_GI;
			}

			// parse nss and ldpc according to group id
			uint8_t group_id = vht_siga1_mu->group_id;
			// check if STA is in the group
			if (s_group_id_mgmt.membership &
			    (uint64_t)(1 << group_id)) {
				// get user position
				u8 nsts = 0;
				u8 ldpc = 0;
				switch (s_user_position[group_id]) {
				case 0:
					nsts = vht_siga1_mu->mu0_nsts;
					ldpc = vht_siga1_mu->mu0_coding;
					break;
				case 1:
					nsts = vht_siga1_mu->mu1_nsts;
					ldpc = vht_siga1_mu->mu1_coding;
					break;
				case 2:
					nsts = vht_siga1_mu->mu2_nsts;
					ldpc = vht_siga1_mu->mu2_coding;
					break;
				case 3:
					nsts = vht_siga1_mu->mu3_nsts;
					ldpc = vht_siga1_mu->mu3_coding;
					break;
				default:
					espwl_warn(
						sip->wpub,
						"sip: vht_mu_user_pos_unknown pos=%u\n",
						s_user_position[group_id]);
					break;
				}
				rx_status->nss = nsts + 1;
				if (ldpc) {
					rx_status->enc_flags |=
						RX_ENC_FLAG_LDPC;
				}
			}
		}
	} else if ((rx_phytype >= RX_BB_FORMAT_HE_SU) &&
		   (rx_phytype <= RX_BB_FORMAT_HE_TB)) {
		rx_status->encoding = RX_ENC_HE;
		if (rx_phytype == RX_BB_FORMAT_HE_SU ||
		    rx_phytype == RX_BB_FORMAT_HE_ERSU) {
			// SU
			esp_wifi_su_siga1_t *he_su_siga1 =
				(esp_wifi_su_siga1_t *)&mac_ctrl->he_siga1;
			esp_wifi_su_siga2_t *he_su_siga2 =
				(esp_wifi_su_siga2_t *)&mac_ctrl->he_siga2;
			rx_status->rate_idx =
				he_su_siga1
					->he_mcs; // TODO : add log for mcs out of range
			/* Update MCS statistics */
			if (he_su_siga1->he_mcs < 12) {
				atomic_inc(&rx_mcs_stats[he_su_siga1->he_mcs]);
			}
			struct he_gi_ltf gi_ltf;
			espwl_2_nl80211_he_gi_ltf(
				he_su_siga1->gi_and_he_ltf_size, &gi_ltf);
			rx_status->he_gi = gi_ltf.gi;
			// consider DCM and stbc
			if ((he_su_siga1->dcm) && (he_su_siga2->stbc)) {
				rx_status->he_gi = NL80211_RATE_INFO_HE_GI_0_8;
			}

			if (rx_phytype == RX_BB_FORMAT_HE_SU) {
				rx_status->bw = espwl_bw_to_rate_info_bw(
					he_su_siga1->bw);
			} else {
				// only for 20MHZ
				rx_status->bw = RATE_INFO_BW_HE_RU;
			}
			if (he_su_siga2->doppler) {
				// B23–B24: bits[0:1] = NSTS (minus 1), B25: bit[2] = midamble periodicity
				uint8_t nsts =
					he_su_siga1
						->nsts_and_midamble_periodicity &
					0x3; // get low 2 bits
				rx_status->nss = nsts + 1;
			} else {
				// If the Doppler field is 0, indicates the number of space-time streams.
				// Set to the number of space-time streams minus 1
				rx_status->nss =
					(he_su_siga1
						 ->nsts_and_midamble_periodicity +
					 1);
			}
			espwl_update_he_radiotap(rx_status, skb, rx_phytype,
						 he_su_siga1, he_su_siga2,
						 gi_ltf);

		} else if (rx_phytype == RX_BB_FORMAT_HE_MU) {
			esp_wifi_mu_siga1_t *he_mu_siga1 =
				(esp_wifi_mu_siga1_t *)&mac_ctrl->he_siga1;
			mac_he_siga1_t *mac_he_siga =
				(mac_he_siga1_t *)&mac_ctrl->he_siga1;
			esp_wifi_mu_siga2_t *he_mu_siga2 =
				(esp_wifi_mu_siga2_t *)&mac_ctrl->he_siga2;
			unsigned int user_info = mac_ctrl->he_sigb_user_info;

			rx_status->flag |= RX_FLAG_RADIOTAP_HE_MU;
			/* Per-user data rate from he_sigb_user_info (HW always provides a match). */
			rx_status->rate_idx = (user_info >> 15) & 0xf;
			if (mac_he_siga->dl_mumimo_flag) {
				/* DL MU-MIMO: NSS from HW all_scene_nss (NSS-1). */
				rx_status->nss = mac_he_siga->all_scene_nss + 1;
			} else {
				/* OFDMA: Table 27-28 NSTS (B11-B13) is NSTS-1.
				 * STBC (27.3.12.12, Table 27-15): NSTS=2, NSS=1 for mac80211.
				 */
				if (he_mu_siga2->stbc)
					rx_status->nss = 1;
				else
					rx_status->nss =
						((user_info >> 11) & 0x7) + 1;
			}
			if (rx_status->rate_idx > 11)
				rx_status->rate_idx = 11;
			if (!rx_status->nss || rx_status->nss > 8)
				rx_status->nss = 1;
			if (rx_status->rate_idx < 12)
				atomic_inc(&rx_mcs_stats[rx_status->rate_idx]);

			rx_status->bw = (he_mu_siga1->bw <= 4) ?
						espwl_bw_to_rate_info_bw(
							(u8)he_mu_siga1->bw) :
						RATE_INFO_BW_80;
			struct he_gi_ltf mu_gi_ltf;
			espwl_2_nl80211_he_gi_ltf(
				he_mu_siga1->gi_and_he_ltf_size, &mu_gi_ltf);
			rx_status->he_gi = mu_gi_ltf.gi;
			if (he_mu_siga2->stbc)
				rx_status->enc_flags |=
					FIELD_PREP(RX_ENC_FLAG_STBC_MASK, 1);
			espwl_update_he_mu_radiotap(rx_status, skb, he_mu_siga1,
						    he_mu_siga2, &mu_gi_ltf);
		} else {
			// RX_BB_FORMAT_HE_TB
		}
	} else {
		espwl_warn(sip->wpub, "sip: unknown_rx_bb_format format=%u\n",
			   rx_phytype);
	}

	// timestamp
	rx_status->flag |=
		RX_FLAG_MACTIME_PLCP_START; // The timestamp passed in the RX status (mactime field) is valid and contains the time the SYNC preamble was received.
	rx_status->mactime =
		le64_to_cpu(mac_ctrl->timestamp); // TSF at on air rise
	rx_status->device_timestamp =
		le32_to_cpu(mac_ctrl->timestamp); // todo:GP2 at on air rise

	if (espwl_ampdu_check(mac_ctrl)) {
		rx_status->flag |= RX_FLAG_AMPDU_DETAILS;
		if (last_timestamp != mac_ctrl->timestamp) {
			// new A-MPDU
			if (!(++ampdu_ref)) {
				ampdu_ref++; // avoid overflow
			}
			last_timestamp = mac_ctrl->timestamp;
		}
		rx_status->ampdu_reference = ampdu_ref;
	}

	espwl_dbg(sip->wpub, ESPWL_DBG_SIP_PKT,
		  "%s freq: %u; signal: %d;  rate_idx %d; flag: %d \n",
		  __func__, rx_status->freq, rx_status->signal,
		  rx_status->rate_idx, rx_status->flag);

	return 0;
}

static int parse_vht_mu_group_id_mgmt(struct espwl_sip *sip,
				      struct sk_buff *skb)
{
	uint8_t cur_user_pos_byte, cur_user_pos;
	int cur_user_pos_byte_offset;
	int cur_user_pos_bit_offset;
	int i = 0;

	/* Parse VHT Group ID Management action frame (Category 0x17, Action 0) */
	if (skb->len >= sizeof(espwl_vht_mu_group_id_mgmt_t) + 24) {
		struct ieee80211_hdr *rx_hdr =
			(struct ieee80211_hdr *)skb->data;
		if (ieee80211_is_mgmt(rx_hdr->frame_control) &&
		    ieee80211_is_action(rx_hdr->frame_control)) {
			espwl_vht_mu_group_id_mgmt_t *vht_mu_group_id_mgmt =
				(espwl_vht_mu_group_id_mgmt_t
					 *)(skb->data + 24); // after mac header
			if (vht_mu_group_id_mgmt->category ==
				    WLAN_CATEGORY_VHT &&
			    vht_mu_group_id_mgmt->action ==
				    WLAN_VHT_ACTION_GROUPID_MGMT) { // group id management action
				// check if the same group id and user position
				if (memcmp(&s_group_id_mgmt,
					   &vht_mu_group_id_mgmt->frame,
					   sizeof(espwl_group_id_mgmt_frame_t)) ==
				    0) {
					pr_warn("VHT Group ID Management: same group id and user position\n");
					return 0;
				}
				// update group id management
				memcpy(&s_group_id_mgmt,
				       &vht_mu_group_id_mgmt->frame,
				       sizeof(espwl_group_id_mgmt_frame_t));
				// check if membership is all 0
				if (vht_mu_group_id_mgmt->frame.membership ==
				    0) {
					pr_warn("VHT Group ID Management: membership is all 0\n");
					return 0;
				}

				// parse user positoon
				for (i = 0; i < MAX_MU_GROUP_ID; i++) {
					if (!((vht_mu_group_id_mgmt->frame
						       .membership) &
					      (uint64_t)(1ULL << i))) {
						// STA is not assigned to this group id
						continue;
					}

					cur_user_pos_byte_offset = (2 * i) / 8;
					cur_user_pos_bit_offset = (2 * i) % 8;
					cur_user_pos_byte = *(
						uint8_t *)(vht_mu_group_id_mgmt
								   ->frame
								   .user_position +
							   cur_user_pos_byte_offset);
					cur_user_pos =
						(cur_user_pos_byte &
						 (3
						  << cur_user_pos_bit_offset)) >>
						cur_user_pos_bit_offset;
					espwl_dbg(
						sip->wpub, ESPWL_DBG_SIP,
						"VHT Group ID Management: group id %d, user position %d\n",
						i, cur_user_pos);

					s_user_position[i] = cur_user_pos;
				}

				/* send membership + user_position to FW (like sip_cmd_setsta) */
				struct sip_cmd_mu_group_id cmd;

				cmd.membership = s_group_id_mgmt.membership;
				espwl_dbg(
					sip->wpub, ESPWL_DBG_SIP,
					"VHT Group ID Management: membership 0x%llx\n",
					cmd.membership);
				memcpy(cmd.user_position, s_user_position,
				       sizeof(cmd.user_position));
				espwl_send_sip_cmd(sip->wpub,
						   SIP_CMD_MU_GROUP_ID,
						   (u8 *)&cmd, sizeof(cmd));
			}
		}
	}

	return 0;
}

static void pm_rx_data_filter(struct espwl_sip *sip, struct sk_buff *skb)
{
	if (!ps_enable)
		return;

	struct ieee80211_hdr *hdr;
	struct espwl_vif *evif;
	struct espwl *wpub = sip->wpub;

	hdr = (struct ieee80211_hdr *)skb->data;
	if (ieee80211_is_data(hdr->frame_control)) {
		if (ether_addr_equal(wpub->wl.bssid, hdr->addr2)) {
			evif = (struct espwl_vif *)sip->wpub->vif->drv_priv;
			// restart rx_tx_idle
			espwl_restart_tx_rx_idle_timer(evif);
		}
	}
}

static struct sk_buff *espwl_sip_parse_data_rx_info(
	struct espwl_sip *sip, struct sk_buff *skb, int pkt_len_enc,
	int buf_len, struct espwl_mac_rx_ctrl *mac_ctrl, int *pulled_len,
	espwl_rx_mpdu_info_t *rx_mpdu_info)
{
	/*
	 *	 | mac_rx_ctrl | real_data_payload | ampdu_entries |
	 */
	//without enc
	int pkt_len = 0;
	int ret;
	uint32_t need_put_len;

	if (rx_mpdu_info == NULL) {
		pr_warn("%s rx_mpdu_info is NULL\n", __func__);
		return NULL;
	}

	// make skb->len equal to pkt_len_enc

	if (pkt_len_enc > skb->len) {
		need_put_len = pkt_len_enc - skb->len;

		if (unlikely(skb_tailroom(skb) < need_put_len)) {
			espwl_err(
				sip->wpub,
				"RX skb overflow: pkt_len_enc=%u skb_len=%u need=%u tailroom=%u\n",
				pkt_len_enc, skb->len, need_put_len,
				skb_tailroom(skb));
			return NULL;
		}

		skb_put(skb, need_put_len);
	}

	espwl_dbg(sip->wpub, ESPWL_DBG_SIP_PKT,
		  "%s pkt_len %u, pkt_len_enc %u!, delta %d\n", __func__,
		  pkt_len, pkt_len_enc, pkt_len_enc - pkt_len);

	parse_vht_mu_group_id_mgmt(sip, skb);
	// filter pkts from ap:
	pm_rx_data_filter(sip, skb);

	ret = espwl_sip_parse_mac_rx_info(sip, mac_ctrl, skb, rx_mpdu_info);
	if (ret == -1 && !mac_ctrl->cur_single_mpdu) {
		kfree_skb(skb);
		return NULL;
	}

	espwl_dbg(sip->wpub, ESPWL_DBG_SIP_PKT,
		  "%s after pull headers, skb->len %d\n", __func__, skb->len);
	return skb;
}

static bool espwl_wmac_rxsec_error(u8 error)
{
	return (error >= RX_SECOV_ERR && error <= RX_SECFIFO_TIMEOUT) ||
	       (error >= RX_WEPICV_ERR && error <= RX_WAPIMIC_ERR);
}

static bool espwl_sip_ampdu_occupy_buf(struct espwl_sip *sip,
				       espwl_rx_mpdu_info_t *ampdusub_len)
{
	return (ampdusub_len->rx_state == 0xc6 || ampdusub_len->rx_state == 0 ||
		espwl_wmac_rxsec_error(ampdusub_len->rx_state) ||
		(sip->dump_rpbm_err && ampdusub_len->rx_state == RX_RPBM_ERR));
}

/*
 * RX(Legacy) Process Packet to ieee80211_rx(...)
 */
static bool espwl_sip_rx_pkt_process(struct espwl_sip *sip, struct sk_buff *skb)
{
#define DO_NOT_COPY false
#define DO_COPY true

	struct sip_hdr *hdr = NULL;
	struct sk_buff *rskb = NULL;
	int remains_len = 0;
	u8 *bufptr = NULL;
	bool trigger_rxq = false;

	if (WARN_ON(!skb)) {
		espwl_err(sip->wpub, "%s NULL SKB!!!!!!!! \n", __func__);
		return trigger_rxq;
	}

	hdr = (struct sip_hdr *)skb->data;
	bufptr = skb->data;

	remains_len = skb->len;

	/*
	 * pkts handling, including the first pkt, should alloc new skb for each data pkt.
	 * free the original whole skb after parsing is done.
	 */
	while (remains_len) {
		if (remains_len < sizeof(struct sip_hdr)) {
			espwl_sip_recalc_credit_claim(sip, 0);
			ESSERT(0);
			espwl_show_buf(sip->wpub, ESPWL_DBG_SIP_PKT, "sip_hdr",
				       hdr, 512);
			goto _exit;
		}

		hdr = (struct sip_hdr *)bufptr;
		if (hdr->len <= 0) {
			espwl_sip_recalc_credit_claim(sip, 0);
			espwl_show_buf(sip->wpub, ESPWL_DBG_SIP_PKT, "sip_hdr",
				       hdr, 512);
			ESSERT(0);
			goto _exit;
		}

		if (unlikely(hdr->seq != sip->rxseq++)) {
			espwl_sip_recalc_credit_claim(sip, 0);
			espwl_dbg(sip->wpub, ESPWL_DBG_SIP_PKT,
				  "%s seq mismatch! got %u, expect %u\n",
				  __func__, hdr->seq, sip->rxseq - 1);
			sip->rxseq = hdr->seq + 1;
			ESSERT(0);
		}
		if (SIP_HDR_IS_CTRL(hdr)) {
			//STRACE_RX_EVENT_INC();
			espwl_dbg(sip->wpub, ESPWL_DBG_SIP_PKT,
				  "SIP Ctrl: seq %u \n", hdr->seq);

			espwl_sip_parse_events(sip, bufptr);

			skb_pull(skb, hdr->len);

		} else if (SIP_HDR_IS_DATA(hdr)) {
			struct espwl_mac_rx_ctrl *mac_ctrl = NULL;
			int pkt_len_enc = 0, buf_len = 0, pulled_len = 0;
			//STRACE_RX_DATA_INC();
			espwl_dbg(sip->wpub, ESPWL_DBG_SIP_PKT,
				  "SIP Data: seq %u \n", hdr->seq);
			mac_ctrl = espwl_sip_parse_normal_mac_ctrl(
				sip, skb, &pkt_len_enc, &buf_len, &pulled_len,
				NULL);
			rskb = espwl_sip_parse_data_rx_info(sip, skb,
							    pkt_len_enc,
							    buf_len, mac_ctrl,
							    &pulled_len, NULL);

			if (rskb == NULL)
				goto _move_on;

			if (likely(atomic_read(&sip->wpub->wl.off) == 0)) {
				local_bh_disable();
				ieee80211_rx(sip->wpub->hw, rskb);
				local_bh_enable();
			} else {
				/* still need go thro parsing as skb_pull should invoke */
				kfree_skb(rskb);
			}
		} else if (SIP_HDR_IS_AMPDU(hdr)) {
			struct espwl_mac_rx_ctrl *mac_ctrl = NULL;
			//struct espwl_mac_rx_ctrl new_mac_ctrl;
			//struct espwl_rx_ampdu_len *ampdu_len;
			espwl_rx_mpdu_info_t *ampdusub_len;
			//int pkt_num;
			int pulled_len = 0;
			static int pkt_dropped = 0;
			//static int pkt_total = 0;
			bool have_rxabort = false;
			bool have_goodpkt = false;
			static u8 frame_head[16];
			static u8 frame_buf_ttl = 0;

			//ampdu_len = (struct espwl_rx_ampdu_len *)(skb->data + hdr->len/sip->rx_blksz * sip->rx_blksz);
			espwl_dbg(sip->wpub, ESPWL_DBG_SIP_PKT,
				  "%s rx ampdu total len %u\n", __func__,
				  hdr->len);

			if (skb->data != (u8 *)hdr) {
				espwl_err(sip->wpub, "%p %p\n", skb->data, hdr);
				espwl_show_buf(sip->wpub, ESPWL_DBG_SIP_PKT,
					       "skb_mismatch", skb->data, 512);
				espwl_show_buf(sip->wpub, ESPWL_DBG_SIP_PKT,
					       "hdr_mismatch", hdr, 512);
				ESSERT(0);
				goto _exit;
			}

			mac_ctrl = espwl_sip_parse_normal_mac_ctrl(
				sip, skb, NULL, NULL, &pulled_len,
				&ampdusub_len);
			//pkt_num = mac_ctrl->ampdu_cnt;

			//espwl_dbg(sip->wpub, ESPWL_DBG_SIP_PKT, "%s %d rx ampdu %u pkts, %d pkts dumped, first len %u\n",__func__,
			//	__LINE__, (unsigned int)((hdr->len % sip->rx_blksz) / sizeof(struct espwl_rx_ampdu_len)),
			//	pkt_num, (unsigned int)ampdu_len->sublen);

			//pkt_total += mac_ctrl->ampdu_cnt;

			//espwl_dbg(sip->wpub, ESPWL_DBG_SIP_PKT, "%s ampdu dropped %d/%d\n", __func__, pkt_dropped, pkt_total);

			while (hdr->len - pulled_len > 0) {
				//espwl_dbg(sip->wpub, ESPWL_DBG_SIP_PKT, "%s %d ampdu sub state %02x,\n", __func__, __LINE__,
				//	ampdu_len->substate);

				if (espwl_sip_ampdu_occupy_buf(
					    sip,
					    ampdusub_len)) { //pkt is dumped
					rskb = espwl_sip_parse_data_rx_info(
						sip, skb,
						ampdusub_len
							->curr_submpdu_dump_len,
						0, mac_ctrl, &pulled_len, NULL);
					if (!rskb) {
						ESSERT(0);
						goto _exit;
					}

					if (likely(atomic_read(
							   &sip->wpub->wl.off) ==
						   0) &&
					    (ampdusub_len->rx_state == 0 ||
					     ampdusub_len->rx_state ==
						     RX_TKIPMIC_ERR ||
					     (sip->sendup_rpbm_pkt &&
					      ampdusub_len->rx_state ==
						      RX_RPBM_ERR)) &&
					    (sip->rxabort_fixed ||
					     !have_rxabort)) {
						if (!have_goodpkt) {
							have_goodpkt = true;
							memcpy(frame_head,
							       rskb->data, 16);
							frame_head[1] &= ~0x80;
							frame_buf_ttl = 3;
						}

						local_bh_disable();
						ieee80211_rx(sip->wpub->hw,
							     rskb);
						local_bh_enable();
					} else {
						kfree_skb(rskb);
					}
				} else {
					pkt_dropped++;
					espwl_dbg(sip->wpub, ESPWL_DBG_SIP_PKT,
						  "%s ampdu dropped %d\n",
						  __func__, pkt_dropped);
				}

				//pkt_num--;

				if (hdr->len - pulled_len > 0) {
					ampdusub_len = (espwl_rx_mpdu_info_t *)
							       skb->data;
					skb_pull(skb,
						 sizeof(espwl_rx_mpdu_info_t));
					pulled_len +=
						sizeof(espwl_rx_mpdu_info_t);
				}
				//ampdu_len++;
			}

			if (frame_buf_ttl)
				frame_buf_ttl--;

			//skb_pull(skb, hdr->len - pulled_len);
		} else {
			espwl_err(sip->wpub, "%s %d unknown type\n", __func__,
				  __LINE__);
		}

_move_on:
		if (hdr->len < remains_len) {
			remains_len -= hdr->len;
		} else {
			break;
		}
		bufptr += hdr->len;
	}

_exit:
	kfree_skb(skb);

	return trigger_rxq;

#undef DO_NOT_COPY
#undef DO_COPY
}

/*
 * RX(Legacy) Process Packet
 */
static void espwl_sip_rxq_process_pkt(struct espwl_sip *sip)
{
	struct sk_buff *skb = NULL;

	while ((skb = skb_dequeue(&sip->rxq)))
		espwl_sip_rx_pkt_process(sip, skb);

	/* probably tx_credit is updated, try txq */
	espwl_sip_trigger_txq_process(sip);
}

/*
 * RX(Legacy) Process Work
 */
void espwl_sip_rxq_process(struct work_struct *work)
{
	struct espwl_sip *sip =
		container_of(work, struct espwl_sip, rx_process_work);

	if (WARN_ON(!sip)) {
		ESSERT(0);
		return;
	}

	if (unlikely(atomic_read(&sip->state) == SIP_SEND_INIT)) {
		espwl_sip_send_chip_init(sip);
		atomic_set(&sip->state, SIP_WAIT_BOOTUP);
		return;
	}

	mutex_lock(&sip->rx_mtx);
	espwl_sip_rxq_process_pkt(sip);
	mutex_unlock(&sip->rx_mtx);
}

/*
 * RX(RXDMA) Process Packet to ieee80211_rx(...)
 */
static bool espwl_sip_rx_dma_pkt_process(struct espwl_sip *sip,
					 struct sk_buff *skb)
{
	bool trigger_rxq = false;
	bool isampdu = false;
	struct espwl_mac_rx_ctrl *mac_ctrl = NULL;
	espwl_rx_mpdu_info_t *mac_mpdu_info = NULL;

	if (WARN_ON(!skb)) {
		espwl_err(sip->wpub, "%s NULL SKB!!!!!!!! \n", __func__);
		return trigger_rxq;
	}

	mac_mpdu_info = (espwl_rx_mpdu_info_t *)(skb->data);

	if (mac_mpdu_info->rx_state != 0) {
		kfree_skb(skb);
		return false;
	}

	mac_ctrl = (struct espwl_mac_rx_ctrl *)((u8 *)skb->data +
						sizeof(espwl_rx_mpdu_info_t));
	mac_ctrl->channel = mac_mpdu_info->rf_channel_idx;

	isampdu = espwl_ampdu_check(mac_ctrl);

	struct ieee80211_hdr *hdr =
		(struct ieee80211_hdr *)((u8 *)mac_ctrl +
					 sizeof(struct espwl_mac_rx_ctrl));
	wifi_update_rx_stats(sip, mac_ctrl, mac_mpdu_info, hdr);
#ifdef ESPWL_HE_OPER_BEACON_SYNC
	if (!isampdu) {
		u8 *rx_80211 = (u8 *)mac_ctrl +
			       sizeof(struct espwl_mac_rx_ctrl) +
			       roundup(mac_ctrl->rx_channel_estimate_len, 4);
		size_t fc_off = rx_80211 - (u8 *)skb->data;
		if (fc_off + 16 <= skb->len) {
			u8 fc = rx_80211[0];
			if ((fc & 0x0C) == 0 && (fc & 0xF0) == 0x80 &&
			    memcmp(rx_80211 + 10, sip->wpub->wl.bssid,
				   ETH_ALEN) == 0) {
				s_rx_was_our_beacon = true;
				/* Parse HE Operation from beacon (TXOP duration / RTS threshold); mac80211 does not update bss_conf from beacon for these. */
				s_beacon_he_oper_found =
					espwl_parse_beacon_he_oper(
						rx_80211, skb->len - fc_off,
						&s_beacon_he_oper_params);
			} else {
				s_rx_was_our_beacon = false;
			}
		} else {
			s_rx_was_our_beacon = false;
		}
	}
#endif /* ESPWL_HE_OPER_BEACON_SYNC */

	if (isampdu) {
		espwl_rx_mpdu_info_t *ampdusub_len;
		//int pkt_num;
		int pulled_len = 0;
		static int pkt_dropped = 0;
		//static int pkt_total = 0;
		bool have_rxabort = false;

		espwl_dbg(sip->wpub, ESPWL_DBG_SIP_PKT,
			  "%s rx dma ampdu total len %u\n", __func__, skb->len);
		mac_ctrl = espwl_sip_parse_normal_mac_ctrl_rx_dma(
			sip, skb, NULL, NULL, &pulled_len, &ampdusub_len);

		if (espwl_sip_ampdu_occupy_buf(sip,
					       ampdusub_len)) { //pkt is dumped
			//submpdu_dump_len do not include encrypt tail & FCS
			int enc_tail_len = espwl_get_encrypt_tail_len();
			espwl_sip_parse_data_rx_info(
				sip, skb,
				ampdusub_len->curr_submpdu_dump_len +
					enc_tail_len,
				0, mac_ctrl, &pulled_len, ampdusub_len);

			if (likely(atomic_read(&sip->wpub->wl.off) == 0) &&
			    (ampdusub_len->rx_state == 0 ||
			     ampdusub_len->rx_state == RX_TKIPMIC_ERR ||
			     (sip->sendup_rpbm_pkt &&
			      ampdusub_len->rx_state == RX_RPBM_ERR)) &&
			    (sip->rxabort_fixed || !have_rxabort)) {
				local_bh_disable();
				ieee80211_rx(sip->wpub->hw, skb);
				local_bh_enable();
			} else {
				kfree_skb(skb);
			}
		} else {
			pkt_dropped++;
			espwl_dbg(sip->wpub, ESPWL_DBG_FW,
				  "%s ampdu dropped %d\n", __func__,
				  pkt_dropped);
		}
	} else {
		int pkt_len_enc = 0, buf_len = 0, pulled_len = 0;
		espwl_dbg(sip->wpub, ESPWL_DBG_SIP_PKT,
			  "%s rx dma not ampdu total len %u\n", __func__,
			  skb->len);
		mac_ctrl = espwl_sip_parse_normal_mac_ctrl_rx_dma(
			sip, skb, &pkt_len_enc, &buf_len, &pulled_len, NULL);
		espwl_sip_parse_data_rx_info(sip, skb, pkt_len_enc, buf_len,
					     mac_ctrl, &pulled_len,
					     mac_mpdu_info);

		if (likely(atomic_read(&sip->wpub->wl.off) == 0)) {
			local_bh_disable();
			ieee80211_rx(sip->wpub->hw, skb);
			local_bh_enable();
#ifdef ESPWL_HE_OPER_BEACON_SYNC
			if (s_rx_was_our_beacon) {
				espwl_beacon_he_oper_sync(
					sip->wpub, s_beacon_he_oper_params,
					s_beacon_he_oper_found);
				s_rx_was_our_beacon = false;
			}
#endif /* ESPWL_HE_OPER_BEACON_SYNC */
		} else {
			/* still need go thro parsing as skb_pull should invoke */
			kfree_skb(skb);
		}
	}

	return trigger_rxq;
}

/*
 * RX(RXDMA) Process Packet
 */
static void espwl_sip_rx_dma_process_pkt(struct espwl_sip *sip)
{
	struct sk_buff *skb = NULL;

	while ((skb = skb_dequeue(&sip->rxq_dma)))
		espwl_sip_rx_dma_pkt_process(sip, skb);

	/* probably tx_credit is updated, try txq */
	if (atomic_read(&sip->wpub->txq_stopped)) {
		espwl_sip_trigger_txq_process(sip);
	}
}

/*
 * RX(RXDMA) Process Work
 */
void espwl_sip_rx_dma_process(struct work_struct *work)
{
	struct espwl_sip *sip =
		container_of(work, struct espwl_sip, rx_dma_process_work);

	if (WARN_ON(!sip)) {
		ESSERT(0);
		return;
	}

	mutex_lock(&sip->rx_mtx);
	espwl_sip_rx_dma_process_pkt(sip);
	mutex_unlock(&sip->rx_mtx);
}

static bool espwl_sip_queue_may_resume(struct espwl_sip *sip)
{
#define SIP_TXFIFO_RESUME_THRESHOLD 6
	const u32 qth = sip->tx_queue_resume_threshold;
	const int queued_pkts = atomic_read(&sip->tx_data_pkt_queued);
	return atomic_read(&sip->wpub->txq_stopped) &&
	       !test_bit(ESPWL_FLAG_STOP_TXQ, &sip->wpub->wl.flags) &&
	       ((atomic_read(&(sip->tx_credits)) & 0xfff) >=
		SIP_TXFIFO_RESUME_THRESHOLD) &&
	       (queued_pkts < (int)qth) &&
	       ((atomic_read(&(sip->tx_queue_fw)) & 0xfff) > qth);
}

/*
 * TX Trigger Process
 */
void espwl_sip_trigger_txq_process(struct espwl_sip *sip)
{
	if (espwl_sip_queue_may_resume(sip)) {
		/* wakeup upper queue only if we have sufficient credits */

		//espwl_dbg(sip->wpub, ESPWL_DBG_SIP_PKT, "%s wakeup ieee80211 txq \n", __func__);

		ieee80211_wake_queues(sip->wpub->hw);
		atomic_set(&sip->wpub->txq_stopped, false);
		espwl_info(sip->wpub,
			   "sip: txq_wake tx_credits=%d fw_credits=%d\n",
			   atomic_read(&sip->tx_credits),
			   atomic_read(&sip->tx_queue_fw));
	} else if (atomic_read(&sip->wpub->txq_stopped)) {
		espwl_dbg(sip->wpub, ESPWL_DBG_SIP,
			  "%s can't wake txq, credits: %d \n", __func__,
			  atomic_read(&sip->tx_credits));
	}
	/* fetch pkts in wpub->txq but no post */
	espwl_ops_fetch_wake_tx_queue(sip->wpub);

	if (!skb_queue_empty(&sip->wpub->txq)) {
		/* try to send out pkt already in sip queue once we have credits */

		//espwl_dbg(sip->wpub, ESPWL_DBG_SIP_PKT, "%s resume sip txq \n", __func__);

		if (sip->wpub->own_wq_disable) {
			ieee80211_queue_work(sip->wpub->hw,
					     &sip->wpub->tx_work);
		} else {
			queue_work(sip->wpub->espwl_wq, &sip->wpub->tx_work);
		}
	}
}
EXPORT_SYMBOL(espwl_sip_trigger_txq_process);

/*
 * MUST be right.
 */
static u8 espwl_init_data[] = {
	0x50, 0x48, 0x59, 0x49, 0x4e, 0x49, 0x54, 0x00, 0x03, 0x00, 0x05, 0x09,
	0x06, 0x05, 0x03, 0x06, 0x05, 0x04, 0x06, 0x04, 0x05, 0x00, 0x00, 0x00,
	0x00, 0x05, 0x09, 0x06, 0x05, 0x03, 0x06, 0x05, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0xfc, 0xfc, 0xfe, 0xf0, 0xf0, 0xf0, 0xe0, 0xe0,
	0xe0, 0x18, 0x18, 0x18, 0x42, 0x42, 0x42, 0x3c, 0x38, 0x34, 0x01, 0x01,
	0x01, 0x02, 0x02, 0x03, 0x04, 0x05, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x50, 0x48, 0x59, 0x49, 0x4e, 0x49, 0x54, 0x00,
};

struct espwl_init_table_elem espwl_init_table[MAX_ATTR_NUM] = {
	{ "crystal_26M_en", 1, 0 },
	{ "test_xtal", 49, -1 },
	{ "sdio_configure", 50, -1 },
	{ "bt_configure", 51, -1 },
	{ "bt_protocol", 52, -1 },
	{ "dual_ant_configure", 53, -1 },
	{ "test_uart_configure", 54, -1 },
	{ "share_xtal", 55, -1 },
	{ "gpio_wake", 56, -1 },
	{ "no_auto_sleep", 57, -1 },
	{ "speed_suspend", 58, -1 },
	{ "wifi_bt_open", 136, 1 },
	{ "attr12", -1, -1 },
	{ "attr13", -1, -1 },
	{ "attr14", -1, -1 },
	{ "attr15", -1, -1 },
	//attr that is not send to target
	{ "ext_rst", -1, -1 },
	{ "wakeup_gpio", -1, -1 },
	{ "ate_test", -1, -1 },
	{ "sdio_output", -1, -1 },
	{ "attr20", -1, -1 },
	{ "attr21", -1, -1 },
	{ "attr22", -1, -1 },
	{ "attr23", -1, -1 },
};

static void espwl_fix_init_data(u8 *init_data_buf, int buf_size)
{
	int i;

	for (i = 0; i < 16; i++) {
		if (espwl_init_table[i].offset > -1 &&
		    espwl_init_table[i].offset < buf_size &&
		    espwl_init_table[i].value > -1) {
			*(u8 *)(init_data_buf + espwl_init_table[i].offset) =
				espwl_init_table[i].value;
		} else if (espwl_init_table[i].offset > buf_size) {
			pr_err("%s: offset[%d] longer than init_data_buf len[%d] Ignore\n",
			       __func__, espwl_init_table[i].offset, buf_size);
		}
	}
}

void espwl_sip_send_chip_init(struct espwl_sip *sip)
{
	size_t size = 0;
	size = sizeof(espwl_init_data);

	BUG_ON(!sip || !sip->wpub);

	espwl_fix_init_data(espwl_init_data, size);

	espwl_dbg(sip->wpub, ESPWL_DBG_BOOT, "init_data size = %d\n",
		  (uint32_t)size);

	//credits_window
	atomic_add(1, &sip->tx_credits);

	sip->wpub->trans_ops->send_sip_cmd(sip->wpub, SIP_CMD_INIT,
					   (void *)espwl_init_data, size);
}
EXPORT_SYMBOL(espwl_sip_send_chip_init);

void espwl_sip_get_mac_addr(struct espwl_sip *sip)
{
	BUG_ON(!sip || !sip->wpub);
	sip->wpub->trans_ops->send_sip_cmd(sip->wpub, SIP_CMD_GET_MAC_ADDR,
					   NULL, 0);
}
EXPORT_SYMBOL(espwl_sip_get_mac_addr);

static void espwl_sip_free_init_ctrl_buf(struct espwl_sip *sip)
{
	struct sip_pkt *pkt, *tpkt;

	list_for_each_entry_safe(pkt, tpkt, &sip->free_ctrl_txbuf, list) {
		list_del(&pkt->list);
		kfree(pkt->buf_begin);
		kfree(pkt);
	}

	list_for_each_entry_safe(pkt, tpkt, &sip->free_ctrl_rxbuf, list) {
		list_del(&pkt->list);
		kfree(pkt->buf_begin);
		kfree(pkt);
	}
}

/*
 * SDIO/PCIE/USB SIP Attach to entry when boot up
 */
struct espwl_sip *espwl_sip_attach(struct espwl_sif_ctrl *sctrl)
{
	struct espwl_sip *sip = NULL;
	struct sip_pkt *pkt = NULL;
	int i;
	int po = 0;

	if (sctrl && sctrl->shmem && sctrl->shmem->sip) {
		atomic_inc(&sctrl->shmem->sip->ref);
		return sctrl->shmem->sip;
	}

	sip = kzalloc(sizeof(struct espwl_sip), GFP_KERNEL);
	if (sip == NULL) {
		pr_err("no mem for sip! \n");
		goto _err_sip;
	}

	sip->sctrl = sctrl;

	po = get_order(SIP_TX_AGGR_BUF_SIZE);
	sip->tx_aggr_buf = (u8 *)__get_free_pages(GFP_ATOMIC, po);
	if (sip->tx_aggr_buf == NULL) {
		pr_err("no mem for tx_aggr_buf! \n");
		goto _err_aggr;
	}

	spin_lock_init(&sip->lock);

	INIT_LIST_HEAD(&sip->free_ctrl_txbuf);
	INIT_LIST_HEAD(&sip->free_ctrl_rxbuf);

	for (i = 0; i < SIP_CTRL_BUF_N; i++) {
		pkt = kzalloc(sizeof(struct sip_pkt), GFP_KERNEL);
		if (!pkt)
			goto _err_pkt;

		pkt->buf_begin = kzalloc(SIP_CTRL_BUF_SZ, GFP_KERNEL);
		if (pkt->buf_begin == NULL) {
			kfree(pkt);
			pkt = NULL;
			goto _err_pkt;
		}

		pkt->buf_len = SIP_CTRL_BUF_SZ;
		pkt->buf = pkt->buf_begin;

		if (i < SIP_CTRL_TXBUF_N) {
			list_add_tail(&pkt->list, &sip->free_ctrl_txbuf);
		} else {
			list_add_tail(&pkt->list, &sip->free_ctrl_rxbuf);
		}
	}

	mutex_init(&sip->rx_mtx);
	skb_queue_head_init(&sip->rxq);
	skb_queue_head_init(&sip->rxq_dma);
	INIT_WORK(&sip->rx_process_work, espwl_sip_rxq_process);
	INIT_WORK(&sip->rx_dma_process_work, espwl_sip_rx_dma_process);

	atomic_set(&sip->noise_floor, -96);
	atomic_set(&sip->state, SIP_INIT);
	atomic_set(&sip->tx_credits, 0);
	sip->tx_recycle_cnt = 0;

	sip->txseq = 0;
	sip->rxseq = 2; //workaround for esp32e22

	sip->last_rx_pkt_len = 0;

	if (sip->rawbuf == NULL) {
		sip->rawbuf = kzalloc(SIP_BOOT_BUF_SIZE, GFP_KERNEL);
		if (sip->rawbuf == NULL) {
			pr_err("no mem for rawbuf! \n");
			goto _err_pkt;
		}
	}

	sip->to_host_seq = 0;
	atomic_set(&sip->ref, 0);
	atomic_set(&sip->state, SIP_PREPARE_BOOT);
	sip->tx_queue_resume_threshold = SIP_TX_QUEUE_RESUME_THRESHOLD_DEFAULT;

	return sip;

_err_pkt:
	espwl_sip_free_init_ctrl_buf(sip);
	if (sip->tx_aggr_buf) {
		po = get_order(SIP_TX_AGGR_BUF_SIZE);
		free_pages((unsigned long)sip->tx_aggr_buf, po);
		sip->tx_aggr_buf = NULL;
	}
_err_aggr:
	if (sip) {
		kfree(sip);
		sip = NULL;
	}
_err_sip:
	return NULL;
}
EXPORT_SYMBOL(espwl_sip_attach);

static void espwl_sip_free_ctrl_skbuff(struct espwl_sip *sip,
				       struct sk_buff *skb)
{
	memset(IEEE80211_SKB_CB(skb), 0, sizeof(struct ieee80211_tx_info));
	kfree_skb(skb);
}

/*
 *	TX Routine
 */
static bool espwl_is_ip_pkt(struct sk_buff *skb)
{
	struct ieee80211_hdr *hdr = (struct ieee80211_hdr *)skb->data;
	int hdrlen;
	struct llc_snap_hdr *llc;
	bool is_amsdu;

	if (!ieee80211_is_data(hdr->frame_control))
		return false;

	is_amsdu = ieee80211_is_data_qos(hdr->frame_control) &&
		   (*ieee80211_get_qos_ctl(hdr) &
		    IEEE80211_QOS_CTL_A_MSDU_PRESENT);
	if (is_amsdu) {
		return true;
	}

	hdrlen = ieee80211_hdrlen(hdr->frame_control);

	if (ieee80211_has_protected(hdr->frame_control))
		hdrlen += IEEE80211_SKB_CB(skb)->control.hw_key->iv_len;

	if (skb->len < hdrlen + sizeof(struct llc_snap_hdr))
		return false;

	llc = (struct llc_snap_hdr *)(skb->data + hdrlen);

	if (ntohs(llc->eth_type) != ETH_P_IP)
		return false;
	else
		return true;
}

static __maybe_unused bool espwl_check_ac_tid(u8 *pkt, u8 ac, u8 tid)
{
	struct ieee80211_hdr *wh = (struct ieee80211_hdr *)pkt;

#ifdef TID_DEBUG
	u16 real_tid = 0;
#endif //TID_DEBUG

	if (ieee80211_is_data_qos(wh->frame_control)) {
#ifdef TID_DEBUG
		real_tid = *ieee80211_get_qos_ctl(wh) &
			   IEEE80211_QOS_CTL_TID_MASK;

		pr_info("ac:%u, tid:%u, tid in pkt:%u\n", ac, tid, real_tid);
		if (tid != real_tid) {
			pr_debug("111 ac:%u, tid:%u, tid in pkt:%u\n", ac, tid,
				 real_tid);
		}
		if (TID_TO_AC(tid) != ac) {
			pr_debug("222 ac:%u, tid:%u, tid in pkt:%u\n", ac, tid,
				 real_tid);
		}
#endif /* TID_DEBUG*/

	} else if (ieee80211_is_mgmt(wh->frame_control)) {
#ifdef TID_DEBUG
		pr_info("ac:%u, tid:%u\n", ac, tid);
		if (tid != 7 || ac != WME_AC_VO) {
			pr_debug("333 ac:%u, tid:%u\n", ac, tid);
		}
#endif /* TID_DEBUG*/

	} else {
		if (ieee80211_is_ctl(wh->frame_control)) {
#ifdef TID_DEBUG
			pr_info("%s is ctrl pkt fc 0x%04x ac:%u, tid:%u, tid in pkt:%u\n",
				__func__, wh->frame_control, ac, tid, real_tid);
#endif /* TID_DEBUG*/

		} else {
			if (tid != 0 || ac != WME_AC_BE) {
				//pr_debug("444 ac:%u, tid:%u \n", ac, tid);
				if (tid == 7 && ac == WME_AC_VO)
					return false;
			}
			return true; //hack to modify non-qos null data.
		}
	}

	return false;
}

static void espwl_sip_tx_status_report(struct espwl_sip *sip,
				       struct sk_buff *skb,
				       struct ieee80211_tx_info *tx_info,
				       bool success)
{
	if (!(tx_info->flags & IEEE80211_TX_CTL_AMPDU)) {
		if (likely(success))
			tx_info->flags |= IEEE80211_TX_STAT_ACK;
		else
			tx_info->flags &= ~IEEE80211_TX_STAT_ACK;

		/* manipulate rate status... */
		tx_info->status.rates[0].idx = 11;
		tx_info->status.rates[0].count = 1;
		tx_info->status.rates[0].flags = 0;
		tx_info->status.rates[1].idx = -1;
	} else {
		tx_info->flags |= IEEE80211_TX_STAT_AMPDU |
				  IEEE80211_TX_STAT_ACK;

		tx_info->status.ampdu_len = 1;
		tx_info->status.ampdu_ack_len = 1;

		/* manipulate rate status... */
		tx_info->status.rates[0].idx = 7;
		tx_info->status.rates[0].count = 1;
		tx_info->status.rates[0].flags = IEEE80211_TX_RC_MCS |
						 IEEE80211_TX_RC_SHORT_GI;
		tx_info->status.rates[1].idx = -1;
	}

	if (tx_info->flags & IEEE80211_TX_STAT_AMPDU) {
		espwl_dbg(sip->wpub, ESPWL_DBG_TX, "%s ampdu status! \n",
			  __func__);
	}

	if (!mod_support_no_txampdu()) {
		struct ieee80211_tx_info *tx_info = IEEE80211_SKB_CB(skb);
		struct ieee80211_hdr *wh = (struct ieee80211_hdr *)skb->data;

		if (ieee80211_is_data_qos(wh->frame_control)) {
			if (!(tx_info->flags & IEEE80211_TX_CTL_AMPDU)) {
				u8 tidno = ieee80211_get_qos_ctl(wh)[0] &
					   IEEE80211_QOS_CTL_TID_MASK;
				struct espwl_sta *node;
				struct espwl_tx_tid *tid;
				struct ieee80211_sta *sta;

				node = espwl_get_node_by_addr(sip->wpub,
							      wh->addr1);
				if (WARN_ON(!node || !node->sta))
					goto _exit;

				sta = node->sta;
				tid = &node->tid[tidno];

				spin_lock_bh(&sip->wpub->tx_ampdu_lock);
				//start session
				if (tid == NULL) {
					spin_unlock_bh(
						&sip->wpub->tx_ampdu_lock);
					ESSERT(0);
					goto _exit;
				}

				if ((tid->state == ESPWL_TID_STATE_INIT) &&
				    (TID_TO_AC(tidno) != WME_AC_VO) &&
				    tid->cnt >= 0) {
					tid->state = ESPWL_TID_STATE_TRIGGER;

					espwl_info(
						sip->wpub,
						"sip: tx_ba_session_start addr=%pM tid=%u\n",
						wh->addr1, tidno);

					spin_unlock_bh(
						&sip->wpub->tx_ampdu_lock);
					ieee80211_start_tx_ba_session(sta,
								      tidno, 0);
				} else {
					if (tid->state == ESPWL_TID_STATE_INIT)
						tid->cnt++;
					else
						tid->cnt = 0;

					spin_unlock_bh(
						&sip->wpub->tx_ampdu_lock);
				}
			}
		}
	}

_exit:
	skb_queue_tail(&sip->wpub->txdoneq, skb);
}

static __maybe_unused uint8_t tid_map_to_ac(uint8_t tid)
{
	uint8_t ac = 0;
	switch (tid) {
	case 0:
	case 3:
		ac = 2;
		break;
	case 1:
	case 2:
		ac = 3;
		break;
	case 4:
	case 5:
		ac = 1;
		break;
	default:
		ac = 0;
		break;
	}
	return ac;
}

/* IP/UDP protocol constants */
#define IPV4_PROTOCOL_OFFSET 8 /* Protocol field offset in IP header */
#define IPV4_PROTOCOL_UDP 17 /* UDP protocol number */
#define IPV4_UDP_SOURCE_PORT_OFFSET \
	0 /* UDP source port offset (relative to UDP header) */
#define IPV4_UDP_DESTINATION_PORT_OFFSET \
	2 /* UDP destination port offset (relative to UDP header) */
#define IPV4_DHCP_PORT1 67 /* DHCP server port */
#define IPV4_DHCP_PORT2 68 /* DHCP client port */
#define IPV4_DNS_PORT 53 /* DNS port */

static u8 *get_ether_dhost(struct ieee80211_hdr *whdr)
{
	u16 fc = le16_to_cpu(whdr->frame_control);

	/* ToDS=1, FromDS=0 → STA->AP, DA在addr3 */
	if (ieee80211_has_tods(fc) && !ieee80211_has_fromds(fc))
		return whdr->addr3;

	/* ToDS=0, FromDS=1 → AP->STA, DA在addr1 */
	if (!ieee80211_has_tods(fc) && ieee80211_has_fromds(fc))
		return whdr->addr1;

	/* ToDS=1, FromDS=1 → WDS，DA在addr3 */
	if (ieee80211_has_tods(fc) && ieee80211_has_fromds(fc))
		return whdr->addr3;

	/* ToDS=0, FromDS=0 → IBSS/STA->STA，DA在addr1 */
	return whdr->addr1;
}
/*
 * Set per_pkt_rate based on ethernet frame type
 * For non A-MSDU data frames, extract ethernet frame type from LLC/SNAP header
 * Set per_pkt_rate to 1 for EAPOL, WAPI, ARP frames of STA, or IP/UDP DHCP/DNS frames, otherwise keep default 0
 */
static void
espwl_set_per_pkt_rate_from_ether_type(struct sk_buff *skb,
				       struct ieee80211_hdr *whdr,
				       struct ieee80211_tx_info *itx_info,
				       struct esp_mpdu_txdesc_info *tx_desc)
{
	int hdrlen;
	u8 *pos;
	int len;
	bool is_amsdu = false;
	u8 *dhost;

	if (!ieee80211_is_data(whdr->frame_control))
		return;

	if (ieee80211_is_data_qos(whdr->frame_control)) {
		return;
	}

	dhost = get_ether_dhost(whdr);
	/* Check if destination is multicast or node doesn't support QoS */
	if (is_multicast_ether_addr(dhost)) {
		tx_desc->per_pkt_rate = 1;
		return;
	}

	hdrlen = ieee80211_hdrlen(whdr->frame_control);

	if (ieee80211_has_protected(whdr->frame_control) &&
	    itx_info->control.hw_key)
		hdrlen += itx_info->control.hw_key->iv_len;

	if (skb->len <= hdrlen)
		return;

	pos = skb->data + hdrlen;
	len = skb->len - hdrlen;

	/* Check if this is an A-MSDU frame */
	if (ieee80211_is_data_qos(whdr->frame_control)) {
		u8 *qos_ctl = ieee80211_get_qos_ctl(whdr);
		is_amsdu = (qos_ctl[0] & IEEE80211_QOS_CTL_A_MSDU_PRESENT) != 0;
	}

	/* ---------- Non A-MSDU: LLC/SNAP ---------- */
	if (!is_amsdu) {
		if (len >= sizeof(struct llc_snap_hdr)) {
			struct llc_snap_hdr *llc = (void *)pos;
			__be16 ether_type = llc->eth_type;
			u8 *ip_hdr;
			int ip_hdr_len;
			u8 *udp_hdr;
			__be16 sport, dport;

			/* Check for EAPOL, WAPI, or ARP frames */
			if (ether_type == htons(0x888e) || /* EAPOL */
			    ether_type == htons(0x88b4) || /* WAPI */
			    (tx_desc->ifidx == 0 &&
			     ether_type == htons(ETH_P_ARP))) {
				tx_desc->per_pkt_rate = 1;
				return;
			}

			/* Check for IP frames */
			if (ether_type == htons(ETH_P_IP)) {
				/* IP frame: check UDP protocol and DHCP/DNS ports */
				ip_hdr = pos + sizeof(struct llc_snap_hdr);

				/* Check if we have enough data for IP header */
				if (len < sizeof(struct llc_snap_hdr) + 20)
					return;

				/* Get IP header length (IHL field, in 32-bit words) */
				ip_hdr_len = (ip_hdr[0] & 0x0f) * 4;
				if (ip_hdr_len < 20)
					return;

				/* Check if we have enough data for IP header + UDP header */
				if (len < sizeof(struct llc_snap_hdr) +
						  ip_hdr_len + 8)
					return;

				/* Check if protocol is UDP */
				if (ip_hdr[IPV4_PROTOCOL_OFFSET] ==
				    IPV4_PROTOCOL_UDP) {
					/* Get UDP header (after IP header) */
					udp_hdr = ip_hdr + ip_hdr_len;

					/* Get UDP source and destination ports */
					sport = ntohs(*(
						__be16 *)(udp_hdr +
							  IPV4_UDP_SOURCE_PORT_OFFSET));
					dport = ntohs(*(
						__be16 *)(udp_hdr +
							  IPV4_UDP_DESTINATION_PORT_OFFSET));

					/* Check if it's DHCP or DNS */
					if ((sport == IPV4_DHCP_PORT1 ||
					     sport == IPV4_DHCP_PORT2) ||
					    (sport == IPV4_DNS_PORT ||
					     dport == IPV4_DNS_PORT)) {
						tx_desc->per_pkt_rate = 1;
						return;
					}
				}
			}
		}
	}
}
static int espwl_enc_plus_len(int crypto)
{
	int len = 0;
	switch (crypto) {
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

/* setup sip header and tx info, copy pkt into aggr buf */
static int espwl_sip_pack_pkt(struct espwl_sip *sip, struct sk_buff *skb,
			      int *pm_state, bool *first_mpdu)
{
	struct ieee80211_tx_info *itx_info;
	struct sip_hdr *shdr;
	u32 tx_len = 0, offset = 0, tx_offset = 0;
	bool is_data = true;
	//__le32 htc = 0x13;
	int enc_plus_len = 0;
	struct esp_mpdu_txdesc_info *tx_desc;
	struct espwl_tx_ampdu_entry *entry;
	struct sip_txbuff_addr tx_addr;
	bool tx_alloced = false;
	u16 seq;
	u32 tx_blksz = READ_ONCE(sip->tx_blksz);

	itx_info = IEEE80211_SKB_CB(skb);

	if (itx_info->flags == 0xffffffff) {
		shdr = (struct sip_hdr *)skb->data;
		is_data = false;
		tx_len = skb->len;
		shdr->seq = sip->txseq++;
		memcpy(sip->tx_aggr_write_ptr + offset, skb->data, skb->len);
		espwl_sip_free_ctrl_skbuff(sip, skb);
		tx_len = roundup(tx_len, tx_blksz);
		sip->tx_aggr_write_ptr += tx_len;
		sip->tx_tot_len += tx_len;
		*first_mpdu = true; /* fix cmd+data combine skb */
		return 0;
	} else {
		struct ieee80211_hdr *whdr = (struct ieee80211_hdr *)skb->data;
		struct espwl_vif *evif =
			(struct espwl_vif *)itx_info->control.vif->drv_priv;
		u8 sta_index;
		struct espwl_sta *node;

		if (*first_mpdu) {
			/* sip header place */
			shdr = (struct sip_hdr *)(sip->tx_aggr_write_ptr);
			/* update sip header */
			shdr->fc[0] = 0;
			shdr->fc[1] = 0;

			SIP_HDR_SET_TYPE(shdr->fc[0], SIP_DESC_DATA);

			shdr->seq = sip->txseq++; /* update sip_hdr seq */
			shdr->len = cpu_to_le16(
				tx_blksz); /* sip hdr len fixed to one blksz */
			*first_mpdu = false; /* fix data+data combine skb */
			sip->tx_aggr_write_ptr += tx_blksz; /* one mblk size */
		} else {
			/* sip header place */
			shdr = (struct sip_hdr *)(sip->tx_aggr_write_ptr -
						  tx_blksz);
		}

		if (unlikely(!evif->wpub)) {
			espwl_sip_tx_status_report(sip, skb, itx_info, false);
			atomic_dec(&sip->tx_data_pkt_queued);
			return -EINVAL;
		}

		/*
* put in one 512 bytes mlbk
*
*  Case:
* +---------+---------+----------+---------+--------------+
* | sip_hdr | tx_desc |  tx_desc | tx_desc |.....(len 521)|
* +---------+---------+----------+---------+--------------+
*                  \
*               +------------------+
*               |entry | skb->data |
*               +------------------+
*/

		/* make sure data is start at 4 bytes aligned addr. */
		offset += (roundup(sizeof(struct sip_hdr), 4) +
			   (sip->txdesc_offset *
			    roundup(sizeof(struct esp_mpdu_txdesc_info), 4)));

		/* update txdesc header */
		tx_desc =
			(struct esp_mpdu_txdesc_info *)(sip->tx_aggr_write_ptr -
							tx_blksz + offset);
		memset(tx_desc, 0, sizeof(struct esp_mpdu_txdesc_info));

		tx_desc->is_ampdu =
			(itx_info->flags & IEEE80211_TX_CTL_AMPDU) &&
			(espwl_is_ip_pkt(skb));

		/* make room for encrypted pkt */
		if (itx_info->control.hw_key) {
			int alg = espwl_cipher2alg(
				itx_info->control.hw_key->cipher);

			if (unlikely(alg == -1)) {
				espwl_sip_tx_status_report(sip, skb, itx_info,
							   false);
				atomic_dec(&sip->tx_data_pkt_queued);
				return -1;
			} else {
				//tx_desc->ds_enc_flag = alg + 1;
				tx_desc->encrypt = alg;
			}

			// 2bit for 4bssid index,use bit(7) ,bit(6);1bit for 2bssid,bit(7)
			tx_desc->hw_kid =
				(itx_info->control.hw_key->hw_key_idx - 2) |
				(evif->index << 6);
			enc_plus_len = espwl_enc_plus_len(
				itx_info->control.hw_key->cipher);
		} else {
			tx_desc->encrypt = 0;
			tx_desc->hw_kid = (evif->index << 6 | evif->index);
		}

		tx_desc->ifidx = evif->index;

		/* update sip tx info */
		node = espwl_get_node_by_addr(evif->wpub, whdr->addr1);
		if (node != NULL) {
			sta_index = node->index;
			tx_desc->index = sta_index;
			tx_desc->peer_id = node->index; // use index as peer_id
		} else {
			sta_index = ESPWL_MAX_STA + 1;
			tx_desc->peer_id = ESPWL_MAX_STA + 1;
		}

		//TODO
		//SIP_HDR_SET_IFIDX(tx_desc->ifdex, evif->index << 3 | sta_index);
		//tx_desc->ds_p2p = itx_info->control.vif->p2p;

		//if(evif->index == 1)
		//	tx_desc->ds_p2p = 1;

		// tx_desc->ac = skb_get_queue_mapping(skb);
		tx_desc->tid = skb->priority & IEEE80211_QOS_CTL_TAG1D_MASK;
		tx_desc->ac = TID_TO_AC(tx_desc->tid) + 4 * (tx_desc->ifidx);
		//tx_desc->peer_id = tid_map_to_peer_id(tx_desc->tid);
		//tx_desc->peer_id = SIP_HDR_GET_IFIDX(shdr->fc[0]);
		tx_desc->fc_type = *(u8 *)whdr & 0x0c;
		tx_desc->fc_subtype = *(u8 *)whdr & 0xf0;

		if (ieee80211_is_mgmt(whdr->frame_control)) {
			/* addba/delba/bar may use different tid/ac */
#if 1
			// if (tx_desc->ds_ac == WME_AC_VO) {
			// 		tx_desc->ds_tid = 7;
			// }
			// if(ieee80211_is_action(whdr->frame_control))
			// {
			tx_desc->tid = 8;
			//tx_desc->peer_id = 8;
			//tx_desc->ac = 7;
			tx_desc->ac = WME_AC_VO + 4 * (tx_desc->ifidx);
			// }

			if (ieee80211_is_action(whdr->frame_control)) {
				// Parse ADDBA Req Info
				uint8_t *mac_frm = (uint8_t *)(skb->data);
				uint8_t *action_field =
					mac_frm + 24; // TODO: PMF enabled?
				if ((*action_field == 0x03) &&
				    (*(action_field + 1) == 0x01)) {
					tx_desc->addba_peer_id = 0;
					tx_desc->addba_tid =
						(*(action_field + 5) >> 2) &
						0xf;
					tx_desc->addba_valid = 1;
				} else {
					tx_desc->addba_valid = 0;
				}
			}
#endif
		}
		if ((tx_desc->tid != 0) && (tx_desc->tid != 1) &&
		    (tx_desc->tid != 5) && (tx_desc->tid != 7) &&
		    (tx_desc->tid != 8)) {
			if (tx_desc->tid == 2) {
				tx_desc->tid = 1;
			} else if (tx_desc->tid == 3) {
				tx_desc->tid = 0;
			} else if (tx_desc->tid == 4) {
				tx_desc->tid = 5;
			} else if (tx_desc->tid == 6) {
				tx_desc->tid = 7;
			}
			tx_desc->ac =
				TID_TO_AC(tx_desc->tid) +
				4 * (tx_desc->ifidx); // TODO: just work-around for this version
		}
		/* frame seq */
		seq = (le16_to_cpu(whdr->seq_ctrl) & IEEE80211_SCTL_SEQ) >> 4;
		tx_desc->seq = cpu_to_le16(seq);
		/* bmc */
		if (is_broadcast_ether_addr(whdr->addr1)) {
			tx_desc->is_multicast = 2;
		} else if (is_multicast_ether_addr(whdr->addr1)) {
			tx_desc->is_multicast = 1;
		} else {
			tx_desc->is_multicast = 0;
		}

		/* alloc txaddr */
		spin_lock_bh(&sip->wpub->bitmap_lock);
		tx_alloced = sip->wpub->hif.ops->alloc_txbuff(sip->wpub,
							      &tx_addr, skb);
		if (unlikely(!tx_alloced)) {
			spin_unlock_bh(&sip->wpub->bitmap_lock);
			espwl_sip_tx_status_report(sip, skb, itx_info, false);
			atomic_dec(&sip->tx_data_pkt_queued);
			return -EINVAL;
		} else {
			atomic_dec(&sip->tx_queue_fw);
			sip->txdesc_num++;
			sip->txdesc_offset++;
			/* update sip header */
			shdr->u.recycled_credits =
				sip->txdesc_num; //reuse credits
			if (sip->txdesc_num >= sip->tx_desc_num_limit)
				*first_mpdu = true;
		}
		spin_unlock_bh(&sip->wpub->bitmap_lock);

		/* set more txinfo */

		tx_desc->length =
			skb->len +
			sizeof(struct espwl_tx_ampdu_entry); // need consider ampdu entry

		tx_desc->tx_owner = cpu_to_le16(1);
		tx_desc->tx_vaild = cpu_to_le16(true);

		tx_desc->buff_addr =
			(u32)((tx_addr.paddr & (sip->wpub->mapaddr_mask)) |
			      (sip->wpub->mapaddr_start));
		tx_desc->occued_bit = tx_addr.curr_bit;

		/* txbuff always carry ampdu entry */
		entry = (struct espwl_tx_ampdu_entry *)(tx_addr.vaddr);
		entry->mpdu_len = skb->len + enc_plus_len +
				  FCS_LEN; // fw will add FCS for tx DMA length
		entry->single =
			0; // nor MPDU & AMPDU do not set this bit, only used for SAMPDU
		entry->seq = cpu_to_le16(seq);

		tx_offset = roundup(sizeof(struct espwl_tx_ampdu_entry), 4);
		memcpy((u8 *)(tx_addr.vaddr + tx_offset), skb->data, skb->len);

		/* Set per_pkt_rate based on ethernet frame type */
		espwl_set_per_pkt_rate_from_ether_type(skb, whdr, itx_info,
						       tx_desc);
	}

	if (is_data) {
		spin_lock_bh(&sip->wpub->tx_lock);
		sip->txdataseq = shdr->seq;
		spin_unlock_bh(&sip->wpub->tx_lock);

		/* fake a tx_status and report to mac80211 stack to speed up tx, may affect
		 *	1) rate control (now it's all in target, so should be OK)
		 *	2) ps mode, mac80211 want to check ACK of ps/nulldata to see if AP is awake
		 *	3) BAR, mac80211 do BAR by checking ACK
		 */
		/*
		 *	XXX: need to adjust for 11n, e.g. report tx_status according to BA received in target
		 */
		espwl_sip_tx_status_report(sip, skb, itx_info,
					   true); // fast report txstatus
		atomic_dec(&sip->tx_data_pkt_queued);

		//STRACE_TX_DATA_INC();
	}

	return 0;
}

static void espwl_sip_after_write_pkts(struct espwl_sip *sip)
{
	espwl_sip_txdoneq_process(sip);
	//disable tx_data
}

/* write pkts in aggr buf to target memory */
static int espwl_sip_write_pkts(struct espwl_sip *sip, int pm_state)
{
	int tx_aggr_len = 0;
	int err = 0;

	tx_aggr_len = sip->tx_aggr_write_ptr - sip->tx_aggr_buf;
	if (tx_aggr_len < sizeof(struct sip_hdr)) {
		espwl_err(sip->wpub, "%s tx_aggr_len %d\n", __func__,
			  tx_aggr_len);
		ESSERT(0);
		return 0;
	}

	if ((tx_aggr_len & 0x3) != 0) {
		ESSERT(0);
		return 0;
	}

	err = sip->wpub->hif.ops->common_write(sip, sip->tx_aggr_buf,
					       tx_aggr_len, ESP_SIF_NOSYNC);

	sip->tx_aggr_write_ptr = sip->tx_aggr_buf;
	sip->tx_tot_len = 0;
	sip->txdesc_num = 0;
	sip->txdesc_offset = 0;

	if (err) {
		espwl_err(sip->wpub, "func %s: err!!!!!!!!!: %d\n", __func__,
			  err);
	}

	return err;
}

/*
 *	NB: this routine should be locked when calling
 */

//Compare Wi-Fi sequence numbers (with wraparound handling)
#define SEQ_LT(a, b) ((((a) - (b)) & 0xfff) > 2048)

// A 2D array records the last processed sequence number for each (peer_id, tid) pair
// peer_id range: 0 to ESPWL_MAX_STA + 1 (total 6 values)
// tid range: 0 to 7 (8 TIDs)
u16 last_seq_record[ESPWL_MAX_STA + 2][8] = { [0 ... ESPWL_MAX_STA +
					       1] = { [0 ... 7] = 0xFFFF } };

void espwl_reset_last_seq_record(void)
{
	int i, j;
	for (i = 0; i < ESPWL_MAX_STA + 2; i++) {
		for (j = 0; j < 8; j++) {
			last_seq_record[i][j] = 0xFFFF;
		}
	}
	pr_info("espwl: Reset last_seq_record for all peer_id and TIDs\n");
}
EXPORT_SYMBOL(espwl_reset_last_seq_record);

void espwl_sip_txq_process(struct espwl *wpub)
{
	struct sk_buff *skb;
	//struct espwl_sip *sip = wpub->esp_sip;
	u32 pkt_len = 0, tx_len = 0, tx_blksz = 0;
	int blknum = 0;
	bool queued_back = false;
	bool out_of_credits = false;
	struct ieee80211_tx_info *itx_info;
	int pm_state = 0;
	int ret = 0;
	bool first_mpdu = true;
	struct espwl_sip *sip;

	if (unlikely(!wpub || !(sip = wpub->esp_sip))) {
		pr_err("func %s, invalid params\n", __func__);
		return;
	}

	/*
	 * Firstly fill tx credits in sifctrl
	 */
	wpub->trans_ops->reclaim_tx_credits(wpub);
	tx_blksz = READ_ONCE(sip->tx_blksz);

	while ((skb = skb_dequeue(&wpub->txq))) {
		itx_info = IEEE80211_SKB_CB(skb);

		/* Data Skb */
		if (itx_info->flags != 0xffffffff) {
			/* check if current enough txdesc, use it at least 32 */

			// If it's a data packet, ensure that the MAC sequence number increases monotonically
			struct ieee80211_hdr *whdr =
				(struct ieee80211_hdr *)skb->data;
			if (ieee80211_is_data_qos(whdr->frame_control)) {
				u16 seq = (le16_to_cpu(whdr->seq_ctrl) &
					   IEEE80211_SCTL_SEQ) >>
					  4;
				u8 tid = skb->priority &
					 IEEE80211_QOS_CTL_TAG1D_MASK;
				struct espwl_sta *node;

				// Get peer_id/index from the destination address
				// If node is NULL, it means not connected yet, skip out-of-order check
				node = espwl_get_node_by_addr(wpub,
							      whdr->addr1);
				if (node != NULL) {
					u8 peer_id = node->index;

					if (last_seq_record[peer_id][tid] !=
					    0xFFFF) {
						if (SEQ_LT(seq,
							   last_seq_record
								   [peer_id]
								   [tid])) {
							// The current packet's sequence number is less than the last recorded one, it is considered an out-of-order packet
							pr_warn("[HOST] Drop out-of-order packet: peer_id=%u, tid=%u, seq=%u (last=%u)\n",
								peer_id, tid,
								seq,
								last_seq_record
									[peer_id]
									[tid]);
							kfree_skb(skb);
							continue;
						}
					}

					// update records
					last_seq_record[peer_id][tid] = seq;
				}
			}

			if (atomic_read(&sip->tx_queue_fw) < 32) {
				queued_back = true;
				out_of_credits = true;
				break;
			}
			/* start mpdu */
			if (first_mpdu) {
				pkt_len = tx_blksz;
				blknum =
					1; // only need one block to carry all txdesc
				sip->txdesc_num = 0;
				sip->txdesc_offset = 0;
			} else {
				pkt_len = 0;
				blknum = 0;
			}
		} else { /* Cmd Skb */
			/* current design simply requires every sip_hdr must be at the begin of mblk, that definitely
		 * need to be optimized, e.g. calculate remaining length in the previous mblk, if it larger than
		 * certain threshold (e.g, whole pkt or > 50% of pkt or 2 x sizeof(struct sip_hdr), append pkt
		 * to the previous mblk.  This might be done in sip_pack_pkt()
		 */
			pkt_len = roundup(skb->len, tx_blksz);
			blknum = pkt_len / tx_blksz;
		}

		/* tx_credits make sure enough txfifo */
		if (atomic_read(&sip->tx_credits) < blknum) {
			queued_back = true;
			out_of_credits = true;
			break;
		}

		tx_len += pkt_len;
		if (tx_len > SIP_TX_AGGR_BUF_SIZE) {
			/* do we need to have limitation likemax 8 pkts in a row? */
			//espwl_dbg(wpub, ESPWL_DBG_SIP, "%s too much pkts in one shot!\n", __func__);
			espwl_warn(
				wpub,
				"sip: tx_aggr too_many_pkts tx_len=%d cap=%ld tx_credits=%d\n",
				tx_len, (long)SIP_TX_AGGR_BUF_SIZE,
				atomic_read(&sip->tx_credits));
			//STRACE_TX_ONE_SHOT_INC();
			tx_len -= pkt_len;
			queued_back = true;
			break;
		}
		if (espwl_sip_pack_pkt(sip, skb, &pm_state, &first_mpdu) != 0) {
			espwl_err(wpub, "sip: pack_pkt failed\n");
			/* wrong pkt, won't send to target */
			tx_len -= pkt_len;
			continue;
		}
		if (blknum) {
			atomic_sub(blknum, &sip->tx_credits);
		}
	} /* end of skb_dequeue */

	if (queued_back) {
		espwl_dbg(wpub, ESPWL_DBG_SIP, "%s queued back!\n", __func__);
		skb_queue_head(&wpub->txq, skb);
	}

	if (atomic_read(&sip->state) == SIP_STOP) {
		espwl_dbg(wpub, ESPWL_DBG_SIP, "%s sip stop!\n", __func__);
		queued_back = 1;
		tx_len = 0;
		espwl_sip_after_write_pkts(sip);
	}
	/* fetch pkts in wpub->txq but no post */
	espwl_ops_fetch_wake_tx_queue(wpub);

	if (tx_len) {
		ret = espwl_sip_write_pkts(sip, pm_state);
		if (unlikely(ret)) {
			espwl_err(wpub, "%s: sip write pkts err = %d\n",
				  __func__, ret);
			return;
		}

		espwl_sip_after_write_pkts(sip);
		espwl_sip_trigger_txq_process(sip);
	}

	if (queued_back && !out_of_credits) {
		/* skb pending, do async process again */
		espwl_sip_trigger_txq_process(sip);
	}
}

static void espwl_sip_reclaim_ctrl_buf(struct espwl_sip *sip,
				       struct sip_pkt *pkt, SIP_BUF_TYPE bftype)
{
	struct list_head *bflist = NULL;

	if (bftype == SIP_TX_CTRL_BUF)
		bflist = &sip->free_ctrl_txbuf;
	else if (bftype == SIP_RX_CTRL_BUF)
		bflist = &sip->free_ctrl_rxbuf;
	else
		return;

	pkt->buf = pkt->buf_begin;

	spin_lock_bh(&sip->lock);
	list_add_tail(&pkt->list, bflist);
	spin_unlock_bh(&sip->lock);
}

static struct sip_pkt *espwl_sip_get_ctrl_buf(struct espwl_sip *sip,
					      SIP_BUF_TYPE bftype)
{
	struct sip_pkt *pkt = NULL;
	struct list_head *bflist;
	struct sip_hdr *chdr;

	bflist = (bftype == SIP_TX_CTRL_BUF) ? &sip->free_ctrl_txbuf :
					       &sip->free_ctrl_rxbuf;

	spin_lock_bh(&sip->lock);

	if (list_empty(bflist)) {
		spin_unlock_bh(&sip->lock);
		return NULL;
	}

	pkt = list_first_entry(bflist, struct sip_pkt, list);
	list_del(&pkt->list);
	spin_unlock_bh(&sip->lock);

	if (bftype == SIP_TX_CTRL_BUF) {
		chdr = (struct sip_hdr *)pkt->buf_begin;
		SIP_HDR_SET_TYPE(chdr->fc[0], SIP_CTRL);
		pkt->buf = pkt->buf_begin + SIP_CTRL_HDR_LEN;
	} else {
		pkt->buf = pkt->buf_begin;
	}

	return pkt;
}

int espwl_sip_send_cmd(struct espwl_sip *sip, int cid, u32 cmdlen, void *cmd)
{
	struct sip_hdr *chdr;
	struct sip_pkt *pkt = NULL;
	int ret = 0;

	pkt = espwl_sip_get_ctrl_buf(sip, SIP_TX_CTRL_BUF);
	if (pkt == NULL)
		return -ENOMEM;

	chdr = (struct sip_hdr *)pkt->buf_begin;
	chdr->len = cpu_to_le16(SIP_CTRL_HDR_LEN + cmdlen);
	chdr->seq = sip->txseq++;
	chdr->c_cmdid = cid;

	if (cmd) {
		memset(pkt->buf, 0, cmdlen);
		memcpy(pkt->buf, (u8 *)cmd, cmdlen);
	}

	espwl_dbg(sip->wpub, ESPWL_DBG_SIP, "cid %d, len %u, seq %u\n",
		  chdr->c_cmdid, chdr->len, chdr->seq);
	espwl_dbg(sip->wpub, ESPWL_DBG_SIP, "c1 0x%08x c2 0x%08x\n",
		  *(u32 *)&pkt->buf[0], *(u32 *)&pkt->buf[4]);

	if (!sip->wpub->hif.ops->common_write) {
		pr_warn("hif common_write not supported\n");
		return -EINVAL;
	}

	ret = sip->wpub->hif.ops->common_write(sip, pkt->buf_begin, chdr->len,
					       ESP_SIF_SYNC);
	if (ret) {
		espwl_err(sip->wpub, "%s send cmd %d failed \n", __func__, cid);
		return ret;
	}

	espwl_sip_reclaim_ctrl_buf(sip, pkt, SIP_TX_CTRL_BUF);

	/*
	 *	Hack here: reset tx/rx seq before target ram code is up...
	 */
	if (cid == SIP_CMD_BOOTUP) {
		espwl_dbg(sip->wpub, ESPWL_DBG_SDIO,
			  "rx tx txdata seq set to 0 rxseq=%d\n", sip->rxseq);
		sip->rxseq = 2;
		sip->txseq = 0;
		sip->txdataseq = 0;
	}

	return ret;
}
EXPORT_SYMBOL(espwl_sip_send_cmd);

int espwl_sip_cmd_enqueue(struct espwl *wpub, struct sk_buff *skb, int prior,
			  bool force_espwl_wq)
{
	if (WARN_ON(!skb)) {
		espwl_err(wpub, "func %s, skb is NULL\n", __func__);
		return -EINVAL;
	}

	if (prior == ENQUEUE_PRIOR_HEAD)
		skb_queue_head(&wpub->txq, skb);
	else
		skb_queue_tail(&wpub->txq, skb);

	if (force_espwl_wq)
		queue_work(wpub->espwl_wq, &wpub->tx_work);
	else if (wpub->own_wq_disable)
		ieee80211_queue_work(wpub->hw, &wpub->tx_work);
	else
		queue_work(wpub->espwl_wq, &wpub->tx_work);

	return 0;
}
EXPORT_SYMBOL(espwl_sip_cmd_enqueue);

struct sk_buff *espwl_sip_alloc_ctrl_skbuf(struct espwl *wpub, u16 len, u32 cid)
{
	struct sip_hdr *si = NULL;
	struct ieee80211_tx_info *ti = NULL;
	struct sk_buff *skb = NULL;

	BUG_ON(!wpub || !wpub->esp_sip);
	//ESSERT(len <= wpub->esp_sip->tx_blksz);

	/* no need to reserve space for net stack */
	skb = __dev_alloc_skb(len, GFP_KERNEL);
	if (unlikely(!skb)) {
		espwl_err(wpub, "no skb for ctrl alloc!\n");
		return NULL;
	}

	skb->len = len;

	ti = IEEE80211_SKB_CB(skb);
	/* set tx_info flags to 0xffffffff to indicate sip_ctrl pkt */
	ti->flags = 0xffffffff;
	si = (struct sip_hdr *)skb->data;
	memset(si, 0, sizeof(struct sip_hdr));
	SIP_HDR_SET_TYPE(si->fc[0], SIP_CTRL);
	si->len = len;
	si->c_cmdid = cid;

	return skb;
}
EXPORT_SYMBOL(espwl_sip_alloc_ctrl_skbuf);

int espwl_send_sip_cmd(struct espwl *wpub, enum sip_cmd_id cmd_id, u8 *cmd_buf,
		       u16 cmd_len)
{
	struct sk_buff *skb = NULL;

	espwl_dbg(wpub, ESPWL_DBG_SIP, "%s: cmd_id %d len %d\n", __func__,
		  cmd_id, cmd_len);

	if (cmd_id == SIP_CMD_INIT || cmd_id == SIP_CMD_GET_MAC_ADDR) {
		return espwl_sip_send_cmd(wpub->esp_sip, cmd_id, cmd_len,
					  cmd_buf);
	}

	skb = espwl_sip_alloc_ctrl_skbuf(wpub, cmd_len + sizeof(struct sip_hdr),
					 cmd_id);
	if (!skb)
		return -ENOMEM;

	memcpy(skb->data + sizeof(struct sip_hdr), cmd_buf, cmd_len);

	return espwl_sip_cmd_enqueue(wpub, skb, ENQUEUE_PRIOR_TAIL,
				     cmd_id == SIP_CMD_SET_WOW ||
					     cmd_id ==
						     SIP_CMD_SET_WOW_PATTERN ||
					     cmd_id == SIP_CMD_CLEAR_WOW ||
					     cmd_id == SIP_CMD_WOW_FW_WAKEUP);
}
EXPORT_SYMBOL(espwl_send_sip_cmd);

static bool espwl_sip_queue_need_stop(struct espwl_sip *sip)
{
#define SIP_STOP_QUEUE_THRESHOLD 96
#define SIP_TXFIFO_STOP_THRESHOLD 3
	const int queued_pkts = atomic_read(&sip->tx_data_pkt_queued);
	return (queued_pkts >= SIP_STOP_QUEUE_THRESHOLD / 2) ||
	       ((atomic_read(&sip->tx_credits) & 0xffff) <
		SIP_TXFIFO_STOP_THRESHOLD) ||
	       ((atomic_read(&sip->tx_queue_fw) & 0xffff) <
		SIP_STOP_QUEUE_THRESHOLD / 8);
}

void espwl_sip_tx_data_pkt_enqueue(struct espwl *wpub, struct sk_buff *skb)
{
	if (WARN_ON(!wpub || !wpub->esp_sip)) {
		pr_err("func %s: wpub or wpub->sip is NULL\n", __func__);
		return;
	}

	if (WARN_ON(!skb)) {
		pr_err("func %s: skb is NULL\n", __func__);
		return;
	}

	skb_queue_tail(&wpub->txq, skb);

	atomic_inc(&wpub->esp_sip->tx_data_pkt_queued);

	if (espwl_sip_queue_need_stop(wpub->esp_sip)) {
		if (wpub->hw) {
			ieee80211_stop_queues(wpub->hw);
			atomic_set(&wpub->txq_stopped, true);
		}
		espwl_dbg(wpub, ESPWL_DBG_TX,
			  "sip: stop_queues threshold hit\n");
	}

	if (wpub->own_wq_disable) {
		ieee80211_queue_work(wpub->hw, &wpub->tx_work);
	} else {
		queue_work(wpub->espwl_wq, &wpub->tx_work);
	}

	return;
}
EXPORT_SYMBOL(espwl_sip_tx_data_pkt_enqueue);

bool espwl_sip_rxfifo_ring1_rptr_wptr_equal_timeout(struct espwl_sip *sip,
						    unsigned int timeout_ms)
{
	struct espwl *wpub;

	if (!sip)
		return false;
	wpub = sip->wpub;
	if (!wpub || !wpub->trans_ops)
		return false;
	if (!wpub->trans_ops->rxfifo_ring1_rptr_wptr_equal_timeout)
		return false;
	return wpub->trans_ops->rxfifo_ring1_rptr_wptr_equal_timeout(
		wpub, timeout_ms);
}
EXPORT_SYMBOL(espwl_sip_rxfifo_ring1_rptr_wptr_equal_timeout);
