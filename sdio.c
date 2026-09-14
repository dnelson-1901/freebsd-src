// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */
#include <linux/module.h>
#include <linux/mmc/card.h>
#include <linux/mmc/mmc.h>
#include <linux/mmc/host.h>
#include <linux/mmc/sdio_func.h>
#include <linux/mmc/sdio_ids.h>
#include <linux/mmc/sdio.h>
#include <linux/mmc/sd.h>
#include <linux/bitfield.h>

#include "debug.h"
#include "fw.h"
#include "core.h"
#include "sdio.h"
#include "sip.h"

int espwl_sdio_rx_indication(struct espwl *wpub, int budget)
{
	//TODO
	return 0;
}

static int espwl_sdio_napi_poll(struct napi_struct *ctx, int budget)
{
	struct espwl *wpub = container_of(ctx, struct espwl, napi);
	int done;

	done = espwl_sdio_rx_indication(wpub, budget);
	espwl_dbg(wpub, ESPWL_DBG_SDIO, "napi poll: done %d, budget %d\n", done,
		  budget);

	if (done < budget)
		napi_complete_done(ctx, done);

	return done;
}

#define MANUFACTURER_CODE 0x6666
static const struct sdio_device_id espwl_sdio_devices[] = {
	{ SDIO_DEVICE(MANUFACTURER_CODE, 0x1111) }, //ESP8689
	//{SDIO_DEVICE(MANUFACTURER_CODE, 0x3333)},
	//{SDIO_DEVICE(0x0092, 0x100d)}, //ESP32C6
	//{SDIO_DEVICE(0x0092, 0x200d)}, //ESP32C6
	{ SDIO_DEVICE(0x0092, 0x1015) }, //ESP32T2
	//{SDIO_DEVICE(0x0092, 0x2015)},
	{},
};
MODULE_DEVICE_TABLE(sdio, espwl_sdio_devices);

static inline u32 espwl_sdio_read32(struct espwl *wpub, u32 offset)
{
	//TODO
	return 0;
}

static inline void espwl_sdio_write32(struct espwl *wpub, u32 address,
				      u32 value)
{
	//TODO
}

static int espwl_sdio_enqueue_hcmd(struct espwl *wpub,
				   struct espwl_host_cmd *cmd)
{
	//TODO
	return 0;
}

static int espwl_sido_tx(struct espwl *wpub, struct sk_buff *skb,
			 struct espwl_device_tx_cmd *dev_cmd, int txq_id)
{
	//TODO
	return 0;
}

void espwl_sido_txq_reclaim(struct espwl *wpub, int txq_id, int ssn,
			    struct sk_buff_head *skbs)
{
	//TODO
}

static int espwl_sdio_sip_write_memory(struct espwl_sip *sip, u32 addr, u8 *buf,
				       u32 len)
{
	struct sip_cmd_write_memory *cmd;
	struct sip_hdr *chdr;
	u32 remains;
	u16 hdrs, bufsize;
	u32 loadaddr;
	u8 *src;
	int ret = 0;
	u32 *t = NULL;

	if (sip == NULL || sip->rawbuf == NULL) {
		ESSERT(sip != NULL);
		ESSERT(sip->rawbuf != NULL);
		return -EINVAL;
	}

	memset(sip->rawbuf, 0, SIP_BOOT_BUF_SIZE);

	chdr = (struct sip_hdr *)sip->rawbuf;
	SIP_HDR_SET_TYPE(chdr->fc[0], SIP_CTRL);
	chdr->c_cmdid = SIP_CMD_WRITE_MEMORY;

	remains = len;
	hdrs = sizeof(struct sip_hdr) + sizeof(struct sip_cmd_write_memory);

	while (remains) {
		src = &buf[len - remains];
		loadaddr = addr + (len - remains);

		if (remains < (SIP_BOOT_BUF_SIZE - hdrs)) {
			/* aligned with 4 bytes */
			bufsize = roundup(remains, 4);
			memset(sip->rawbuf + hdrs, 0, bufsize);
			remains = 0;
		} else {
			bufsize = SIP_BOOT_BUF_SIZE - hdrs;
			remains -= bufsize;
		}

		chdr->len = bufsize + hdrs;
		chdr->seq = sip->txseq++;
		cmd = (struct sip_cmd_write_memory *)(sip->rawbuf +
						      SIP_CTRL_HDR_LEN);
		cmd->len = bufsize;
		cmd->addr = loadaddr;
		if (sip)
			memcpy(sip->rawbuf + hdrs, src, bufsize);

		t = (u32 *)sip->rawbuf;

		//espwl_dbg(sip->wpub, ESPWL_DBG_SDIO, "%s t0: 0x%08x t1: 0x%08x t2:0x%08x loadaddr 0x%08x \n",
		//                                    __func__, t[0], t[1], t[2], loadaddr);

		ret = espwl_common_write(sip->sctrl, sip->rawbuf, chdr->len,
					 ESP_SIF_SYNC);
		if (ret) {
			espwl_err(sip->wpub, "%s send buffer failed\n",
				  __func__);
			return ret;
		}

		// 1ms is enough, in fact on dell-d430, need not delay at all.
		mdelay(1);
	}

	return ret;
}

