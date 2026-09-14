// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */

/*
 *	  Serial Interconnctor Protocol
 */

#ifndef __SIP_H__
#define __SIP_H__

#include <linux/skbuff.h>
#include <linux/mmc/sdio_func.h>

#include "sdio_stub.h"
#include "wow.h"

#define SIP_CTRL_CREDIT_RESERVE 2

#define SIP_PKT_MAX_LEN (1024 * 16)

#define SIP_TX_AGGR_BUF_SIZE (3 * PAGE_SIZE) //12KB
#define SIP_RX_AGGR_BUF_SIZE (4 * PAGE_SIZE)

#define MAX_MU_GROUP_ID 63
struct sk_buff;

enum io_sync_type {
	ESP_SIF_NOSYNC = 0,
	ESP_SIF_SYNC,
};

struct espwl_share_mem {
	spinlock_t lock;
	atomic_t ref;
	u32 boot_state;
	bool download_flag;
	struct espwl_sif_ctrl *prev_sctrl;
	struct espwl_sip *sip;

	struct sdio_func *func_wifi;
	struct sdio_func *func_bt;

	bool uni_func;
	struct task_struct *wifi_init_thread;
	struct task_struct *wifi_exit_thread;
	struct task_struct *bt_init_thread;
	struct task_struct *bt_exit_thread;
};

struct espwl_sif_ctrl {
	struct espwl_sif_ctrl *next;
	struct espwl_sif_ctrl *prev;

	int for_who; /* 1 for wifi , 2 for bt */
	struct espwl_sip *sip;
	//struct espwl_sbp *sbp;
	struct espwl_share_mem *shmem;

	struct sdio_func *func;

	struct list_head free_req;

	u8 *dma_buffer;

	spinlock_t scat_lock;
	struct list_head scat_req;

	bool off;
	atomic_t irq_handling;
	const struct sdio_device_id *id;
	u32 slc_blk_sz;
	u32 target_id;
	u32 slc_window_end_addr;

	struct slc_host_regs slc_regs;

	atomic_t irq_installed;

	struct completion *gl_bootup_cplx;
	struct completion *gl_target_on_cplx;
#ifdef CONFIG_ESPWL_GENETLINK_TESTMODE
	struct completion *gl_tm_debug_cplx;
#endif
};

/* not more than 4byte long */
struct sip_tx_data_info {
	u8 tid;
	u8 ac : 4;
	u8 peer_id : 4;
	u8 p2p : 1, enc_flag : 7;
	u8 hw_kid;
} __packed;

/* NB: this structure should be not more than 4byte !! */
struct sip_tx_info {
	union {
		u32 cmdid;
		struct sip_tx_data_info dinfo;
	} u;
} __packed;

/* max 16 types */
typedef enum {
	SIP_CTRL = 0,
	SIP_DATA,
	SIP_DATA_AMPDU,
	SIP_HRBRID_DATA,
	SIP_DESC_DATA,
} SIP_TYPE;

typedef enum {
	SIP_TX_CTRL_BUF = 0, /* from host */
	SIP_RX_CTRL_BUF, /* to host */
	SIP_TX_DATA_BUF, /* from host */
	SIP_RX_DATA_BUF /* to host */
} SIP_BUF_TYPE;

enum sip_cmd_id {
	SIP_CMD_GET_VER = 0,
	SIP_CMD_WRITE_MEMORY, //1 ROM code
	SIP_CMD_READ_MEMORY, //2
	SIP_CMD_WRITE_REG, //3 ROM code
	SIP_CMD_READ_REG, //4
	SIP_CMD_BOOTUP, //5 ROM code
	SIP_CMD_COPYBACK, //6
	SIP_CMD_INIT, //7
	SIP_CMD_SCAN, //8
	SIP_CMD_SETKEY, //9
	SIP_CMD_CONFIG, //10
	SIP_CMD_BSS_INFO_UPDATE, //11
	SIP_CMD_LOOPBACK, //12  ROM code
	// Note: do not add cmd before this line
	SIP_CMD_SET_WMM_PARAM,
	SIP_CMD_AMPDU_ACTION,
	SIP_CMD_HB_REQ, //15
	SIP_CMD_RESET_MAC, //16
	SIP_CMD_PRE_DOWN, //17
	SIP_CMD_SLEEP, /* for sleep testing */
	SIP_CMD_WAKEUP, /* for sleep testing */
	SIP_CMD_DEBUG, /* for general testing */
	SIP_CMD_GET_FW_VER, /* get fw rev. */
	SIP_CMD_SETVIF,
	SIP_CMD_SETSTA,
	SIP_CMD_PS,
	SIP_CMD_ATE,
	SIP_CMD_SUSPEND,
	SIP_CMD_SET_WOW,
	SIP_CMD_SET_WOW_PATTERN,
	SIP_CMD_CLEAR_WOW,
	SIP_CMD_WOW_FW_WAKEUP, /* host resume: wake firmware after WOW/suspend (no payload) */
	SIP_CMD_RECALC_CREDIT,
	SIP_CMD_START_HW_SCAN,
	SIP_CMD_WIFI,
	SIP_CMD_GET_MAC_ADDR,
	SIP_CMD_MU_GROUP_ID,
	SIP_CMD_BT_STATE,
	SIP_CMD_TEST,
	SIP_CMD_SW_SCAN_NOTIFICATION,
	SIP_CMD_CANCEL_HW_SCAN,
	SIP_CMD_MAX,
};

enum sip_event_id {
	SIP_EVT_TARGET_ON = 0, //
	SIP_EVT_BOOTUP, //1 in ROM code
	SIP_EVT_COPYBACK, //2
	SIP_EVT_SCAN_RESULT, //3
	SIP_EVT_TX_STATUS, //4
	SIP_EVT_CREDIT_RPT, //5, in ROM code
	SIP_EVT_ERROR, //6
	SIP_EVT_LOOPBACK, //7, in ROM code
	SIP_EVT_SNPRINTF_TO_HOST, //8  in ROM code
	// Note: do not add evt before this line
	SIP_EVT_HB_ACK, //9
	SIP_EVT_RESET_MAC_ACK, //10
	SIP_EVT_WAKEUP, //11 /* for sleep testing */
	SIP_EVT_DEBUG, //12 /* for general testing */
	SIP_EVT_PRINT_TO_HOST, //13
	SIP_EVT_TRC_AMPDU, //14
	SIP_EVT_ROC, //15
	SIP_EVT_RESETTING,
	SIP_EVT_ATE,
	SIP_EVT_EP,
	SIP_EVT_INIT_EP,
	SIP_EVT_SLEEP,
	SIP_EVT_TXIDLE,
	SIP_EVT_NOISEFLOOR,
	SIP_EVT_NULLFUNC_REPORT,
	SIP_EVT_HW_SCAN_DONE,
	SIP_EVT_MAX
};

#define SIP_IFIDX_MASK 0xf0
#define SIP_IFIDX_S 4
#define SIP_TYPE_MASK 0x0f
#define SIP_TYPE_S 0

#define SIP_HDR_GET_IFIDX(fc0) (((fc0) & SIP_IFIDX_MASK) >> SIP_IFIDX_S)
#define SIP_HDR_SET_IFIDX(fc0, ifidx)        \
	((fc0) = ((fc0) & ~SIP_IFIDX_MASK) | \
		 ((ifidx) << SIP_IFIDX_S & SIP_IFIDX_MASK))
#define SIP_HDR_GET_TYPE(fc0) ((fc0) & SIP_TYPE_MASK)
/* assume type field is cleared */
#define SIP_HDR_SET_TYPE(fc0, type) \
	((fc0) = ((fc0) & ~SIP_TYPE_MASK) | ((type) & SIP_TYPE_MASK))

/* sip 2.0, not hybrid header so far */
#define SIP_HDR_IS_CTRL(hdr) (SIP_HDR_GET_TYPE((hdr)->fc[0]) == SIP_CTRL)
#define SIP_HDR_IS_DATA(hdr) (SIP_HDR_GET_TYPE((hdr)->fc[0]) == SIP_DATA)
#define SIP_HDR_IS_AMPDU(hdr) (SIP_HDR_GET_TYPE((hdr)->fc[0]) == SIP_DATA_AMPDU)
#define SIP_HDR_IS_HRBRID(hdr) \
	(SIP_HDR_GET_TYPE((hdr)->fc[0]) == SIP_HRBRID_DATA)
#define SIP_HDR_IS_TXDESC(hdr) (SIP_HDR_GET_TYPE((hdr)->fc[0]) == SIP_DESC_DATA)

/* fc[1] flags, only for data pkt. Ctrl pkts use fc[1] as eventID */
#define SIP_HDR_SET_FLAGS(hdr, flags) ((hdr)->fc[1] |= (flags))
#define SIP_HDR_F_MORE_PKT 0x1
#define SIP_HDR_F_NEED_CRDT_RPT 0x2
#define SIP_HDR_F_SYNC 0x4
#define SIP_HDR_F_SYNC_RESET 0x8
#define SIP_HDR_F_PM_TURNING_ON 0x10
#define SIP_HDR_F_PM_TURNING_OFF 0x20

