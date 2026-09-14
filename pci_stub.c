// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */

#include <linux/module.h>
#include <net/mac80211.h>
#include <linux/time.h>
#include <linux/pm.h>
#include <linux/pci.h>

#include "sip.h"
#include "pci.h"
#include "debug.h"
#ifdef CONFIG_ESPWL_GENETLINK_TESTMODE
#include "genl_testmode.h"
#endif

static u32 espwl_sip_pci_get_blksz(struct espwl_sif_ctrl *sctrl)
{
	return 1728;
}

void espwl_sip_pci_state(struct espwl_sif_ctrl *sctrl)
{
	if (sctrl->sip != NULL) {
		atomic_set(&sctrl->sip->state, SIP_BOOT);
	}
}

static int espwl_sip_pci_evt_process(struct espwl_sip *sip,
				     struct sip_hdr *shdr)
{
	struct espwl_sif_ctrl *sctrl = sip->sctrl;
	int state = atomic_read(&sip->state);

	switch (shdr->c_evtid) {
	case SIP_EVT_SLEEP:
		atomic_set(&sip->ps.state, ESPWL_PM_ON);
		espwl_dbg(sip->wpub, ESPWL_DBG_SIP_EVT, "sleep event\n");
		return 0;

	case SIP_EVT_TARGET_ON:
		if (state == SIP_PREPARE_BOOT || state == SIP_BOOT) {
			espwl_dbg(sip->wpub, ESPWL_DBG_SIP_EVT, "target on\n");
			atomic_set(&sip->state, SIP_SEND_INIT);
			struct sip_evt_target_on *target_on_evt =
				(struct sip_evt_target_on *)((uint8_t *)shdr +
							     SIP_CTRL_HDR_LEN);

			espwl_sip_set_tx_queue_resume_threshold(
				sip, target_on_evt->tx_desc_nums);
			uint32_t tx_buff_num = min(target_on_evt->tx_desc_nums,
						   PCIE_DMA_TXBUFF_BITS);
			pr_warn("Dynamic txbuff num in fw: %d, PCIE_DMA_TXBUFF_BITS: %ld, Init txbuff with num:%d\n",
				tx_buff_num, PCIE_DMA_TXBUFF_BITS, tx_buff_num);
			//sip->wpub->hif.ops->init_txbuff(sip, tx_buff_num);
			memcpy(sip->wifi_addr, target_on_evt->mac_addr,
			       ETH_ALEN);
			espwl_pci_init_txbuff(sip, tx_buff_num);
			espwl_dbg(sip->wpub, ESPWL_DBG_SIP_EVT,
				  "tx chip init\n");
			atomic_set(&sip->state, SIP_WAIT_BOOTUP);

			/* post the completion */
			if (sctrl->gl_target_on_cplx) {
				complete(sctrl->gl_target_on_cplx);
			}
		} else {
			pr_warn("%s: boot during wrong state %d\n", __func__,
				state);
		}
		return 0;

	case SIP_EVT_BOOTUP: {
		struct sip_evt_bootup *bootup_evt =
			(struct sip_evt_bootup *)((uint8_t *)shdr +
						  SIP_CTRL_HDR_LEN);

		kfree(sip->rawbuf);
		sip->rawbuf = NULL;

		espwl_dbg(sip->wpub, ESPWL_DBG_SIP_EVT, "%s: boot up\n",
			  __func__);
		espwl_sip_post_init(sip, bootup_evt);

		/* post the completion */
		if (sctrl->gl_bootup_cplx)
			complete(sctrl->gl_bootup_cplx);

		return 0;
	}

#ifdef CONFIG_ESPWL_GENETLINK_TESTMODE
	case SIP_EVT_DEBUG: {
		// struct sip_evt_debug *debug_evt = (struct sip_evt_debug *)((uint8_t *)shdr + SIP_CTRL_HDR_LEN);
		struct sip_evt_debug *debug_evt =
			(struct sip_evt_debug *)((uint8_t *)shdr +
						 SIP_CTRL_HDR_LEN);

		espwl_tm_debug_evt_process(debug_evt);

		if (sctrl->gl_tm_debug_cplx)
			complete(sctrl->gl_tm_debug_cplx);

		return 0;
	}
#endif

#ifdef CONFIG_ESPWL_HW_SCAN
	case SIP_EVT_HW_SCAN_DONE: {
		struct sip_evt_scan_report *scan_report =
			(struct sip_evt_scan_report *)((uint8_t *)shdr +
						       SIP_CTRL_HDR_LEN);
		struct cfg80211_scan_info info = {
			.aborted = (scan_report->aborted == 0) ? false : true,
		};
		espwl_info(sip->wpub, "scan done, aborted = %d\n",
			   info.aborted);
		ieee80211_scan_completed(sip->wpub->hw, &info);
		return 0;
	}
#endif

	default:
		return 0;
	}
}

