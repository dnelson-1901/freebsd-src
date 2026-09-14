// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */
#ifndef DRIVER_COMPAT_H
#define DRIVER_COMPAT_H

#include <net/cfg80211.h>
#include <net/mac80211.h>
#include <linux/netdevice.h>
#include <linux/skbuff.h>
#include <linux/nl80211.h>
#include <linux/types.h>
#include <linux/dma-mapping.h>
#include <linux/version.h>
#include <linux/timer.h>
#include <linux/hrtimer.h>
#include <linux/slab.h>

/* macro definition */

#ifndef MAX
#define MAX(x, y)                   \
	({                          \
		typeof(x) _x = (x); \
		typeof(y) _y = (y); \
		_x > _y ? _x : _y;  \
	})
#endif

#ifndef PCI_STD_NUM_BARS
#define PCI_STD_NUM_BARS 6
#endif

#ifndef IEEE80211_HE_MAC_CAP4_AMSDU_IN_AMPDU
#define IEEE80211_HE_MAC_CAP4_AMSDU_IN_AMPDU \
	IEEE80211_HE_MAC_CAP4_AMDSU_IN_AMPDU
#endif

#ifndef IEEE80211_HE_MAC_CAP3_MAX_AMPDU_LEN_EXP_EXT_1
#define IEEE80211_HE_MAC_CAP3_MAX_AMPDU_LEN_EXP_EXT_1 \
	IEEE80211_HE_MAC_CAP3_MAX_AMPDU_LEN_EXP_VHT_1
#endif

#ifndef IEEE80211_HE_PHY_CAP9_NOMINAL_PKT_PADDING_16US
#define IEEE80211_HE_PHY_CAP9_NOMINAL_PKT_PADDING_16US \
	IEEE80211_HE_PHY_CAP9_NOMIMAL_PKT_PADDING_16US
#endif

#ifndef IEEE80211_HE_MAC_CAP3_MAX_AMPDU_LEN_EXP_EXT_2
#define IEEE80211_HE_MAC_CAP3_MAX_AMPDU_LEN_EXP_EXT_2 \
	IEEE80211_HE_MAC_CAP3_MAX_AMPDU_LEN_EXP_VHT_2
#endif

#ifndef IEEE80211_HE_PHY_CAP3_RX_PARTIAL_BW_SU_IN_20MHZ_MU
#define IEEE80211_HE_PHY_CAP3_RX_PARTIAL_BW_SU_IN_20MHZ_MU \
	IEEE80211_HE_PHY_CAP3_RX_HE_MU_PPDU_FROM_NON_AP_STA
#endif

#ifndef IEEE80211_HE_PHY_CAP6_TRIG_SU_BEAMFORMING_FB
#define IEEE80211_HE_PHY_CAP6_TRIG_SU_BEAMFORMING_FB \
	IEEE80211_HE_PHY_CAP6_TRIG_MU_BEAMFORMER_FB
#endif

#ifndef IEEE80211_HE_PHY_CAP7_POWER_BOOST_FACTOR_SUPP
#define IEEE80211_HE_PHY_CAP7_POWER_BOOST_FACTOR_SUPP \
	IEEE80211_HE_PHY_CAP7_POWER_BOOST_FACTOR_AR
#endif

#if LINUX_VERSION_CODE < KERNEL_VERSION(5, 19, 0)
/* Linux 5.19.y and earlier: fields are directly in struct ieee80211_sta */
#define STA_HT_CAP(sta) ((sta)->ht_cap)
#define STA_VHT_CAP(sta) ((sta)->vht_cap)
#define STA_HE_CAP(sta) ((sta)->he_cap)
/* he_6ghz_capa may not exist */
/* Use a workaround: access through offsetof if field exists, otherwise use zero */
#define STA_HE_6GHZ_CAPA(sta)             \
	({                                \
		static const struct {     \
			__le16 capa;      \
		} __zero = { .capa = 0 }; \
		__zero;                   \
	})
#define STA_BANDWIDTH(sta) ((sta)->bandwidth)
#define STA_RX_NSS(sta) ((sta)->rx_nss)
#define STA_SUPP_RATES(sta) ((sta)->supp_rates)
#define STA_AGG(sta) ((sta))
/* chanctx_conf is in struct ieee80211_vif, not in bss_conf */
#define VIF_CHANCTX_CONF(vif) rcu_dereference((vif)->chanctx_conf)
#else
/* Linux 5.19+ : fields are in deflink sub-structure */
#define STA_HT_CAP(sta) ((sta)->deflink.ht_cap)
#define STA_VHT_CAP(sta) ((sta)->deflink.vht_cap)
#define STA_HE_CAP(sta) ((sta)->deflink.he_cap)
#define STA_HE_6GHZ_CAPA(sta) ((sta)->deflink.he_6ghz_capa)
#define STA_BANDWIDTH(sta) ((sta)->deflink.bandwidth)
#define STA_RX_NSS(sta) ((sta)->deflink.rx_nss)
#define STA_SUPP_RATES(sta) ((sta)->deflink.supp_rates)
#define STA_AGG(sta) (&(sta)->deflink.agg)
/* chanctx_conf is in struct ieee80211_bss_conf */
#define VIF_CHANCTX_CONF(vif) rcu_dereference((vif)->bss_conf.chanctx_conf)
#endif

