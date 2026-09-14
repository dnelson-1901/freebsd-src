// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/slab.h>
#include <linux/errno.h>
#include <linux/mutex.h>
#include <asm/uaccess.h>
#include <linux/usb.h>
#include <linux/list.h>
#include <linux/kthread.h>
#include <linux/platform_device.h>
#include <linux/string.h>
#include <linux/delay.h>
#include <linux/mm.h>
#include <linux/vmalloc.h>
#include <linux/wait.h>
#include "core.h"
#include "sip.h"

#ifndef __USB_OPS_LINUX_H__
#define __USB_OPS_LINUX_H__

#define MAX_VENDOR_REQ_CMD_SIZE 1024
#define MAX_USBCTRL_VENDORREQ_TIMES 5
#define MAX_USB_CONTROL_MSG_TIMEOUT 500 /* ms */

#define ESP_USB_VENQT_READ 0xC0
#define ESP_USB_VENQT_WRITE 0x40
#define ESP_USB_VENQT_CMD_REQ 0x05
#define ESP_USB_VENQT_CMD_IDX 0x00

#define USBLINK_CTRL_BUFFER_SIZE (4096)
#define USBLINK_RX_BUFFER_SIZE (8192)
#define USBLINK_TX_BUFFER_SIZE (8192)
#define USBLINK_RX_EP_SIZE (512) //MPS for HS

#define __ESP_RX_ORDER 3
#define __ESP_RX_URB_SIZE (PAGE_SIZE << __ESP_RX_ORDER)
#define __ESP_EP_OUT_MAX 4

#define N_RX_ENTRIES 16
struct espwl_usb_rx_queue {
	struct espwl_usb *dev;

	struct espwl_dma_buf_rx {
		struct urb *urb;
		struct page *p;
	} e[N_RX_ENTRIES];

	u32 start;
	u32 end;
	u32 entries;
	u32 pending;
};

#define N_TX_ENTRIES 64
struct espwl_usb_tx_queue {
	struct espwl_usb *dev;

	struct espwl_dma_buf_tx {
		struct urb *urb;
		struct sk_buff *skb;
	} e[N_TX_ENTRIES];

	u32 start;
	u32 end;
	u32 entries;
	u32 used;
	u32 fifo_seq;
};

enum usb_ep_in {
	EP_IN_PKT_RX,
	__EP_IN_MAX,
};

enum usb_ep_out {
	EP_OUT_PKT_TX,
	__EP_OUT_MAX,
};

/* Structure to hold all of usb device specific stuff */
struct espwl_usb {
	// usb device info
	struct usb_device *udev;
	struct usb_interface *interface;
	struct espwl *wpub; // uplayer obj
	struct mutex usb_req_mutex;

	struct espwl_share_mem *shmem;
	struct espwl_sif_ctrl *sifctrl;

	int is_alive;

	u8 *ctrl_buffer;
	u8 *rx_buffer; // data buffer used for the IN endpoint
	int rx_len;

	/* TX */
	spinlock_t tx_lock;
	struct tasklet_struct tx_tasklet;
	struct espwl_usb_tx_queue *tx_q;
	struct sk_buff_head tx_skb_done;

	/* RX */
	spinlock_t rx_lock;
	struct tasklet_struct rx_tasklet;
	struct espwl_usb_rx_queue rx_q;

	u8 out_eps[8];
	u8 in_eps[8];
	u16 out_max_packet;
	u16 in_max_packet;

	int usb_rx_pipe_status;
};

static inline struct espwl_usb *espwl_usb_priv(struct espwl *wpub)
{
	return (struct espwl_usb *)wpub->drv_priv;
}

static inline struct espwl *espwl_usb_get_espwl(struct espwl_usb *wpub_usb)
{
	return container_of((void *)wpub_usb, struct espwl, drv_priv);
}

typedef void (*_usb_tx_finished_cb)(struct urb *urb);
typedef void (*_usb_rx_finished_cb)(struct urb *urb);

#endif // __USB_OPS_LINUX_H__
