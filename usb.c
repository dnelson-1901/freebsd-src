// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */

#include <linux/kernel.h>
#include <linux/errno.h>
#include <linux/slab.h>
#include <linux/module.h>
#include <linux/kref.h>
#include <linux/uaccess.h>
#include <linux/usb.h>
#include <linux/mutex.h>
#include <linux/completion.h>

#include "usb.h"
#include "debug.h"
#include "sip.h"
#include "usb_stub.h"

/* Define these values to match your devices */
#define USB_WIFI_VENDOR_ID 0x303A
#define USB_WIFI_PRODUCT_ID 0x4020

/* table of devices that work with this driver */
static const struct usb_device_id espwl_usb_table[] = {
	{ USB_DEVICE(USB_WIFI_VENDOR_ID, USB_WIFI_PRODUCT_ID) },
	{} /* Terminating entry */
};
MODULE_DEVICE_TABLE(usb, espwl_usb_table);

static inline bool espwl_usb_urb_has_error(struct urb *urb)
{
	return urb->status && urb->status != -ENOENT &&
	       urb->status != -ECONNRESET && urb->status != -ESHUTDOWN;
}

static int espwl_usb_alloc_tx_queue(struct espwl_usb *dev,
				    struct espwl_usb_tx_queue *q)
{
	int i;

	q->dev = dev;
	q->entries = N_TX_ENTRIES;

	for (i = 0; i < N_TX_ENTRIES; i++) {
		q->e[i].urb = usb_alloc_urb(0, GFP_ATOMIC);
		if (!q->e[i].urb)
			return -ENOMEM;
	}

	return 0;
}

static int espwl_usb_alloc_tx(struct espwl_usb *dev)
{
	int i;

	dev->tx_q = devm_kcalloc(&dev->udev->dev, __ESP_EP_OUT_MAX,
				 sizeof(*dev->tx_q), GFP_KERNEL);
	if (!dev->tx_q)
		return -ENOMEM;

	for (i = 0; i < __ESP_EP_OUT_MAX; i++)
		if (espwl_usb_alloc_tx_queue(dev, &dev->tx_q[i]))
			return -ENOMEM;

	return 0;
}

static void espwl_usb_free_tx_queue(struct espwl_usb_tx_queue *q)
{
	int i;

	WARN_ON(q->used);

	for (i = 0; i < q->entries; i++) {
		usb_poison_urb(q->e[i].urb);
		usb_free_urb(q->e[i].urb);
	}
}

static void espwl_usb_free_tx(struct espwl_usb *dev)
{
	int i;

	for (i = 0; i < __ESP_EP_OUT_MAX; i++)
		espwl_usb_free_tx_queue(&dev->tx_q[i]);
}

static void _usb_dma_tx_finished(struct urb *urb)
{
	struct espwl_usb_tx_queue *q = urb->context;
	struct espwl_usb *dev = q->dev;
	struct espwl *wpub = dev->wpub;
	unsigned long flags;

	if (!dev->is_alive)
		return;

	switch (urb->status) {
	case -ECONNRESET:
	case -ESHUTDOWN:
	case -ENOENT:
	case -EPROTO:
		return;
	default:
		dev_err_ratelimited(&dev->udev->dev, "tx urb failed: %d\n",
				    urb->status);
		fallthrough;
	case 0:
		break;
	}

	spin_lock_irqsave(&dev->tx_lock, flags);
	if (WARN_ONCE(q->e[q->start].urb != urb, "TX urb mismatch"))
		goto out;

	//skb = q->e[q->start].skb;
	//q->e[q->start].skb = NULL;
	//trace_mt_tx_dma_done(dev, skb);

	//__skb_queue_tail(&dev->tx_skb_done, skb);
	//tasklet_schedule(&dev->tx_tasklet);

	if (q->used == q->entries - q->entries / 8) {
		//ieee80211_wake_queue(dev->hw, skb_get_queue_mapping(skb));
		ieee80211_queue_work(wpub->hw, &wpub->tx_work);
	}

	q->start = (q->start + 1) % q->entries;
	q->used--;
out:
	spin_unlock_irqrestore(&dev->tx_lock, flags);
}

static void espwl_usb_tx_tasklet(unsigned long data)
{
	//todo:
}

