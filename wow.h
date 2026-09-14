// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */
#ifndef __wow_h__
#define __wow_h__

struct espwl;

/* 802.11 header + LLC (RFC1042) length used for WOWL pattern conversion */
#define ESPWL_WOW_HDR_LEN \
	(sizeof(struct ieee80211_hdr_3addr) + sizeof(struct rfc1042_hdr))
#define ESPWL_WOW_MAX_PATTERN_SIZE 148
#define ESPWL_WOW_MAX_NUM_PATTERNS 22

enum espwl_wow_wakeup_event {
	WOW_BMISS_EVENT = 0,
	WOW_DEAUTH_RECVD_EVENT,
	WOW_MAGIC_PKT_RECVD_EVENT,
	WOW_FOURWAY_HSHAKE_EVENT,
	WOW_DISASSOC_RECVD_EVENT,
	WOW_PATTERN_MATCH_EVENT,
	WOW_CSA_IE_EVENT,
	WOW_EVENT_MAX,
};

#ifdef CONFIG_PM

int espwl_wow_init(struct espwl *wpub);

#else

static inline int espwl_wow_init(struct espwl *wpub)
{
	return 0;
}

#endif /* CONFIG_PM */

#endif /* __wow_h__ */
