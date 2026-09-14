// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */
#include <linux/completion.h>
#include <linux/dma-mapping.h>
#include <linux/module.h>
#include <linux/vmalloc.h>

#include "modparams.h"
#include "debug.h"
#include "debugfs.h"
#include "mac.h"
#include "fw.h"
#include "core.h"
#include "hw.h"
#include <net/cfg80211.h>
#include "compat.h"

#if (LINUX_VERSION_CODE <= KERNEL_VERSION(6, 0, 0))
#include <linux/kernel.h>
#else
#include <linux/container_of.h>
#endif

uint32_t tx_buff_num_record = 0;
EXPORT_SYMBOL(tx_buff_num_record);
#define CHAN2G(_ch, _freq)                 \
	{                                  \
		.band = NL80211_BAND_2GHZ, \
		.center_freq = (_freq),    \
		.hw_value = (_ch),         \
		.max_power = 20,           \
	}
#define CHAN5G(_ch, _freq)                 \
	{                                  \
		.band = NL80211_BAND_5GHZ, \
		.center_freq = (_freq),    \
		.hw_value = (_ch),         \
		.max_power = 20,           \
		.flags = 0,                \
	}
#define CHAN5G_DFS(_ch, _freq)                 \
	{                                      \
		.band = NL80211_BAND_5GHZ,     \
		.center_freq = (_freq),        \
		.hw_value = (_ch),             \
		.max_power = 20,               \
		.flags = IEEE80211_CHAN_RADAR, \
	}

#define CHAN6G(_ch, _freq)                 \
	{                                  \
		.band = NL80211_BAND_6GHZ, \
		.center_freq = (_freq),    \
		.hw_value = (_ch),         \
		.max_power = 20,           \
		.flags = 0,                \
	}

struct ieee80211_channel espwl_channels_2ghz[13] = {
	CHAN2G(1, 2412),  CHAN2G(2, 2417),  CHAN2G(3, 2422),  CHAN2G(4, 2427),
	CHAN2G(5, 2432),  CHAN2G(6, 2437),  CHAN2G(7, 2442),  CHAN2G(8, 2447),
	CHAN2G(9, 2452),  CHAN2G(10, 2457), CHAN2G(11, 2462), CHAN2G(12, 2467),
	CHAN2G(13, 2472),
	// CHAN2G(14, 2484),
};

/* 5G band channels*/
/* Channels 52-64 and 100-144 require DFS (Dynamic Frequency Selection) */
struct ieee80211_channel espwl_channels_5ghz[27] = {
	CHAN5G(36, 5180),      CHAN5G(40, 5200),      CHAN5G(44, 5220),
	CHAN5G(48, 5240),      CHAN5G_DFS(52, 5260),  CHAN5G_DFS(56, 5280),
	CHAN5G_DFS(60, 5300),  CHAN5G_DFS(64, 5320),

	CHAN5G_DFS(100, 5500), CHAN5G_DFS(104, 5520), CHAN5G_DFS(108, 5540),
	CHAN5G_DFS(112, 5560), CHAN5G_DFS(116, 5580), CHAN5G_DFS(120, 5600),
	CHAN5G_DFS(124, 5620), CHAN5G_DFS(128, 5640), CHAN5G_DFS(132, 5660),
	CHAN5G_DFS(136, 5680), CHAN5G_DFS(140, 5700), CHAN5G_DFS(144, 5720),

	CHAN5G(149, 5745),     CHAN5G(153, 5765),     CHAN5G(157, 5785),
	CHAN5G(161, 5805),     CHAN5G(165, 5825),     CHAN5G(169, 5845),
	CHAN5G(173, 5865),
};

/* 6G band channels */
struct ieee80211_channel espwl_channels_6ghz[59] = {
	CHAN6G(1, 5955),   CHAN6G(5, 5975),   CHAN6G(9, 5995),
	CHAN6G(13, 6015),  CHAN6G(17, 6035),  CHAN6G(21, 6055),
	CHAN6G(25, 6075),  CHAN6G(29, 6095),  CHAN6G(33, 6115),
	CHAN6G(37, 6135),  CHAN6G(41, 6155),  CHAN6G(45, 6175),
	CHAN6G(49, 6195),  CHAN6G(53, 6215),  CHAN6G(57, 6235),
	CHAN6G(61, 6255),  CHAN6G(65, 6275),  CHAN6G(69, 6295),
	CHAN6G(73, 6315),  CHAN6G(77, 6335),  CHAN6G(81, 6355),
	CHAN6G(85, 6375),  CHAN6G(89, 6395),  CHAN6G(93, 6415),
	CHAN6G(97, 6435),  CHAN6G(101, 6455), CHAN6G(105, 6475),
	CHAN6G(109, 6495), CHAN6G(113, 6515), CHAN6G(117, 6535),
	CHAN6G(121, 6555), CHAN6G(125, 6575), CHAN6G(129, 6595),
	CHAN6G(133, 6615), CHAN6G(137, 6635), CHAN6G(141, 6655),
	CHAN6G(145, 6675), CHAN6G(149, 6695), CHAN6G(153, 6715),
	CHAN6G(157, 6735), CHAN6G(161, 6755), CHAN6G(165, 6775),
	CHAN6G(169, 6795), CHAN6G(173, 6815), CHAN6G(177, 6835),
	CHAN6G(181, 6855), CHAN6G(185, 6875), CHAN6G(189, 6895),
	CHAN6G(193, 6915), CHAN6G(197, 6935), CHAN6G(201, 6955),
	CHAN6G(205, 6975), CHAN6G(209, 6995), CHAN6G(213, 7015),
	CHAN6G(217, 7035), CHAN6G(221, 7055), CHAN6G(225, 7075),
	CHAN6G(229, 7095), CHAN6G(233, 7115),
};

/* Band and Channels */
#define ESPWL_DEF_CHAN(_freq, _hw_val, _flags, _band) \
	{                                             \
		.center_freq = _freq,                 \
		.hw_value = _hw_val,                  \
		.flags = _flags,                      \
		.band = _band,                        \
	}
