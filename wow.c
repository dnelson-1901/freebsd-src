// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */

#include "core.h"
#include "wow.h"

#define ESPWL_WOW_MIN_PATTERN_SIZE 1
#define ESPWL_WOW_MAX_PKT_OFFSET 128

static const struct wiphy_wowlan_support espwl_wowlan_support = {
	.flags = WIPHY_WOWLAN_DISCONNECT | WIPHY_WOWLAN_MAGIC_PKT |
		 WIPHY_WOWLAN_4WAY_HANDSHAKE,
	.pattern_min_len = ESPWL_WOW_MIN_PATTERN_SIZE,
	.pattern_max_len = ESPWL_WOW_MAX_PATTERN_SIZE,
	.max_pkt_offset = ESPWL_WOW_MAX_PKT_OFFSET,
	.n_patterns = ESPWL_WOW_MAX_NUM_PATTERNS,
};

int espwl_wow_init(struct espwl *wpub)
{
	struct ieee80211_hw *hw = wpub->hw;

	hw->wiphy->wowlan = &espwl_wowlan_support;

	device_set_wakeup_capable(
		wpub->dev,
		true); // tell the PM core that this device can wake up the system from suspend
	return 0;
}