#define SIP_HDR_NEED_CREDIT_UPDATE(hdr) ((hdr)->fc[1] & SIP_HDR_F_NEED_CRDT_RPT)
#define SIP_HDR_IS_MORE_PKT(hdr) ((hdr)->fc[1] & SIP_HDR_F_MORE_PKT)
#define SIP_HDR_IS_CRDT_RPT(hdr) ((hdr)->fc[1] & SIP_HDR_F_CRDT_RPT)
#define SIP_HDR_IS_SYNC(hdr) ((hdr)->fc[1] & SIP_HDR_F_SYNC)
#define SIP_HDR_IS_SYNC_RESET(hdr) ((hdr)->fc[1] & SIP_HDR_F_SYNC_RESET)
#define SIP_HDR_IS_SYNC_PKT(hdr) \
	(SIP_HDR_IS_SYNC(hdr) | SIP_HDR_IS_SYNC_RESET(hdr))
#define SIP_HDR_SET_SYNC(hdr) SIP_HDR_SET_FLAGS((hdr), SIP_HDR_F_SYNC)
#define SIP_HDR_SET_SYNC_RESET(hdr) \
	SIP_HDR_SET_FLAGS((hdr), SIP_HDR_F_SYNC_RESET)
#define SIP_HDR_SET_MORE_PKT(hdr) SIP_HDR_SET_FLAGS((hdr), SIP_HDR_F_MORE_PKT)
#define SIP_HDR_SET_PM_TURNING_ON(hdr) \
	SIP_HDR_SET_FLAGS((hdr), SIP_HDR_F_PM_TURNING_ON)
#define SIP_HDR_IS_PM_TURNING_ON(hdr) ((hdr)->fc[1] & SIP_HDR_F_PM_TURNING_ON)
#define SIP_HDR_SET_PM_TURNING_OFF(hdr) \
	SIP_HDR_SET_FLAGS((hdr), SIP_HDR_F_PM_TURNING_OFF)
#define SIP_HDR_IS_PM_TURNING_OFF(hdr) ((hdr)->fc[1] & SIP_HDR_F_PM_TURNING_OFF)

struct sip_hdr {
	u8 fc[2]; //fc[0]: type and ifidx ; fc[1] is eventID if the first ctrl pkt in the chain. data pkt still can use fc[1] to set flag
	__le16 len;
	union {
		volatile u32
			recycled_credits; /* last 12bits is credits, first 20 bits is actual length of the first pkt in the chain */
		struct sip_tx_info tx_info;
	} u;
	u32 seq;
} __packed;

#define h_credits u.recycled_credits
#define c_evtid fc[1]
#define c_cmdid u.tx_info.u.cmdid
#define d_ac u.tx_info.u.dinfo.ac
#define d_tid u.tx_info.u.dinfo.tid
#define d_peer_id u.tx_info.u.dinfo.peer_id
#define d_p2p u.tx_info.u.dinfo.p2p
#define d_enc_flag u.tx_info.u.dinfo.enc_flag
#define d_hw_kid u.tx_info.u.dinfo.hw_kid

#define SIP_CREDITS_MASK 0xfff /* last 12 bits */

struct sip_cmd_debug {
	u16 cmd;
	u16 len;
	u8 data[0];
} __packed;

/*
 * DEBUG_CMD_TXSET payload; keep in sync with sip2_common.h and testtool txset_params.h.
 * Wire format: __packed, send sizeof(struct txset_params) bytes via sip_cmd_debug.len.
 * LTF/GI use 0.1us unit:
 * - ltf: 32/64/128 -> 3.2/6.4/12.8us
 * - gi : 8/16/32   -> 0.8/1.6/3.2us
 */
struct txset_params {
	u32 peer_id : 8;
	u32 mcs : 8; /* wifi_phy_rate_t; 254=unfix, 255=do not override */
	u32 bw_sgnl : 2; /* 0=off, 1=on, 2/3=do not override */
	u32 dyc_bw : 2; /* 0=off, 1=on, 2/3=do not override */
	u32 rsvd0 : 12;
	union {
		struct {
			u32 cbw : 3;
			u32 bcc : 2;
			u32 nsts : 2;
			u32 stbc : 2;
			u32 ant_sel : 3;
			u32 txtime : 4;
			u32 sig_mode : 3;
			u32 ltf : 8;
			u32 gi : 6;
			u32 ersu : 2; /* 0=off, 1=on, 2/3=do not override */
			u32 rsvd1 : 29;
		};
		u64 rate_status;
	};
} __packed;

/* sip_cmd_debug.cmd value; keep in sync with enum espwl_tm_debug_cmd DEBUG_CMD_TXSET */
#define ESPWL_SIP_DEBUG_CMD_TXSET 11U

/* VHT MU group id: membership + user_position[] to send to fw */
struct sip_cmd_mu_group_id {
	uint64_t membership;
	uint8_t user_position[MAX_MU_GROUP_ID + 1];
} __packed;

struct sip_evt_reg {
	uint32_t cmd;
	uint32_t addr;
	uint32_t val;
} __packed;

struct sip_pkt {
	struct list_head list;
	u8 *buf_begin;
	u32 buf_len;
	u8 *buf;
};

struct esp_mpdu_txdesc_info {
	uint8_t ifidx;
	uint8_t index;
	uint8_t ac;
	uint8_t tid;

	uint8_t peer_id;
	uint8_t fc_type; // mac fc[0] & 0xc
	uint8_t fc_subtype; // mac fc[0] & 0xf0
	uint8_t is_ampdu;

	uint16_t seq; // seq num
	uint16_t length; // MPDU length

	uint8_t is_multicast; // 0:ucast, 1 multicast, 2 broadcast
	uint8_t per_pkt_rate;
	uint8_t tx_vaild;
	uint8_t tx_owner;

	uint32_t occued_bit; /* match to bitmap arr */
	uint32_t buff_addr;

	uint8_t encrypt;
	uint8_t hw_kid;
	uint8_t addba_peer_id;
	uint8_t addba_tid;
	uint8_t addba_valid;
} __packed;

struct sip_txbuff_addr {
	void *vaddr;
	dma_addr_t paddr;
	u32 curr_bit; /* txbuff location */
};

typedef enum RECALC_CREDIT_STATE {
	RECALC_CREDIT_DISABLE = 0,
	RECALC_CREDIT_ENABLE = 1,
} RECALC_CREDIT_STATE;

typedef enum ENQUEUE_PRIOR {
	ENQUEUE_PRIOR_TAIL = 0,
	ENQUEUE_PRIOR_HEAD,
} ENQUEUE_PRIOR;

typedef enum SIP_STATE {
	SIP_INIT = 0,
	SIP_PREPARE_BOOT,
	SIP_BOOT,
	SIP_SEND_INIT,
	SIP_WAIT_BOOTUP,
	SIP_RUN,
	SIP_SUSPEND,
	SIP_STOP
} SIP_STATE;

enum sip_notifier {
	SIP_TX_DONE = 1,
	SIP_RX_DONE = 2,
};

enum {
	ESPWL_PM_OFF = 0,
	ESPWL_PM_TURNING_ON,
	ESPWL_PM_ON,
	ESPWL_PM_TURNING_OFF, /* Do NOT change the order */
};

struct espwl_ps {
	u32 dtim_period;
	u32 max_sleep_period;
	unsigned long last_config_time;
	atomic_t state;
	bool nulldata_pm_on;
};

struct espwl_sip {
	struct list_head free_ctrl_txbuf;
	struct list_head free_ctrl_rxbuf;

	atomic_t ref;
	struct espwl_sif_ctrl *
		sctrl; /* wifi on/bt on wifi_func, wifi only wifi_func, bt only bt_func */

	u32 rxseq; /* sip pkt seq, should match target side */
	u32 txseq;
	u32 txdataseq;

	u8 to_host_seq;

	atomic_t state;
	spinlock_t lock;
	atomic_t tx_credits;
	atomic_t tx_credits_fw;
	atomic_t tx_queue_fw;
	atomic_t tx_ask_credit_update;
	u32 tx_recycle_cnt;

	u32 last_rx_pkt_len;

	u8 *rawbuf; /* used in boot stage, free once chip is fully up */
	u8 *tx_aggr_buf;
	u8 *tx_aggr_write_ptr; /* update after insertion of each pkt */
	u8 *tx_aggr_lastpkt_ptr;

	struct mutex rx_mtx;
	struct sk_buff_head rxq;
	struct sk_buff_head rxq_dma;
	struct work_struct rx_process_work;
	struct work_struct rx_dma_process_work;

	u16 tx_blksz;
	u16 rx_blksz;

	bool dump_rpbm_err;
	bool sendup_rpbm_pkt;
	bool rxabort_fixed;
	bool support_bgscan;
	u8 credit_to_reserve;

	atomic_t credit_status;
	struct timer_list credit_timer;

	atomic_t noise_floor;

	u32 tx_tot_len; /* total len for one transaction */
	u32 rx_tot_len;
	u32 txdesc_num; /* txdesc accu num */
	u32 txdesc_offset; /* txdesc addr offset */

	atomic_t rx_handling;
	atomic_t tx_data_pkt_queued;

	atomic_t data_tx_stopped;
	atomic_t tx_stopped;

	atomic_t credits_reg_on;

	struct espwl_ps ps;
	int enable_int;
	int wait_reset;

	u8 wifi_addr[ETH_ALEN];
	u8 bt_addr[ETH_ALEN];
	uint16_t tx_desc_num_limit;
	/* Host txq resume: compare queued_pkts / tx_queue_fw against this (from fw tx_desc_nums/2). */
	u32 tx_queue_resume_threshold;
	struct espwl *wpub; /* pointer for wpub entry */
};