#define ESPWL_DEF_CHAN_2G(_freq, _hw_val) \
	ESPWL_DEF_CHAN(_freq, _hw_val, 0, NL80211_BAND_2GHZ)
#define ESPWL_DEF_CHAN_5G(_freq, _hw_val) \
	ESPWL_DEF_CHAN(_freq, _hw_val, 0, NL80211_BAND_5GHZ)
#define ESPWL_DEF_CHAN_5G_NO_HT40MINUS(_freq, _hw_val)              \
	ESPWL_DEF_CHAN(_freq, _hw_val, IEEE80211_CHAN_NO_HT40MINUS, \
		       NL80211_BAND_5GHZ)
#define ESPWL_DEF_CHAN_6G(_freq, _hw_val) \
	ESPWL_DEF_CHAN(_freq, _hw_val, 0, NL80211_BAND_6GHZ)

static struct ieee80211_rate espwl_bitrates[] = {
	{
		.bitrate = 10,
		.hw_value = 0x00,
	},
	{
		.bitrate = 20,
		.hw_value = 0x01,
	},
	{
		.bitrate = 55,
		.hw_value = 0x02,
	},
	{
		.bitrate = 110,
		.hw_value = 0x03,
	},
	{
		.bitrate = 60,
		.hw_value = 0x04,
	},
	{
		.bitrate = 90,
		.hw_value = 0x05,
	},
	{
		.bitrate = 120,
		.hw_value = 0x06,
	},
	{
		.bitrate = 180,
		.hw_value = 0x07,
	},
	{
		.bitrate = 240,
		.hw_value = 0x08,
	},
	{
		.bitrate = 360,
		.hw_value = 0x09,
	},
	{
		.bitrate = 480,
		.hw_value = 0x0a,
	},
	{
		.bitrate = 540,
		.hw_value = 0x0b,
	},
};

static const struct ieee80211_supported_band espwl_sband_2ghz = {
	.band = NL80211_BAND_2GHZ,
	.channels = espwl_channels_2ghz,
	.n_channels = ARRAY_SIZE(espwl_channels_2ghz),
	.bitrates = espwl_bitrates,
	.n_bitrates = ARRAY_SIZE(espwl_bitrates),
	.ht_cap = { 0 },
	.vht_cap = { 0 },
};

static const struct ieee80211_supported_band espwl_sband_5ghz = {
	.band = NL80211_BAND_5GHZ,
	.channels = espwl_channels_5ghz,
	.n_channels = ARRAY_SIZE(espwl_channels_5ghz),

	/* 5G has no CCK rates, 1M/2M/5.5M/11M */
	.bitrates = espwl_bitrates + 4,
	.n_bitrates = ARRAY_SIZE(espwl_bitrates) - 4,
	.ht_cap = { 0 },
	.vht_cap = { 0 },
};

static const struct ieee80211_supported_band espwl_sband_6ghz = {
	.band = NL80211_BAND_6GHZ,
	.channels = espwl_channels_6ghz,
	.n_channels = ARRAY_SIZE(espwl_channels_6ghz),

	/* 6G has no CCK rates, 1M/2M/5.5M/11M */
	.bitrates = espwl_bitrates + 4,
	.n_bitrates = ARRAY_SIZE(espwl_bitrates) - 4,
};

static const struct ieee80211_iface_limit espwl_iface_limits[] = {
	{
		.max = 1,
		.types = BIT(NL80211_IFTYPE_STATION),
	},
	{
		.max = 1,
		.types = BIT(NL80211_IFTYPE_P2P_CLIENT) |
			 BIT(NL80211_IFTYPE_P2P_GO) | BIT(NL80211_IFTYPE_AP),
	},
};

static const struct ieee80211_iface_combination espwl_iface_combinations[] = {
	{
		.num_different_channels = 1,
		.max_interfaces = 2,
		.limits = espwl_iface_limits,
		.n_limits = ARRAY_SIZE(espwl_iface_limits),
		/* Support radar detection for DFS channels */
		.radar_detect_widths = BIT(NL80211_CHAN_WIDTH_20_NOHT) |
				       BIT(NL80211_CHAN_WIDTH_20) |
				       BIT(NL80211_CHAN_WIDTH_40) |
				       BIT(NL80211_CHAN_WIDTH_80) |
				       BIT(NL80211_CHAN_WIDTH_80P80) |
				       BIT(NL80211_CHAN_WIDTH_160),
		/* Support all DFS regions: FCC, ETSI, and JP */
		.radar_detect_regions = BIT(NL80211_DFS_FCC) |
					BIT(NL80211_DFS_ETSI) |
					BIT(NL80211_DFS_JP),
	},
};

static void espwl_init_ht_cap(struct espwl *wpub,
			      struct ieee80211_sta_ht_cap *ht_cap)
{
	static const __le16 highest[ESPWL_RF_PATH_MAX] = {
		cpu_to_le16(150),
		cpu_to_le16(300),
		cpu_to_le16(450),
		cpu_to_le16(600),
	};
	u8 nss = wpub->hw_params.rx_nss;
	int i;

	ht_cap->ht_supported = true;
	ht_cap->cap = 0;
	ht_cap->cap |= IEEE80211_HT_CAP_SGI_20 | IEEE80211_HT_CAP_MAX_AMSDU |
		       IEEE80211_HT_CAP_TX_STBC |
		       (1 << IEEE80211_HT_CAP_RX_STBC_SHIFT);
	ht_cap->cap |= IEEE80211_HT_CAP_LDPC_CODING;
	ht_cap->cap |= IEEE80211_HT_CAP_SUP_WIDTH_20_40 |
		       IEEE80211_HT_CAP_DSSSCCK40 | IEEE80211_HT_CAP_SGI_40;
	ht_cap->ampdu_factor = IEEE80211_HT_MAX_AMPDU_64K;
	ht_cap->ampdu_density = IEEE80211_HT_MPDU_DENSITY_NONE;
	ht_cap->mcs.tx_params = IEEE80211_HT_MCS_TX_DEFINED;
	for (i = 0; i < nss; i++)
		ht_cap->mcs.rx_mask[i] = 0xFF;
	ht_cap->mcs.rx_mask[4] = 0x01;
	ht_cap->mcs.rx_highest = highest[nss - 1];
}

