// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */

#ifndef __SDIO_STUB_H__
#define __SDIO_STUB_H__

#define BOOT_WIFI_ONLY 1
#define BOOT_BT_ONLY 2
#define BOOT_WIFI_BT_INV 3
#define BOOT_WIFI_BT_UNI 4

/* S/W struct mapping to slc registers */
struct slc_host_regs {
	/* do NOT read token_rdata
         *
                u32 pf_data;
                u32 token_rdata;
        */
	u32 slc0_token_rdata;
	u32 slc0_host_pf;
	u32 slc1_host_pf;
	u32 intr_raw;
	u32 intr_raw1;
	u32 intr_status;
	u32 intr_status1;
	u32 pkt_len;
	u32 state_w0;
	u32 state_w1;
	u32 config_w0;
	u32 config_w1;
	u32 config_w2;
	u32 config_w3;
	u32 config_w4;
	u32 config_w5;
	u32 win_cmd;
	u32 config_w6;
	u32 config_w7;
	u32 pkt_len0;
	u32 pkt_len1;
	u32 pkt_len2;
	u32 config_w8;
	u32 config_w9;
	u32 config_w10;
	u32 config_w11;
	u32 config_w12;
	u32 config_w13;
	u32 config_w14;
	u32 config_w15;
	u32 check_sum0;
	u32 check_sum1;
};

#endif /* __SDIO_STUB_H__ */