int espwl_sip_pci_rx(struct espwl_sip *sip)
{
	struct espwl *wpub = sip->wpub;
	struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);
	struct espwl_sif_ctrl *sctrl = sip->sctrl;
	struct sip_hdr *shdr;
	u8 *rx_buf;
	u32 first_sz = LLDESC_RX_MBLK_SIZE;
	u32 rx_blksz = espwl_sip_pci_get_blksz(sctrl);

	struct sk_buff *first_skb =
		__dev_alloc_skb(roundup(first_sz, rx_blksz), GFP_ATOMIC);
	if (unlikely(!first_skb)) {
		return -ENOMEM;
	}

	rx_buf = skb_put(first_skb, first_sz);
	if (unlikely(!rx_buf)) {
		kfree_skb(first_skb);
		return -ENOMEM;
	}

	__fifo_get(&wpub_pci->rx_fifo, rx_buf, first_sz);

	shdr = (struct sip_hdr *)rx_buf;
	skb_trim(first_skb, shdr->len);

	if (SIP_HDR_IS_CTRL(shdr)) {
		espwl_sip_pci_evt_process(sip, shdr);
		kfree_skb(first_skb);
		return 0;
	}

	if (unlikely(atomic_read(&sip->state) == SIP_STOP)) {
		kfree_skb(first_skb);
		espwl_dbg(sip->wpub, ESPWL_DBG_SIP_EVT,
			  "%s: when sip stopped\n", __func__);
		return 0;
	}

	skb_queue_tail(&sip->rxq, first_skb);

	return 0;
}

int espwl_sip_pci_rx_dma(struct espwl_sip *sip, u32 index, u32 nblks)
{
	struct espwl *wpub = sip->wpub;
	struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);
	struct espwl_pci_dma_ring *rx_ring = &wpub_pci->rx_ring;
	struct espwl_pci_dma_buf *rx_dma_buf = &wpub_pci->rx_dma_buf;
	struct espwl_pci_dma_rx_desc *rx_desc;
	struct sk_buff *first_skb;
	u32 first_sz = 0;
	u32 length = 0;
	u32 cur_index;
	u8 *skb_buf;
	u8 *rx_buf;
	int n;

	first_sz = (LLDESC_RX_DMA_MBLK_SIZE * nblks);
	first_skb = __dev_alloc_skb(first_sz, GFP_ATOMIC);
	if (unlikely(!first_skb)) {
		return -ENOMEM;
	}

	skb_buf = skb_put(first_skb, first_sz);
	if (unlikely(!skb_buf)) {
		kfree_skb(first_skb);
		return -ENOMEM;
	}

	for (n = 0; n < nblks; n++) {
		cur_index = (index + n) % PCIE_RX_DESC_NUM;
		rx_desc = (struct espwl_pci_dma_rx_desc
				   *)(rx_ring->ring_head +
				      (sizeof(struct espwl_pci_dma_rx_desc) *
				       cur_index));

		rx_buf = (u8 *)(rx_dma_buf->vaddr +
				(cur_index * PCIE_RX_BUFF_SIZE));

		/* do cache invalidate for cpu */
		dma_sync_single_for_cpu(wpub_pci->dev,
					rx_dma_buf->paddr +
						(cur_index * PCIE_RX_BUFF_SIZE),
					rx_desc->buffer_len, DMA_FROM_DEVICE);
		memcpy(skb_buf + length, rx_buf, rx_desc->buffer_len);
		length += rx_desc->buffer_len;
	}

	skb_trim(first_skb, length);
	skb_queue_tail(&sip->rxq_dma, first_skb);

	return 0;
}
