// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */
#ifndef __core_h__
#define __core_h__

#include <linux/average.h>
#include <linux/bitfield.h>
#include <linux/firmware.h>
#include <linux/iopoll.h>
#include <linux/workqueue.h>
#include <net/mac80211.h>
#include <linux/version.h>
#include <linux/hrtimer.h>
#include "hw.h"
#include "trans.h"

#define DRV_DESCRIPTION "Espressif 802.11 Wireless driver for Linux"
#define ESPWL_TX_RX_IDLE_INTERVAL_MS 50
/* Driver Name */
#define DRV_NAME "espwifi"

extern uint32_t tx_buff_num_record;
/* Enable HE Operation (TXOP/RTS) sync from beacon; undef to disable */
#define ESPWL_HE_OPER_BEACON_SYNC 1

struct espwl_chip_info {
	const char *fw_name;
};

union espwl_bus_info {
	const struct espwl_pci_info *pci;
};

struct espwl_driver_info {
	const struct espwl_chip_info *chip;
	union espwl_bus_info bus;
};

struct espwl_wl {
	u8 bssid[ETH_ALEN];
	u8 req_bssid[ETH_ALEN];

	//struct hw_scan_timeout *hsd;
	struct cfg80211_scan_request *scan_req;
	atomic_t ptk_cnt;
	atomic_t gtk_cnt;
	atomic_t tkip_key_set;

	/* MIMO support 2.4G, 5G & 6G */
	struct ieee80211_supported_band sbands[NUM_NL80211_BANDS];

	unsigned long flags;
	atomic_t off;
};

struct espwl_hw_idx_map {
	u8 mac[ETH_ALEN];
	u8 flag;
};

struct espwl_vif {
	struct espwl *wpub;
	u8 index;
	u32 beacon_interval;
	bool ap_up;
	struct timer_list beacon_timer;
	struct timer_list nulldata_timer;
	struct hrtimer tx_rx_idle_timer;
#ifdef ESPWL_HE_OPER_BEACON_SYNC
	/* HE operation: cache last params sent to firmware; sync from beacon when changed */
	u32 last_sent_he_oper_params;
	bool last_sent_he_oper_valid;
	spinlock_t he_oper_lock;
#endif /* ESPWL_HE_OPER_BEACON_SYNC */
};

static inline void espwl_restart_tx_rx_idle_timer(struct espwl_vif *evif)
{
	if (!evif)
		return;
	hrtimer_start(&evif->tx_rx_idle_timer,
		      ms_to_ktime(ESPWL_TX_RX_IDLE_INTERVAL_MS),
		      HRTIMER_MODE_REL);
}

struct espwl_tx_tid {
	u8 state;
	u8 cnt;
	u16 ssn;
};

enum espwl_dev_flags {
	/* Indicates that device is registered */
	ESPWL_FLAG_CORE_REGISTERED,

	/* Use Raw mode instead of native WiFi Tx/Rx encap mode.
	 * Raw mode supports both hardware and software crypto. Native WiFi only
	 * supports hardware crypto.
	 */
	ESPWL_FLAG_RAW_MODE,

	/* Disable HW crypto engine */
	ESPWL_FLAG_HW_CRYPTO_DISABLED,

	/* Bluetooth coexistence enabled */
	ESPWL_FLAG_BTCOEX,

	/* Per Station statistics service */
	ESPWL_FLAG_PEER_STATS,

	/* Indicates that espwl device is during recovery process and not complete */
	ESPWL_FLAG_RESTARTING,

	/* protected by conf_mutex */
	ESPWL_FLAG_NAPI_ENABLED,
};

struct espwl_fw_components {
	size_t board_len;
};

#define ESPWL_MAX_STA 4 /* for one interface */
#define ESPWL_LOSS_COUNT_MAX 5
#define ESPWL_ND_TIME_REMAIN_MAX 11 /* 12*500ms 6000ms (12-1) */
#define ESPWL_ND_TIME_REMAIN_MIN 0 /* immediate */
#define ESPWL_ND_TIMER_INTERVAL 500 /* 500ms */
#define ESPWL_WME_NUM_TID 16

struct espwl_sta {
	struct espwl_tx_tid tid[ESPWL_WME_NUM_TID];
	struct ieee80211_sta *sta;

	u8 ifidx;
	u8 index;
	atomic_t loss_count;
	atomic_t time_remain;
	atomic_t sta_state;
};

#define WME_AC_BE 2
#define WME_AC_BK 3
#define WME_AC_VI 1
#define WME_AC_VO 0

#define TID_TO_AC(_tid)                             \
	((_tid) == 0 || ((_tid) == 3) ? WME_AC_BE : \
	 ((_tid) < 3)		      ? WME_AC_BK : \
	 ((_tid) < 6)		      ? WME_AC_VI : \
					WME_AC_VO)