static int espwl_sdio_load_section(struct espwl *wpub,
				   struct esp_img_blk *block)
{
	int ret = 0;
	struct espwl_sdio *wpub_sdio = espwl_sdio_priv(wpub);
	struct espwl_sif_ctrl *sctrl = wpub_sdio->sifctrl;

	ret = espwl_sdio_sip_write_memory(sctrl->sip, block->load_addr,
					  block->data, block->data_len);
	if (ret) {
		espwl_err(wpub, "failed to write fw, err %d\n", ret);
	}
	return ret;
}

static int espwl_sdio_sctrl_common_write(struct espwl_sip *sip, u8 *buf,
					 u32 len, int sync)
{
	int err = 0;

	/* still use lock bus instead of sif_lldesc_write_sync
     * since we want to protect several global variables assignments */
	espwl_sif_lock_bus(sip->sctrl);
	err = espwl_common_write(sip->sctrl, buf, len, sync);
	espwl_sif_unlock_bus(sip->sctrl);

	return err;
}

static void espwl_scrtrl_reclaim_tx_credits(struct espwl *wpub)
{
	struct espwl_sdio *wpub_sdio = espwl_sdio_priv(wpub);
	struct espwl_sif_ctrl *sctrl =
		(struct espwl_sif_ctrl *)wpub_sdio->sifctrl;
	struct slc_host_regs *regs = NULL;
	int retry_read = 20;
	int ret;

	espwl_sif_lock_bus(sctrl);

	regs = &(sctrl->slc_regs);

	if ((((atomic_read(&(sctrl->sip->tx_credits_fw)) & 0xfff) -
	      (atomic_read(&(sctrl->sip->tx_credits)) & 0xfff)) &
	     0xfff) < 128) {
		while (retry_read-- > 0) {
			ret = espwl_common_read_with_addr(
				sctrl, SLC0HOST_TOKEN_RDATA, (u8 *)regs,
				sizeof(struct slc_host_regs), ESP_SIF_NOSYNC);
			if (likely(ret == 0)) {
				ret = espwl_common_checksum_reg_read(sctrl,
								     regs);
				if (ret) {
					espwl_dbg(
						wpub, ESPWL_DBG_SDIO,
						"%s read reg check sum err, retry_read = %d\n",
						__func__, retry_read);
				} else {
					break;
				}
			} else {
				espwl_err(wpub,
					  "%s: read reg err, retry_read = %d\n",
					  __func__, retry_read);
				espwl_show_buf(wpub, ESPWL_DBG_SDIO,
					       "slc_host_regs", regs, 128);
				continue;
			}
		}

		if (retry_read > 0)
			atomic_set(&sctrl->sip->tx_credits_fw,
				   ((regs->slc0_token_rdata >> 16) & 0xfff));

		if (unlikely((((atomic_read(&(sctrl->sip->tx_credits_fw)) &
				0xfff) -
			       (atomic_read(&(sctrl->sip->tx_credits)) &
				0xfff)) &
			      0xfff) > 400)) {
			espwl_dbg(
				wpub, ESPWL_DBG_SDIO,
				"credits_debug credits err !! regs->intr_raw=0x%08x,regs->pkt_len=%d,HOSTSLC0_TOKEN1=%d. tx_credits_fw = %d, tx_credits = %d \n",
				regs->intr_raw, regs->pkt_len & 0xFFFFF,
				(regs->slc0_token_rdata >> 16) & 0xfff,
				atomic_read(&(sctrl->sip->tx_credits_fw)) &
					0xfff,
				atomic_read(&(sctrl->sip->tx_credits)) & 0xfff);
		}
	}

	espwl_sif_unlock_bus(sctrl);
}

