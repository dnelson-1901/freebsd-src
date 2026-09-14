// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */

#include "sip.h"

#ifndef __PCI_STUB_LINUX_H__
#define __PCI_STUB_LINUX_H__

void espwl_sip_pci_state(struct espwl_sif_ctrl *sctrl);
int espwl_sip_pci_rx(struct espwl_sip *sip);
int espwl_sip_pci_rx_dma(struct espwl_sip *sip, u32 index, u32 nblks);

#endif // __PCI_STUB_LINUX_H__