#define SIP_HDR_MIN_LEN 4
#define SIP_HDR_LEN sizeof(struct sip_hdr)
#define SIP_CTRL_HDR_LEN SIP_HDR_LEN /* same as sip_hdr in sip2 design */
#define SIP_BOOT_BUF_SIZE 256
#define SIP_CTRL_BUF_SZ 256 /* too much?? */
#define SIP_CTRL_BUF_N 6
#define SIP_CTRL_TXBUF_N 2
#define SIP_CTRL_RXBUF_N 4

/* WAR for mblk */
#define SIP_RX_ADDR_PREFIX_MASK 0xfc000000
#define SIP_RX_ADDR_SHIFT 6 /* [31:5],  shift 6 bits*/

struct sip_cmd_write_memory {
	u32 addr;
	u32 len;
} __packed;

struct sip_cmd_read_memory {
	u32 addr;
	u32 len;
} __packed;

struct sip_cmd_write_i2c {
	u8 addr;
	u8 block;
	u8 hostid;
	u32 pdata;
} __packed;

struct sip_cmd_read_i2c {
	u8 addr;
	u8 block;
	u8 hostid;
	u32 val;
} __packed;

struct sip_cmd_write_reg {
	u32 addr;
	u32 val;
} __packed;

struct sip_cmd_bootup {
	u32 boot_addr;
	u32 discard_link;
} __packed;

struct sip_cmd_loopback {
	u32 txlen; // host to target packet len, 0 means no txpacket
	u32 rxlen; // target to host packet len, 0 means no rxpacket
	u32 pack_id; // sequence of packet
} __packed;

struct sip_evt_loopback {
	u32 txlen; // host to target packet len, 0 means no txpacket
	u32 rxlen; // target to host packet len, 0 means no rxpacket
	u32 pack_id; // sequence of packet
} __packed;

struct sip_cmd_copyback {
	u32 addr;
	u32 len;
} __packed;

struct sip_cmd_scan {
	//u8  ssid[32];
	u8 ssid_len;
	//u8 hw_channel[14];
	u8 n_channels;
	u8 ie_len;
	u8 aborted;
} __packed; // ie[] append at the end

struct sip_cmd_setkey {
	u8 bssid_no;
	u8 addr[ETH_ALEN];
	u8 alg;
	u8 keyidx;
	u8 hw_key_idx;
	u8 flags;
	u8 keylen;
	u8 key[32];
	u8 en_pmf : 1, en_amsdu : 1, recv : 6;
} __packed;

#define IEEE80211_CHAN_HT40U 0x00020000
#define IEEE80211_CHAN_HT40D 0x00040000
#define ESPWL_2G_CHANNELS_NUM 13

struct sip_cmd_config {
	u16 center_freq;
	u16 duration;
	u32 channel_type;
	bool scan_flag;
	u8 ch_num;
	u8 snd_ch;
	u8 bw;
	u8 band;
	s8 snd_ch_cfg;
	u8 pri20_offset;
	u16 freq;
	u8 channel_band_map;
} __packed;

struct sip_cmd_bss_info_update {
	u8 bssid[ETH_ALEN];
	u16 isassoc;
	u32 beacon_int;
	u8 ifidx;
	u16 aid;
	u32 he_operation;
	u8 nontransmitted;
	u8 transmitted_bssid_5;
	u8 bssid_index;
	u8 bssid_indicator;
} __packed;

enum espwl_snd_chan {
	WIFI_SND_CHAN_NONE = 0,
	WIFI_SND_CHAN_ABOVE = 1,
	WIFI_SND_CHAN_BELOW = 2,
};

static __maybe_unused enum espwl_snd_chan
nl2wl_snd_chan(enum nl80211_channel_type chan_type)
{
	enum espwl_snd_chan snd_chan = WIFI_SND_CHAN_NONE;
	if (chan_type == NL80211_CHAN_HT40MINUS) {
		snd_chan = WIFI_SND_CHAN_BELOW;
	} else if (chan_type == NL80211_CHAN_HT40PLUS) {
		snd_chan = WIFI_SND_CHAN_ABOVE;
	}
	return snd_chan;
}

enum espwl_bandwidth {
	WIFI_BW_HT20 = 1,
	WIFI_BW_HT40 = 2,
	WIFI_BW_HT2040 = 3,
	WIFI_BW80 = 4,
	WIFI_BW160 = 5,
	WIFI_BW160_BW80_80 = 6,
};

enum espwl_bw {
	ESPWL_BW_20,
	ESPWL_BW_40,
	ESPWL_BW_80,
	ESPWL_BW_160,
	ESPWL_BW_320,
};

static __maybe_unused enum espwl_bandwidth
nl2wl_bandwidth(enum nl80211_chan_width nl_chan_width)
{
	enum espwl_bandwidth bw = WIFI_BW_HT20;
	if (nl_chan_width == NL80211_CHAN_WIDTH_40) {
		bw = WIFI_BW_HT40;
	} else if (nl_chan_width == NL80211_CHAN_WIDTH_80) {
		bw = WIFI_BW80;
	} else if (nl_chan_width == NL80211_CHAN_WIDTH_80P80) {
		bw = WIFI_BW160_BW80_80;
	} else if (nl_chan_width == NL80211_CHAN_WIDTH_160) {
		bw = WIFI_BW160;
	}
	return bw;
}

/* enum espwl_band and nl2wl_band moved to core.h to avoid circular dependency */
struct sip_cmd_setvif {
	u8 index;
	u8 mac[ETH_ALEN];
	u8 set;
	u8 op_mode;
	u8 is_p2p;
} __packed;

enum espwl_ieee80211_phytype {
	ESPWL_IEEE80211_T_CCK = 0,
	ESPWL_IEEE80211_T_OFDM = 1,
	ESPWL_IEEE80211_T_HT20_L = 2,
	ESPWL_IEEE80211_T_HT20_S = 3,
	ESPWL_IEEE80211_T_HT40_L = 4,
	ESPWL_IEEE80211_T_HT40_S = 5,
	ESPWL_ESPRESSIF_T_LR = 6,
	ESPWL_IEEE80211_T_VHT20_L = 7,
	ESPWL_IEEE80211_T_VHT20_S = 8,
	ESPWL_IEEE80211_T_VHT40_L = 9,
	ESPWL_IEEE80211_T_VHT40_S = 10,
	ESPWL_IEEE80211_T_VHT80_L = 11,
	ESPWL_IEEE80211_T_VHT80_S = 12,
	ESPWL_IEEE80211_T_VHT160_L = 13,
	ESPWL_IEEE80211_T_VHT160_S = 14,
	ESPWL_IEEE80211_T_HE20_L = 15,
	ESPWL_IEEE80211_T_HE20_S = 16,
	ESPWL_IEEE80211_T_HE40_L = 17,
	ESPWL_IEEE80211_T_HE40_S = 18,
	ESPWL_IEEE80211_T_HE80_L = 19,
	ESPWL_IEEE80211_T_HE80_S = 20,
	ESPWL_IEEE80211_T_HE160_L = 21,
	ESPWL_IEEE80211_T_HE160_S = 22,
};

struct sip_cmd_setsta {
	u8 set;
	u8 phytype;
	u16 aid;
	u8 mac[ETH_ALEN];
	u8 ifidx;
	u8 index;
	u8 ampdu_factor;
	u8 ampdu_density;
	u8 phymode;
	u8 ldpc; // support ldpc or not
	u8 ht_rx_nss; // HT max RX spatial streams
	u8 vht_rx_nss; // VHT max RX spatial streams
	u8 he_rx_nss; // HE max RX spatial streams
	u8 gi_type;
	u16 max_rate;
	s8 rssi;
	u8 ampdu_factor_tx;
} __packed;

struct sip_cmd_ps {
	u8 ps_on;
} __packed;

struct sip_cmd_suspend {
	u8 suspend;
	u8 resv[3];
} __packed;

struct sip_cmd_set_wow {
	u32 wow_mask;
} __packed;

struct sip_cmd_set_wow_pattern {
	u16 pattern_len; /* length of pattern (<= ESPWL_WOW_MAX_PATTERN_SIZE) */
	u16 pkt_offset; /* offset in packet where pattern starts */
	u8 pattern[ESPWL_WOW_MAX_PATTERN_SIZE];
	u8 mask[ESPWL_WOW_MAX_PATTERN_SIZE];
} __packed;

#define SIP_DUMP_RPBM_ERR BIT(0)
#define SIP_RXABORT_FIXED BIT(1)
#define SIP_SUPPORT_BGSCAN BIT(2)

struct sip_evt_bootup {
	u16 tx_blksz;
	u8 mac_addr[ETH_ALEN];
	u16 rx_blksz;
	u8 credit_to_reserve;
	u8 options;
	s16 noise_floor;
	u8 mac_type;
	u8 resv[1];
	/* anything else ? */
} __packed;

struct sip_evt_target_on {
	uint32_t tx_desc_nums;
	u8 mac_addr[ETH_ALEN];
} __packed;

struct sip_evt_debug {
	u16 cmd;
	u16 len;
	u8 results[0];
} __packed;

