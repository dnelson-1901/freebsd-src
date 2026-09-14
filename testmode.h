// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */
#ifndef __testmode_h__
#define __testmode_h__

#include "core.h"

#define ESPWL_TESTMODE_VERSION_MAJOR 1
#define ESPWL_TESTMODE_VERSION_MINOR 0

#define ESPWL_TM_DATA_MAX_LEN 5000

/* Testmode Attributes */
enum espwl_tm_attr {
	ESPWL_TM_ATTR_INVALID = 0,
	ESPWL_TM_ATTR_CMD = 1,
	ESPWL_TM_ATTR_DATA = 2,
	ESPWL_TM_ATTR_WMI_CMDID = 3,
	ESPWL_TM_ATTR_VERSION_MAJOR = 4,
	ESPWL_TM_ATTR_VERSION_MINOR = 5,
	ESPWL_TM_ATTR_WMI_OP_VERSION = 6,

	/* keep last */
	ESPWL_TM_ATTR_LAST,
};

#define ESPWL_TM_ATTR_MAX (ESPWL_TM_ATTR_LAST - 1)

/* All espwl testmode interface commands specified in
 * ESPWL_TM_ATTR_CMD
 */
enum espwl_tm_cmd {
	/* Returns the supported espwl testmode interface version in
	 * ESPWL_TM_ATTR_VERSION. Always guaranteed to work. User space
	 * uses this to verify it's using the correct version of the
	 * testmode interface
	 */
	ESPWL_TM_CMD_GET_VERSION = 0,

	/* Boots the UT firmware, the netdev interface must be down at the
	 * time.
	 */
	ESPWL_TM_CMD_UTF_START = 1,

	/* Shuts down the UT firmware and puts the driver back into OFF
	 * state.
	 */
	ESPWL_TM_CMD_UTF_STOP = 2,

	/* The command used to transmit a WMI (Wireless Message Interface)
     * command to the firmware and
	 * the event to receive WMI events from the firmware. Without
	 * struct wmi_cmd_hdr header, only the WMI payload. Command id is
	 * provided with ESPWL_TM_ATTR_WMI_CMDID and payload in
	 * ESPWL_TM_ATTR_DATA.
	 */
	ESPWL_TM_CMD_WMI = 3,
};

#ifdef CONFIG_NL80211_TESTMODE

void espwl_testmode_destroy(struct espwl *ar);

bool espwl_tm_event_wmi(struct espwl *ar, u32 cmd_id, struct sk_buff *skb);
int espwl_tm_cmd(struct ieee80211_hw *hw, struct ieee80211_vif *vif, void *data,
		 int len);

#else

static inline void espwl_testmode_destroy(struct espwl *ar)
{
}

static inline bool espwl_tm_event_wmi(struct espwl *ar, u32 cmd_id,
				      struct sk_buff *skb)
{
	return false;
}

static inline int espwl_tm_cmd(struct ieee80211_hw *hw,
			       struct ieee80211_vif *vif, void *data, int len)
{
	return 0;
}

#endif

#endif /* __testmode_h__ */