static int espwl_sdio_run_fw_msg(struct espwl *wpub, u32 magic, u32 app_addr)
{
	int ret = 0;
	struct sip_cmd_bootup bootcmd;
	struct espwl_sdio *wpub_sdio = espwl_sdio_priv(wpub);
	struct espwl_sif_ctrl *sctrl = wpub_sdio->sifctrl;

	bootcmd.boot_addr = app_addr;
	bootcmd.discard_link = 1;

	ret = espwl_sip_send_cmd(sctrl->sip, SIP_CMD_BOOTUP,
				 sizeof(struct sip_cmd_bootup), &bootcmd);
	if (ret) {
		espwl_err(wpub, "failed to send run fw command\n");
		return ret;
	}

	return 0;
}

static const struct espwl_hif_ops espwl_sdio_hif_ops = {
	.read32 = espwl_sdio_read32,
	.write32 = espwl_sdio_write32,
	.common_write = espwl_sdio_sctrl_common_write,
};

static const struct espwl_trans_ops espwl_sido_trans_ops = {
	.send_cmd = espwl_sdio_enqueue_hcmd,
	.tx = espwl_sido_tx,
	.reclaim = espwl_sido_txq_reclaim,
	.load_fw_section = espwl_sdio_load_section,
	.start_fw = espwl_sdio_run_fw_msg,
	.send_sip_cmd = espwl_send_sip_cmd,
	.cmd_enqueue = espwl_sip_cmd_enqueue,
	.tx_pkt_enqueue = espwl_sip_tx_data_pkt_enqueue,
	.alloc_ctrl_skb = espwl_sip_alloc_ctrl_skbuf,
	.reclaim_tx_credits = espwl_scrtrl_reclaim_tx_credits,
};