static void espwl_init_vht_cap(struct espwl *wpub,
			       struct ieee80211_sta_vht_cap *vht_cap)
{
	static const __le16 highest_bw80[ESPWL_RF_PATH_MAX] = {
		cpu_to_le16(433),
		cpu_to_le16(867),
		cpu_to_le16(1300),
		cpu_to_le16(1733),
	};
	static const __le16 highest_bw160[ESPWL_RF_PATH_MAX] = {
		cpu_to_le16(867),
		cpu_to_le16(1733),
		cpu_to_le16(2600),
		cpu_to_le16(3467),
	};

	const struct espwl_hw_params *chip = &wpub->hw_params;
	const __le16 *highest = chip->support_bw160 ? highest_bw160 :
						      highest_bw80;
	u16 tx_mcs_map = 0, rx_mcs_map = 0;
	u8 sts_cap = 3;
	int i;

	for (i = 0; i < 8; i++) {
		if (i < chip->tx_nss)
			tx_mcs_map |= IEEE80211_VHT_MCS_SUPPORT_0_9 << (i * 2);
		else
			tx_mcs_map |= IEEE80211_VHT_MCS_NOT_SUPPORTED
				      << (i * 2);
		if (i < chip->rx_nss)
			rx_mcs_map |= IEEE80211_VHT_MCS_SUPPORT_0_9 << (i * 2);
		else
			rx_mcs_map |= IEEE80211_VHT_MCS_NOT_SUPPORTED
				      << (i * 2);
	}

	vht_cap->vht_supported = true;
	vht_cap->cap = IEEE80211_VHT_CAP_MAX_MPDU_LENGTH_11454 |
		       IEEE80211_VHT_CAP_SHORT_GI_80 |
		       IEEE80211_VHT_CAP_RXSTBC_1 | IEEE80211_VHT_CAP_HTC_VHT |
		       IEEE80211_VHT_CAP_MAX_A_MPDU_LENGTH_EXPONENT_MASK | 0;
	vht_cap->cap |= IEEE80211_VHT_CAP_TXSTBC;
	vht_cap->cap |= IEEE80211_VHT_CAP_RXLDPC;
	vht_cap->cap |= IEEE80211_VHT_CAP_MU_BEAMFORMEE_CAPABLE |
			IEEE80211_VHT_CAP_SU_BEAMFORMEE_CAPABLE;
	vht_cap->cap |= sts_cap << IEEE80211_VHT_CAP_BEAMFORMEE_STS_SHIFT;
	if (chip->support_bw160) {
		vht_cap->cap |= IEEE80211_VHT_CAP_SHORT_GI_160;
		vht_cap->cap |=
			(chip->support_bw160_bw80_plus_80 ?
				 IEEE80211_VHT_CAP_SUPP_CHAN_WIDTH_160_80PLUS80MHZ :
				 IEEE80211_VHT_CAP_SUPP_CHAN_WIDTH_160MHZ);
	}
	vht_cap->vht_mcs.rx_mcs_map = cpu_to_le16(rx_mcs_map);
	vht_cap->vht_mcs.tx_mcs_map = cpu_to_le16(tx_mcs_map);
	vht_cap->vht_mcs.rx_highest = highest[chip->rx_nss - 1];
	vht_cap->vht_mcs.tx_highest = highest[chip->tx_nss - 1];
}

#define ESPWL_SBAND_IFTYPES_NR 2

static void espwl_init_he_cap(struct espwl *wpub, enum nl80211_band band,
			      struct ieee80211_supported_band *sband)
{
	const struct espwl_hw_params *chip = &wpub->hw_params;
	struct ieee80211_sband_iftype_data *iftype_data;
	u16 mcs_map = 0;
	int i;
	int nss = chip->rx_nss;
	int idx = 0;

	iftype_data = kcalloc(ESPWL_SBAND_IFTYPES_NR, sizeof(*iftype_data),
			      GFP_KERNEL);
	if (!iftype_data)
		return;

	for (i = 0; i < 8; i++) {
		if (i < nss)
			mcs_map |= IEEE80211_HE_MCS_SUPPORT_0_11 << (i * 2);
		else
			mcs_map |= IEEE80211_HE_MCS_NOT_SUPPORTED << (i * 2);
	}