typedef enum {
	TRC_TX_AMPDU_STOPPED = 1,
	TRC_TX_AMPDU_OPERATIONAL,
	TRC_TX_AMPDU_WAIT_STOP,
	TRC_TX_AMPDU_WAIT_OPERATIONAL,
	TRC_TX_AMPDU_START,
} trc_ampdu_state_t;

struct sip_evt_trc_ampdu {
	u8 state;
	u8 tid;
	u8 addr[ETH_ALEN];
} __packed;

struct sip_cmd_set_wmm_params {
	u8 aci;
	u8 aifs;
	u8 ecw_min;
	u8 ecw_max;
	u16 txop_us;
	u8 mu_edca;
	u8 aifsn;
	u8 ecw_min_max;
	u8 mu_edca_timer;
} __packed;

#define SIP_AMPDU_RX_START 0
#define SIP_AMPDU_RX_STOP 1
#define SIP_AMPDU_TX_OPERATIONAL 2
#define SIP_AMPDU_TX_STOP 3

struct sip_cmd_ampdu_action {
	u8 action;
	u8 ifx;
	u8 index;
	u8 tid;
	u8 win_size;
	u16 ssn;
	u8 addr[ETH_ALEN];
	u8 band;
	u8 rx_addba_index;
} __packed;

#define SIP_TX_ST_OK 0
#define SIP_TX_ST_NOEB 1
#define SIP_TX_ST_ACKTO 2
#define SIP_TX_ST_ENCERR 3

//NB: sip_tx_status must be 4 bytes aligned
struct sip_tx_status {
	u32 sip_seq;
	u8 errno; /* success or failure code */
	u8 rate_index;
	char ack_signal;
	u8 pad;
} __packed;

struct sip_evt_tx_report {
	u32 pkts;
	struct sip_tx_status status[0];
} __packed;

struct sip_evt_tx_mblk {
	u32 mblk_map;
} __packed;

struct sip_evt_scan_report {
	u16 scan_id;
	u16 aborted;
} __packed;

struct sip_evt_roc {
	u16 state; //start:1, end :0
	u16 is_ok;
} __packed;

struct sip_evt_txidle {
	u32 last_seq;
} __packed;

struct sip_evt_noisefloor {
	s16 noise_floor;
	u16 pad;
} __packed;

struct sip_evt_nullfunc_report {
	u8 ifidx;
	u8 index;
	u8 status;
	u8 pad;
} __packed;

/*
 *	for mblk direct memory access, no need for sip_hdr. tx: first 2k for control msg,
 *	rest of 14k for data.  rx, same.
 */
struct espwl_sip_cmd_sleep {
	u32 sleep_mode;
	u32 sleep_tm_ms;
	u32 wakeup_tm_ms; //zero: after receive bcn, then sleep; nonzero: delay nonzero ms to sleep
	u32 sleep_times; //zero: always sleep; nonzero: after nonzero number sleep/wakeup, then end up sleep
} __packed;

struct espwl_sip_cmd_wakeup {
	u32 check_data; // 0: copy to event
} __packed;

struct espwl_sip_cmd_bt_state {
	u8 state;
} __packed;

struct espwl_sip_cmd_sw_scan_notification {
	u8 state; // 1: start, 0: complete
} __packed;

struct espwl_mac_prefix {
	u8 mac_index;
	u8 mac_addr_prefix[3];
};

enum espwl_tid_state {
	ESPWL_TID_STATE_INIT,
	ESPWL_TID_STATE_TRIGGER,
	ESPWL_TID_STATE_PROGRESS,
	ESPWL_TID_STATE_OPERATIONAL,
	ESPWL_TID_STATE_WAIT_STOP,
	ESPWL_TID_STATE_STOP,
};

enum espwl_sta_state {
	ESPWL_STA_STATE_NORM,
	ESPWL_STA_STATE_WAIT,
	ESPWL_STA_STATE_LOST,
};

#ifdef CONFIG_ESPWL_HW_SCAN
typedef enum {
	WIFI_SCAN_TYPE_ACTIVE = 0, /**< Active scan */
	WIFI_SCAN_TYPE_PASSIVE, /**< Passive scan */
} hw_scan_type_t;

typedef struct {
	u32 min; /**< Minimum active scan time per channel, units: millisecond */
	u32 max; /**< Maximum active scan time per channel, units: millisecond, values above 1500 ms may
                                          cause station to disconnect from AP and are not recommended.  */
} wifi_active_scan_time_t;

typedef struct {
	wifi_active_scan_time_t
		active; /**< Active scan time per channel, units: millisecond. */
	u32 passive; /**< Passive scan time per channel, units: millisecond, values above 1500 ms may
                                          cause station to disconnect from AP and are not recommended. */
} hw_scan_time_t;

struct espwl_scan_channel {
	uint8_t band; /* 1: 2.4GHz, 2: 5.0GHz, 4: 6GHz */
	u8 channel; /* channel number */
} __packed;

struct espwl_hw_scan_req {
	u8 ssid[32];
	u8 ssid_len;
	u8 bssid[ETH_ALEN];
	struct espwl_scan_channel channel;
	bool show_hidden;
	hw_scan_type_t scan_type;
	hw_scan_time_t scan_time;
	u8 home_chan_dwell_time;
	struct espwl_scan_channel channels[101]; //14+8+12+8+59=101
	u8 n_channels;
} __packed;
#endif

struct espwl_rx_ampdu_len {
	unsigned substate : 8;
	unsigned sublen : 12;
	unsigned : 12;
};

/* 11.2.1 RxControl */
struct espwl_mac_rx_ctrl {
	//WORD 1
	signed legacy_rssi0 : 8;
	unsigned rate : 5;
	unsigned dump_with_data : 1;
	unsigned sig_mode : 2;
	unsigned legacy_length : 12;
	unsigned rxmatch0 : 1;
	unsigned rxmatch1 : 1;
	unsigned rxmatch2 : 1;
	unsigned rxmatch3 : 1;
	//WORD 2
	union {
		uint32_t he_siga1; // ->mac_he_siga1_t
		//reuse
		uint32_t vht_siga1;
	};
	//WORD 3
	uint16_t he_siga2;
	unsigned he_sigb_common_info_hi : 14;
	unsigned cur_single_mpdu : 1;
	unsigned is_group : 1;
	//WORD 4
	unsigned he_sigb_user_info : 21;
	unsigned he_sigb_dump_valid : 1;
	unsigned he_sigb_common_info_lo : 10;
	//WORD 5
	unsigned he_sigb_dump_match : 1;
	unsigned he_sigb_dump_channel : 1;
	unsigned cur_bb_format : 4;
	unsigned rx_channel_estimate_len : 10;
	unsigned : 1;
	unsigned bb_cw : 2;
	unsigned he_sigb_common_info_mid : 13;
	//WORD 6
	unsigned vht_sigb : 24;
	signed rx_noise1 : 8;
	//WORD 7
	unsigned sigb_ch0_len_bits : 10;
	unsigned sigb_ch1_len_bits : 10;
	unsigned csi_ring_wptr : 11;
	unsigned sig_vld : 1;
	//WORD 8
	unsigned rxstart_time_cycle : 10;
	unsigned rxstart_time_cycle_dec : 20;
	unsigned : 2;
	//WORD 9
	unsigned timestamp : 32;
	//WORD 10
	unsigned tx_ack_start_time : 32;
	//WORD 11
	unsigned tx_ack_start_time_cyc : 10;
	unsigned channel : 8;
	unsigned second : 4;
	unsigned : 10;
	//WORD 12
	unsigned cur_service : 8;
	signed xltf_rssi0 : 8;
	unsigned rx_cfo : 16;
	//WORD 13
	unsigned rx_ppm : 16;
	unsigned rx_gain0 : 8;
	unsigned rx_gain1 : 8;
	//WORD 14
	unsigned mimo_s0_evm : 11;
	unsigned mimo_s1_evm : 11;
	unsigned xltf_ant : 2;
	signed legacy_rssi1 : 8;
	//WORD 15
	signed rx_noise0 : 8;
	signed xltf_rssi1 : 8;
	unsigned he_siga2_hi : 4;
	unsigned rx_signaling_ta : 1;
	unsigned ant_status : 2;
	unsigned : 1;
	unsigned rxend_state : 8;
	//WORD 16
	unsigned sigb_ru_ch0 : 9;
	unsigned sigb_ru_ch1 : 9;
	unsigned sigb_ru_ch2 : 9;
	unsigned sigb_ru_size : 5;
	//WORD 17
	unsigned sigb_ru_ch3 : 9;
	unsigned sigb_ru_ch4 : 9;
	unsigned sigb_ru_ch5 : 9;
	unsigned sigb_ru_ch_idx : 3;
	unsigned rx_channel_estimate_info_vld : 1;
	unsigned rsd : 1;
	//WORD 18
	unsigned sigb_ru_ch6 : 9;
	unsigned sigb_ru_ch7 : 9;
	unsigned sigb_ru_pos_idx : 6;
	unsigned sigb_ru_punc_info : 8;
	//WORD 19
	unsigned lltf_fft_win : 6;
	unsigned xltf_fft_win : 6;
	unsigned legacy_gain_ant0 : 8;
	unsigned legacy_gain_ant1 : 8;
	unsigned rx_trlr_vld : 1;
	unsigned non_ht_occupied_channel_num : 3;
	// PPDU Info End
	// mpdu_info (7×4) + rxctrl (25×4) must be padded to 128 bytes or a multiple thereof, which is required by pcie.
	// The memory layout is mpdu_info (7) + rxctrl (19) + padding (6), followed by the sub-MPDU.
	//WORD 20
	unsigned reserved0 : 32;
	//WORD 21
	unsigned reserved1 : 32;
	//WORD 22
	unsigned reserved2 : 32;
	//WORD 23
	unsigned reserved3 : 32;
	//WORD 24
	unsigned reserved4 : 32;
	//WORD 25
	unsigned reserved5 : 32;
} __attribute__((packed));

