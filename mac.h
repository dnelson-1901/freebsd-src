// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */
#ifndef __mac_h__
#define __mac_h__

struct work_struct;
#include <net/mac80211.h>
#include "core.h"

void espwl_rc_txset_work(struct work_struct *work);

#define ESPWL_TRANS_INVALID_STA 0xFF
#define ESPWL_TRANS_INVALID_QUEUE 0xFFFF
#define ESPWL_TRANS_NON_TRANSMITTING_AP 0
#define ESPWL_MAX_TID_COUNT 8

/* TID for non QoS frames */
#define ESPWL_TID_NON_QOS 0

#define IEEE80211_MAX_11AX_MCS11_RATE 287
#define IEEE80211_MAX_11AX_MCS9_RATE 229
#define IEEE80211_MAX_11AX_MCS7_RATE 172
#define IEEE80211_MAX_11AC_MCS9_RATE 200
#define IEEE80211_MAX_11AC_MCS8_RATE 173
#define IEEE80211_MAX_11AC_MCS7_RATE 144
#define IEEE80211_MAX_11N_MCS7L_RATE 130
#define IEEE80211_MAX_11G_RATE 108
#define IEEE80211_MAX_11B_RATE 22

enum ieee80211_phymode {
	IEEE80211_MODE_AUTO = 0,
	IEEE80211_MODE_11B = 1,
	IEEE80211_MODE_11G = 2,
	IEEE80211_MODE_11N = 3,
	IEEE80211_MODE_11LR = 4,
	IEEE80211_MODE_11A = 5,
	IEEE80211_MODE_11AC = 6,
	IEEE80211_MODE_11AX = 7,
};

enum ieee80211_phytype {
	IEEE80211_T_CCK,
	IEEE80211_T_OFDM,
	IEEE80211_T_HT20_L,
	IEEE80211_T_HT20_S,
	IEEE80211_T_HT40_L,
	IEEE80211_T_HT40_S,
	ESPRESSIF_T_LR,
	IEEE80211_T_VHT80_L,
	IEEE80211_T_VHT80_S,
	IEEE80211_T_VHT160_L,
	IEEE80211_T_VHT160_S,
};

// the same as vnc
#define IEEE80211_HE_HT_MAX_AMPDU_EXP 3
#define IEEE80211_HE_VHT_MAX_AMPDU_EXP 7
#define IEEE80211_HE_6G_MAX_AMPDU_EXP 7

enum {
	CONF_HW_BIT_RATE_1MBPS = BIT(0),
	CONF_HW_BIT_RATE_2MBPS = BIT(1),
	CONF_HW_BIT_RATE_5_5MBPS = BIT(2),
	CONF_HW_BIT_RATE_11MBPS = BIT(3),
	CONF_HW_BIT_RATE_6MBPS = BIT(4),
	CONF_HW_BIT_RATE_9MBPS = BIT(5),
	CONF_HW_BIT_RATE_12MBPS = BIT(6),
	CONF_HW_BIT_RATE_18MBPS = BIT(7),
	CONF_HW_BIT_RATE_22MBPS = BIT(8),
	CONF_HW_BIT_RATE_24MBPS = BIT(9),
	CONF_HW_BIT_RATE_36MBPS = BIT(10),
	CONF_HW_BIT_RATE_48MBPS = BIT(11),
	CONF_HW_BIT_RATE_54MBPS = BIT(12),
	CONF_HW_BIT_RATE_11B_MASK =
		(CONF_HW_BIT_RATE_1MBPS | CONF_HW_BIT_RATE_2MBPS |
		 CONF_HW_BIT_RATE_5_5MBPS | CONF_HW_BIT_RATE_11MBPS),
};

/* The state machine of the BA agreement establishment / teardown.
 * These states related to a specific RA/TID */
enum espwl_trans_agg_state {
	ESPWL_AGG_OFF = 0,
	ESPWL_AGG_QUEUED,
	ESPWL_AGG_STARTING,
	ESPWL_AGG_ON,
	ESPWL_EMPTYING_HW_QUEUE_ADDRBA,
	ESPWL_EMPTYING_HW_QUEUE_DELBA,
};