static int espwl_sdio_probe(struct sdio_func *func,
			    const struct sdio_device_id *id)
{
	int ret = 0;
	struct espwl *wpub;
	struct espwl_sdio *wpub_sdio;

	wpub = espwl_core_create(sizeof(*wpub_sdio), &func->dev, ESPWL_BUS_SDIO,
				 &espwl_sdio_hif_ops, &espwl_sido_trans_ops);
	if (!wpub) {
		dev_err(&func->dev, "failed to allocate core\n");
		return -ENOMEM;
	}

	espwl_dbg(
		wpub, ESPWL_DBG_BOOT,
		"sdio_func_num: 0x%X, vendor id: 0x%X, dev id: 0x%X, block size: 0x%X/0x%X\n",
		func->num, func->vendor, func->device, func->max_blksize,
		func->cur_blksize);

	wpub_sdio = espwl_sdio_priv(wpub);
	wpub_sdio->func = func;
	wpub_sdio->wpub = wpub;

	/* Share Mem for BT&WIFI */
	wpub_sdio->shmem = (struct espwl_share_mem *)kzalloc(
		sizeof(struct espwl_share_mem), GFP_KERNEL);
	if (!wpub_sdio->shmem) {
		espwl_dbg(wpub, ESPWL_DBG_BOOT,
			  "espwl share mem create failed, func num %d\n",
			  func->num);
		ret = -ENOMEM;
		goto err_core_destroy;
	}

	/* init something about share mem */
	spin_lock_init(&wpub_sdio->shmem->lock);
	atomic_set(&wpub_sdio->shmem->ref, 0);
	wpub_sdio->shmem->boot_state = 0;
	wpub_sdio->shmem->download_flag = false;
	wpub_sdio->shmem->boot_state = BOOT_STATE_ALL_IDLE;
	wpub_sdio->shmem->sip = NULL;

	wpub->hwid = func->device;
	if (func->device == 0x1111 || func->device == 0x1015) { // wifi
		wpub_sdio->shmem->func_wifi = func;
	} else if (func->device == 0x3333) { // bt
		wpub_sdio->shmem->func_bt = func;
	}
	wpub_sdio->shmem->prev_sctrl = NULL;

	/* Init SIF Ctrl */
	if (likely(wpub_sdio->shmem)) {
		wpub_sdio->sifctrl =
			kzalloc(sizeof(struct espwl_sif_ctrl), GFP_KERNEL);
		if (!wpub_sdio->sifctrl) {
			ret = -ENOMEM;
			goto err_alloc_mem;
		}
		wpub_sdio->sifctrl->shmem = wpub_sdio->shmem;

		if (!wpub_sdio->sifctrl->sip) {
			wpub_sdio->shmem->sip = wpub_sdio->sifctrl->sip =
				espwl_sip_attach(wpub_sdio->sifctrl);
			if (likely(wpub_sdio->sifctrl->sip)) {
				espwl_dbg(wpub, ESPWL_DBG_BOOT,
					  "sip->rxseq = %d\n",
					  wpub_sdio->sifctrl->sip->rxseq);
			}
			if (!wpub_sdio->sifctrl->sip) {
				espwl_dbg(wpub, ESPWL_DBG_BOOT,
					  "sip alloc error, func %d\n",
					  func->num);
				ret = -ENOMEM;
				goto err_alloc_mem;
			}
			/* loop pointer for each other */
			wpub->esp_sip = wpub_sdio->sifctrl->sip;
			wpub_sdio->sifctrl->sip->wpub = wpub;
		}

		/* temp buffer reserved for un-dma-able request */
		wpub_sdio->sifctrl->dma_buffer =
			kzalloc(ESPWL_DMA_IBUFSZ, GFP_KERNEL);
		if (!wpub_sdio->sifctrl->dma_buffer) {
			espwl_err(wpub, "sifctrl alloc dma error\n");
			ret = -ENOMEM;
			goto err_alloc_mem;
		}

		if (wpub_sdio->shmem->prev_sctrl) {
			wpub_sdio->shmem->prev_sctrl->next = wpub_sdio->sifctrl;
			wpub_sdio->sifctrl->prev = wpub_sdio->shmem->prev_sctrl;
		} else {
			wpub_sdio->sifctrl->prev = NULL;
		}
		wpub_sdio->sifctrl->next = NULL;
		wpub_sdio->shmem->prev_sctrl = wpub_sdio->sifctrl;

		wpub_sdio->sifctrl->slc_blk_sz = SIF_SLC_BLOCK_SIZE;
		wpub_sdio->sifctrl->func = func;
		wpub_sdio->sifctrl->id = id;

		sdio_set_drvdata(func, wpub_sdio);

		wpub_sdio->sifctrl->off = true;
		/* give us some time to enable, in ms */
		func->enable_timeout = 100;

		ret = espwl_sdio_power_on(wpub_sdio->sifctrl);
		if (ret) {
			espwl_dbg(wpub, ESPWL_DBG_BOOT, "power_on err %d \n",
				  ret);
			goto err_alloc_mem;
		}

		if (func->num == FUNC_NUM_WIFI) {
			espwl_sif_lock_bus(wpub_sdio->sifctrl);

			if (boot_get_sdio_output() == 1) {
				//ret = sdio_readsb(func, val, 0x1f4, 4);
				//espwl_dbg(wpub, ESPWL_DBG_BOOT, "2222sdio_read 0x1f3 val = 0x%08x ret = %d\n", (int)(val[0]), ret);
				sdio_writeb(
					func, 0x08, SLCHOST_CONF + 3,
					&ret); //change sdio output to ascend
				espwl_dbg(wpub, ESPWL_DBG_BOOT,
					  "sdio_wirteb 0x1f3 ret = %d\n", ret);
				//ret = sdio_readsb(func, val, 0x1f4, 4);
				//esp_dbg(ESP_SHOW, "line %d 3333sdio_read 0x1f3 val = 0x%08x ret = %d\n", __LINE__, (int)(val[0]), ret);
			} else if (boot_get_sdio_output() == 0) {
				sdio_writeb(
					func, 0x1f, SLCHOST_CONF,
					&ret); //change sdio output to descend
				espwl_dbg(wpub, ESPWL_DBG_BOOT,
					  "sdio_wirteb 0x1f0 ret = %d\n", ret);
			}
			espwl_sif_unlock_bus(wpub_sdio->sifctrl);
		}

		espwl_sif_check_target_id(wpub_sdio->sifctrl);
		espwl_dbg(wpub, ESPWL_DBG_BOOT, "func->num %d\n", func->num);
		sdio_claim_host(func);

		ret = sdio_set_block_size(func, wpub_sdio->sifctrl->slc_blk_sz);
		if (ret) {
			espwl_err(wpub, "Set sdio block size %d failed: %d)\n",
				  wpub_sdio->sifctrl->slc_blk_sz, ret);
			sdio_release_host(func);
			goto err_alloc_mem;
		}

		sdio_release_host(func);
		/* fix clock for dongle */
		espwl_sif_set_clock(func, 20);

		if (wpub_sdio->shmem->download_flag == false) {
			/* download fw */
			wpub_sdio->shmem->download_flag = true;
			ret = espwl_sdio_init_for_fw(wpub, wpub_sdio->sifctrl);
			if (ret) {
				wpub_sdio->shmem->download_flag = false;
				espwl_err(
					wpub,
					"download fw image failed, func num %d\n",
					func->num);
				goto err_alloc_mem;
			} else {
				/* init fw is sync function, it will return until fw ok */
				wpub_sdio->shmem->download_flag = true;
			}
		}
	}

	if (func->num == FUNC_NUM_WIFI) {
		wpub_sdio->sifctrl->for_who = SCTRL_FOR_WIFI;
	} else if (func->num != FUNC_NUM_BT) {
		espwl_err(wpub, "unknown sdio func num %d\n", func->num);
		ret = -ENOTSUPP;
		goto err_alloc_mem;
	}

	ret = espwl_core_register(wpub);
	if (ret) {
		espwl_err(wpub, "failed to register driver core: %d\n", ret);
		goto err_free_wq;
	}

	return 0;

err_free_wq:
	destroy_workqueue(wpub->espwl_wq);
err_alloc_mem:
	if (wpub_sdio->sifctrl->dma_buffer)
		kfree(wpub_sdio->sifctrl->dma_buffer);
	if (wpub_sdio->sifctrl)
		kfree(wpub_sdio->sifctrl);
	if (wpub_sdio->shmem)
		kfree(wpub_sdio->shmem);
err_core_destroy:
	espwl_core_destory(wpub);

	return ret;
}