typedef enum {
	HE_SU_1_LTF_0_8US_GI,
	HE_SU_2_LTF_0_8US_GI,
	HE_SU_2_LTF_1_6US_GI,
	HE_SU_4_LTF_3_2US_GI,
} espwl_he_su_gi_and_ltf_type_t;

typedef enum {
	WIFI_PHY_RATE_1M_L = 0x00, /**< 1 Mbps with long preamble */
	WIFI_PHY_RATE_2M_L = 0x01, /**< 2 Mbps with long preamble */
	WIFI_PHY_RATE_5M_L = 0x02, /**< 5.5 Mbps with long preamble */
	WIFI_PHY_RATE_11M_L = 0x03, /**< 11 Mbps with long preamble */
	WIFI_PHY_RATE_2M_S = 0x05, /**< 2 Mbps with short preamble */
	WIFI_PHY_RATE_5M_S = 0x06, /**< 5.5 Mbps with short preamble */
	WIFI_PHY_RATE_11M_S = 0x07, /**< 11 Mbps with short preamble */
	WIFI_PHY_RATE_48M = 0x08, /**< 48 Mbps */
	WIFI_PHY_RATE_24M = 0x09, /**< 24 Mbps */
	WIFI_PHY_RATE_12M = 0x0A, /**< 12 Mbps */
	WIFI_PHY_RATE_6M = 0x0B, /**< 6 Mbps */
	WIFI_PHY_RATE_54M = 0x0C, /**< 54 Mbps */
	WIFI_PHY_RATE_36M = 0x0D, /**< 36 Mbps */
	WIFI_PHY_RATE_18M = 0x0E, /**< 18 Mbps */
	WIFI_PHY_RATE_9M = 0x0F, /**< 9 Mbps */
	/**< rate table and guard interval information for each MCS rate*/
	/*
	  -----------------------------------------------------------------------------------------------------------
	       MCS RATE             |          HT20           |          HT40           |          HE20           |
	WIFI_PHY_RATE_MCS0_LGI      |     6.5 Mbps (800ns)    |    13.5 Mbps (800ns)    |     8.1 Mbps (1600ns)   |
	WIFI_PHY_RATE_MCS1_LGI      |      13 Mbps (800ns)    |      27 Mbps (800ns)    |    16.3 Mbps (1600ns)   |
	WIFI_PHY_RATE_MCS2_LGI      |    19.5 Mbps (800ns)    |    40.5 Mbps (800ns)    |    24.4 Mbps (1600ns)   |
	WIFI_PHY_RATE_MCS3_LGI      |      26 Mbps (800ns)    |      54 Mbps (800ns)    |    32.5 Mbps (1600ns)   |
	WIFI_PHY_RATE_MCS4_LGI      |      39 Mbps (800ns)    |      81 Mbps (800ns)    |    48.8 Mbps (1600ns)   |
	WIFI_PHY_RATE_MCS5_LGI      |      52 Mbps (800ns)    |     108 Mbps (800ns)    |      65 Mbps (1600ns)   |
	IFI_PHY_RATE_MCS6_LGI      |    58.5 Mbps (800ns)    |   121.5 Mbps (800ns)    |    73.1 Mbps (1600ns)   |
	WIFI_PHY_RATE_MCS7_LGI      |      65 Mbps (800ns)    |     135 Mbps (800ns)    |    81.3 Mbps (1600ns)   |
	WIFI_PHY_RATE_MCS8_LGI      |          -----          |          -----          |    97.5 Mbps (1600ns)   |
	WIFI_PHY_RATE_MCS9_LGI      |          -----          |          -----          |   108.3 Mbps (1600ns)   |
	-----------------------------------------------------------------------------------------------------------
	*/
	WIFI_PHY_RATE_MCS0_LGI = 0x10, /**< MCS0 with long GI */
	WIFI_PHY_RATE_MCS1_LGI = 0x11, /**< MCS1 with long GI */
	WIFI_PHY_RATE_MCS2_LGI = 0x12, /**< MCS2 with long GI */
	WIFI_PHY_RATE_MCS3_LGI = 0x13, /**< MCS3 with long GI */
	WIFI_PHY_RATE_MCS4_LGI = 0x14, /**< MCS4 with long GI */
	WIFI_PHY_RATE_MCS5_LGI = 0x15, /**< MCS5 with long GI */
	WIFI_PHY_RATE_MCS6_LGI = 0x16, /**< MCS6 with long GI */
	WIFI_PHY_RATE_MCS7_LGI = 0x17, /**< MCS7 with long GI */
	WIFI_PHY_RATE_MCS8_LGI, /**< MCS8 with long GI */
	WIFI_PHY_RATE_MCS9_LGI, /**< MCS9 with long GI */
	WIFI_PHY_RATE_MCS10_LGI, /**< MCS10 with long GI */
	WIFI_PHY_RATE_MCS11_LGI, /**< MCS11 with long GI */
	/*
	-----------------------------------------------------------------------------------------------------------
	       MCS RATE             |          HT20           |          HT40           |          HE20           |
	WIFI_PHY_RATE_MCS0_SGI      |     7.2 Mbps (400ns)    |      15 Mbps (400ns)    |      8.6 Mbps (800ns)   |
	WIFI_PHY_RATE_MCS1_SGI      |    14.4 Mbps (400ns)    |      30 Mbps (400ns)    |     17.2 Mbps (800ns)   |
	WIFI_PHY_RATE_MCS2_SGI      |    21.7 Mbps (400ns)    |      45 Mbps (400ns)    |     25.8 Mbps (800ns)   |
	WIFI_PHY_RATE_MCS3_SGI      |    28.9 Mbps (400ns)    |      60 Mbps (400ns)    |     34.4 Mbps (800ns)   |
	WIFI_PHY_RATE_MCS4_SGI      |    43.3 Mbps (400ns)    |      90 Mbps (400ns)    |     51.6 Mbps (800ns)   |
	WIFI_PHY_RATE_MCS5_SGI      |    57.8 Mbps (400ns)    |     120 Mbps (400ns)    |     68.8 Mbps (800ns)   |
	WIFI_PHY_RATE_MCS6_SGI      |      65 Mbps (400ns)    |     135 Mbps (400ns)    |     77.4 Mbps (800ns)   |
	WIFI_PHY_RATE_MCS7_SGI      |    72.2 Mbps (400ns)    |     150 Mbps (400ns)    |       86 Mbps (800ns)   |
	WIFI_PHY_RATE_MCS8_SGI      |          -----          |          -----          |    103.2 Mbps (800ns)   |
	WIFI_PHY_RATE_MCS9_SGI      |          -----          |          -----          |    114.7 Mbps (800ns)   |
	-----------------------------------------------------------------------------------------------------------
	*/
	WIFI_PHY_RATE_MCS0_SGI, /**< MCS0 with short GI */
	WIFI_PHY_RATE_MCS1_SGI, /**< MCS1 with short GI */
	WIFI_PHY_RATE_MCS2_SGI, /**< MCS2 with short GI */
	WIFI_PHY_RATE_MCS3_SGI, /**< MCS3 with short GI */
	WIFI_PHY_RATE_MCS4_SGI, /**< MCS4 with short GI */
	WIFI_PHY_RATE_MCS5_SGI, /**< MCS5 with short GI */
	WIFI_PHY_RATE_MCS6_SGI, /**< MCS6 with short GI */
	WIFI_PHY_RATE_MCS7_SGI, /**< MCS7 with short GI */
	WIFI_PHY_RATE_MCS8_SGI, /**< MCS8 with short GI */
	WIFI_PHY_RATE_MCS9_SGI, /**< MCS9 with short GI */
	WIFI_PHY_RATE_MCS10_SGI, /**< MCS10 with short GI */
	WIFI_PHY_RATE_MCS11_SGI, /**< MCS11 with short GI */

	WIFI_PHY_RATE_LORA_250K = 0x29, /**< 250 Kbps */
	WIFI_PHY_RATE_LORA_500K = 0x2A, /**< 500 Kbps */

	WIFI_PHY_RATE_LR_MCS0 = 0x30, /* LR MCS0: DBSPK 1/2*/
	WIFI_PHY_RATE_LR_MCS1 = 0x31, /* LR MCS1: DBSPK 3/4*/
	WIFI_PHY_RATE_LR_MCS2 = 0x32, /* LR MCS2: DQSPK 1/2*/
	WIFI_PHY_RATE_LR_MCS3 = 0x33, /* LR MCS3: DQSPK 3/4*/

	WIFI_PHY_RATE_MAX,
} espwl_phy_rate_t;