static int espwl_usb_dma_submit_tx(struct espwl_usb *dev,
				   _usb_tx_finished_cb cb, u8 *msg,
				   size_t transfer_size)
{
	struct usb_device *usb_dev = dev->udev;
	struct espwl *wpub = dev->wpub;
	unsigned snd_pipe =
		usb_sndbulkpipe(usb_dev, dev->out_eps[EP_OUT_PKT_TX]);
	struct espwl_dma_buf_tx *e;
	struct espwl_usb_tx_queue *q = &dev->tx_q[dev->out_eps[EP_OUT_PKT_TX]];
	unsigned long flags;
	int ret;

	if (!dev->is_alive)
		return 0;

	spin_lock_irqsave(&dev->tx_lock, flags);

	if (WARN_ON(q->entries <= q->used)) {
		ret = -ENOSPC;
		goto out;
	}

	e = &q->e[q->end];
	usb_fill_bulk_urb(e->urb, usb_dev, snd_pipe, msg, transfer_size, cb, q);
	e->urb->transfer_flags |= URB_ZERO_PACKET;
	ret = usb_submit_urb(e->urb, GFP_ATOMIC);
	if (ret)
		goto out;

	q->end = (q->end + 1) % q->entries;
	q->used++;

	if (q->used >= q->entries) {
		//ieee80211_stop_queue(dev->hw, skb_get_queue_mapping(skb));
		ieee80211_stop_queues(wpub->hw);
	}

out:
	spin_unlock_irqrestore(&dev->tx_lock, flags);

	return ret;
}

static struct espwl_dma_buf_rx *
espwl_usb_rx_get_pending_entry(struct espwl_usb *dev)
{
	struct espwl_usb_rx_queue *q = &dev->rx_q;
	struct espwl_dma_buf_rx *buf = NULL;
	unsigned long flags;

	spin_lock_irqsave(&dev->rx_lock, flags);

	if (!q->pending)
		goto out;

	buf = &q->e[q->start];
	q->pending--;
	q->start = (q->start + 1) % q->entries;

out:
	spin_unlock_irqrestore(&dev->rx_lock, flags);

	return buf;
}

static void _usb_dma_rx_finished(struct urb *urb)
{
	struct espwl_usb *dev = urb->context;
	struct espwl_usb_rx_queue *q = &dev->rx_q;
	unsigned long flags;

	spin_lock_irqsave(&dev->rx_lock, flags);

	if (espwl_usb_urb_has_error(urb))
		goto out;

#if 1
	// there is a bug that urb always mismatch, but it seems that does not matter.
	if (WARN_ONCE(q->e[q->end].urb != urb, "RX urb mismatch"))
		goto out;
#endif

	q->end = (q->end + 1) % q->entries;
	q->pending++;
	tasklet_schedule(&dev->rx_tasklet);

out:
	spin_unlock_irqrestore(&dev->rx_lock, flags);
}

static int espwl_usb_submit_rx_buf(struct espwl_usb *dev,
				   struct espwl_dma_buf_rx *e, gfp_t gfp)
{
	struct usb_device *usb_dev = dev->udev;
	u8 *buf = page_address(e->p);
	unsigned pipe;
	int ret;

	pipe = usb_rcvbulkpipe(usb_dev, dev->in_eps[EP_IN_PKT_RX]);

	usb_fill_bulk_urb(e->urb, usb_dev, pipe, buf, __ESP_RX_URB_SIZE,
			  _usb_dma_rx_finished, dev);
	ret = usb_submit_urb(e->urb, gfp);
	if (ret)
		dev_err(&usb_dev->dev, "Error: submit RX URB failed: %d\n",
			ret);

	return ret;
}

static void espwl_usb_rx_process_entry(struct espwl_usb *dev,
				       struct espwl_dma_buf_rx *e)
{
	u32 data_len = e->urb->actual_length;
	u8 *data = page_address(e->p);
	unsigned long flags;

	spin_lock_irqsave(&dev->rx_lock, flags);

	dev->rx_len = data_len;
	// todo: avoid memcpy
	if (data_len != 0) {
		memcpy(dev->rx_buffer, data, data_len);
		espwl_sip_usb_rx(dev->sifctrl->sip);
	}

	spin_unlock_irqrestore(&dev->rx_lock, flags);
}

static void espwl_usb_rx_tasklet(unsigned long data)
{
	struct espwl_usb *dev = (struct espwl_usb *)data;
	struct espwl_dma_buf_rx *e;

	while ((e = espwl_usb_rx_get_pending_entry(dev))) {
		if (e->urb->status)
			continue;

		espwl_usb_rx_process_entry(dev, e);
		espwl_usb_submit_rx_buf(dev, e, GFP_KERNEL);
	}
}