	for (i = 0; i < NUM_NL80211_IFTYPES; i++) {
		struct ieee80211_sta_he_cap *he_cap;
		u8 *mac_cap_info;
		u8 *phy_cap_info;

		switch (i) {
		case NL80211_IFTYPE_STATION:
		case NL80211_IFTYPE_AP:
			break;
		default:
			continue;
		}

		if (idx >= ESPWL_SBAND_IFTYPES_NR) {
			espwl_warn(wpub, "run out of iftype_data\n");
			break;
		}

		iftype_data[idx].types_mask = BIT(i);
		he_cap = &iftype_data[idx].he_cap;
		mac_cap_info = he_cap->he_cap_elem.mac_cap_info;
		phy_cap_info = he_cap->he_cap_elem.phy_cap_info;

		he_cap->has_he = true;
		mac_cap_info[0] = IEEE80211_HE_MAC_CAP0_HTC_HE;
		if (i == NL80211_IFTYPE_STATION)
			mac_cap_info[1] =
				IEEE80211_HE_MAC_CAP1_TF_MAC_PAD_DUR_16US;
		mac_cap_info[2] = IEEE80211_HE_MAC_CAP2_ALL_ACK |
				  IEEE80211_HE_MAC_CAP2_BSR;
		mac_cap_info[3] = IEEE80211_HE_MAC_CAP3_MAX_AMPDU_LEN_EXP_EXT_2;
		if (i == NL80211_IFTYPE_AP)
			mac_cap_info[3] |= IEEE80211_HE_MAC_CAP3_OMI_CONTROL;
		mac_cap_info[4] = IEEE80211_HE_MAC_CAP4_OPS |
				  IEEE80211_HE_MAC_CAP4_AMSDU_IN_AMPDU;
		if (i == NL80211_IFTYPE_STATION)
			mac_cap_info[5] =
				IEEE80211_HE_MAC_CAP5_HT_VHT_TRIG_FRAME_RX;
		if (band == NL80211_BAND_2GHZ) {
			phy_cap_info[0] =
				IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_40MHZ_IN_2G;
		} else {
			phy_cap_info[0] =
				IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_40MHZ_80MHZ_IN_5G;
			if (chip->support_bw160) {
				phy_cap_info[0] |=
					IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_160MHZ_IN_5G;
				if (chip->support_bw160_bw80_plus_80) {
					phy_cap_info[0] |=
						IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_80PLUS80_MHZ_IN_5G;
				}
			}
		}
		phy_cap_info[1] =
			IEEE80211_HE_PHY_CAP1_DEVICE_CLASS_A |
			IEEE80211_HE_PHY_CAP1_LDPC_CODING_IN_PAYLOAD |
			IEEE80211_HE_PHY_CAP1_HE_LTF_AND_GI_FOR_HE_PPDUS_0_8US;
		phy_cap_info[2] = IEEE80211_HE_PHY_CAP2_NDP_4x_LTF_AND_3_2US |
				  IEEE80211_HE_PHY_CAP2_STBC_TX_UNDER_80MHZ |
				  IEEE80211_HE_PHY_CAP2_STBC_RX_UNDER_80MHZ |
				  IEEE80211_HE_PHY_CAP2_DOPPLER_TX;
		phy_cap_info[3] = IEEE80211_HE_PHY_CAP3_DCM_MAX_CONST_RX_16_QAM;
		if (i == NL80211_IFTYPE_STATION)
			phy_cap_info[3] |=
				IEEE80211_HE_PHY_CAP3_DCM_MAX_CONST_TX_16_QAM |
				IEEE80211_HE_PHY_CAP3_DCM_MAX_TX_NSS_2;
		if (i == NL80211_IFTYPE_AP)
			phy_cap_info[3] |=
				IEEE80211_HE_PHY_CAP3_RX_PARTIAL_BW_SU_IN_20MHZ_MU;
		phy_cap_info[4] =
			IEEE80211_HE_PHY_CAP4_SU_BEAMFORMEE |
			IEEE80211_HE_PHY_CAP4_BEAMFORMEE_MAX_STS_UNDER_80MHZ_4;
		if (chip->support_bw160)
			phy_cap_info[4] |=
				IEEE80211_HE_PHY_CAP4_BEAMFORMEE_MAX_STS_ABOVE_80MHZ_4;
		phy_cap_info[5] = IEEE80211_HE_PHY_CAP5_NG16_SU_FEEDBACK |
				  IEEE80211_HE_PHY_CAP5_NG16_MU_FEEDBACK;
		phy_cap_info[6] = IEEE80211_HE_PHY_CAP6_CODEBOOK_SIZE_42_SU |
				  IEEE80211_HE_PHY_CAP6_CODEBOOK_SIZE_75_MU |
				  IEEE80211_HE_PHY_CAP6_TRIG_SU_BEAMFORMING_FB |
				  IEEE80211_HE_PHY_CAP6_PARTIAL_BW_EXT_RANGE;
		phy_cap_info[7] =
			IEEE80211_HE_PHY_CAP7_POWER_BOOST_FACTOR_SUPP |
			IEEE80211_HE_PHY_CAP7_HE_SU_MU_PPDU_4XLTF_AND_08_US_GI |
			IEEE80211_HE_PHY_CAP7_MAX_NC_1;
		phy_cap_info[8] =
			IEEE80211_HE_PHY_CAP8_HE_ER_SU_PPDU_4XLTF_AND_08_US_GI |
			IEEE80211_HE_PHY_CAP8_HE_ER_SU_1XLTF_AND_08_US_GI |
			IEEE80211_HE_PHY_CAP8_DCM_MAX_RU_996;
		if (chip->support_bw160)
			phy_cap_info[8] |=
				IEEE80211_HE_PHY_CAP8_20MHZ_IN_160MHZ_HE_PPDU |
				IEEE80211_HE_PHY_CAP8_80MHZ_IN_160MHZ_HE_PPDU;
		phy_cap_info[9] =
			IEEE80211_HE_PHY_CAP9_LONGER_THAN_16_SIGB_OFDM_SYM |
			IEEE80211_HE_PHY_CAP9_RX_1024_QAM_LESS_THAN_242_TONE_RU |
			IEEE80211_HE_PHY_CAP9_RX_FULL_BW_SU_USING_MU_WITH_COMP_SIGB |
			IEEE80211_HE_PHY_CAP9_RX_FULL_BW_SU_USING_MU_WITH_NON_COMP_SIGB |
#if defined(IEEE80211_HE_PHY_CAP9_NOMIMAL_PKT_PADDING_16US)
			IEEE80211_HE_PHY_CAP9_NOMIMAL_PKT_PADDING_16US;
#else
			u8_encode_bits(
				IEEE80211_HE_PHY_CAP9_NOMINAL_PKT_PADDING_16US,
				IEEE80211_HE_PHY_CAP9_NOMINAL_PKT_PADDING_MASK);
#endif
		if (i == NL80211_IFTYPE_STATION)
			phy_cap_info[9] |=
				IEEE80211_HE_PHY_CAP9_TX_1024_QAM_LESS_THAN_242_TONE_RU;
		he_cap->he_mcs_nss_supp.rx_mcs_80 = cpu_to_le16(mcs_map);
		he_cap->he_mcs_nss_supp.tx_mcs_80 = cpu_to_le16(mcs_map);
		if (chip->support_bw160) {
			he_cap->he_mcs_nss_supp.rx_mcs_160 =
				cpu_to_le16(mcs_map);
			he_cap->he_mcs_nss_supp.tx_mcs_160 =
				cpu_to_le16(mcs_map);
		}

		if (band == NL80211_BAND_6GHZ) {
			__le16 capa;

			capa = le16_encode_bits(
				       IEEE80211_HT_MPDU_DENSITY_NONE,
				       ESPWL_HE_6GHZ_CAP_MIN_MPDU_START) |
			       le16_encode_bits(
				       IEEE80211_VHT_MAX_AMPDU_1024K,
				       ESPWL_HE_6GHZ_CAP_MAX_AMPDU_LEN_EXP) |
			       le16_encode_bits(
				       IEEE80211_VHT_CAP_MAX_MPDU_LENGTH_11454,
				       ESPWL_HE_6GHZ_CAP_MAX_MPDU_LEN) |
			       ESPWL_HE_6GHZ_CAP_RX_ANTPAT_CONS |
			       ESPWL_HE_6GHZ_CAP_TX_ANTPAT_CONS;
			espwl_set_he_6ghz_capa(&iftype_data[idx], capa);
		}

		idx++;
	}

