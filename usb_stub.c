// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */

#include <linux/module.h>
#include <net/mac80211.h>
#include <linux/time.h>
#include <linux/pm.h>

#include "sip.h"
#include "usb.h"
#include "debug.h"

static u32 espwl_sip_usb_get_blksz(struct espwl_sif_ctrl *sctrl)
{
	return 512;
}

void espwl_sip_usb_state(struct espwl_sif_ctrl *sctrl)
{
	if (sctrl->sip != NULL) {
		atomic_set(&sctrl->sip->state, SIP_BOOT);
	}
}

int espwl_sip_usb_rx(struct espwl_sip *sip)
{
	struct espwl *wpub = sip->wpub;
	struct espwl_usb *udev = espwl_usb_priv(wpub);
	struct espwl_sif_ctrl *sctrl = sip->sctrl;
	struct sip_hdr *shdr = NULL;
	int err = 0;
	struct sk_buff *first_skb = NULL;
	u8 *rx_buf = NULL;
	u32 rx_blksz;
	struct sk_buff *rx_skb = NULL;
	u32 first_sz;

	BUG_ON(!sip || !sip->sctrl || !sip->wpub);
	espwl_dbg(sip->wpub, ESPWL_DBG_SIP, "%s: enter\n", __func__);

	// usb recv data length
	first_sz = udev->rx_len;

	// round up to MPS(512)
	rx_blksz = espwl_sip_usb_get_blksz(sctrl);

	// alloc skb
	first_skb = __dev_alloc_skb(roundup(first_sz, rx_blksz), GFP_KERNEL);
	if (unlikely(!first_skb)) {
		espwl_err(sip->wpub,
			  "%s first no memory rx_buf ptr %p first_sz=%d\n",
			  __func__, rx_buf, first_sz);
		goto _err;
	}

	memset(first_skb->data, 0x0, 16);
	if (first_skb->len != 0) {
		espwl_err(sip->wpub, "skb len != 0\n");
	}

	rx_buf = skb_put(first_skb, first_sz);

	espwl_dbg(sip->wpub, ESPWL_DBG_SIP, "%s: rx_buf ptr %p, first_sz %d\n",
		  __func__, rx_buf, first_sz);

	memcpy(rx_buf, udev->rx_buffer, first_sz);

	shdr = (struct sip_hdr *)rx_buf;
	sip->to_host_seq++;

	if ((shdr->len & 3) != 0) {
		espwl_err(sip->wpub, "%s shdr->len[%d] error\n", __func__,
			  shdr->len);
		kfree_skb(first_skb);
		err = -EIO;
		goto _err;
	}

	rx_skb = first_skb;

	if (SIP_HDR_IS_CTRL(shdr)) {
		switch (shdr->c_evtid) {
		case SIP_EVT_SLEEP:
			atomic_set(&sip->ps.state, ESPWL_PM_ON);
			espwl_dbg(sip->wpub, ESPWL_DBG_SIP_EVT,
				  "sleep event\n");

			kfree_skb(rx_skb);
			return 0;
		case SIP_EVT_TARGET_ON: {
			struct sip_evt_target_on *target_on_evt =
				(struct sip_evt_target_on *)(rx_skb->data +
							     SIP_CTRL_HDR_LEN);

			espwl_sip_set_tx_queue_resume_threshold(
				sip, target_on_evt->tx_desc_nums);
			/* use rx work queue to send... */
			if (atomic_read(&sip->state) == SIP_PREPARE_BOOT ||
			    atomic_read(&sip->state) == SIP_BOOT) {
				espwl_dbg(sip->wpub, ESPWL_DBG_SIP_EVT,
					  "target on\n");
				atomic_set(&sip->state, SIP_SEND_INIT);

				espwl_dbg(sip->wpub, ESPWL_DBG_SIP_EVT,
					  "tx chip init\n");
				espwl_sip_send_chip_init(sip);
				atomic_set(&sip->state, SIP_WAIT_BOOTUP);
			} else {
				pr_err("%s boot during wrong state %d\n",
				       __func__, atomic_read(&sip->state));
			}
			kfree(rx_skb);
			return 0;
		}
		case SIP_EVT_BOOTUP: {
			struct sip_evt_bootup *bootup_evt =
				(struct sip_evt_bootup *)(rx_skb->data +
							  SIP_CTRL_HDR_LEN);
			if (sip->rawbuf)
				kfree(sip->rawbuf);

			espwl_dbg(sip->wpub, ESPWL_DBG_SIP_EVT, "%s: boot up\n",
				  __func__);

			espwl_sip_post_init(sip, bootup_evt);

			/* post the completion */
			if (sctrl->gl_bootup_cplx)
				complete(sctrl->gl_bootup_cplx);
			kfree(rx_skb);
			return 0;
		}
		default:
			break;
		}
	}

	if (atomic_read(&sip->state) == SIP_STOP) {
		kfree_skb(rx_skb);
		espwl_dbg(sip->wpub, ESPWL_DBG_SIP_EVT,
			  "%s: when sip stopped\n", __func__);
		return 0;
	}

	/* wake rx work queue */
	skb_queue_tail(&sip->rxq, rx_skb);
	queue_work(sip->wpub->espwl_wq, &sip->rx_process_work);

_err:
	return err;
}