static int espwl_usb_submit_rx(struct espwl_usb *dev)
{
	int i, ret;

	for (i = 0; i < dev->rx_q.entries; i++) {
		ret = espwl_usb_submit_rx_buf(dev, &dev->rx_q.e[i], GFP_KERNEL);
		if (ret)
			return ret;
	}

	return 0;
}

static void espwl_usb_free_rx(struct espwl_usb *dev)
{
	int i;

	for (i = 0; i < dev->rx_q.entries; i++) {
		__free_pages(dev->rx_q.e[i].p, __ESP_RX_ORDER);
		usb_free_urb(dev->rx_q.e[i].urb);
	}
}

static int espwl_usb_alloc_rx(struct espwl_usb *dev)
{
	int i;

	memset(&dev->rx_q, 0, sizeof(dev->rx_q));
	dev->rx_q.dev = dev;
	dev->rx_q.entries = N_RX_ENTRIES;

	for (i = 0; i < N_RX_ENTRIES; i++) {
		dev->rx_q.e[i].urb = usb_alloc_urb(0, GFP_KERNEL);
		dev->rx_q.e[i].p = dev_alloc_pages(__ESP_RX_ORDER);

		if (!dev->rx_q.e[i].urb || !dev->rx_q.e[i].p)
			return -ENOMEM;
	}

	return 0;
}

static void espwl_usb_kill_rx(struct espwl_usb *dev)
{
	int i;
	unsigned long flags;

	spin_lock_irqsave(&dev->rx_lock, flags);

	for (i = 0; i < dev->rx_q.entries; i++) {
		int next = dev->rx_q.end;

		spin_unlock_irqrestore(&dev->rx_lock, flags);
		usb_poison_urb(dev->rx_q.e[next].urb);
		spin_lock_irqsave(&dev->rx_lock, flags);
	}

	spin_unlock_irqrestore(&dev->rx_lock, flags);
}

static void espwl_usb_dma_cleanup(struct espwl_usb *dev)
{
	espwl_usb_kill_rx(dev);

	tasklet_kill(&dev->rx_tasklet);

	espwl_usb_free_rx(dev);
	espwl_usb_free_tx(dev);

	tasklet_kill(&dev->tx_tasklet);
}

static inline int _usb_enter_critical_mutex(struct mutex *pmutex,
					    unsigned long *pirqL)
{
	int ret;

	ret = mutex_lock_interruptible(pmutex);
	return ret;
}

static inline void _usb_exit_critical_mutex(struct mutex *pmutex,
					    unsigned long *pirqL)
{
	mutex_unlock(pmutex);
}

static int espwl_usb_ctrl_vendorreq(struct espwl_usb *dev, u8 request,
				    u16 value, u16 index, void *pdata, u16 len,
				    u8 requesttype)
{
	struct usb_device *udev = dev->udev;
	unsigned int pipe;
	int status = 0;
	u8 reqtype;
	u8 *pIo_buf;
	int vendorreq_times = 0;

	if (len > MAX_VENDOR_REQ_CMD_SIZE) {
		//LOGE("buffer len error\n");
		return -1;
	}
	_usb_enter_critical_mutex(&dev->usb_req_mutex, NULL);
	pIo_buf = dev->ctrl_buffer;

	while (++vendorreq_times <= MAX_USBCTRL_VENDORREQ_TIMES) {
		memset(pIo_buf, 0, len);

		if (requesttype == 0x01) {
			pipe = usb_rcvctrlpipe(udev, 0); /* read_in */
			reqtype = ESP_USB_VENQT_READ;
		} else {
			pipe = usb_sndctrlpipe(udev, 0); /* write_out */
			reqtype = ESP_USB_VENQT_WRITE;
			memcpy(pIo_buf, pdata, len);
		}

		status = usb_control_msg(udev, pipe, request, reqtype, value,
					 index, pIo_buf, len,
					 MAX_USB_CONTROL_MSG_TIMEOUT);

		if (status == len) { /*  Success this control transfer. */
			if (requesttype == 0x01)
				memcpy(pdata, pIo_buf, len);
		} else { /*  error cases */
			if (status > 0) {
				if (requesttype == 0x01) {
					/*	For Control read transfer, we have to copy the read data from pIo_buf to pdata. */
					memcpy(pdata, pIo_buf, len);
				}
			}
		}

		if (status == len)
			break;
	}
	_usb_exit_critical_mutex(&dev->usb_req_mutex, NULL);
	return status;
}

