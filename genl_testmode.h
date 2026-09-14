// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */
#ifndef __genl_testmode_h__
#define __genl_testmode_h__

#include "core.h"

// #define ESPWL_TM_DATA_MAX_LEN		    5000

/* Testmode Attributes */
enum espwl_tm_genl_attr {
	ESPWL_TM_GENL_ATTR_INVALID = 0,
	ESPWL_TM_GENL_ATTR_CMD,
	ESPWL_TM_GENL_ATTR_LEN,
	ESPWL_TM_GENL_ATTR_DATA,
	ESPWL_TM_GENL_ATTR_STR,

	ESPWL_TM_GENL_ATTR_LAST,
};

#define ESPWL_TM_GENL_ATTR_MAX (ESPWL_TM_GENL_ATTR_LAST - 1)

/* All espwl testmode interface commands specified in
 * ESPWL_TM_ATTR_CMD
 */
enum espwl_tm_genl_cmd {
	/* Returns the supported espwl testmode interface version in
	 * ESPWL_TM_ATTR_VERSION. Always guaranteed to work. User space
	 * uses this to verify it's using the correct version of the
	 * testmode interface
	 */
	ESPWL_TM_GENL_CMD_UNSPEC = 0,
	ESPWL_TM_GENL_CMD_GET_VERSION,
	ESPWL_TM_GENL_CMD_REG_READ,
	ESPWL_TM_GENL_CMD_REG_WRITE,
	ESPWL_TM_GENL_CMD_DEBUG,
	ESPWL_TM_GENL_CMD_GET_MCS_STATS,
	ESPWL_TM_GENL_CMD_CLEAR_MCS_STATS,
	ESPWL_TM_GENL_CMD_GET_TX_CREDITS,
	ESPWL_TM_GENL_CMD_WIFI,
};

enum espwl_tm_debug_cmd {
	DEBUG_CMD_UNSPEC = 0,
	DEBUG_CMD_HEX = 1,
	DEBUG_CMD_STRING,
	DEBUG_CMD_PRINT,
	DEBUG_CMD_BUF_CNT,
	DEBUG_CMD_PPDU_LOGGER,
	DEBUG_CMD_TRACE_MEM,
	DEBUG_CMD_TXRX_STATS,
	DEBUG_CMD_TX_FIX_RATE,
	DEBUG_CMD_PPDU_LOG,
	DEBUG_CMD_RX_LOG, /* deprecated */
	DEBUG_CMD_TXSET,
	DEBUG_CMD_TXPWR,
	DEBUG_CMD_CFO,
};

enum espwl_tm_wifi_cmd {
	WIFI_CMD_UNSPEC = 0,
	WIFI_CMD_TX_POWER = 1,
};

enum {
	ESPWL_TM_GENL_DEBUG_CMD_STATS_SET = 1,
	ESPWL_TM_GENL_DEBUG_CMD_STATS_GET = 2,
};
enum {
	ESPWL_TM_GENL_DEBUG_CMD_STATS_TX = 1,
	ESPWL_TM_GENL_DEBUG_CMD_STATS_RX = 2,
};
enum {
	ESPWL_TM_GENL_DEBUG_CMD_STATS_ON = 1,
	ESPWL_TM_GENL_DEBUG_CMD_STATS_OFF = 2,
	ESPWL_TM_GENL_DEBUG_CMD_STATS_CLEAR = 3,
};
struct espwl_genl_txrx_stats_cmd {
	uint32_t type : 8;
	uint32_t txrx : 8;
	uint32_t action : 8;
	uint32_t reserved : 8;
};

struct espwl_genl_cfo_cmd {
	uint16_t cnt;
	int16_t cap;
};
#ifdef CONFIG_ESPWL_GENETLINK_TESTMODE

int espwl_tm_genl_init(struct espwl *wpub);
void espwl_tm_genl_exit(void);
int espwl_tm_debug_evt_process(struct sip_evt_debug *debug_evt);
int espwl_tm_reg_evt_process(struct sip_evt_reg *reg_evt);

int espwl_tm_cmd_reply_event(char *reply_str);

// static inline void espwl_testmode_destroy(struct espwl *ar)
// {
// }

// static inline bool espwl_tm_event_wmi(struct espwl *ar, u32 cmd_id,
// 				       struct sk_buff *skb)
// {
// 	return false;
// }

// static inline int espwl_tm_cmd(struct ieee80211_hw *hw,
// 				struct ieee80211_vif *vif,
// 				void *data, int len)
// {
// 	return 0;
// }

#endif /* CONFIG_ESPWL_GENETLINK_TESTMODE */

#endif /* __genl_testmode_h__ */
