// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */
#ifndef __hw_h__
#define __hw_h__

enum espwl_bus {
	ESPWL_BUS_PCI,
	ESPWL_BUS_SDIO,
	ESPWL_BUS_USB,
};

#define ESPWL_RF_PATH_MAX 4
#define ESPWL_MAX_RX_AGG_NUM 64
#define ESPWL_MAX_TX_AGG_NUM 128
#define ESPWL_SCANOFLD_MAX_SSID 8
#define ESPWL_SCANOFLD_MAX_IE_LEN 512

struct espwl_hw_params {
	u32 id;
	u32 hwid;
	const char *name;
	enum espwl_bus bus;
	struct espwl_hw_params_fw {
		const char *file;
	} fw;

	u8 support_bands;
	bool support_bw160;
	bool support_bw160_bw80_plus_80;

	u8 rf_path_num;
	u8 tx_nss;
	u8 rx_nss;
};

enum espwl_sub_entity_idx {
	ESPWL_SUB_ENTITY_0 = 0,
	NUM_OF_ESPWL_SUB_ENTITY,
	ESPWL_SUB_ENTITY_IDLE = NUM_OF_ESPWL_SUB_ENTITY,
};

struct espwl_chanctx_cfg {
	enum espwl_sub_entity_idx idx;
};

bool mod_support_no_txampdu(void);
bool mod_support_no_rxampdu(void);
void mod_support_no_txampdu_set(bool value);

#endif /* __hw_h__ */