static u8 espwl_usb_read8(struct espwl *wpub, u32 addr)
{
	struct espwl_usb *dev = espwl_usb_priv(wpub);

	u8 request;
	u8 requesttype;
	u16 wvalue;
	u16 index;
	u16 len;
	u8 data = 0;

	request = 0x04;
	requesttype = 0x01; /* read_in */
	index = 0; /* n/a */

	wvalue = (u16)(addr & 0x0000ffff);
	len = 1;

	espwl_usb_ctrl_vendorreq(dev, request, wvalue, index, &data, len,
				 requesttype);

	return data;
}

static u16 espwl_usb_read16(struct espwl *wpub, u32 addr)
{
	struct espwl_usb *dev = espwl_usb_priv(wpub);

	u8 request;
	u8 requesttype;
	u16 wvalue;
	u16 index;
	u16 len;
	__le32 data;

	request = 0x04;
	requesttype = 0x01; /* read_in */
	index = 0; /* n/a */
	wvalue = (u16)(addr & 0x0000ffff);
	len = 2;

	espwl_usb_ctrl_vendorreq(dev, request, wvalue, index, &data, len,
				 requesttype);

	return (u16)(le32_to_cpu(data) & 0xffff);
}

static u32 espwl_usb_read32(struct espwl *wpub, u32 addr)
{
	struct espwl_usb *dev = espwl_usb_priv(wpub);

	u8 request;
	u8 requesttype;
	u16 wvalue;
	u16 index;
	u16 len;
	__le32 data;

	request = 0x04;
	requesttype = 0x01; /* read_in */
	index = 0; /* n/a */

	wvalue = (u16)(addr & 0x0000ffff);
	len = 4;

	espwl_usb_ctrl_vendorreq(dev, request, wvalue, index, &data, len,
				 requesttype);

	return le32_to_cpu(data);
}

static void espwl_usb_write8(struct espwl *wpub, u32 addr, u8 val)
{
	struct espwl_usb *dev = espwl_usb_priv(wpub);

	u8 request;
	u8 requesttype;
	u16 wvalue;
	u16 index;
	u16 len;
	u8 data;

	request = 0x04;
	requesttype = 0x00; /* write_out */
	index = 0; /* n/a */
	wvalue = (u16)(addr & 0x0000ffff);
	len = 1;
	data = val;

	espwl_usb_ctrl_vendorreq(dev, request, wvalue, index, &data, len,
				 requesttype);
}

static void espwl_usb_write16(struct espwl *wpub, u32 addr, u16 val)
{
	struct espwl_usb *dev = espwl_usb_priv(wpub);

	u8 request;
	u8 requesttype;
	u16 wvalue;
	u16 index;
	u16 len;
	__le32 data;

	request = 0x04;
	requesttype = 0x00; /* write_out */
	index = 0; /* n/a */

	wvalue = (u16)(addr & 0x0000ffff);
	len = 2;

	data = cpu_to_le32(val & 0x0000ffff);

	espwl_usb_ctrl_vendorreq(dev, request, wvalue, index, &data, len,
				 requesttype);
}

static void espwl_usb_write32(struct espwl *wpub, u32 addr, u32 val)
{
	struct espwl_usb *dev = espwl_usb_priv(wpub);

	u8 request;
	u8 requesttype;
	u16 wvalue;
	u16 index;
	u16 len;
	__le32 data;

	request = 0x04;
	requesttype = 0x00; /* write_out */
	index = 0; /* n/a */

	wvalue = (u16)(addr & 0x0000ffff);
	len = 4;
	data = cpu_to_le32(val);

	espwl_usb_ctrl_vendorreq(dev, request, wvalue, index, &data, len,
				 requesttype);
}

static int espwl_usb_writeN(struct espwl *wpub, u32 addr, u8 *pdata, u32 length)
{
	struct espwl_usb *dev = espwl_usb_priv(wpub);

	u8 request;
	u8 requesttype;
	u16 wvalue;
	u16 index;
	u16 len;

	request = 0x05;
	requesttype = 0x00; /* write_out */
	index = 0; /* n/a */

	wvalue = (u16)(addr & 0x0000ffff);
	len = length;

	return espwl_usb_ctrl_vendorreq(dev, request, wvalue, index, pdata, len,
					requesttype);
}