#define GET_NEXT_SEQ(seq) (((seq) + 1) & 0x0fff)

struct llc_snap_hdr {
	u8 dsap;
	u8 ssap;
	u8 cntl;
	u8 org_code[3];
	__be16 eth_type;
} __packed;

#define ESPWL_FLAG_RFKILL BIT(0)
#define ESPWL_FLAG_HW_REGISTERED BIT(1)
#define ESPWL_FLAG_CONNECT BIT(2)
#define ESPWL_FLAG_STOP_TXQ BIT(3)

#define ESPWL_MAX_VIF 3
#define ESPWL_MAX_RXAMPDU 8 /* for all interfaces */
#define ESPWL_BEACON_TIM_SAVE_MAX 12

struct espwl {
	struct device *dev;
	struct ieee80211_hw *hw;
	struct ieee80211_ops *ops;

	struct ieee80211_vif *vif;
	u8 vif_slot;

	/* MAC Info */
	u8 mac_addr[ETH_ALEN];
	u8 p2p_mac_addr[ETH_ALEN * 2];
	u8 master_addr[ETH_ALEN];
	u8 master_ifidx;

	struct {
		u32 vendor;
		u32 device;
		u32 subsystem_vendor;
		u32 subsystem_device;
	} id;

	struct {
		struct ieee80211_supported_band sbands[NUM_NL80211_BANDS];
	} mac;

	/* chip hardware specific info */
	uint32_t hwid;
	struct espwl_hw_params hw_params;

	/* transport layer */
	enum espwl_trans_state state;
#ifdef CONFIG_LOCKDEP
	struct lockdep_map sync_cmd_lockdep_map;
#endif
	const struct espwl_trans_ops *trans_ops;
	struct espwl_trans_txqs txqs;
	unsigned long status;

	bool hif_running; /* host interface flag */
	struct {
		enum espwl_bus bus;
		const struct espwl_hif_ops *ops;
	} hif;

	/* the following fields are internal only */
	struct kmem_cache *dev_cmd_pool;
	char dev_cmd_pool_name[32];
	wait_queue_head_t wait_command_queue;

	struct espwl_sip *esp_sip; // specific for esp8689
	struct espwl_wl wl;
	struct espwl_hw_idx_map hi_map[19];
	struct espwl_hw_idx_map low_map[ESPWL_MAX_VIF][2];
	u8 roc_flags; //0: not in remain on channel state, 1: in roc state

	bool own_wq_disable; /* use alone workqueue */
	struct workqueue_struct *espwl_wq;
	struct work_struct tx_work; /* attach to ieee80211 workqueue */
	/* Deferred DEBUG_CMD_TXSET from sta_rc_update (must not sleep in rc_update) */
	struct work_struct rc_txset_work;
	u8 rc_txset_buf[sizeof(struct txset_params)];
	/* latest mac80211 has multiple tx queue, but we stick with single queue now */
	spinlock_t rx_lock;
	spinlock_t tx_ampdu_lock;
	spinlock_t rx_ampdu_lock;
	spinlock_t tx_lock;
	struct mutex tx_mutex;
	struct sk_buff_head txq;
	atomic_t txq_stopped;

	struct sk_buff_head txdoneq;
	struct sk_buff_head rxq;

	/* addr mapping */
	u32 mapaddr_start;
	u32 mapaddr_mask;
	spinlock_t bitmap_lock;

	u32 rx_filter;
	/* SCAN */
	unsigned long scan_permit;
	bool scan_permit_valid;
	struct delayed_work scan_timeout_work;

	/* node */
	u32 enodes_map;
	u8 rxampdu_map;
	u32 enodes_maps[ESPWL_MAX_VIF];
	struct espwl_sta *enodes[ESPWL_MAX_STA + 1];
	struct espwl_sta *rxampdu_node[ESPWL_MAX_RXAMPDU];
	u8 rxampdu_tid[ESPWL_MAX_RXAMPDU];

	/* beacon */
	u8 beacon_tim_saved[ESPWL_BEACON_TIM_SAVE_MAX];
	int beacon_tim_count;
	spinlock_t tim_lock;
	unsigned long init_jiffies;
	unsigned long cycle_beacon_count;

	/* signal */
	int signal_count;
	int avg_signal;

	/* prevents concurrent FW reconfiguration */
	struct mutex conf_mutex;

	unsigned long dev_flags;

	/* protects shared structure data */
	spinlock_t data_lock;

#ifdef CONFIG_ESPWL_DEBUGFS
	struct dentry *debugfs_drv_root;
#endif