#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 0, 0)
/* vif->cfg doesn't exist, use bss_conf instead */
#define VIF_CFG_ASSOC(vif) ((vif)->bss_conf.assoc)
#define VIF_CFG_AID(vif) ((vif)->bss_conf.aid)
#define VIF_CFG_PS(vif) ((vif)->bss_conf.ps)
#else
#define VIF_CFG_ASSOC(vif) ((vif)->cfg.assoc)
#define VIF_CFG_AID(vif) ((vif)->cfg.aid)
#define VIF_CFG_PS(vif) ((vif)->cfg.ps)
#endif

#if LINUX_VERSION_CODE > KERNEL_VERSION(5, 7, 0)
#define HE_OPER_PARAMS(info) (info->he_oper.params)
/* HE 6 GHz band capabilities */
#define ESPWL_HE_6GHZ_CAP_MIN_MPDU_START IEEE80211_HE_6GHZ_CAP_MIN_MPDU_START
#define ESPWL_HE_6GHZ_CAP_MAX_AMPDU_LEN_EXP \
	IEEE80211_HE_6GHZ_CAP_MAX_AMPDU_LEN_EXP
#define ESPWL_HE_6GHZ_CAP_MAX_MPDU_LEN IEEE80211_HE_6GHZ_CAP_MAX_MPDU_LEN
#define ESPWL_HE_6GHZ_CAP_SM_PS IEEE80211_HE_6GHZ_CAP_SM_PS
#define ESPWL_HE_6GHZ_CAP_RD_RESPONDER IEEE80211_HE_6GHZ_CAP_RD_RESPONDER
#define ESPWL_HE_6GHZ_CAP_RX_ANTPAT_CONS IEEE80211_HE_6GHZ_CAP_RX_ANTPAT_CONS
#define ESPWL_HE_6GHZ_CAP_TX_ANTPAT_CONS IEEE80211_HE_6GHZ_CAP_TX_ANTPAT_CONS
#else
#define HE_OPER_PARAMS(info) (info->he_operation.he_oper_params)
#define ESPWL_HE_6GHZ_CAP_MIN_MPDU_START 0
#define ESPWL_HE_6GHZ_CAP_MAX_AMPDU_LEN_EXP 0
#define ESPWL_HE_6GHZ_CAP_MAX_MPDU_LEN 0
#define ESPWL_HE_6GHZ_CAP_SM_PS 0
#define ESPWL_HE_6GHZ_CAP_RD_RESPONDER 0
#define ESPWL_HE_6GHZ_CAP_RX_ANTPAT_CONS 0
#define ESPWL_HE_6GHZ_CAP_TX_ANTPAT_CONS 0
#endif

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 1, 0)
#define ESPWL_GENL_RESV_OP(_x) .resv_start_op = (_x),
#else
#define ESPWL_GENL_RESV_OP(_x)
#endif

/* API changes */

void cfg80211_cac_event_compat(struct net_device *netdev,
			       const struct cfg80211_chan_def *chandef,
			       enum nl80211_radar_event event, gfp_t gfp,
			       unsigned int link_id);

struct sk_buff *ieee80211_beacon_get_compat(struct ieee80211_hw *hw,
					    struct ieee80211_vif *vif,
					    unsigned int link_id);

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 0, 0)
#define ESPWL_CHANGED_TYPE u64
#else
#define ESPWL_CHANGED_TYPE u32
#endif

void espwl_bss_info_changed_impl(struct ieee80211_hw *hw,
				 struct ieee80211_vif *vif,
				 struct ieee80211_bss_conf *info, u64 changed);
void espwl_ops_bss_info_changed(struct ieee80211_hw *hw,
				struct ieee80211_vif *vif,
				struct ieee80211_bss_conf *info,
				ESPWL_CHANGED_TYPE changed);

int espwl_conf_tx_impl(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
		       unsigned int link_id, u16 queue,
		       const struct ieee80211_tx_queue_params *params);
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 0, 0)
int espwl_ops_conf_tx(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
		      unsigned int link_id, u16 queue,
		      const struct ieee80211_tx_queue_params *params);
#else
int espwl_ops_conf_tx(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
		      u16 queue,
		      const struct ieee80211_tx_queue_params *params);
#endif