static int espwl_usb_common_write(struct espwl_sip *sip, u8 *buf, u32 length,
				  int sync)
{
	int status;
	struct espwl *wpub = sip->wpub;
	struct espwl_usb *dev = espwl_usb_priv(wpub);

	status =
		espwl_usb_dma_submit_tx(dev, _usb_dma_tx_finished, buf, length);
	if (status < 0) {
		// TODO: upper_layer_stop_queue
	}
	return status;
}

static void espwl_usb_write_seg_addr(struct espwl *wpub, u32 load_addr)
{
	return espwl_usb_write32(wpub, 0x01, load_addr);
}

static void espwl_usb_write_seg_size(struct espwl *wpub, u32 load_size)
{
	return espwl_usb_write32(wpub, 0x02, load_size);
}

static void espwl_usb_write_entry(struct espwl *wpub, u32 entry_addr)
{
	return espwl_usb_write32(wpub, 0x03, entry_addr);
}

static int espwl_usb_write_seg_data(struct espwl *wpub, void *buffer, u32 size)
{
	int ret = 0;
	u32 pageNums, remainSize;
	u32 page, offset;
	u8 *bufferPtr = (u8 *)buffer;

#define MAX_PAGE_SIZE 1024 /*	@ page : 4K bytes */
	pageNums = size / MAX_PAGE_SIZE;
	remainSize = size % MAX_PAGE_SIZE;

	for (page = 0; page < pageNums; page++) {
		offset = page * MAX_PAGE_SIZE;
		ret = espwl_usb_writeN(wpub, page, bufferPtr + offset,
				       MAX_PAGE_SIZE);

		if (ret < 0)
			goto exit;
	}
	if (remainSize) {
		offset = pageNums * MAX_PAGE_SIZE;
		page = pageNums;
		ret = espwl_usb_writeN(wpub, page, bufferPtr + offset,
				       remainSize);

		if (ret < 0)
			goto exit;
	}
exit:
	return ret;
}

static int espwl_usb_load_section(struct espwl *wpub, struct esp_img_blk *block)
{
	int ret = 0;

	// tell the device the load_addr information
	espwl_usb_write_seg_addr(wpub, block->load_addr);
	// tell the device the load_size information
	espwl_usb_write_seg_size(wpub, block->data_len);
	// write the segment data to device
	ret = espwl_usb_write_seg_data(wpub, block->data, block->data_len);

	if (ret < 0) {
		espwl_err(wpub, "failed to write fw, err %d\n", ret);
		return -1;
	}

	return 0;
}

static int espwl_usb_run_fw_msg(struct espwl *wpub, u32 magic, u32 app_addr)
{
	struct espwl_usb *dev = espwl_usb_priv(wpub);
	(void)magic;
	(void)dev;

	espwl_usb_write_entry(wpub, app_addr);

	return 0;
}

static int espwl_usb_init_for_fw(struct espwl *wpub, struct espwl_usb *dev)
{
	int ret = 0;

	/* download image and trigger run cmd */
	ret = espwl_run_firmware(wpub);
	if (ret) {
		espwl_dbg(wpub, ESPWL_DBG_FW, "could not run fw success(%d)\n",
			  ret);
		return ret;
	}

	return ret;
}

static void espwl_usb_reclaim_tx_credits(struct espwl *wpub)
{
	struct espwl_usb *dev = espwl_usb_priv(wpub);
	struct espwl_sif_ctrl *sctrl = (struct espwl_sif_ctrl *)dev->sifctrl;
	struct espwl_usb_tx_queue *q = &dev->tx_q[dev->out_eps[EP_OUT_PKT_TX]];

	atomic_set(&(sctrl->sip->tx_credits), (q->entries - q->used));
}

static int espwl_usb_poll_bootup_evt(struct espwl_sif_ctrl *sifctrl)
{
	int ret = 0;

	BUG_ON(!sifctrl || !sifctrl->sip);

	espwl_dbg(sifctrl->sip->wpub, ESPWL_DBG_BOOT,
		  "polling boot up event... 5\n");

	if (sifctrl->gl_bootup_cplx) {
		ret = wait_for_completion_timeout(sifctrl->gl_bootup_cplx,
						  5 * HZ);
	}

	espwl_dbg(sifctrl->sip->wpub, ESPWL_DBG_BOOT,
		  "******time remain****** = [%d]\n", ret);
	if (ret <= 0) {
		espwl_err(sifctrl->sip->wpub, "boot up event timeout\n");
		return -ETIMEDOUT;
	}

	atomic_set(&sifctrl->sip->state, SIP_RUN);

	espwl_dbg(sifctrl->sip->wpub, ESPWL_DBG_BOOT, "target booted up\n");
	return ret;
}