typedef enum {
	HAL_SIG_MODE_LEGACY = 0,
	HAL_SIG_MODE_HT = 1,
	HAL_SIG_MODE_HE = 2,
	HAL_SIG_MODE_VHT = 3,
} hal_sig_mode_t;

typedef struct {
	uint32_t mcs : 7;
	uint32_t cbw : 1;
	uint32_t ht_length : 16;
	uint32_t smoothing : 1;
	uint32_t not_sounding : 1;
	uint32_t : 1;
	uint32_t aggregation : 1;
	uint32_t stbc : 2;
	uint32_t fec_coding : 1;
	uint32_t sgi : 1;
} esp_wifi_htsig_t;

typedef struct {
	uint32_t cbw : 2;
	uint32_t pro_reserved : 1;
	uint32_t stbc : 1;
	uint32_t group_id : 6;
	uint32_t su_nsts : 3;
	uint32_t su_partial_aid : 9;
	uint32_t txop_ps_not_allowed : 1;
	uint32_t pro_reserved2 : 1;
	uint32_t sgi : 1;
	uint32_t sgi_nsym_disambigution : 1;
	uint32_t su_coding : 1;
	uint32_t ldpc_extra_ofdm_symbol : 1;
	uint32_t su_mcs : 4;
} __attribute__((packed)) esp_wifi_vht_siga1_t;

typedef struct {
	// VHT-SIG1: 24bits
	uint32_t cbw
		: 2; // BIT[0, 1] 0:20MHz, 1:40MHz, 2:80MHz, 3:160MHz/80+80MHZ
	uint32_t pro_reserved : 1; // BIT[2] set to 1
	uint32_t stbc
		: 1; // BIT[3] (SU)1:space time block coding is used, 0: others; (MU)0
	uint32_t group_id : 6; // BIT[4, 9] (SU)0 or 63; (MU) others
	uint32_t mu0_nsts : 3; // BIT[10, 12] (MU0)space-time streams
	uint32_t mu1_nsts : 3; // BIT[13, 15] (MU1)space-time streams
	uint32_t mu2_nsts : 3; // BIT[16, 18] (MU2)space-time streams
	uint32_t mu3_nsts : 3; // BIT[19, 21] (MU3)space-time streams
	uint32_t txop_ps_not_allowed
		: 1; // BIT[22] (STA)reserved and set to 1; (AP) 1: if it allows non-AP VHT STAs in TXOP power save mode to enter doze state during a TXOP; 0: others
	uint32_t pro_reserved2 : 1; // BIT[23] set to 1
	// VHT-SIG2: 8 bits of total 24 bits
	uint32_t sgi : 1; // BIT[0] short GI
	uint32_t sgi_nsym_disambigution
		: 1; // BIT[1] short GI is used and (Nsym % 10 == 9); 0:others;
	uint32_t mu0_coding : 1; // BIT[2] (MU0)0:BCC, 1:LDPC
	uint32_t ldpc_extra_ofdm_symbol
		: 1; // BIT[3] 1: if (SU)LDPC PPDU encoding process or ()
	uint32_t mu1_coding : 1; // BIT[4] (MU1) coding
	uint32_t mu2_coding : 1; // BIT[5] (MU2) coding
	uint32_t mu3_coding : 1; // BIT[6] (MU3) coding
	uint32_t pro_reserved3 : 1; // BIT[7] reserved
} __attribute__((packed)) esp_wifi_vht_siga1_mu_t;

typedef struct mac_he_siga1 {
	uint32_t he_siga1 : 26;
	uint32_t starting_nsts : 3; // BIT[28:26]
	uint32_t all_scene_nss : 2; // BIT[30:29]
	uint32_t dl_mumimo_flag : 1; // BIT[31]
} __attribute__((packed)) mac_he_siga1_t;

typedef struct {
	uint32_t mu_cbw20_preeofpad_unit4bytes_len : 16;
	uint32_t mcs : 4;
	uint32_t : 12;
} __attribute__((packed)) esp_wifi_vht_sigb_mu_20mhz_t;

typedef struct {
	uint32_t mu_cbw40_preeofpad_unit4bytes_len : 17;
	uint32_t mcs : 4;
	uint32_t : 11;
} __attribute__((packed)) esp_wifi_vht_sigb_mu_40mhz_t;

