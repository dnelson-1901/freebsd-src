// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */
#include <linux/average.h>
#include <linux/bitfield.h>
#include <linux/firmware.h>
#include <linux/version.h>

#include "mac.h"
#include "debug.h"
#include "fw.h"
#include "hw.h"

/* shared module parameters */
struct espwl_mod_params espwl_modparams = {
	.bt_coex_active = true,
	.no_rxampdu = 0,
	.no_txampdu = 0,
#ifdef CONFIG_ESPWL_DEBUG
	.debug_level =
		0, /* set at runtime: modparam debug= or debugfs debug_level */
#endif
};
EXPORT_SYMBOL(espwl_modparams);

bool mod_support_no_txampdu(void)
{
	return espwl_modparams.no_txampdu;
}
EXPORT_SYMBOL(mod_support_no_txampdu);

bool mod_support_no_rxampdu(void)
{
	return espwl_modparams.no_rxampdu;
}
EXPORT_SYMBOL(mod_support_no_rxampdu);

void mod_support_no_txampdu_set(bool value)
{
	espwl_modparams.no_txampdu = value;
}
EXPORT_SYMBOL(mod_support_no_txampdu_set);

static const struct espwl_hw_params espwl_hw_params_list[] = {
    {
        .id = ESP32E22_HW_1_0_VERSION,
        .hwid = 0x0,
        .name = "esp32e22 hw1.0",
        .bus = ESPWL_BUS_PCI,
        .fw = {
            .file = ESP32E22_HW_FW_FILE,
        },
        .support_bands = BIT(NL80211_BAND_2GHZ) | BIT(NL80211_BAND_5GHZ) | BIT(NL80211_BAND_6GHZ),
        .support_bw160 = true,
        .support_bw160_bw80_plus_80 = false,
        .rf_path_num = 2,
        .tx_nss = 2,
        .rx_nss = 2,
    },
    {
        .id = ESP8689_HW_1_0_VERSION,
        .hwid = 0x1111,
        .name = "esp8689 hw1.0",
        .bus = ESPWL_BUS_SDIO,
        .fw = {
            .file = ESP8689_HW_FW_FILE,
        },
        .support_bands = BIT(NL80211_BAND_2GHZ),
    },
    {
        .id = ESP32T2_HW_1_0_VERSION,
        .name = "esp32t2 hw1.0",
        .bus = ESPWL_BUS_USB,
        .fw = {
            .file = ESP32T2_HW_FW_FILE,
        },
        .support_bands = BIT(NL80211_BAND_2GHZ),
    },
    {
        .id = ESP32T2_HW_1_0_VERSION,
        .name = "esp32t2 hw1.0",
        .hwid = 0x1015,
        .bus = ESPWL_BUS_SDIO,
        .fw = {
            .file = ESP32T2_HW_FW_FILE,
        },
        .support_bands = BIT(NL80211_BAND_2GHZ),
    }
};

int espwl_init_hw_params(struct espwl *wpub)
{
	const struct espwl_hw_params *hw_params;
	int i;

	for (i = 0; i < ARRAY_SIZE(espwl_hw_params_list); i++) {
		hw_params = &espwl_hw_params_list[i];
		if (wpub->hif.bus == ESPWL_BUS_SDIO) {
			if (hw_params->hwid == wpub->hwid)
				break;
		} else {
			if (hw_params->bus == wpub->hif.bus)
				break;
		}
	}

	if (i == ARRAY_SIZE(espwl_hw_params_list)) {
		espwl_err(wpub, "unsupported hardware device.\n");
		return -EINVAL;
	}

	wpub->hw_params = *hw_params;

	espwl_dbg(wpub, ESPWL_DBG_BOOT, "hardware name %s\n",
		  wpub->hw_params.name);
	return 0;
}
EXPORT_SYMBOL(espwl_init_hw_params);