	struct {
		/* protected by conf_mutex */
		struct espwl_fw_components ut_mode_fw;

		/* protected by data_lock */
		bool ut_monitor;
	} testmode;

	/* firmware parsing */
	struct esp_fw_suit fw;
	enum esp_fw_state fw_state;
	/* indicates that the fw has been copied */
	wait_queue_head_t fw_write_waitq;
	bool fw_write_complete;
	/* PCIe FW irq: WOW parameters applied (PCIE_FW_WOW_SET_WOW_DONE) */
	wait_queue_head_t wow_set_done_waitq;
	bool wow_set_done_complete;
	/* PCIe FW irq: SIP WOW FW wakeup cmd done (PCIE_FW_WOW_FW_WAKEUP_DONE) */
	wait_queue_head_t wakeup_completed_waitq;
	bool wakeup_completed;
	/* firmware running */
	//completion fw_req_run;

	struct work_struct register_work;
	struct work_struct restart_work;

	/* NAPI */
	struct net_device *napi_dev;
	struct napi_struct napi;
	int napi_budget_countdown;

	/* NAPI RX DMA */
	struct net_device *rx_napi_dev;
	struct napi_struct rx_napi;

	/* must be last */
	u8 drv_priv[] __aligned(sizeof(void *));
};

static inline u32 espwl_hif_read32(struct espwl *wpub, u32 address)
{
	if (!wpub->hif.ops->read32) {
		pr_warn("hif read32 not supported\n");
		return 0xdeadbeef;
	}
	return wpub->hif.ops->read32(wpub, address);
}

static inline void espwl_hif_write32(struct espwl *wpub, u32 address, u32 data)
{
	if (!wpub->hif.ops->write32) {
		pr_warn("hif write32 not supported\n");
		return;
	}

	wpub->hif.ops->write32(wpub, address, data);
}

static inline int espwl_trans_tx(struct espwl *wpub, struct sk_buff *skb,
				 struct espwl_device_tx_cmd *dev_cmd, int queue)
{
	return wpub->trans_ops->tx(wpub, skb, dev_cmd, queue);
}

static inline int espwl_trans_start(struct espwl *wpub)
{
	might_sleep();
	return wpub->trans_ops->start_hw(wpub);
}

static inline void espwl_trans_stop(struct espwl *wpub)
{
	might_sleep();
	wpub->trans_ops->stop_hw(wpub);
}

static inline u16 espwl_txq_get_cmd_index(const struct espwl_txq *q, u32 index)
{
	return index & (q->n_window - 1);
}

static inline void *espwl_txq_get_tfd(struct espwl *wpub, struct espwl_txq *txq,
				      int idx)
{
	idx = espwl_txq_get_cmd_index(txq, idx);

	return (u8 *)txq->tfds + wpub->txqs.tfd.size * idx;
}

static inline struct espwl_device_tx_cmd *
espwl_trans_alloc_tx_cmd(struct espwl *wpub)
{
	return kmem_cache_zalloc(wpub->dev_cmd_pool, GFP_ATOMIC);
}

static inline void espwl_trans_free_tx_cmd(struct espwl *wpub,
					   struct espwl_device_tx_cmd *dev_cmd)
{
	kmem_cache_free(wpub->dev_cmd_pool, dev_cmd);
}

void espwl_core_napi_enable(struct espwl *wpub);
void espwl_core_napi_sync_disable(struct espwl *wpub);
int espwl_core_register(struct espwl *wpub);
void espwl_core_unregister(struct espwl *wpub);
struct espwl *espwl_core_create(size_t priv_size, struct device *dev,
				enum espwl_bus bus,
				const struct espwl_hif_ops *hif_ops,
				const struct espwl_trans_ops *trans_ops);
void espwl_core_destory(struct espwl *wpub);

int espwl_init_hw_params(struct espwl *wpub);

/* Band conversion definitions */
enum espwl_band {
	WIFI_BAND_UNSUPPORTED = 0,
	WIFI_BAND_2GHZ = 1,
	WIFI_BAND_5GHZ = 2,
	WIFI_BAND_6GHZ = 4,
};

static inline enum espwl_band nl2wl_band(enum nl80211_band nl_band)
{
	enum espwl_band wl_band = WIFI_BAND_UNSUPPORTED;
	if (nl_band == NL80211_BAND_2GHZ) {
		wl_band = WIFI_BAND_2GHZ;
	} else if (nl_band == NL80211_BAND_5GHZ) {
		wl_band = WIFI_BAND_5GHZ;
	} else if (nl_band == NL80211_BAND_6GHZ) {
		wl_band = WIFI_BAND_6GHZ;
	}
	return wl_band;
}

#endif /*__core_h__*/