typedef struct {
	uint32_t mu_cbw80_preeofpad_unit4bytes_len : 19;
	uint32_t mcs : 4;
	uint32_t : 19;
} __attribute__((packed)) esp_wifi_vht_sigb_mu_80mhz_t;

typedef struct {
	uint32_t beamformed : 1;
	uint32_t rsvd : 1;
	uint32_t su_cbw20_preeofpad_unit4bytes_len : 17;
	uint32_t : 13;
} __attribute__((packed)) esp_wifi_vht_siga2_t;

typedef struct {
	uint32_t format : 1;
	uint32_t beam_change : 1;
	uint32_t ul_dl : 1;
	uint32_t he_mcs : 4;
	uint32_t dcm : 1;
	uint32_t bss_color : 6;
	uint32_t rsvd : 1;
	uint32_t spatial_reuse : 4;
	uint32_t bw : 2;
	uint32_t gi_and_he_ltf_size : 2;
	uint32_t nsts_and_midamble_periodicity : 3;
	uint32_t rsvd1 : 6;
} esp_wifi_su_siga1_t;

typedef struct {
	uint16_t txop : 7;
	uint16_t coding : 1;
	uint16_t ldpc_extra_symbol_segment : 1;
	uint16_t stbc : 1;
	uint16_t beamformed : 1;
	uint16_t pre_fec_padding_factor : 2;
	uint16_t pe_disambiguity : 1;
	uint16_t rsvd : 1;
	uint16_t doppler : 1;
} __attribute__((packed)) esp_wifi_su_siga2_t;

typedef struct {
	uint32_t ul_dl : 1;
	uint32_t sigb_mcs : 3;
	uint32_t sigb_dcm : 1;
	uint32_t bss_color : 6;
	uint32_t spatial_reuse : 4;
	uint32_t bw : 3;
	uint32_t sigb_sym_num_or_mu_mimo_users : 4;
	uint32_t sigb_compression : 1;
	uint32_t gi_and_he_ltf_size : 2;
	uint32_t doppler : 1;
	uint32_t rsvd : 6;
} esp_wifi_mu_siga1_t;

typedef struct {
	uint16_t txop : 7;
	uint16_t rsvd : 1;
	uint16_t nltf_and_midamble_periodicity : 3;
	uint16_t ldpc_extra_symbol_segment : 1;
	uint16_t stbc : 1;
	uint16_t pre_fec_padding_factor : 2;
	uint16_t pe_disambiguation : 1;
} __attribute__((packed)) esp_wifi_mu_siga2_t;

/* Holds the states for each RA/TID */
struct espwl_trans_tid_data {
	u16 seq_number;
	u16 next_reclaimed;
	/* The rest is Tx AGG related */
	u32 rate_n_flags;
	u8 lq_color;
	bool amsdu_in_ampdu_allowed;
	enum espwl_trans_agg_state state;
	u16 txq_id;
	u16 ssn;
	u16 tx_time;
	unsigned long tpt_meas_start;
	u32 tx_count_last;
	u32 tx_count;
};

/* struct espwl_trans_sta - representation of a station in the driver */
struct espwl_trans_sta {
	u32 sta_id;
	enum ieee80211_sta_state sta_state;
	spinlock_t lock;
	struct espwl_trans_tid_data tid_data[ESPWL_MAX_TID_COUNT + 1];

	struct ieee80211_vif *vif;
};

struct espwl_save_ap_addr {
	u8 addr[ETH_ALEN];
	int count;
};

/*MGMT --------------------------------------------------------- */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpacked-not-aligned"
struct espwl_80211_deauth {
	struct ieee80211_hdr_3addr hdr;
	__le16 reason_code;
} __packed;

/*CONTROL --------------------------------------------------------- */
struct espwl_80211_disasso {
	struct ieee80211_hdr_3addr hdr;
	__le16 reason_code;
} __packed;