static int espwl_usb_device_new(struct espwl *wpub)
{
	struct espwl_usb *dev = espwl_usb_priv(wpub);
	struct espwl_sif_ctrl *sctrl = wpub->esp_sip->sctrl;
	DECLARE_COMPLETION(poll_complete);

	/* init the mutex for usb interface */
	mutex_init(&dev->usb_req_mutex);
	spin_lock_init(&dev->tx_lock);

	espwl_usb_alloc_tx(dev);
	espwl_usb_alloc_rx(dev);

	tasklet_init(&dev->tx_tasklet, espwl_usb_tx_tasklet,
		     (unsigned long)dev);
	tasklet_init(&dev->rx_tasklet, espwl_usb_rx_tasklet,
		     (unsigned long)dev);

	/* start usb recv data */
	espwl_usb_submit_rx(dev);

	/* alloc memory for ctrl buffer */
	dev->ctrl_buffer = kzalloc(USBLINK_CTRL_BUFFER_SIZE, GFP_KERNEL);
	if (!dev->ctrl_buffer) {
		espwl_err(wpub, "failed to alloc ctrl buffer\n");
		goto error;
	}

	/* alloc memory for rx buffer */
	dev->rx_buffer = kzalloc(USBLINK_RX_BUFFER_SIZE, GFP_KERNEL);
	if (!dev->rx_buffer) {
		espwl_err(wpub, "failed to alloc rx buffer\n");
		goto error;
	}

	dev->is_alive = 1;

	/* completion for boot up event poll */
	sctrl->gl_bootup_cplx = &poll_complete;

	/* firmware download */
	if (espwl_usb_init_for_fw(wpub, dev)) {
		goto error;
	}

	/* waiting for chip boot up */
	msleep(500);
	espwl_sip_usb_state(dev->sifctrl);

	if (espwl_usb_poll_bootup_evt(sctrl)) {
		espwl_dbg(wpub, ESPWL_DBG_FW,
			  "espwl_usb_poll_bootup_evt err\n");
	}

	sctrl->gl_bootup_cplx = NULL;
	memcpy(wpub->mac_addr, wpub->esp_sip->wifi_addr, ETH_ALEN);

	return 0;

error:
	if (dev->ctrl_buffer)
		kfree(dev->ctrl_buffer);

	if (dev->rx_buffer)
		kfree(dev->rx_buffer);

	espwl_usb_dma_cleanup(dev);
	mutex_destroy(&dev->usb_req_mutex);

	return -ENOMEM;
}