typedef enum {
	RX_BB_FORMAT_11B = 0,
	RX_BB_FORMAT_11G = 1,
	RX_BB_FORMAT_11A = RX_BB_FORMAT_11G,
	RX_BB_FORMAT_HT = 2,
	RX_BB_FORMAT_VHT = 3,
	RX_BB_FORMAT_HE_SU = 4,
	RX_BB_FORMAT_HE_MU = 5,
	RX_BB_FORMAT_HE_ERSU = 6,
	RX_BB_FORMAT_HE_TB = 7,
	RX_BB_FORMAT_LR = 9,
	RX_BB_FORMAT_VHT_MU = 15,
	RX_BB_FORMAT_MAX,
} espwl_rx_bb_format_t;

typedef struct {
	//WORD 1
	unsigned curr_submpdu_dump_len
		: 14; // mpdu_len, excluding fcs and encryption tail
	unsigned rx_type : 2;
	unsigned rx_subtype : 4;
	unsigned rx_qos_amsdu : 1;
	unsigned tid : 4;
	unsigned he_sigb_dump_valid : 1;
	unsigned curr_mpdu_buf_cnt : 6;
	//WORD 2
	unsigned rx_state : 8;
	unsigned rx_ba_session_index : 5;
	unsigned group_flag : 1;
	unsigned : 1;
	unsigned rx_fc_more_fragment : 1;
	unsigned rx_fragno : 4;
	unsigned rx_seqno : 12;
	//WORD 3
	unsigned rx_ppdu_info_ring_wptr : 11;
	unsigned rx_upper_layer_match_bmp : 4;
	unsigned rx_csi_info_ring_wptr : 11;
	unsigned dual_ppdu_ring_vld : 1;
	unsigned ppdu_ring_vld : 1;
	unsigned rxmatch0 : 1;
	unsigned rxmatch1 : 1;
	unsigned rxmatch2 : 1;
	unsigned rxmatch3 : 1;
	//WORD 4
	unsigned rx_tsf_timer_lo : 32;
	//WORD 5
	unsigned rx_mpdu_len : 14;
	unsigned mpdu_index : 12;
	unsigned ppdu_format : 4;
	unsigned is_ampdu : 1;
	unsigned : 1;
	//WORD 6
	unsigned rx_dual_ppdu_info_ring_wptr : 13;
	unsigned rf_channel_idx : 8;
	unsigned : 8;
	unsigned : 3;
	//WORD 7
	unsigned legacy_rssi0 : 8;
	unsigned legacy_rssi1 : 8;
	unsigned legacy_ant_sel : 2;
	unsigned non_ht_occupied_channel_num : 3;
	unsigned : 11;
} __attribute__((packed)) espwl_rx_mpdu_info_t;

struct espwl_rx_ampdusub_len {
	unsigned sig_len : 14;
	unsigned : 2;
	unsigned dump_len : 14;
	unsigned : 2;
	unsigned rx_state : 8;
	unsigned mpdu_index : 12;
	unsigned : 12;
};

#define SIP_PENDING_STOP_TX_THRESHOLD 6
#define SIP_PENDING_RESUME_TX_THRESHOLD 6

struct espwl_tx_ampdu_entry {
	unsigned mpdu_len : 14;
	unsigned : 2;
	unsigned seq : 8;
	unsigned single : 1;
	unsigned pre_fec_padding_factor : 3;
	unsigned pe_disambiguity : 1;
	unsigned null_byte : 3;
	unsigned deli_num : 8;
	unsigned cbw40_deli_num : 8;
	unsigned cbw80_deli_num : 8;
	unsigned omc_flag : 1;
	unsigned rsvd : 7;
} __attribute__((packed));

/*
 * min 8022 hdr is 24
 */
#define SIP_MIN_DATA_PKT_LEN (sizeof(struct espwl_mac_rx_ctrl) + 24)

/*
 * rxend_state flags
 */
#define RX_PYH_ERR_MIN 0x42
#define RX_AGC_ERR_MIN 0x42
#define RX_AGC_ERR_MAX 0x47
#define RX_OFDM_ERR_MIN 0x50
#define RX_OFDM_ERR_MAX 0x58
#define RX_CCK_ERR_MIN 0x59
#define RX_CCK_ERR_MAX 0x5F
#define RX_ABORT 0x80
#define RX_SF_ERR 0x40
#define RX_FCS_ERR 0x41
#define RX_AHBOV_ERR 0xC0
#define RX_BUFOV_ERR 0xC1
#define RX_BUFINV_ERR 0xC2
#define RX_AMPDUSF_ERR 0xC3
#define RX_AMPDUBUFOV_ERR 0xC4
#define RX_MACBBFIFOOV_ERR 0xC5
#define RX_RPBM_ERR 0xC6
#define RX_BTFORCE_ERR 0xC7
#define RX_SECOV_ERR 0xE1
#define RX_SECPROT_ERR0 0xE2
#define RX_SECPROT_ERR1 0xE3
#define RX_SECKEY_ERR 0xE4
#define RX_SECCRLEN_ERR 0xE5
#define RX_SECFIFO_TIMEOUT 0xE6
#define RX_WEPICV_ERR 0xF0
#define RX_TKIPICV_ERR 0xF4
#define RX_TKIPMIC_ERR 0xF5
#define RX_CCMPMIC_ERR 0xF8
#define RX_WAPIMIC_ERR 0xFC

#define ESPWL_FLAG_RFKILL BIT(0)
#define ESPWL_FLAG_HW_REGISTERED BIT(1)
#define ESPWL_FLAG_CONNECT BIT(2)
#define ESPWL_FLAG_STOP_TXQ BIT(3)

#define CONF_ATTR_LEN 24
#define CONF_VAL_LEN 3
#define MAX_ATTR_NUM 24
#define MAX_FIX_ATTR_NUM 16
#define MAX_BUF_LEN ((CONF_ATTR_LEN + CONF_VAL_LEN + 2) * MAX_ATTR_NUM + 2)

struct espwl_init_table_elem {
	char attr[CONF_ATTR_LEN];
	int offset;
	short value;
};

struct espwl_80211_wmm_ac_param {
	u8 aci_aifsn; /* AIFSN, ACM, ACI */
	u8 cw; /* ECWmin, ECWmax (CW = 2^ECW - 1) */
	__le16 txop_limit;
} __packed;

struct espwl_80211_wmm_param_element {
	/* Element ID 221 (0xdd); length: 24 */
	/* required fields for WMM version 1 */
	u8 oui[3]; /* 00:50:f2 */
	u8 oui_type; /* 2 */
	u8 oui_subtype; /* 1 */
	u8 version; /* 1 for WMM version 1.0 */
	u8 qos_info; /* AP/STA specific QoS info */
	u8 reserved; /* 0 */
	struct espwl_80211_wmm_ac_param ac[4]; /* AC_BE, AC_BK, AC_VI, AC_VO */
} __packed;

/*
 * Signal
 */
#define SIGNAL_TOTAL_W_SHIFT 8
#define SIGNAL_TOTAL_W (1 << SIGNAL_TOTAL_W_SHIFT)
#define SIGNAL_COUNT_LIMIT 100
#define SIGNAL_UP_NEW_W_SHIFT 3 /* 8 */
#define SIGNAL_UP_NEW_W (1 << SIGNAL_UP_NEW_W_SHIFT) /* 8 */
#define SIGNAL_DOWN_NEW_W_SHIFT 0 /* 1 */
#define SIGNAL_DOWN_NEW_W (1 << SIGNAL_DOWN_NEW_W_SHIFT) /* 1 */
#define SIGNAL_OPT 3

/*
 * KEY
 */
enum espwl_key_alg {
	WIFI_WPA_ALG_NONE = 0,
	WIFI_WPA_ALG_WEP40 = 1,
	WIFI_WPA_ALG_TKIP = 2,
	WIFI_WPA_ALG_CCMP = 3,
	WIFI_WAPI_ALG_SMS4 = 4,
	WIFI_WPA_ALG_WEP104 = 5,
	WIFI_WPA_ALG_WEP = 6,
	WIFI_WPA_ALG_IGTK = 7,
	WIFI_WPA_ALG_PMK = 8,
	WIFI_WPA_ALG_GCMP = 9,
};

enum {
	WIFI_ACI_VO, /**< voice traffic */
	WIFI_ACI_VI, /**< video traffic */
	WIFI_ACI_BE, /**< best effort traffic */
	WIFI_ACI_BK, /**< background traffic */
	WIFI_ACI_MAX = 11, /**< the max value */
};

typedef struct {
	uint16_t rx_fcs_err;
	uint16_t rx_abort;
	uint16_t rx_abort_fcs_pass;
	uint16_t nrx_err_pwrdrop;
	uint16_t nrx_hesigb_err;
	uint16_t rx_samebm_errcnt;
	uint16_t rx_mpdu;
	uint16_t rx_end_cnt;
	uint16_t rx_datasuc;
	int16_t rx_cfo_hz;
	uint16_t rx_sf;
	uint16_t rx_other_ucast;
	uint16_t rx_buf_fullcnt;
	uint16_t rx_fifo_ovfcnt;
	uint16_t rx_tkip_errcnt;
	uint16_t rx_btblock_err;
	uint16_t rx_freqhop_err;
	uint16_t rx_lastunmatch_err;
	uint16_t rx_ack_int_cnt;
	uint16_t rx_rts_int_cnt;
	uint16_t brx_err_agc;
	uint16_t brx_err;
	uint16_t nrx_err;
	uint16_t nrx_err_abort;
	uint16_t nrx_err_agcexit;
	uint16_t nrx_err_bboff;
	uint16_t nrx_err_fdm_wdg;
	uint16_t nrx_err_restart;
	uint16_t nrx_err_serv;
	uint16_t nrx_err_txover;
	uint16_t nrx_err_unsupport;
	uint16_t nrx_htsig_err;
	uint16_t nrx_heunsupport;
	uint16_t nrx_hesiga_crc;
	uint16_t rxhung_statis;
	uint16_t txhung_statis;
	uint8_t ccahung;
	uint8_t bb_txhung;
	uint8_t bb_rxhung;
	uint32_t rxtxpanic;
	uint8_t bf_ndp_timeout;
	uint8_t bf_report_err;
	uint16_t mimo_rx_ltf_err;
	uint16_t mimo_rx_lsig_err;
	uint16_t mimo_rx_siga_err;
	uint16_t mimo_rx_sigb_err;
	uint16_t mimo_rx_siga_param_err;
	uint16_t mimo_rx_other_err;
} wifi_hw_rx_stats_t;