/* NDPA frame structure */
typedef struct {
	uint32_t aid11 : 11;
	uint32_t ru_start : 7;
	uint32_t ru_end : 7;
	uint32_t feedback_type_ng : 2;
	uint32_t pe_disambiguation : 1;
	uint32_t codebook_size : 1;
	uint32_t nc : 3;
} __packed he_ndpa_sta_t;

typedef struct {
	uint16_t aid12 : 12;
	uint16_t feedback_type : 1;
	uint16_t nc : 3;
} __packed vht_ndpa_sta_t;

typedef struct {
	uint8_t rsvd : 1;
	uint8_t he : 1;
	uint8_t diag_token : 6;
	he_ndpa_sta_t sta_list;
} __packed ndpa_body_t;

struct espwl_80211_ndpa {
	__le16 frame_control;
	__le16 duration_id;
	u8 addr1[ETH_ALEN];
	u8 addr2[ETH_ALEN];
	ndpa_body_t ndpa;
} __packed;

typedef struct {
	uint32_t aid12 : 12;
	uint32_t ru_alloc_region : 1;
	uint32_t ru_alloc : 7;
	uint32_t fec_coding : 1;
	uint32_t mcs : 4;
	uint32_t dcm : 1;
	uint32_t ru_starting_ss : 3;
	uint32_t ru_number_ss : 3;
	uint8_t target_rssi : 7;
	uint8_t rsvd : 1;
} __packed he_trigger_user_info_t;

struct rfc1042_hdr {
	u8 llc_dsap;
	u8 llc_ssap;
	u8 llc_ctrl;
	u8 snap_oui[3];
	__be16 snap_type;
} __packed;
/*DATA --------------------------------------------------------- */
struct espwl_80211_nulldata {
	struct ieee80211_hdr_3addr hdr;
} __packed;
#pragma GCC diagnostic pop

static inline struct espwl_trans_sta *
espwl_trans_sta_from_mac80211(struct ieee80211_sta *sta)
{
	return (void *)sta->drv_priv;
}

struct espwl *espwl_mac_create(size_t priv_size);
void espwl_mac_destroy(struct espwl *wpub);
int espwl_mac_register(struct espwl *wpub);
void espwl_mac_unregister(struct espwl *wpub);
struct espwl_sta *espwl_get_node_by_addr(struct espwl *wpub, const u8 *addr);
void espwl_rocdone_process(struct ieee80211_hw *hw, struct sip_evt_roc *report);
struct espwl_sta *espwl_get_node_by_index(struct espwl *wpub, u8 index);
int espwl_sip_send_ampdu_action(struct espwl *wpub, u8 action_num,
				const u8 *addr, u16 tid, u16 ssn, u8 buf_size,
				u8 ifidx, u8 index, u8 band);
enum espwl_band espwl_get_band_from_vif(struct ieee80211_vif *vif,
					struct ieee80211_hw *hw);
void espwl_ops_fetch_wake_tx_queue(struct espwl *wpub);
int espwl_cipher2alg(int cipher);
int espwl_get_encrypt_tail_len(void);

uint8_t get_current_ch_num(void);
void espwl_clear_wake_tx_queues(void);
#ifdef ESPWL_HE_OPER_BEACON_SYNC
void espwl_beacon_he_oper_sync(struct espwl *wpub, u32 he_oper_params,
			       bool from_beacon_ie);
#endif

extern const uint8_t espwl_ch5g_table[27];

uint8_t espwl_map_ch_to_band(enum nl80211_band band, uint8_t channel);
int espwl_sip_send_bss_info_update(struct espwl *wpub, struct espwl_vif *evif,
				   struct ieee80211_bss_conf *info, int assoc,
				   u16 aid, u32 he_operation, u8 nontransmitted,
				   u8 transmitter_bssid_5, u8 bssid_index,
				   u8 bssid_indicator);
void espwl_ops_flush(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
		     u32 queues, bool drop);
u16 espwl_bitrate_to_wifi_phy(int bitrate_01Mbps);
u16 espwl_legacy_max_rate(struct espwl *wpub, struct ieee80211_sta *sta,
			  struct ieee80211_vif *vif);

bool espwl_sip_rxfifo_ring1_rptr_wptr_equal_timeout(struct espwl_sip *sip,
						    unsigned int timeout_ms);

#endif /* __mac_h__ */
