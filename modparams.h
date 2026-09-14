// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */
#ifndef __modparams_h__
#define __modparams_h__

extern struct espwl_mod_params espwl_modparams;

/**
 * struct espwl_mod_params
 *
 * Holds the module parameters
 *
 */
struct espwl_mod_params {
	bool bt_coex_active;
	int no_txampdu;
	int no_rxampdu;
#ifdef CONFIG_ESPWL_DEBUG
	u32 debug_level;
#endif
};

#endif /* #__modparams_h__ */
