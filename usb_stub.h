// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */

#include "sip.h"

#ifndef __USB_STUB_LINUX_H__
#define __USB_STUB_LINUX_H__

void espwl_sip_usb_state(struct espwl_sif_ctrl *sctrl);
int espwl_sip_usb_rx(struct espwl_sip *sip);

#endif // __USB_STUB_LINUX_H__