	sband->iftype_data = iftype_data;
	sband->n_iftype_data = idx;
}

static int espwl_core_set_supported_band(struct espwl *wpub)
{
	struct ieee80211_hw *hw = wpub->hw;
	struct ieee80211_supported_band *sband_2ghz = NULL, *sband_5ghz = NULL;
	struct ieee80211_supported_band *sband_6ghz = NULL;
	u32 size = sizeof(struct ieee80211_supported_band);
	u8 support_bands = wpub->hw_params.support_bands;

	if (support_bands & BIT(NL80211_BAND_2GHZ)) {
		sband_2ghz = kmemdup(&espwl_sband_2ghz, size, GFP_KERNEL);
		if (!sband_2ghz)
			goto err;
		espwl_init_ht_cap(wpub, &sband_2ghz->ht_cap);
		espwl_init_he_cap(wpub, NL80211_BAND_2GHZ, sband_2ghz);
		hw->wiphy->bands[NL80211_BAND_2GHZ] = sband_2ghz;
	}

	if (support_bands & BIT(NL80211_BAND_5GHZ)) {
		sband_5ghz = kmemdup(&espwl_sband_5ghz, size, GFP_KERNEL);
		if (!sband_5ghz)
			goto err;
		espwl_init_ht_cap(wpub, &sband_5ghz->ht_cap);
		espwl_init_vht_cap(wpub, &sband_5ghz->vht_cap);
		espwl_init_he_cap(wpub, NL80211_BAND_5GHZ, sband_5ghz);
		hw->wiphy->bands[NL80211_BAND_5GHZ] = sband_5ghz;
	}

	if (support_bands & BIT(NL80211_BAND_6GHZ)) {
		sband_6ghz = kmemdup(&espwl_sband_6ghz, size, GFP_KERNEL);
		if (!sband_6ghz)
			goto err;
		espwl_init_he_cap(wpub, NL80211_BAND_6GHZ, sband_6ghz);
		hw->wiphy->bands[NL80211_BAND_6GHZ] = sband_6ghz;
	}

	return 0;

err:
	hw->wiphy->bands[NL80211_BAND_2GHZ] = NULL;
	hw->wiphy->bands[NL80211_BAND_5GHZ] = NULL;
	hw->wiphy->bands[NL80211_BAND_6GHZ] = NULL;
	if (sband_2ghz)
		kfree(sband_2ghz->iftype_data);
	if (sband_5ghz)
		kfree(sband_5ghz->iftype_data);
	if (sband_6ghz)
		kfree(sband_6ghz->iftype_data);
	kfree(sband_2ghz);
	kfree(sband_5ghz);
	kfree(sband_6ghz);
	return -ENOMEM;
}

static void espwl_core_clr_supported_band(struct espwl *wpub)
{
	struct ieee80211_hw *hw = wpub->hw;

	if (hw->wiphy->bands[NL80211_BAND_2GHZ])
		kfree(hw->wiphy->bands[NL80211_BAND_2GHZ]->iftype_data);
	if (hw->wiphy->bands[NL80211_BAND_5GHZ])
		kfree(hw->wiphy->bands[NL80211_BAND_5GHZ]->iftype_data);
	if (hw->wiphy->bands[NL80211_BAND_6GHZ])
		kfree(hw->wiphy->bands[NL80211_BAND_6GHZ]->iftype_data);

	kfree(hw->wiphy->bands[NL80211_BAND_2GHZ]);
	kfree(hw->wiphy->bands[NL80211_BAND_5GHZ]);
	kfree(hw->wiphy->bands[NL80211_BAND_6GHZ]);
	hw->wiphy->bands[NL80211_BAND_2GHZ] = NULL;
	hw->wiphy->bands[NL80211_BAND_5GHZ] = NULL;
	hw->wiphy->bands[NL80211_BAND_6GHZ] = NULL;
}

/*
 * Clear NO_IR flag from 6GHz channels to allow AP mode
 * This is needed because regulatory database may mark 6GHz channels
 * as NO_IR (No Initiating Radiation) which prevents AP mode usage
 */
static void espwl_clear_6ghz_no_ir_flags(struct espwl *wpub)
{
	struct ieee80211_hw *hw = wpub->hw;
	struct ieee80211_supported_band *sband_6ghz;
	int i;

	if (!hw || !hw->wiphy || !hw->wiphy->bands[NL80211_BAND_6GHZ])
		return;

	sband_6ghz = hw->wiphy->bands[NL80211_BAND_6GHZ];

	/* Clear NO_IR flag from all 6GHz channels to enable AP mode */
	for (i = 0; i < sband_6ghz->n_channels; i++) {
		sband_6ghz->channels[i].flags &= ~IEEE80211_CHAN_NO_IR;
	}
}