static void espwl_sdio_remove(struct sdio_func *func)
{
	struct espwl_sdio *wpub_sdio = sdio_get_drvdata(func);
	struct espwl *wpub = wpub_sdio->wpub;

	espwl_dbg(wpub, ESPWL_DBG_BOOT,
		  "sdio removed func %d vendor 0x%x device 0x%x\n", func->num,
		  func->vendor, func->device);

	if (wpub_sdio->sifctrl->dma_buffer)
		kfree(wpub_sdio->sifctrl->dma_buffer);
	if (wpub_sdio->sifctrl)
		kfree(wpub_sdio->sifctrl);
	if (wpub_sdio->shmem)
		kfree(wpub_sdio->shmem);

	destroy_workqueue(wpub->espwl_wq);
	espwl_core_unregister(wpub);
	//netif_napi_del(&wpub->napi);
	espwl_core_destory(wpub);
}

#ifdef CONFIG_PM_SLEEP
static int espwl_sdio_pm_suspend(struct device *device)
{
	struct sdio_func *func = dev_to_sdio_func(device);
	mmc_pm_flag_t pm_flag, pm_caps;
	int ret;

	if (!device_may_wakeup(device))
		return 0;

	pm_flag = MMC_PM_KEEP_POWER;

	ret = sdio_set_host_pm_flags(func, pm_flag);
	if (ret) {
		pm_caps = sdio_get_host_pm_caps(func);
		espwl_warn(
			"failed to set sdio host pm flags (0x%x, 0x%x): %d\n",
			pm_flag, pm_caps, ret);
		return ret;
	}

	return ret;
}

static int espwl_sdio_pm_resume(struct device *device)
{
	return 0;
}

static SIMPLE_DEV_PM_OPS(espwl_sdio_pm_ops, espwl_sdio_pm_suspend,
			 espwl_sdio_pm_resume);

#define ESPWL_SDIO_PM_OPS (&espwl_sdio_pm_ops)

#else
#define ESPWL_SDIO_PM_OPS NULL
#endif /* CONFIG_PM_SLEEP*/

static struct sdio_driver espwl_sdio_driver = {
    .name = "espwl_sdio",
    .id_table = espwl_sdio_devices,
    .probe = espwl_sdio_probe,
    .remove = espwl_sdio_remove,
    .drv = {
        .owner = THIS_MODULE,
        .pm = ESPWL_SDIO_PM_OPS,
    },
};

static int __init elpwl_sdio_init(void)
{
	int ret;

	pr_info(DRV_DESCRIPTION "\n");

	ret = sdio_register_driver(&espwl_sdio_driver);
	if (ret)
		pr_err("espwl sdio driver registration failed, ret=%d\n", ret);
	else
		pr_info("espwl sdio driver registration success.\n");

	return ret;
}
module_init(elpwl_sdio_init);

static void __exit espwl_sdio_exit(void)
{
	sdio_unregister_driver(&espwl_sdio_driver);
}
module_exit(espwl_sdio_exit);

MODULE_AUTHOR("Espressif Systems (Shanghai) CO LTD");
MODULE_DESCRIPTION("Espressif 802.11 Wireless driver for SDIO devices");
MODULE_LICENSE("Dual BSD/GPL");