typedef struct {
	uint32_t ctl;
	uint32_t mgmt;
	uint32_t beacon;
	uint32_t ndpa_tot;
	//below target to dut
	uint32_t ndpa;
	uint32_t ndpa_su[4];
	uint32_t ndpa_su_bcast;
	uint32_t ndpa_su_ucast;
	uint32_t ndpa_mu;
	uint32_t ndpa_cqi;
	uint32_t ndpa_vht_su[4];
	uint32_t trig;
	//below target to dut
	uint32_t basic;
	uint32_t basic_ru_size[8];
	uint32_t bsrp;
	uint32_t bqrp;
	uint32_t bfrp;
	uint32_t nfrp;
	uint32_t mubar;
	uint32_t murts;
	uint32_t trigger_basic_id_0_cnt;
	uint32_t trigger_basic_id_2045_cnt;
	uint32_t trigger_basic_id_2046_cnt;
	uint32_t trigger_basic_id_other_cnt;
} wifi_rx_trig_sounding_stats_t;

#define ESP_WIFI_RX_HEMU_RECORD_MAX_USERNUM (8)
#define ESP_WIFI_RX_HEMU_RUALLOC_MAX_USERNUM (9) //max.17
typedef struct {
	uint16_t aid;
	/* MIMO */
	uint32_t mimo_rx;
	uint32_t mimo_sigb_chan[2];
	uint8_t mimo_sigb_user_num[10];
	uint32_t mimo_sigb_dcm;
	uint32_t mimo_sigb_mcs[6]; //MCS[0, 5]
	/*
     * count sigb info, max: 8 users
     *
     * mimo_user_num_occu[0] = the number of occurrences of user_num=2 within a period of rx
     * mimo_user_num_occu[1] = the number of occurrences of user_num=3 within a period of rx
     * ......
     * mimo_user_num_occu[6] = the number of occurrences of user_num=8 within a period of rx
     */
	uint32_t mimo_user_num_occu[7]; //UserNum[2, 8]

	struct {
		uint16_t aid;
		uint32_t occu_mcs[12];
		/*
         * occu_ss[0] = the number of occurrences of SS0 within a period of rx
         * occu_ss[1] = the number of occurrences of SS1 within a period of rx
         * ......
         * occu_ss[7] = the number of occurrences of SS7 within a period of rx
         */
		uint32_t occu_ss[8];
		uint32_t occu_nsts[2];
	} mimo[ESP_WIFI_RX_HEMU_RECORD_MAX_USERNUM];

	/* Non-MIMO */
	uint32_t nonmimo_rx;
	uint32_t nonmimo_sigb_chan[2];
	uint16_t nonmimo_sigb_len_bits[10];
	uint32_t nonmimo_sigb_dcm;
	uint32_t nonmimo_sigb_mcs[6]; //MCS[0, 5]
	struct {
		uint16_t nonmimo_ru_alloc
			[256]
			[ESP_WIFI_RX_HEMU_RUALLOC_MAX_USERNUM]; //size: 9216 bytes
	} sigb_chan[8]; //size: 36864 bytes
	uint32_t nonmimo_user_num_occu[ESP_WIFI_RX_HEMU_RUALLOC_MAX_USERNUM];
	struct {
		uint16_t aid;
		uint32_t occu_nsts[8];
		uint32_t occu_mcs[12];
		uint32_t txbf;
		uint32_t dcm;
	} nonmimo[ESP_WIFI_RX_HEMU_RECORD_MAX_USERNUM];

	uint32_t mu_bru_id_0 : 16;
	uint32_t mu_bru_id_bssidx : 16;
	uint32_t mu_bru_id_2047 : 16;
	uint32_t mu_uru_id_2046 : 16;
} wifi_rx_mu_stats_t;

typedef struct {
	uint32_t dotb;
	uint32_t dotb_retry;
	uint32_t dotb_ant0;
	uint32_t dotb_ant1;
	uint32_t dotb_noeb;
	uint32_t legacy;
	uint32_t legacy_retry;
	uint32_t legacy_ant0;
	uint32_t legacy_ant1;
	uint32_t legacy_noeb;
	uint32_t ht_ppdu_cnt;
	uint32_t ht;
	uint32_t ht_noeb;
	uint32_t ht_stbc;
	uint32_t ht_2sts;
	uint32_t ht_ant0;
	uint32_t ht_ant1;
	uint32_t ht_retry;
	uint32_t ht_bw[2];
	uint32_t ersu;
	uint32_t ersu_noeb;
	uint32_t ersu_txbf;
	uint32_t ersu_dcm;
	uint32_t ersu_dcm_txbf;
	uint32_t ersu_2sts;
	uint32_t ersu_ant0;
	uint32_t ersu_ant1;
	uint32_t ersu_retry;
	uint32_t su_ppdu_cnt;
	uint32_t su;
	uint32_t su_noeb;
	uint32_t su_stbc;
	uint32_t su_txbf;
	uint32_t su_2sts;
	uint32_t su_4_ltf_0_8_gi;
	uint32_t su_ant0;
	uint32_t su_ant1;
	uint32_t su_retry;
	uint32_t su_frag;
	uint32_t su_bw[4];
	uint32_t mu;
	uint32_t mu_noeb;
	uint32_t mu_stbc;
	uint32_t mu_mimo;
	uint32_t mu_ofdma;
	uint32_t mu_txbf;
	uint32_t mu_retry;
	uint32_t mu_frag;
	/*
     * mu_bw[0] count the 20MHz MU PPDUs
     * mu_bw[1] count the 40MHz MU PPDUs
     * mu_bw[2] count the 80MHz MU PPDUs
     * mu_bw[3] count the 160MHz MU PPDUs
     */
	uint32_t mu_bw[4];
	uint32_t mu_sigb_dump;
	uint32_t vht_ppdu_cnt;
	uint32_t vht;
	uint32_t vht_noeb;
	uint32_t vht_stbc;
	uint32_t vht_txbf;
	uint32_t vht_2sts;
	uint32_t vht_ant0;
	uint32_t vht_ant1;
	uint32_t vht_retry;
	uint32_t vht_bw[4];
	uint32_t vht_mu[64][4];
	uint32_t vht_mu_noeb;
	uint32_t vht_mu_stbc;
	uint32_t vht_mu_retry[64][4];
	uint32_t vht_mu_mcs[64][4][12];
	uint32_t vht_mu_nsts[64][4][2];
	uint32_t vht_mu_bw[4];
	uint32_t ppdu_info_valid_cnt;
	uint32_t ppdu_info_trlr_valid_cnt;
	uint32_t ppdu_info_cfo_valid_cnt;
	uint32_t rx_isr;
	uint32_t rx_nblks;
	uint32_t rx_mu_ppdu_cnt;
	uint8_t rx_max_nblks;
	uint32_t rx_reset_rxbase_cnt;
	uint32_t rx_base_null_cnt;
	uint32_t dfs_detection;
	uint32_t rx_mcs[12];
	/* 0/1/2/3 -> 1M/2M/5.5M/11M */
	uint32_t rx_dotb_rate[4];
	/*
		48M: 0x8
		24M: 0x9
		12M: 0xA
		6M:  0xB
		54M: 0xC
		36M: 0xD
		18M: 0xE
		9M:  0xF
	   */
	uint32_t rx_legacy_rate[8];
	uint32_t cur_ppdu_tsf;
	uint32_t rx_ppm[1000];
	uint32_t ppm_idx;
	wifi_rx_trig_sounding_stats_t rx_trig_sounding_stats;
} wifi_rx_stats_t; //8448 bytes

struct wifi_rx_stats_ctxt {
	wifi_rx_stats_t rx_stats;
	wifi_hw_rx_stats_t rx_hw_stats;
	bool rx_stats_enable;
	uint32_t show_rx_cfo_cnt;
};

/* tx statistics */
typedef enum {
	TEST_TX_SUCCESS,
	TEST_TX_FAIL_RTS,
	TEST_TX_WAIT_CTS, //RX
	TEST_TX_FAIL_CTS,
	TEST_TX_FAIL_DATA,
	TEST_TX_WAIT_ACK = 5, //RX
	TEST_TX_NDP_ERR = 6,
	TEST_TX_NDPA_ERR = 7,
	TEST_TX_BAR_ERR = 9,
	TEST_TX_ADDBA_ERR = 10,
	TEST_TX_FAIL_MAX,
} wifi_tx_fail_state_t;