static void espwl_reg_notifier(struct wiphy *wiphy,
			       struct regulatory_request *request)
{
	struct ieee80211_hw *hw = wiphy_to_ieee80211_hw(wiphy);
	struct espwl *wpub = hw->priv;

	/* Clear NO_IR flags immediately when regulatory updates */
	espwl_clear_6ghz_no_ir_flags(wpub);
}

int espwl_mac_register(struct espwl *wpub)
{
	struct ieee80211_hw *hw = wpub->hw;
	int ret;
	uint8_t bcast_mac[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
	static const u32 cipher_suites[] = {
		WLAN_CIPHER_SUITE_WEP40,	WLAN_CIPHER_SUITE_WEP104,
		WLAN_CIPHER_SUITE_TKIP,		WLAN_CIPHER_SUITE_CCMP,

		WLAN_CIPHER_SUITE_AES_CMAC,	WLAN_CIPHER_SUITE_BIP_CMAC_256,
		WLAN_CIPHER_SUITE_BIP_GMAC_128, WLAN_CIPHER_SUITE_BIP_GMAC_256,

		WLAN_CIPHER_SUITE_SMS4,		WLAN_CIPHER_SUITE_GCMP,
		WLAN_CIPHER_SUITE_GCMP_256,
	};

	//hw->channel_change_time = 420000; /* in us */
	hw->max_listen_interval = 10;

	ieee80211_hw_set(hw, SIGNAL_DBM);
	ieee80211_hw_set(hw, HAS_RATE_CONTROL);
	ieee80211_hw_set(hw, MFP_CAPABLE);
	ieee80211_hw_set(hw, SUPPORTS_PS);
	ieee80211_hw_set(hw, AMPDU_AGGREGATION);
	ieee80211_hw_set(hw, HOST_BROADCAST_PS_BUFFERING);
	/* Allow software crypto only for bip frames */
	ieee80211_hw_set(hw, SW_CRYPTO_CONTROL);
	ieee80211_hw_set(hw, SUPPORTS_AMSDU_IN_AMPDU);
	ieee80211_hw_set(hw, TX_AMSDU);
	ieee80211_hw_set(hw, SUPPORT_FAST_XMIT);
	ieee80211_hw_set(hw, SUPPORTS_MULTI_BSSID);
#if (LINUX_VERSION_CODE >= KERNEL_VERSION(6, 0, 0))
	ieee80211_hw_set(hw, SUPPORTS_DYNAMIC_PS);
#endif
	ieee80211_hw_set(hw, WANT_MONITOR_VIF);
	ieee80211_hw_set(hw, SPECTRUM_MGMT);

	hw->max_rx_aggregation_subframes = 0x40;
	hw->max_tx_aggregation_subframes = 0x40;

	hw->wiphy->cipher_suites = cipher_suites;
	hw->wiphy->n_cipher_suites = ARRAY_SIZE(cipher_suites);
	hw->wiphy->max_scan_ie_len = wpub->esp_sip->tx_blksz -
				     sizeof(struct sip_hdr) -
				     sizeof(struct sip_cmd_scan);

	wiphy_ext_feature_set(hw->wiphy, NL80211_EXT_FEATURE_DFS_OFFLOAD);
	/* Enable DFS support for AP mode on DFS channels */
	/* Note: hostapd detects radar support by checking for DFS channels
	 * (with IEEE80211_CHAN_RADAR flag) and DFS_OFFLOAD feature,
	 * not through a specific wiphy flag */
	/* ONLY station for now, support P2P soon... */
	hw->wiphy->interface_modes =
		BIT(NL80211_IFTYPE_P2P_GO) | BIT(NL80211_IFTYPE_P2P_CLIENT) |
		BIT(NL80211_IFTYPE_STATION) | BIT(NL80211_IFTYPE_AP) |
		BIT(NL80211_IFTYPE_MONITOR);

	hw->wiphy->max_scan_ssids = 2;
	//hw->wiphy->max_sched_scan_ssids = 16;
	//hw->wiphy->max_match_sets = 16;

	hw->wiphy->max_remain_on_channel_duration = 5000;

	/* Set interface combinations with DFS support */
	hw->wiphy->iface_combinations = espwl_iface_combinations;
	hw->wiphy->n_iface_combinations = ARRAY_SIZE(espwl_iface_combinations);

	atomic_set(&wpub->wl.off, 1);
	ret = espwl_core_set_supported_band(wpub);
	if (ret) {
		espwl_err(wpub, "failed to set supported band\n");
		return ret;
	}

	/* Register regulatory notifier to handle regulatory updates */
	hw->wiphy->reg_notifier = espwl_reg_notifier;
	/*no fragment*/
	hw->wiphy->frag_threshold = (u32)-1;

	/* handle AC queue in f/w */
	hw->queues = 4;
	hw->max_rates = 4;

	hw->radiotap_mcs_details |=
		IEEE80211_RADIOTAP_MCS_HAVE_FEC |
		IEEE80211_RADIOTAP_MCS_HAVE_STBC; //to do for verification
	hw->radiotap_vht_details |= IEEE80211_RADIOTAP_VHT_KNOWN_STBC |
				    IEEE80211_RADIOTAP_VHT_KNOWN_BEAMFORMED;

	hw->radiotap_timestamp.units_pos =
		IEEE80211_RADIOTAP_TIMESTAMP_UNIT_US |
		IEEE80211_RADIOTAP_TIMESTAMP_SPOS_PLCP_SIG_ACQ;
	/* this is the case for CCK frames, it's better (only 8) for OFDM */
	hw->radiotap_timestamp.accuracy =
		-1; // TODO: The accuracy N indicates that the timestamp may vary by ±N. A negative value means the exact accuracy is currently unknown

	hw->vif_data_size = sizeof(struct espwl_vif);
	hw->sta_data_size = sizeof(struct espwl_sta);

#ifdef CONFIG_PM
	// hw->wiphy->wowlan = &wowlan_stub;

	ret = espwl_wow_init(wpub);
	if (ret) {
		espwl_err(wpub, "failed to init wow: %d\n", ret);
		return ret;
	}
#endif

	/* Extract MAC address */
	if (!is_valid_ether_addr(wpub->mac_addr)) {
		eth_random_addr(wpub->mac_addr);
		espwl_warn(wpub, "invalid MAC address; choosing random %pM\n",
			   wpub->mac_addr);
	} else { //P2P_CONCURRENT
		u8 *wlan_addr;
		u8 *p2p_addr;
		int idx;
		wpub->hw->wiphy->addresses =
			(struct mac_address *)wpub->p2p_mac_addr;
		memcpy(&wpub->hw->wiphy->addresses[0], wpub->mac_addr,
		       ETH_ALEN);
		memcpy(&wpub->hw->wiphy->addresses[1], wpub->mac_addr,
		       ETH_ALEN);
		memcpy(&wpub->hw->wiphy->addresses[2], bcast_mac, ETH_ALEN);
		wlan_addr = (u8 *)&wpub->hw->wiphy->addresses[0];
		p2p_addr = (u8 *)&wpub->hw->wiphy->addresses[1];
		for (idx = 0; idx < 64; idx++) {
			p2p_addr[0] = wlan_addr[0] | 0x02;
			p2p_addr[0] ^= idx << 2;
			if (memcmp(p2p_addr, wlan_addr, ETH_ALEN) != 0)
				break;
		}
		wpub->hw->wiphy->n_addresses = 3;
	}

	SET_IEEE80211_PERM_ADDR(hw, wpub->mac_addr);

	ret = ieee80211_register_hw(hw);
	if (ret) {
		espwl_err(wpub, "failed to register ieee80211 hw\n");
		goto err_free_supported_band;
	}

	/* Clear NO_IR flags from 6GHz channels to enable AP mode */
	espwl_clear_6ghz_no_ir_flags(wpub);

	wiphy_dbg(wpub->hw->wiphy, "hwaddr %pM registered\n",
		  wpub->hw->wiphy->perm_addr);
	set_bit(ESPWL_FLAG_HW_REGISTERED, &wpub->wl.flags);

	return 0;

err_free_supported_band:
	espwl_core_clr_supported_band(wpub);
	SET_IEEE80211_DEV(wpub->hw, NULL);

	return ret;
}

void espwl_mac_unregister(struct espwl *wpub)
{
	struct ieee80211_hw *hw = wpub->hw;

	cancel_work_sync(&wpub->rc_txset_work);

	if (test_and_clear_bit(ESPWL_FLAG_HW_REGISTERED, &wpub->wl.flags)) {
		ieee80211_unregister_hw(hw);
	}

	//ieee80211_unregister_hw(hw);
	espwl_core_clr_supported_band(wpub);
}

/*
 * NAPI Mechanism NetDev
 */
void espwl_core_napi_enable(struct espwl *wpub)
{
	lockdep_assert_held(&wpub->conf_mutex);

	if (test_bit(ESPWL_FLAG_NAPI_ENABLED, &wpub->dev_flags))
		return;

	napi_enable(&wpub->napi);
	set_bit(ESPWL_FLAG_NAPI_ENABLED, &wpub->dev_flags);
}
EXPORT_SYMBOL(espwl_core_napi_enable);

void espwl_core_napi_sync_disable(struct espwl *wpub)
{
	lockdep_assert_held(&wpub->conf_mutex);

	if (!test_bit(ESPWL_FLAG_NAPI_ENABLED, &wpub->dev_flags))
		return;

	napi_synchronize(&wpub->napi);
	napi_disable(&wpub->napi);
	clear_bit(ESPWL_FLAG_NAPI_ENABLED, &wpub->dev_flags);
}
EXPORT_SYMBOL(espwl_core_napi_sync_disable);

static void espwl_core_register_work(struct work_struct *work)
{
	struct espwl *wpub = container_of(work, struct espwl, register_work);
	int status = 0;
	//u32 value;

	//status = espwl_run_firmware(wpub);
	if (status) {
		espwl_err(wpub, "could not run fw (%d)\n", status);
		goto err;
	}

	/* peer stats are enabled by default */
	set_bit(ESPWL_FLAG_PEER_STATS, &wpub->dev_flags);

	status = espwl_mac_register(wpub);
	if (status) {
		espwl_err(wpub, "could not register to mac80211 (%d)\n",
			  status);
		goto err;
	}

	status = espwl_debugfs_register(wpub);
	if (status) {
		espwl_err(wpub, "could not initialize debugfs\n");
		goto err_unregister_mac;
	}

	set_bit(ESPWL_FLAG_CORE_REGISTERED, &wpub->dev_flags);

	return;

err_unregister_mac:
	espwl_mac_unregister(wpub);
err:
	//TODO
	return;
}

static void espwl_tx_work(struct work_struct *work)
{
	struct espwl *wpub = container_of(work, struct espwl, tx_work);

	//rcu_read_lock();
	mutex_lock(&wpub->tx_mutex);
	espwl_sip_txq_process(wpub);
	mutex_unlock(&wpub->tx_mutex);
	//rcu_read_unlock();
}

static void espwl_hw_scan_timeout_report(struct work_struct *work)
{
	struct espwl *wpub =
		container_of(work, struct espwl, scan_timeout_work.work);
	bool aborted;

	espwl_dbg(wpub, ESPWL_DBG_MAC, "eagle hw scan done\n");

	if (test_and_clear_bit(ESPWL_FLAG_STOP_TXQ, &wpub->wl.flags)) {
		espwl_sip_trigger_txq_process(wpub->esp_sip);
	}
	/*check if normally complete or aborted like timeout/hw error */
	aborted = (wpub->wl.scan_req) ? true : false;

	if (aborted == true) {
		wpub->wl.scan_req = NULL;
	}
	ieee80211_scan_completed(wpub->hw, NULL);
}

int espwl_core_register(struct espwl *wpub)
{
	queue_work(wpub->espwl_wq, &wpub->register_work);

	return 0;
}
EXPORT_SYMBOL(espwl_core_register);

void espwl_core_unregister(struct espwl *wpub)
{
	cancel_work_sync(&wpub->register_work);

	if (!test_bit(ESPWL_FLAG_CORE_REGISTERED, &wpub->dev_flags))
		return;

	espwl_mac_unregister(wpub);
	espwl_debugfs_unregister(wpub);
}
EXPORT_SYMBOL(espwl_core_unregister);

struct espwl *espwl_core_create(size_t priv_size, struct device *dev,
				enum espwl_bus bus,
				const struct espwl_hif_ops *hif_ops,
				const struct espwl_trans_ops *trans_ops)
{
	struct espwl *wpub;
	int ret;
	int txcmd_size, txcmd_align;

	/* Create ieee80211 hw entry */
	wpub = espwl_mac_create(priv_size);
	if (!wpub) {
		return NULL;
	}

	wpub->dev = dev;
	wpub->trans_ops = trans_ops; /* transport ops */
	wpub->hif.ops = hif_ops; /* binding HIF */
	wpub->hif.bus = bus; /* bus type */

	/* alloc the command pool */
	txcmd_size = sizeof(struct espwl_tx_cmd);
	txcmd_align = 64;

	txcmd_size += sizeof(struct espwl_cmd_header);
	txcmd_size += 36; /* biggest possible 802.11 header */

	/* Ensure device TX cmd cannot reach/cross a page boundary */
	dev_info(dev, "alloc cmd pool: txcmd_size %d, txcmd_align %d\n",
		 txcmd_size, txcmd_align);
	//if (WARN_ON(txcmd_size >= txcmd_align))
	//	goto err_free_mac;

	snprintf(wpub->dev_cmd_pool_name, sizeof(wpub->dev_cmd_pool_name),
		 "espwl_cmd_pool:%s", dev_name(wpub->dev));
	wpub->dev_cmd_pool = kmem_cache_create(wpub->dev_cmd_pool_name,
					       txcmd_size, txcmd_align,
					       SLAB_HWCACHE_ALIGN, NULL);
	if (!wpub->dev_cmd_pool)
		goto err_free_mac;

	/* Init workqueue */
	skb_queue_head_init(&wpub->txq);
	skb_queue_head_init(&wpub->txdoneq);
	skb_queue_head_init(&wpub->rxq);

	spin_lock_init(&wpub->tx_ampdu_lock);
	spin_lock_init(&wpub->rx_ampdu_lock);
	spin_lock_init(&wpub->tx_lock);
	mutex_init(&wpub->tx_mutex);
	spin_lock_init(&wpub->rx_lock);

	INIT_WORK(&wpub->tx_work, espwl_tx_work);
	INIT_WORK(&wpub->rc_txset_work, espwl_rc_txset_work);

	wpub->own_wq_disable = true; //default ieee80211 wq
	wpub->espwl_wq = alloc_ordered_workqueue("espwl_wq", WQ_MEM_RECLAIM);
	//wpub->espwl_wq = create_singlethread_workqueue("espwl_wq");
	if (!wpub->espwl_wq)
		goto err_free_pool;

	wpub->master_ifidx = ESPWL_MAX_VIF;
	wpub->scan_permit_valid = false;
	INIT_DELAYED_WORK(&wpub->scan_timeout_work,
			  espwl_hw_scan_timeout_report);

	mutex_init(&wpub->conf_mutex);
	spin_lock_init(&wpub->data_lock);

	INIT_WORK(&wpub->register_work, espwl_core_register_work);
	//INIT_WORK(&wpub->restart_work, espwl_core_restart);

	SET_IEEE80211_DEV(wpub->hw, wpub->dev);

	ret = espwl_debug_create(wpub);
	if (ret)
		goto err_free_wq;

	return wpub;

err_free_wq:
	destroy_workqueue(wpub->espwl_wq);
err_free_pool:
	kmem_cache_destroy(wpub->dev_cmd_pool);
err_free_mac:
	espwl_mac_destroy(wpub);

	return NULL;
}
EXPORT_SYMBOL(espwl_core_create);

void espwl_core_destory(struct espwl *wpub)
{
	flush_workqueue(wpub->espwl_wq);
	destroy_workqueue(wpub->espwl_wq);
	mutex_destroy(&wpub->tx_mutex);
	kmem_cache_destroy(wpub->dev_cmd_pool);
	espwl_mac_destroy(wpub);
}
EXPORT_SYMBOL(espwl_core_destory);

#ifdef CONFIG_ESPWL_DEBUG
module_param_named(debug, espwl_modparams.debug_level, uint, 0644);
MODULE_PARM_DESC(
	debug,
	"verbose log bitmask (hex), e.g. 0xffffffff; default 0; same as debugfs debug_level");
#endif
module_param_named(bt_coex_active, espwl_modparams.bt_coex_active, bool, 0444);
MODULE_PARM_DESC(bt_coex_active, "enable wifi/bt co-exist (default: enable)");

module_param_named(no_txampdu, espwl_modparams.no_txampdu, int, 0444);
MODULE_PARM_DESC(no_txampdu, "Disable tx ampdu.");
module_param_named(no_rxampdu, espwl_modparams.no_rxampdu, int, 0444);
MODULE_PARM_DESC(no_rxampdu, "Disable rx ampdu.");

MODULE_AUTHOR("Espressif Systems (Shanghai) CO LTD");
MODULE_DESCRIPTION(DRV_DESCRIPTION);
MODULE_LICENSE("Dual BSD/GPL");