void espwl_ops_stop_impl(struct ieee80211_hw *hw, bool suspend);
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 11, 0)
void espwl_ops_stop(struct ieee80211_hw *hw, bool suspend);
#else
void espwl_ops_stop(struct ieee80211_hw *hw);
#endif

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 0, 0)
#define ESPWL_HAVE_TRIGGER
typedef struct ieee80211_trigger espwl_trigger_t;
#else
typedef struct {
	/* null or u8 dummy; */
} espwl_trigger_t;
#endif
bool ieee80211_is_trigger_compat(__le16 fc);
void wifi_parse_trigger_frame_compat(uint16_t aid, struct ieee80211_hdr *hdr,
				     void *mpdu_info);
void wifi_parse_trigger_frame(uint16_t aid, struct ieee80211_hdr *hdr,
			      void *mpdu_info);

void netif_napi_add_compat(struct net_device *dev, struct napi_struct *napi,
			   int (*poll)(struct napi_struct *, int));

void espwl_set_he_6ghz_capa(struct ieee80211_sband_iftype_data *data, u16 capa);

#if LINUX_VERSION_CODE < KERNEL_VERSION(5, 10, 0)
#ifndef dma_alloc_noncoherent
#define dma_alloc_noncoherent(dev, size, dma, dir, gfp) \
	dma_alloc_attrs(dev, size, dma, gfp, DMA_ATTR_NON_CONSISTENT)
#endif
#endif

#ifndef ieee80211_is_any_nullfunc
#define ieee80211_is_any_nullfunc(fc) \
	(ieee80211_is_nullfunc(fc) || ieee80211_is_qos_nullfunc(fc))
#endif

void ieee80211_tx_status_compat(struct ieee80211_hw *hw, struct sk_buff *skb);

/*
 * mac80211 ops signature compat: commit b74947b4f6ff
 * ("wifi: cfg80211/mac80211: Add support to get radio index") added an
 * `int radio_idx` parameter to .config / .set_rts_threshold. Mainline
 * v6.18; backported to rpi-linux 6.17.y.
 *
 * Drivers declare these ops using the macros below so the source has
 * a single form independent of the kernel version. The driver is
 * single-radio, so radio_idx is unused.
 */
/*
 * mac80211 ops: sta_rc_update renamed to link_sta_rc_update (v6.17+).
 * Pre-6.17: struct ieee80211_sta; 6.17+: struct ieee80211_link_sta.
 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 17, 0)
#define ESPWL_HAVE_LINK_STA_RC_UPDATE 1
#endif

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 17, 0)
#define ESPWL_OPS_CONFIG_ARGS \
	struct ieee80211_hw *hw, int radio_idx, u32 changed
#define ESPWL_OPS_SET_RTS_THRESHOLD_ARGS \
	struct ieee80211_hw *hw, int radio_idx, u32 value
#else
#define ESPWL_OPS_CONFIG_ARGS struct ieee80211_hw *hw, u32 changed
#define ESPWL_OPS_SET_RTS_THRESHOLD_ARGS struct ieee80211_hw *hw, u32 value
#endif

/*
 * timer / hrtimer API rename compat. Always call the modern names in
 * driver code; provide shims for older kernels:
 *   - del_timer_sync() was renamed to timer_delete_sync() in v6.2;
 *     the back-compat macro was finally removed in v6.17.
 *   - hrtimer_init() was removed in v6.16 in favour of hrtimer_setup(),
 *     which combines init + ->function assignment.
 */
#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 2, 0)
static inline int timer_delete_sync(struct timer_list *timer)
{
	return del_timer_sync(timer);
}
#endif

#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 15, 0)
static inline void
hrtimer_setup(struct hrtimer *timer,
	      enum hrtimer_restart (*function)(struct hrtimer *),
	      clockid_t clock_id, enum hrtimer_mode mode)
{
	hrtimer_init(timer, clock_id, mode);
	timer->function = function;
}
#endif

/*
 * dummy netdev allocator compat:
 *   < 6.10: only init_dummy_netdev() exists; we kzalloc a net_device
 *           and run init_dummy_netdev() on it. Free with kfree() (no
 *           registration was done).
 *   >= 6.10: alloc_netdev_dummy()/free_netdev() are the supported API
 *           (init_dummy_netdev() was removed in 6.13).
 */
#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 10, 0)
static inline struct net_device *espwl_alloc_dummy_netdev(void)
{
	struct net_device *dev = kzalloc(sizeof(*dev), GFP_KERNEL);

	if (dev)
		init_dummy_netdev(dev);
	return dev;
}
static inline void espwl_free_dummy_netdev(struct net_device *dev)
{
	kfree(dev);
}
#else
static inline struct net_device *espwl_alloc_dummy_netdev(void)
{
	return alloc_netdev_dummy(0);
}
static inline void espwl_free_dummy_netdev(struct net_device *dev)
{
	if (dev)
		free_netdev(dev);
}
#endif

#endif /* DRIVER_COMPAT_H */