static int espwl_usb_sip_init(struct espwl *wpub)
{
	int retval = 0;
	struct espwl_usb *wpub_usb = espwl_usb_priv(wpub);

	wpub_usb->shmem = (struct espwl_share_mem *)kzalloc(
		sizeof(struct espwl_share_mem), GFP_KERNEL);
	if (!wpub_usb->shmem) {
		espwl_dbg(wpub, ESPWL_DBG_BOOT,
			  "espwl share mem create failed\n");
		retval = -ENOMEM;
		goto err_alloc_mem;
	}

	/* init something about share mem */
	spin_lock_init(&wpub_usb->shmem->lock);
	atomic_set(&wpub_usb->shmem->ref, 0);
	wpub_usb->shmem->boot_state = 0;
	wpub_usb->shmem->download_flag = false;
	//wpub_usb->shmem->boot_state = BOOT_STATE_ALL_IDLE;
	wpub_usb->shmem->sip = NULL;
	wpub_usb->shmem->prev_sctrl = NULL;

	/* init sif ctrl */
	if (likely(wpub_usb->shmem)) {
		wpub_usb->sifctrl =
			kzalloc(sizeof(struct espwl_sif_ctrl), GFP_KERNEL);
		if (!wpub_usb->sifctrl) {
			retval = -ENOMEM;
			goto err_alloc_mem;
		}
		wpub_usb->sifctrl->shmem = wpub_usb->shmem;

		if (!wpub_usb->sifctrl->sip) {
			wpub_usb->shmem->sip = wpub_usb->sifctrl->sip =
				espwl_sip_attach(wpub_usb->sifctrl);
			if (likely(wpub_usb->sifctrl->sip)) {
				espwl_dbg(wpub, ESPWL_DBG_BOOT,
					  "sip->rxseq = %d\n",
					  wpub_usb->sifctrl->sip->rxseq);
			}
			if (!wpub_usb->sifctrl->sip) {
				espwl_dbg(wpub, ESPWL_DBG_BOOT,
					  "sip alloc error\n");
				retval = -ENOMEM;
				goto err_alloc_mem;
			}
			/* loop pointer for each other */
			wpub->esp_sip = wpub_usb->sifctrl->sip;
			wpub_usb->sifctrl->sip->wpub = wpub;
		}

		/* temp buffer reserved for un-dma-able request */
		wpub_usb->sifctrl->dma_buffer = kzalloc(2048, GFP_KERNEL);
		if (!wpub_usb->sifctrl->dma_buffer) {
			espwl_err(wpub, "sifctrl alloc dma error\n");
			retval = -ENOMEM;
			goto err_alloc_mem;
		}

		if (wpub_usb->shmem->prev_sctrl) {
			wpub_usb->shmem->prev_sctrl->next = wpub_usb->sifctrl;
			wpub_usb->sifctrl->prev = wpub_usb->shmem->prev_sctrl;
		} else {
			wpub_usb->sifctrl->prev = NULL;
		}
		wpub_usb->sifctrl->next = NULL;
		wpub_usb->shmem->prev_sctrl = wpub_usb->sifctrl;
		wpub_usb->sifctrl->slc_blk_sz = 512; //todo
		//wpub_usb->sifctrl->func = func;
		//wpub_usb->sifctrl->id = id;
		wpub_usb->sifctrl->off = true;
	}

	return 0;

err_alloc_mem:
	if (wpub_usb->sifctrl->dma_buffer)
		kfree(wpub_usb->sifctrl->dma_buffer);
	if (wpub_usb->sifctrl)
		kfree(wpub_usb->sifctrl);
	if (wpub_usb->shmem)
		kfree(wpub_usb->shmem);

	return retval;
}

static int espwl_usb_assign_pipes(struct usb_interface *interface,
				  struct espwl_usb *dev)
{
	struct usb_endpoint_descriptor *ep_desc;
	struct usb_host_interface *intf_desc = interface->cur_altsetting;
	unsigned i, ep_i = 0, ep_o = 0;

	BUILD_BUG_ON(sizeof(dev->in_eps) < __EP_IN_MAX);
	BUILD_BUG_ON(sizeof(dev->out_eps) < __EP_OUT_MAX);

	for (i = 0; i < intf_desc->desc.bNumEndpoints; i++) {
		ep_desc = &intf_desc->endpoint[i].desc;

		if (usb_endpoint_is_bulk_in(ep_desc) && ep_i++ < __EP_IN_MAX) {
			dev->in_eps[ep_i - 1] = usb_endpoint_num(ep_desc);
			dev->in_max_packet = usb_endpoint_maxp(ep_desc);
			/* Note: this is ignored by usb sub-system but vendor
			 *	 code does it. We can drop this at some point.
			 */
			dev->in_eps[ep_i - 1] |= USB_DIR_IN;
		} else if (usb_endpoint_is_bulk_out(ep_desc) &&
			   ep_o++ < __EP_OUT_MAX) {
			dev->out_eps[ep_o - 1] = usb_endpoint_num(ep_desc);
			dev->out_max_packet = usb_endpoint_maxp(ep_desc);
		}
	}

	if (ep_i != __EP_IN_MAX || ep_o != __EP_OUT_MAX) {
		dev_err(&interface->dev,
			"Error: wrong pipe number in:%d out:%d\n", ep_i, ep_o);
		return -EINVAL;
	}

	return 0;
}

static const struct espwl_hif_ops espwl_usb_hif_ops = {
	.read8 = espwl_usb_read8,
	.read16 = espwl_usb_read16,
	.read32 = espwl_usb_read32,
	.write8 = espwl_usb_write8,
	.write16 = espwl_usb_write16,
	.write32 = espwl_usb_write32,
	.common_write = espwl_usb_common_write,
};

static const struct espwl_trans_ops espwl_usb_trans_ops = {
	.send_cmd = NULL,
	.tx = NULL,
	.start_hw = NULL,
	.stop_hw = NULL,
	.load_fw_section = espwl_usb_load_section,
	.start_fw = espwl_usb_run_fw_msg,
	.send_sip_cmd = espwl_send_sip_cmd,
	.cmd_enqueue = espwl_sip_cmd_enqueue,
	.tx_pkt_enqueue = espwl_sip_tx_data_pkt_enqueue,
	.alloc_ctrl_skb = espwl_sip_alloc_ctrl_skbuf,
	.reclaim_tx_credits = espwl_usb_reclaim_tx_credits,
};