/* only happen when TEST_TX_WAIT_CTS(2), TEST_TX_WAIT_ACK(5) */
typedef enum {
	TEST_RX_SUCCESS,
	TEST_RX_DA_UNMATCH,
	TEST_RX_TYPE_UNMATCH,
	TEST_RX_TIMEOUT,
	TEST_RX_MATRIX_ABNORMAL = 4,
	TEST_RX_MAX,
} wifi_tx_fail_match_t;

/* only happen when TEST_TX_WAIT_MATCH(0) */
typedef enum {
	TEST_TX_FAIL_ERROR_H00,
	TEST_TX_FAIL_ERROR_H80,
	TEST_TX_FAIL_ERROR_H81,
	TEST_TX_FAIL_ERROR_H82,
	TEST_TX_FAIL_ERROR_H83,
	TEST_TX_FAIL_ERROR_H4X,
	TEST_TX_FAIL_ERROR_H5X,
	TEST_TX_FAIL_ERROR_HCX,
	TEST_TX_FAIL_ERROR_HEX,
	TEST_TX_FAIL_ERROR_HFX,
	TEST_TX_FAIL_ERROR_HXX,
	TEST_TX_FAIL_ERROR_MAX = 0x6f,
} wifi_tx_fail_error_t;

typedef struct {
	uint32_t match[TEST_RX_MAX][TEST_TX_FAIL_ERROR_MAX];
	uint32_t count;
} wifi_tx_fail_stats_t;

typedef struct {
	uint32_t tx_format_cnt[RX_BB_FORMAT_MAX];
	uint32_t tx_format_fail_cnt[RX_BB_FORMAT_MAX];
	uint32_t tx_rate[WIFI_PHY_RATE_MCS0_SGI];
	uint32_t tx_fail_rate[WIFI_PHY_RATE_MCS0_SGI];
	uint32_t tot_tx_times;
	uint32_t tot_tx_mpdu;
	uint32_t tot_tx_mpdu_need_ack;
	uint32_t tot_tx_mpdu_retry;
	uint16_t max_tx_mpdu;
	uint16_t min_tx_mpdu;
	uint32_t max_tx_mpdu_64_occurences;
	uint16_t max_backoff;
	uint32_t tot_backoff;
	uint32_t bad_backoff_occurences;
	uint16_t max_ecw;
	uint32_t max_ecw_occurences;
	uint32_t tx_rts_cnt;
	uint32_t tx_cts_cnt;
	uint32_t tx_ldpc_cnt;
	uint32_t tx_ldpc_fail_cnt;
	uint32_t tx_stbc_cnt;
	uint32_t tx_stbc_fail_cnt;
	uint32_t txbf_cnt;
	uint32_t txbf_fail_cnt;
	uint16_t max_fifo_cnt;
	uint16_t min_fifo_cnt;
	uint32_t tot_fifo_cnt;
	uint32_t rts_discard_cnt;
	uint32_t tx_cbw_cnt[4];
	uint32_t tx_cbw_fail_cnt[4];
	uint32_t max_tb_ullen_util;
	uint32_t min_tb_ullen_util;
	uint32_t tot_tb_ullen_util;
	uint32_t tb_last; /* count times of the last TX through TB */
	uint32_t tb_times; /* count total TX times through TB */
	uint32_t tb_rx_ba; /* can't know the exact packets number of BA or ACK*/
	uint32_t retry_edca;
	uint32_t retry_tb;
	uint32_t rx_ack; /* count ACKs response to TX through EDCA */
	uint32_t rx_ba; /* count BAs response to TX through EDCA */
	uint32_t rx_dump_ba;
	uint16_t rx_max_bitmap;
	uint16_t rx_min_bitmap;
	uint32_t rx_tot_bitmap;
	uint32_t tx_enable;
	uint32_t tx_complete;
	uint32_t tx_complete_txbf;
	uint32_t tx_succ;
	uint32_t tx_no_mem;
	uint32_t tx_max_rtt;
	uint32_t tx_min_rtt;
	uint32_t tx_tot_rtt;
	uint32_t tx_seq_max_rtt; /* rtt of a sequence number containing the time of retries */
	uint32_t tx_seq_min_rtt;
	int64_t tx_start_time;
	int64_t tx_seqno_time;
	int64_t tx_muedca_time;
	uint32_t tx_max_muedca_time;
	uint32_t tx_min_muedca_time;
	uint32_t tx_tot_muedca_time;
	uint32_t muedca_times;
	uint32_t tx_muedca_enable; /* count TX times within mu-timer working */
	uint32_t collision;
	uint32_t timeout;
	uint32_t discard_eb_tid[2];
	uint32_t tx_sounding;
	uint32_t tx_sounding_fail;
	uint32_t tx_sounding_matrix_valid;
	uint32_t tx_resounding;
	uint16_t tx_bar;
	uint32_t rx_bcn_miss_isr;
} wifi_tx_stats_t;

typedef struct {
	uint32_t complete_suc_tb;
	uint32_t complete_ack_tb;
	uint32_t complete_err_tb;
	uint32_t complete_tb_suc_count;
	uint32_t complete_tb_ack_count;
	uint32_t complete_tb_err_count;
	uint32_t complete_tb_tot_count;
	uint32_t complete_tb_pack_sent;
} wifi_tx_tb_stats_t;

typedef struct {
	uint16_t rx_trig;
	uint16_t tb_times;
	uint16_t tb_qos_null;
	uint16_t tx_bfrpt;
	uint16_t tb_cca_cancel;
	uint16_t tb_sifs_abort;
	uint16_t tb_pwr_outof_range;
} wifi_hw_tb_stats_t;

typedef struct {
	uint16_t he_tb_sound_rx_cnt;
	uint16_t he_tb_cbf_tx_cnt;
	uint16_t he_non_tb_sound_rx_cnt;
	uint16_t he_non_tb_cbf_tx_cnt;
	uint16_t vht_su_sound_rx_cnt;
	uint16_t vht_su_cbf_tx_cnt;
	uint16_t vht_brp_rx_cnt;
	uint16_t vht_mu_sound_no_poll_rx_cnt;
	uint16_t vht_mu_sound_no_poll_cbf_tx_cnt;
	uint16_t vht_mu_sound_poll_rx_cnt;
	uint16_t vht_mu_sound_poll_cbf_tx_cnt;
	uint16_t cbf_tx_bb_err_cnt;
	uint16_t cbf_tx_poll_timeout_cnt;
	uint16_t cbf_tx_he_tb_wo_matrix_cnt;
	uint16_t cbf_tx_hw_force_format_cnt;
} wifi_hw_bfmee_sounding_stats_t;

typedef struct {
	uint64_t membership;
	uint8_t user_position[WLAN_USER_POSITION_LEN];
} __attribute__((packed)) espwl_group_id_mgmt_frame_t;

typedef struct {
	uint8_t category;
	uint8_t action;
	espwl_group_id_mgmt_frame_t frame;
} __attribute__((packed)) espwl_vht_mu_group_id_mgmt_t;

#define IEEE80211_BAND_2GHZ NL80211_BAND_2GHZ
#define IEEE80211_BAND_5GHZ NL80211_BAND_5GHZ
#define IEEE80211_BAND_6GHZ NL80211_BAND_6GHZ

void espwl_sip_trigger_txq_process(struct espwl_sip *sip);
void espwl_sip_send_chip_init(struct espwl_sip *sip);
void espwl_sip_get_mac_addr(struct espwl_sip *sip);
u32 espwl_sif_get_blksz(struct espwl_sif_ctrl *sctrl);
struct slc_host_regs *espwl_sif_get_regs(struct espwl_sif_ctrl *sctrl);
void espwl_sip_txq_process(struct espwl *wpub);
void espwl_sip_post_init(struct espwl_sip *sip, struct sip_evt_bootup *bevt);
void espwl_sip_set_tx_queue_resume_threshold(struct espwl_sip *sip,
					     u32 tx_desc_nums);
void espwl_sip_pci_state(struct espwl_sif_ctrl *sctrl);
int espwl_sip_pci_rx(struct espwl_sip *sip);
int espwl_sip_pci_rx_dma(struct espwl_sip *sip, u32 index, u32 nblks);

int espwl_sip_send_cmd(struct espwl_sip *sip, int cid, u32 cmdlen, void *cmd);
int espwl_sip_cmd_enqueue(struct espwl *wpub, struct sk_buff *skb, int prior,
			  bool force_espwl_wq);
struct sk_buff *espwl_sip_alloc_ctrl_skbuf(struct espwl *wpub, u16 len,
					   u32 cid);
void espwl_sip_tx_data_pkt_enqueue(struct espwl *wpub, struct sk_buff *skb);
int espwl_send_sip_cmd(struct espwl *wpub, enum sip_cmd_id cmd_id, u8 *cmd_buf,
		       u16 cmd_len);
void espwl_reset_last_seq_record(void);

struct espwl_sip *espwl_sip_attach(struct espwl_sif_ctrl *sctrl);
/* Pass wpub for device-scoped logging; not void (void) — update any out-of-tree callers. */
void espwl_sip_print_rx_mcs_stats(struct espwl *wpub);
void espwl_sip_get_rx_mcs_stats_str(char *buf, size_t buf_size);
void espwl_sip_clear_rx_mcs_stats(void);

#endif /* __SIP_H__ */