static int espwl_usb_probe(struct usb_interface *interface,
			   const struct usb_device_id *id)
{
	struct espwl *wpub;
	struct espwl_usb *wpub_usb;
	struct usb_device *udev = usb_get_dev(interface_to_usbdev(interface));
	int retval = -ENOMEM;

	wpub = espwl_core_create(sizeof(*wpub_usb), &udev->dev, ESPWL_BUS_USB,
				 &espwl_usb_hif_ops, &espwl_usb_trans_ops);
	if (!wpub) {
		return -ENOMEM;
	}

	/* set up the wpub_usb information */
	wpub_usb = espwl_usb_priv(wpub);
	wpub_usb->udev = udev;
	wpub_usb->interface = interface;
	wpub_usb->wpub = wpub;

	/* save our data pointer in this interface device */
	usb_set_intfdata(interface, wpub_usb);

	/* set up the endpoint information */
	retval = espwl_usb_assign_pipes(interface, wpub_usb);
	if (retval)
		goto err;

	/* init sip data */
	retval = espwl_usb_sip_init(wpub);
	if (retval)
		goto err;

	/* init usb tx and rx tasklet */
	retval = espwl_usb_device_new(wpub);
	if (retval)
		goto err;

	retval = espwl_core_register(wpub);
	if (retval)
		goto err_hw;

	return 0;

err_hw:
	espwl_usb_dma_cleanup(wpub_usb);
err:
	usb_set_intfdata(interface, NULL);
	usb_put_dev(interface_to_usbdev(interface));
	espwl_core_destory(wpub);

	return retval;
}

static void espwl_usb_disconnect(struct usb_interface *interface)
{
	struct espwl_usb *wpub_usb = usb_get_intfdata(interface);
	struct espwl *wpub = wpub_usb->wpub;
	int po = 0;

	espwl_dbg(wpub, ESPWL_DBG_BOOT, "usb removed interface\n");

	wpub_usb->is_alive = 0;

	/* waiting for some transfer done */
	msleep(1000);

	if (wpub_usb->sifctrl->dma_buffer)
		kfree(wpub_usb->sifctrl->dma_buffer);

	//espwl_sip_free_init_ctrl_buf(wpub_usb->sifctrl->sip);

	if (wpub_usb->sifctrl->sip->tx_aggr_buf) {
		po = get_order(SIP_TX_AGGR_BUF_SIZE);
		free_pages((unsigned long)wpub_usb->sifctrl->sip->tx_aggr_buf,
			   po);
	}

	if (wpub_usb->sifctrl->sip)
		kfree(wpub_usb->sifctrl->sip);

	if (wpub_usb->sifctrl)
		kfree(wpub_usb->sifctrl);

	if (wpub_usb->shmem)
		kfree(wpub_usb->shmem);

	espwl_core_unregister(wpub);
	espwl_core_destory(wpub);

	if (wpub_usb->ctrl_buffer)
		kfree(wpub_usb->ctrl_buffer);

	if (wpub_usb->rx_buffer)
		kfree(wpub_usb->rx_buffer);

	espwl_usb_dma_cleanup(wpub_usb);
	mutex_destroy(&wpub_usb->usb_req_mutex);

	//on_del_usb_device(dev);

	usb_set_intfdata(interface, NULL);
	wpub_usb->interface = NULL;
}

static int espwl_usb_suspend(struct usb_interface *intf, pm_message_t message)
{
	return 0;
}

static int espwl_usb_resume(struct usb_interface *intf)
{
	return 0;
}

static struct usb_driver espwl_usb_driver = {
	.name = "espwl_usb",
	.id_table = espwl_usb_table,
	.probe = espwl_usb_probe,
	.disconnect = espwl_usb_disconnect,
	.suspend = espwl_usb_suspend,
	.resume = espwl_usb_resume,
	.supports_autosuspend = 1,
};

module_usb_driver(espwl_usb_driver);

MODULE_AUTHOR("Espressif Systems (Shanghai) CO LTD");
MODULE_DESCRIPTION("Espressif 802.11ax Wireless driver for USB devices");
MODULE_LICENSE("Dual BSD/GPL");
