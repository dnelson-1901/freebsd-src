// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */

/*
 *   sdio serial i/f driver
 *    - sdio device control routines
 *    - sync/async DMA/PIO read/write
 *
 */

#include <linux/mmc/card.h>
#include <linux/mmc/mmc.h>
#include <linux/mmc/core.h>
#include <linux/mmc/host.h>
#include <linux/mmc/sdio_func.h>
#include <linux/mmc/sdio_ids.h>
#include <linux/mmc/sdio.h>
#include <linux/mmc/sd.h>
#include <linux/module.h>
#include <net/mac80211.h>
#include <linux/time.h>
#include <linux/pm.h>

#include "sdio.h"
#include "debug.h"

void espwl_sif_lock_bus(struct espwl_sif_ctrl *sctrl)
{
	if (sctrl == NULL)
		return;

	sdio_claim_host(sctrl->func);
}

void espwl_sif_unlock_bus(struct espwl_sif_ctrl *sctrl)
{
	if (sctrl == NULL)
		return;

	sdio_release_host(sctrl->func);
}

static inline bool bad_buf(u8 *buf)
{
	return ((unsigned long)buf & 0x3) || !virt_addr_valid(buf);
}

static u8 espwl_sdio_io_readb(struct espwl_sif_ctrl *sctrl, int addr, int *res)
{
	struct sdio_func *func = NULL;

	if (sctrl == NULL)
		return -EINVAL;

	func = sctrl->func;

	if (func->num == 0)
		return sdio_f0_readb(func, addr, res);
	else
		return sdio_readb(func, addr, res);
}

static void espwl_sdio_io_writeb(struct espwl_sif_ctrl *sctrl, u8 value,
				 int addr, int *res)
{
	struct sdio_func *func = NULL;

	func = sctrl->func;

	if (func->num == 0)
		sdio_f0_writeb(func, value, addr, res);
	else
		sdio_writeb(func, value, addr, res);

	//platform_check_r1_ready(sctrl);
}

static int espwl_sif_io_raw(struct espwl_sif_ctrl *sctrl, u32 addr, u8 *buf,
			    u32 len, u32 flag)
{
	int err = 0;
	u8 *ibuf = NULL;
	bool need_ibuf = false;
	struct sdio_func *func = NULL;

	if (sctrl == NULL || buf == NULL) {
		ESSERT(0);
		err = -EINVAL;
		goto _exit;
	}

	func = sctrl->func;
	if (func == NULL) {
		ESSERT(0);
		err = -EINVAL;
		goto _exit;
	}

	if (bad_buf(buf)) {
		pr_err("%s dst 0x%08x, len %d badbuf\n", __func__, addr, len);
		need_ibuf = true;
		ibuf = sctrl->dma_buffer;
	} else {
		ibuf = buf;
	}

	if (flag & SIF_BLOCK_BASIS) {
		/* round up for block data transaction */
	}

	if (flag & SIF_TO_DEVICE) {
		if (need_ibuf)
			memcpy(ibuf, buf, len);

		if (flag & SIF_FIXED_ADDR)
			err = sdio_writesb(func, addr, ibuf, len);
		else if (flag & SIF_INC_ADDR) {
			err = sdio_memcpy_toio(func, addr, ibuf, len);
		}
		//platform_check_r1_ready(sctrl);
	} else if (flag & SIF_FROM_DEVICE) {
		//pr_info("%s from addr 0x%08x, len %d \n", __func__, addr, len);
		if (flag & SIF_FIXED_ADDR)
			err = sdio_readsb(func, ibuf, addr, len);
		else if (flag & SIF_INC_ADDR) {
			err = sdio_memcpy_fromio(func, ibuf, addr, len);
		}
		if (!err && need_ibuf)
			memcpy(buf, ibuf, len);
	}

_exit:
	return err;
}

static int espwl_sif_io_sync(struct espwl_sif_ctrl *sctrl, u32 addr, u8 *buf,
			     u32 len, u32 flag)
{
	int err = 0;
	u8 *ibuf = NULL;
	bool need_ibuf = false;
	struct sdio_func *func = NULL;

	if (sctrl == NULL || buf == NULL) {
		ESSERT(0);
		err = -EINVAL;
		goto _exit;
	}

	func = sctrl->func;
	if (func == NULL) {
		ESSERT(0);
		err = -EINVAL;
		goto _exit;
	}

	if (bad_buf(buf)) {
		pr_err("%s dst 0x%08x, len %d badbuf\n", __func__, addr, len);
		need_ibuf = true;
		ibuf = sctrl->dma_buffer;
	} else {
		ibuf = buf;
	}

	if (flag & SIF_BLOCK_BASIS) {
		/* round up for block data transaction */
	}

	if (flag & SIF_TO_DEVICE) {
		//pr_info("%s to addr 0x%08x, len %d \n", __func__, addr, len);
		if (need_ibuf)
			memcpy(ibuf, buf, len);

		sdio_claim_host(func);

		if (flag & SIF_FIXED_ADDR)
			err = sdio_writesb(func, addr, ibuf, len);
		else if (flag & SIF_INC_ADDR) {
			err = sdio_memcpy_toio(func, addr, ibuf, len);
		}
		//platform_check_r1_ready(sctrl);
		sdio_release_host(func);
	} else if (flag & SIF_FROM_DEVICE) {
		pr_info("%s from addr 0x%08x, len %d \n", __func__, addr, len);
		sdio_claim_host(func);

		if (flag & SIF_FIXED_ADDR)
			err = sdio_readsb(func, ibuf, addr, len);
		else if (flag & SIF_INC_ADDR) {
			err = sdio_memcpy_fromio(func, ibuf, addr, len);
		}

		sdio_release_host(func);

		if (!err && need_ibuf)
			memcpy(buf, ibuf, len);
	}

_exit:
	return err;
}

static int espwl_sif_lldesc_read_sync(struct espwl_sif_ctrl *sctrl, u8 *buf,
				      u32 len)
{
	u32 read_len;

	if (sctrl == NULL || buf == NULL) {
		ESSERT(0);
		return -EINVAL;
	}

	switch (sctrl->target_id) {
	case 0x100:
		read_len = len;
		break;
	case 0x600:
		read_len = roundup(len, sctrl->slc_blk_sz);
		break;
	default:
		read_len = len;
		break;
	}

	if (sctrl->for_who == SCTRL_FOR_BT)
		return espwl_sif_io_sync((sctrl), 0x0, (buf), (read_len),
					 SIF_FROM_DEVICE | SIF_BYTE_BASIS |
						 SIF_FIXED_ADDR);
	else
		return espwl_sif_io_sync(
			(sctrl), (sctrl->slc_window_end_addr - (len)), (buf),
			(read_len),
			SIF_FROM_DEVICE | SIF_BYTE_BASIS | SIF_INC_ADDR);
}

static int espwl_sif_lldesc_write_sync(struct espwl_sif_ctrl *sctrl, u8 *buf,
				       u32 len)
{
	u32 write_len;

	if (sctrl == NULL || buf == NULL) {
		ESSERT(0);
		return -EINVAL;
	}

	switch (sctrl->target_id) {
	case 0x100:
		write_len = len;
		break;
	case 0x600:
		write_len = roundup(len, sctrl->slc_blk_sz);
		break;
	default:
		write_len = len;
		break;
	}

	if (sctrl->for_who == SCTRL_FOR_BT)
		return espwl_sif_io_sync((sctrl), 0x0, (buf), (write_len),
					 SIF_TO_DEVICE | SIF_BYTE_BASIS |
						 SIF_FIXED_ADDR);
	else
		return espwl_sif_io_sync(
			(sctrl), (sctrl->slc_window_end_addr - (len)), (buf),
			(write_len),
			SIF_TO_DEVICE | SIF_BYTE_BASIS | SIF_INC_ADDR);
}

static int espwl_sif_lldesc_read_raw(struct espwl_sif_ctrl *sctrl, u8 *buf,
				     u32 len, bool noround)
{
	u32 read_len;

	if (sctrl == NULL || buf == NULL) {
		ESSERT(0);
		return -EINVAL;
	}

	switch (sctrl->target_id) {
	case 0x100:
		read_len = len;
		break;
	case 0x600:
		if (!noround)
			read_len = roundup(len, sctrl->slc_blk_sz);
		else
			read_len = len;
		break;
	default:
		read_len = len;
		break;
	}

	if (sctrl->for_who == SCTRL_FOR_BT)
		return espwl_sif_io_raw((sctrl), 0x0, (buf), (read_len),
					SIF_FROM_DEVICE | SIF_BYTE_BASIS |
						SIF_FIXED_ADDR);
	else
		return espwl_sif_io_raw(
			(sctrl), (sctrl->slc_window_end_addr - (len)), (buf),
			(read_len),
			SIF_FROM_DEVICE | SIF_BYTE_BASIS | SIF_INC_ADDR);
}

static int espwl_sif_lldesc_write_raw(struct espwl_sif_ctrl *sctrl, u8 *buf,
				      u32 len)
{
	u32 write_len;

	if (sctrl == NULL || buf == NULL) {
		ESSERT(0);
		return -EINVAL;
	}

	switch (sctrl->target_id) {
	case 0x100:
		write_len = len;
		break;
	case 0x600:
		write_len = roundup(len, sctrl->slc_blk_sz);
		break;
	default:
		write_len = len;
		break;
	}

	if (sctrl->for_who == SCTRL_FOR_BT)
		return espwl_sif_io_raw((sctrl), 0x0, (buf), (write_len),
					SIF_TO_DEVICE | SIF_BYTE_BASIS |
						SIF_FIXED_ADDR);
	else
		return espwl_sif_io_raw(
			(sctrl), (sctrl->slc_window_end_addr - (len)), (buf),
			(write_len),
			SIF_TO_DEVICE | SIF_BYTE_BASIS | SIF_INC_ADDR);
}

void espwl_sif_enable_irq(struct espwl_sif_ctrl *sctrl,
			  sdio_irq_handler_t irq_hdl)
{
	int err;

	sdio_claim_host(sctrl->func);

	err = sdio_claim_irq(sctrl->func, irq_hdl);
	if (err) {
		pr_err("sif %s failed\n", __func__);
	}

	if (sctrl->for_who == SCTRL_FOR_WIFI && sctrl->sip != NULL) {
		atomic_set(&sctrl->sip->state, SIP_BOOT);
	}

	atomic_set(&sctrl->irq_installed, 1);
	sdio_release_host(sctrl->func);
}

void espwl_sif_disable_irq(struct espwl_sif_ctrl *sctrl)
{
	int err;
	int i = 0;

	if (atomic_read(&sctrl->irq_installed) == 0) {
		return;
	}

	sdio_claim_host(sctrl->func);

	while (atomic_read(&sctrl->irq_handling)) {
		sdio_release_host(sctrl->func);
		schedule_timeout(HZ / 100);
		sdio_claim_host(sctrl->func);
		if (i++ >= 400) {
			pr_err("%s force to stop irq\n", __func__);
			break;
		}
	}

	err = sdio_release_irq(sctrl->func);
	if (err) {
		pr_err("%s release irq failed\n", __func__);
	}

	atomic_set(&sctrl->irq_installed, 0);
	sdio_release_host(sctrl->func);
}

void espwl_sif_set_clock(struct sdio_func *func, int clk)
{
	struct mmc_host *host = NULL;
	struct mmc_card *card = NULL;

	card = func->card;
	host = card->host;

	sdio_claim_host(func);

	//currently only set clock
	host->ios.clock = clk * 1000000;

	pr_info("%s clock is %u host->f_max = %u\n", __func__, host->ios.clock,
		host->f_max);
	if (host->ios.clock > host->f_max) {
		host->ios.clock = host->f_max;
	}
	host->ops->set_ios(host, &host->ios);

	mdelay(2);

	sdio_release_host(func);
}

int espwl_sdio_power_on(struct espwl_sif_ctrl *sctrl)
{
	int err = 0;

	if (sctrl->off == false)
		return err;

	sdio_claim_host(sctrl->func);
	err = sdio_enable_func(sctrl->func);

	if (err) {
		//esp_dbg(ESP_DBG_ERROR, "Unable to enable sdio func: %d\n", err);
		sdio_release_host(sctrl->func);
		return err;
	}

	sdio_release_host(sctrl->func);

	/* ensure device is up */
	msleep(5);

	sctrl->off = false;
	return err;
}

int espwl_sdio_power_off(struct espwl_sif_ctrl *sctrl, struct sdio_func *func)
{
	int err;

	if (sctrl->off)
		return 0;

	sdio_claim_host(func);
	err = sdio_disable_func(func);
	sdio_release_host(func);

	if (err)
		return err;

	sctrl->off = true;
	return err;
}

/* Common Functions */
int espwl_common_read(struct espwl_sif_ctrl *sctrl, u8 *buf, u32 len, int sync,
		      bool noround)
{
	if (sync) {
		return espwl_sif_lldesc_read_sync(sctrl, buf, len);

	} else {
		return espwl_sif_lldesc_read_raw(sctrl, buf, len, noround);
	}
}

int espwl_common_write(struct espwl_sif_ctrl *sctrl, u8 *buf, u32 len, int sync)
{
	if (sync) {
		return espwl_sif_lldesc_write_sync(sctrl, buf, len);
	} else {
		return espwl_sif_lldesc_write_raw(sctrl, buf, len);
	}
}

int espwl_common_read_with_addr(struct espwl_sif_ctrl *sctrl, u32 addr, u8 *buf,
				u32 len, int sync)
{
	if (sync) {
		return espwl_sif_io_sync(sctrl, addr, buf, len,
					 SIF_FROM_DEVICE | SIF_SYNC |
						 SIF_BYTE_BASIS | SIF_INC_ADDR);
	} else {
		return espwl_sif_io_raw(sctrl, addr, buf, len,
					SIF_FROM_DEVICE | SIF_BYTE_BASIS |
						SIF_INC_ADDR);
	}
}

int espwl_common_write_with_addr(struct espwl_sif_ctrl *sctrl, u32 addr,
				 u8 *buf, u32 len, int sync)
{
	if (sync) {
		return espwl_sif_io_sync(sctrl, addr, buf, len,
					 SIF_TO_DEVICE | SIF_SYNC |
						 SIF_BYTE_BASIS | SIF_INC_ADDR);
	} else {
		return espwl_sif_io_raw(sctrl, addr, buf, len,
					SIF_TO_DEVICE | SIF_BYTE_BASIS |
						SIF_INC_ADDR);
	}
}

int espwl_common_readbyte_with_addr(struct espwl_sif_ctrl *sctrl, u32 addr,
				    u8 *buf, int sync)
{
	if (sync) {
		int res;
		espwl_sif_lock_bus(sctrl);
		*buf = espwl_sdio_io_readb(sctrl, addr, &res);
		espwl_sif_unlock_bus(sctrl);
		return res;
	} else {
		int res;
		*buf = espwl_sdio_io_readb(sctrl, addr, &res);
		return res;
	}
}

int espwl_common_writebyte_with_addr(struct espwl_sif_ctrl *sctrl, u32 addr,
				     u8 buf, int sync)
{
	if (sync) {
		int res;
		espwl_sif_lock_bus(sctrl);
		espwl_sdio_io_writeb(sctrl, buf, addr, &res);
		espwl_sif_unlock_bus(sctrl);
		return res;
	} else {
		int res;
		espwl_sdio_io_writeb(sctrl, buf, addr, &res);
		return res;
	}
}

int espwl_common_apb_write(struct espwl_sif_ctrl *sctrl, u32 addr, u8 *val,
			   int sync)
{
	int res;
	u8 *p_tbuf = NULL;
	u32 value = 0;

	p_tbuf = kzalloc(4, GFP_KERNEL);
	if (p_tbuf == NULL)
		return -ENOMEM;

	if (sync) {
		espwl_sif_lock_bus(sctrl);
	}

	memcpy(p_tbuf, val, 4);
	res = espwl_common_write_with_addr(sctrl, SLC_APBWIN_WDATA, p_tbuf, 4,
					   ESP_SIF_NOSYNC);
	if (res)
		goto _out;

	value = 0;
	value = SLCHOST_SLC_APBWIN_START | SLCHOST_SLC_APBWIN_WR |
		(addr & SLCHOST_SLC_APBWIN_ADDR);
	memcpy(p_tbuf, (u8 *)&value, 4);
	res = espwl_common_write_with_addr(sctrl, SLC_APBWIN_CONF, p_tbuf, 4,
					   ESP_SIF_NOSYNC);

_out:
	if (sync) {
		espwl_sif_unlock_bus(sctrl);
	}
	kfree(p_tbuf);
	return res;
}

int espwl_common_apb_read(struct espwl_sif_ctrl *sctrl, u32 addr, u8 *val,
			  int sync)
{
	int res;
	u32 value = 0;
	u8 *p_tbuf = NULL;

	p_tbuf = kzalloc(4, GFP_KERNEL);
	if (p_tbuf == NULL)
		return -ENOMEM;

	if (sync) {
		espwl_sif_lock_bus(sctrl);
	}

	value = SLCHOST_SLC_APBWIN_START | (addr & SLCHOST_SLC_APBWIN_ADDR);

	memcpy(p_tbuf, (u8 *)&value, 4);
	res = espwl_common_write_with_addr(sctrl, SLC_APBWIN_CONF, p_tbuf, 4,
					   ESP_SIF_NOSYNC);
	if (res)
		goto _out;

	memset(p_tbuf, 0, 4);
	res = espwl_common_read_with_addr(sctrl, SLC_APBWIN_RDATA, p_tbuf, 4,
					  ESP_SIF_NOSYNC);
	memcpy(val, p_tbuf, 4);
_out:
	if (sync) {
		espwl_sif_unlock_bus(sctrl);
	}
	kfree(p_tbuf);
	return res;
}

int espwl_common_read_reg_window(struct espwl_sif_ctrl *sctrl,
				 unsigned int reg_addr, u8 *value)
{
	u8 *p_tbuf = NULL;
	int ret = 0;
	int retry = 20;

	reg_addr >>= 2;
	if (reg_addr > 0x7f)
		return -1;

	p_tbuf = kzalloc(4, GFP_KERNEL);
	if (p_tbuf == NULL)
		return -ENOMEM;

	p_tbuf[0] = (reg_addr & 0x7f);
	p_tbuf[1] = 0x80;

	ret = espwl_common_write_with_addr(sctrl, SLC_HOST_WIN_CMD, p_tbuf, 4,
					   ESP_SIF_NOSYNC);

	if (ret == 0) {
		do {
			if (retry < 20)
				mdelay(10);
			retry--;
			ret = espwl_common_read_with_addr(sctrl,
							  SLC_HOST_STATE_W0,
							  p_tbuf, 4,
							  ESP_SIF_NOSYNC);
		} while (retry > 0 && ret != 0);
	}

	if (ret == 0)
		memcpy(value, p_tbuf, 4);

	kfree(p_tbuf);
	return ret;
}

int espwl_common_write_reg_window(struct espwl_sif_ctrl *sctrl,
				  unsigned int reg_addr, u8 *value)
{
	u8 *p_tbuf = NULL;
	int ret = 0;

	reg_addr >>= 2;
	if (reg_addr > 0x7f)
		return -1;

	p_tbuf = kzalloc(8, GFP_KERNEL);
	if (p_tbuf == NULL)
		return -ENOMEM;
	memcpy(p_tbuf, value, 4);
	p_tbuf[4] = (reg_addr & 0x7f);
	p_tbuf[5] = 0xc0;
	ret = espwl_common_write_with_addr(sctrl, SLC_HOST_CONF_W5, p_tbuf, 8,
					   ESP_SIF_NOSYNC);

	kfree(p_tbuf);
	return ret;
}

int espwl_common_ack_target_read_err(struct espwl_sif_ctrl *sctrl)
{
	u32 value[1];
	int ret;

	ret = espwl_common_read_reg_window(sctrl, SLC_RX_LINK, (u8 *)value);
	if (ret)
		return ret;
	value[0] |= SLC_RXLINK_START;
	ret = espwl_common_write_reg_window(sctrl, SLC_RX_LINK, (u8 *)value);
	return ret;
}

int espwl_common_checksum_reg_read(struct espwl_sif_ctrl *sctrl,
				   struct slc_host_regs *regs)
{
	unsigned int check_sum0 = 0;
	unsigned int check_sum1 = 0;
	int ret = 0;

	check_sum0 = regs->slc0_host_pf ^ regs->slc1_host_pf ^
		     regs->intr_status ^ regs->intr_status1 ^ regs->state_w0 ^
		     regs->config_w0;
	check_sum1 = regs->config_w1 ^ regs->config_w2 ^ regs->config_w3 ^
		     regs->config_w4 ^ regs->config_w5 ^ regs->config_w6 ^
		     regs->config_w7;
	if (check_sum0 == regs->check_sum0 && check_sum1 == regs->check_sum1) {
		//pr_info(" %s reg check sum ok\n", __func__);
		ret = 0;
	} else {
		pr_err("%s 1read slc_host_regs err check_sum0 = 0x%08x check_sum1 = 0x%08x regs->check_sum0 = 0x%08x regs->check_sum1 = 0x%08x\n",
		       __func__, check_sum0, check_sum1, regs->check_sum0,
		       regs->check_sum1);
		ret = -1;
	}
	return ret;
}

int espwl_common_hda_io_enable(struct espwl_sif_ctrl *sctrl)
{
	u32 *p_tbuf = NULL;
	int ret;

	p_tbuf = kzalloc(sizeof(u32), GFP_KERNEL);
	if (p_tbuf == NULL)
		return -ENOMEM;
	ret = espwl_common_read_with_addr(sctrl, SLC_HOST_CONF_W3, (u8 *)p_tbuf,
					  4, ESP_SIF_NOSYNC);
	*p_tbuf |= 0x1;
	ret = espwl_common_write_with_addr(sctrl, SLC_HOST_CONF_W3,
					   (u8 *)p_tbuf, 4, ESP_SIF_NOSYNC);
	ret = espwl_common_read_with_addr(sctrl, SLC_HOST_CONF_W3, (u8 *)p_tbuf,
					  4, ESP_SIF_NOSYNC);
	pr_info(" SLC_HOST_CONF_W3  = 0x%08x\n", *p_tbuf);

	ret = espwl_common_read_with_addr(sctrl, SLC_HOST_CONF_W4, (u8 *)p_tbuf,
					  4, ESP_SIF_NOSYNC);
	pr_info(" SLC_HOST_CONF_W4  = 0x%08x\n", *p_tbuf);
	*p_tbuf |= 0xc000;
	ret = espwl_common_write_with_addr(sctrl, SLC_HOST_CONF_W4,
					   (u8 *)p_tbuf, 4, ESP_SIF_NOSYNC);
	ret = espwl_common_read_with_addr(sctrl, SLC_HOST_CONF_W4, (u8 *)p_tbuf,
					  4, ESP_SIF_NOSYNC);
	pr_info(" SLC_HOST_CONF_W4  = 0x%08x\n", *p_tbuf);

	ret = espwl_common_read_reg_window(sctrl, SLC_BRIDGE_CONF,
					   (u8 *)p_tbuf);
	*p_tbuf = SLC_HDA_MAP_128K;
	ret = espwl_common_write_reg_window(sctrl, SLC_BRIDGE_CONF,
					    (u8 *)p_tbuf);
	ret = espwl_common_read_reg_window(sctrl, SLC_BRIDGE_CONF,
					   (u8 *)p_tbuf);
	pr_info(" SLC_BRIDGE_CONF  = 0x%08x\n", *p_tbuf);
	if (ret)
		goto _err;

	ret = espwl_common_read_with_addr(sctrl, SLC_HOST_CONF_W4, (u8 *)p_tbuf,
					  4, ESP_SIF_NOSYNC);
	pr_info(" SLC_HOST_CONF_W4 = 0x%08x\n", *p_tbuf);

_err:
	kfree(p_tbuf);
	return ret;
}

typedef enum _SDIO_INTR_MODE {
	SDIO_INTR_IB = 0,
	SDIO_INTR_OOB_TOGGLE,
	SDIO_INTR_OOB_HIGH_LEVEL,
	SDIO_INTR_OOB_LOW_LEVEL,
} SDIO_INTR_MODE;

#define GPIO_NO_BITS 6
#define GPIO_NO_SHIFT 0
#define GPIO_INTR_MODE_BITS 2
#define GPIO_INTR_MODE_SHIFT 6
#define GPIO_REG_OFFSET_BITS 8
#define GPIO_REG_OFFSET_SHIFT 8
#define GPIO_SEL_ALL_BITS \
	(GPIO_NO_BITS + GPIO_INTR_MODE_BITS + GPIO_REG_OFFSET_BITS)
#define GPIO_SEL_ALL_SHIFT (GPIO_REG_OFFSET_BITS + GPIO_REG_OFFSET_SHIFT)
//bit[5:0] = gpio num, 2
//bit[7:6] = gpio intr mode, SDIO_INTR_OOB_TOGGLE
//bit[15:8] = register offset, 0x38
#define GEN_GPIO_SEL(_gpio_num, _intr_mode, _offset) \
	(((_offset) << GPIO_REG_OFFSET_SHIFT) |      \
	 ((_intr_mode) << GPIO_INTR_MODE_SHIFT) |    \
	 ((_gpio_num) << GPIO_NO_SHIFT))

static u32 gpio_sel_sets[41] = {
	GEN_GPIO_SEL(0, SDIO_INTR_OOB_TOGGLE, 0x44), //GPIO0
	GEN_GPIO_SEL(1, SDIO_INTR_OOB_TOGGLE, 0x88), //U0TXD
	GEN_GPIO_SEL(2, SDIO_INTR_OOB_TOGGLE, 0x40), //GPIO2
	GEN_GPIO_SEL(3, SDIO_INTR_OOB_TOGGLE, 0x84), //U0RXD
	GEN_GPIO_SEL(4, SDIO_INTR_OOB_TOGGLE, 0x48), //GPIO4
	GEN_GPIO_SEL(5, SDIO_INTR_OOB_TOGGLE, 0x6c), //GPIO5
	GEN_GPIO_SEL(6, SDIO_INTR_OOB_TOGGLE, 0x60), //SD_CLK
	GEN_GPIO_SEL(7, SDIO_INTR_OOB_TOGGLE, 0x64), //SD_DATA0
	GEN_GPIO_SEL(8, SDIO_INTR_OOB_TOGGLE, 0x68), //SD_DATA1
	GEN_GPIO_SEL(9, SDIO_INTR_OOB_TOGGLE, 0x54), //SD_DATA2
	GEN_GPIO_SEL(10, SDIO_INTR_OOB_TOGGLE, 0x58), //SD_DATA3
	GEN_GPIO_SEL(11, SDIO_INTR_OOB_TOGGLE, 0x5c), //SD_CMD
	GEN_GPIO_SEL(12, SDIO_INTR_OOB_TOGGLE, 0x34), //MTDI
	GEN_GPIO_SEL(13, SDIO_INTR_OOB_TOGGLE, 0x38), //MTCK
	GEN_GPIO_SEL(14, SDIO_INTR_OOB_TOGGLE, 0x30), //MTMS
	GEN_GPIO_SEL(15, SDIO_INTR_OOB_TOGGLE, 0x3c), //MTDO
	GEN_GPIO_SEL(16, SDIO_INTR_OOB_TOGGLE, 0x4c), //GPIO16
	GEN_GPIO_SEL(17, SDIO_INTR_OOB_TOGGLE, 0x50), //GPIO17
	GEN_GPIO_SEL(18, SDIO_INTR_OOB_TOGGLE, 0x70), //GPIO18
	GEN_GPIO_SEL(19, SDIO_INTR_OOB_TOGGLE, 0x74), //GPIO19
	GEN_GPIO_SEL(20, SDIO_INTR_OOB_TOGGLE, 0x78), //GPIO20
	GEN_GPIO_SEL(21, SDIO_INTR_OOB_TOGGLE, 0x7c), //GPIO21
	GEN_GPIO_SEL(22, SDIO_INTR_OOB_TOGGLE, 0x80), //GPIO22
	GEN_GPIO_SEL(23, SDIO_INTR_OOB_TOGGLE, 0x8c), //GPIO23
	GEN_GPIO_SEL(24, SDIO_INTR_OOB_TOGGLE, 0x00), //
	GEN_GPIO_SEL(25, SDIO_INTR_OOB_TOGGLE, 0x24), //GPIO25
	GEN_GPIO_SEL(26, SDIO_INTR_OOB_TOGGLE, 0x28), //GPIO26
	GEN_GPIO_SEL(27, SDIO_INTR_OOB_TOGGLE, 0x2c), //GPIO27
	GEN_GPIO_SEL(28, SDIO_INTR_OOB_TOGGLE, 0x00), //
	GEN_GPIO_SEL(29, SDIO_INTR_OOB_TOGGLE, 0x00), //
	GEN_GPIO_SEL(30, SDIO_INTR_OOB_TOGGLE, 0x00), //
	GEN_GPIO_SEL(31, SDIO_INTR_OOB_TOGGLE, 0x00), //
	GEN_GPIO_SEL(32, SDIO_INTR_OOB_TOGGLE, 0x1c), //GPIO32
	GEN_GPIO_SEL(33, SDIO_INTR_OOB_TOGGLE, 0x20), //GPIO33
	GEN_GPIO_SEL(34, SDIO_INTR_OOB_TOGGLE, 0x14), //GPIO34
	GEN_GPIO_SEL(35, SDIO_INTR_OOB_TOGGLE, 0x18), //GPIO35
	GEN_GPIO_SEL(36, SDIO_INTR_OOB_TOGGLE, 0x04), //GPIO36
	GEN_GPIO_SEL(37, SDIO_INTR_OOB_TOGGLE, 0x08), //GPIO37
	GEN_GPIO_SEL(38, SDIO_INTR_OOB_TOGGLE, 0x0c), //GPIO38
	GEN_GPIO_SEL(39, SDIO_INTR_OOB_TOGGLE, 0x10), //GPIO39
	//pls do not change sel before, if you want to change intr mode,change the one blow
	//GEN_GPIO_SEL(2, 0, SDIO_INTR_OOB_TOGGLE, 0x38)
	GEN_GPIO_SEL(2, SDIO_INTR_OOB_LOW_LEVEL, 0x40)
};

static int espwl_sif_interrupt_target(struct espwl_sif_ctrl *sctrl, u8 index)
{
	u8 low_byte = BIT(index);
	return espwl_common_writebyte_with_addr(sctrl, SLCHOST_CONF_W7,
						low_byte, ESP_SIF_NOSYNC);
}

void espwl_sif_check_target_id(struct espwl_sif_ctrl *sctrl)
{
	u32 date;
	int err = 0;
	int i;

	//EPUB_CTRL_CHECK(sctrl, _err);

	if (sctrl == NULL)
		goto _err;

	espwl_sif_lock_bus(sctrl);
	for (i = 0; i < 4; i++) {
		err = espwl_common_readbyte_with_addr(sctrl, SLC_HOST_DATE + i,
						      (u8 *)&date + i,
						      ESP_SIF_NOSYNC);
		err = espwl_common_readbyte_with_addr(
			sctrl, SLC_HOST_ID + i, (u8 *)&sctrl->target_id + i,
			ESP_SIF_NOSYNC);
	}
	espwl_sif_unlock_bus(sctrl);

	pr_info("\nSLC data 0x%08x, ID 0x%08x\n\n", date, sctrl->target_id);

	switch (sctrl->target_id) {
	case 0x100:
		sctrl->slc_window_end_addr = 0x20000;
		break;
	case 0x600:
		sctrl->slc_window_end_addr = 0x20000 - 0x800;

		do {
			u16 gpio_sel;
			u8 low_byte = 0;
			u8 high_byte = 0;
			u8 byte2 = 0;
			u8 byte3 = 0;

#ifdef USE_OOB_INTR
			gpio_sel = gpio_sel_sets[40];
			low_byte = gpio_sel;
			high_byte = gpio_sel >> 8;
#endif /* USE_OOB_INTR */

			if (boot_get_bt_config() == 1 &&
			    boot_get_rst_config() != 1) {
				u8 gpio_num = boot_get_wakeup_gpio_config();
				gpio_sel = gpio_sel_sets[gpio_num];
				byte2 = gpio_sel;
				byte3 = gpio_sel >> 8;
			}

			espwl_sif_lock_bus(sctrl);
			err = espwl_common_writebyte_with_addr(sctrl,
							       SLC_HOST_CONF_W1,
							       low_byte,
							       ESP_SIF_NOSYNC);
			err = espwl_common_writebyte_with_addr(
				sctrl, SLC_HOST_CONF_W1 + 1, high_byte,
				ESP_SIF_NOSYNC);
			err = espwl_common_writebyte_with_addr(
				sctrl, SLC_HOST_CONF_W1 + 2, byte2,
				ESP_SIF_NOSYNC);
			err = espwl_common_writebyte_with_addr(
				sctrl, SLC_HOST_CONF_W1 + 3, byte3,
				ESP_SIF_NOSYNC);
			espwl_sif_unlock_bus(sctrl);
		} while (0);
		break;
	default:
		sctrl->slc_window_end_addr = 0x20000;
		break;
	}
_err:
	pr_err("%s slc_window_end_addr %08x\n", __func__,
	       sctrl->slc_window_end_addr);
	return;
}

u32 espwl_sif_get_blksz(struct espwl_sif_ctrl *sctrl)
{
	//EPUB_CTRL_CHECK(sctrl, _err);
	if (sctrl == NULL)
		goto _err;

	return sctrl->slc_blk_sz;

_err:
	return 512;
}

u32 espwl_sif_get_target_id(struct espwl_sif_ctrl *sctrl)
{
	//EPUB_CTRL_CHECK(sctrl, _err);
	if (sctrl == NULL)
		goto _err;

	return sctrl->target_id;

_err:
	return 0x600;
}

struct slc_host_regs *espwl_sif_get_regs(struct espwl_sif_ctrl *sctrl)
{
	//EPUB_CTRL_CHECK(sctrl, _err);

	if (sctrl == NULL)
		goto _err;

	return &sctrl->slc_regs;

_err:
	return NULL;
}

void espwl_sif_enable_target_interrupt(struct espwl_sif_ctrl *sctrl)
{
	u32 val;

	espwl_sif_lock_bus(sctrl);

	espwl_common_read_with_addr(sctrl, SLC_HOST_INT_ENA, (u8 *)&val,
				    sizeof(u32), ESP_SIF_NOSYNC);

	espwl_common_write_with_addr(sctrl, SLC_HOST_INT_ENA, (u8 *)&val,
				     sizeof(u32), ESP_SIF_NOSYNC);

	espwl_sif_unlock_bus(sctrl);
}

void espwl_sif_disable_target_interrupt(struct espwl_sif_ctrl *sctrl)
{
	//EPUB_FUNC_CHECK(sctrl, _exit);

	if (sctrl == NULL)
		goto _exit;

	espwl_sif_lock_bus(sctrl);
#ifdef HOST_RESET_BUG
	mdelay(10);
#endif
	memset(sctrl->dma_buffer, 0x00, sizeof(u32));
	espwl_common_write_with_addr(sctrl, SLC_HOST_INT_ENA, sctrl->dma_buffer,
				     sizeof(u32), ESP_SIF_NOSYNC);
#ifdef HOST_RESET_BUG
	mdelay(10);
#endif

	espwl_sif_unlock_bus(sctrl);

	mdelay(1);

	espwl_sif_lock_bus(sctrl);
	espwl_sif_interrupt_target(sctrl, 7);
	espwl_sif_unlock_bus(sctrl);
_exit:
	return;
}

#ifdef SIF_DEBUG_DSR_DUMP_REG
static void dump_slc_regs(struct slc_host_regs *regs)
{
	pr_info("\n\n ------- %s --------------\n", __func__);
	pr_info(" \
                        intr_raw 0x%08X \t \n  \
                        intr_raw1 0x%08X \t \n  \
			intr_status 0x%08X \t \n \
			intr_status1 0x%08X \t \n \
                        state_w0 0x%08X \t state_w1 0x%08X \n  \
                        config_w0 0x%08X \t config_w1 0x%08X \n \
                        config_w2 0x%08X \n \
                        config_w3 0x%08X \t config_w4 0x%08X \n \\n",
		regs->intr_raw, regs->intr_raw1, regs->intr_status,
		regs->intr_status1, regs->state_w0, regs->state_w1,
		regs->config_w0, regs->config_w1, regs->config_w2,
		regs->config_w3, regs->config_w4);
}
#endif /* SIF_DEBUG_DSR_DUMP_REG */

/*
 * SIP PKT INT and Handler for FW
 */
static int espwl_sip_rx(struct espwl_sip *sip)
{
	struct espwl_sif_ctrl *sctrl = sip->sctrl;
	struct sip_hdr *shdr = NULL;
	int err = 0;
	struct sk_buff *first_skb = NULL;
	u8 *rx_buf = NULL;
	u32 rx_blksz;
	struct sk_buff *rx_skb = NULL;

	u32 first_sz;
	u32 packet_len0 = 0;
	u32 packet_len1 = 0;
	u32 check_packet_len = 0;
	u32 check_ret = 0;
	struct slc_host_regs *regs = &(sctrl->slc_regs);
	int retry_read = 20;
	int ret = 0;

	BUG_ON(!sip || !sip->sctrl || !sip->wpub);
	//espwl_dbg(sip->wpub, ESPWL_DBG_SIP, "%s: enter\n", __func__);

	first_sz = ((espwl_sif_get_regs(sctrl)->pkt_len & 0xFFFFF) -
		    (sip->last_rx_pkt_len & 0xFFFFF)) &
		   0xFFFFF;
	sip->last_rx_pkt_len = espwl_sif_get_regs(sctrl)->pkt_len & 0xFFFFF;

	check_packet_len =
		((espwl_sif_get_regs(sctrl)->pkt_len & 0xfff00000) >> 20);
	packet_len0 = (espwl_sif_get_regs(sctrl)->pkt_len & 0x3ff);
	packet_len1 = ((espwl_sif_get_regs(sctrl)->pkt_len & 0xffc00) >> 10);

	memset(regs, 0x5a, sizeof(struct slc_host_regs));

	while (retry_read-- > 0) {
		ret = espwl_common_read_with_addr(sctrl, SLC0HOST_TOKEN_RDATA,
						  (u8 *)regs,
						  sizeof(struct slc_host_regs),
						  ESP_SIF_NOSYNC);
		if (ret == 0) {
			check_ret = espwl_common_checksum_reg_read(sctrl, regs);
			if (check_ret) {
				espwl_err(
					sip->wpub,
					"%s read reg check sum err  retry_read = %d\n",
					__func__, retry_read);
			} else {
				break;
			}
		} else {
			espwl_err(sip->wpub,
				  "%s read reg err retry_read = %d\n", __func__,
				  retry_read);
			continue;
		}
	}

	/* first read one block out, if we luck enough, that's it
     *
     *  To make design as simple as possible, we allocate skb(s)
     *  separately for each sif read operation to avoid global
     *  read_buf_pointe access.  It coule be optimized late.
     */
	rx_blksz = espwl_sif_get_blksz(sctrl);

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

	//espwl_dbg(sip->wpub, ESPWL_DBG_SIP, "%s: rx_buf ptr %p, first_sz %d\n", __func__, rx_buf, first_sz);

	err = espwl_common_read(sctrl, rx_buf, first_sz, ESP_SIF_NOSYNC, false);
	if (unlikely(err)) {
		espwl_err(sip->wpub, "%s: first read err %d %d\n", __func__,
			  err, espwl_sif_get_regs(sctrl)->config_w0);
		kfree_skb(first_skb);
		goto _err;
	}

	shdr = (struct sip_hdr *)rx_buf;

	if (likely(boot_get_ate_config() != 1)) {
		sip->to_host_seq++;
	}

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
		espwl_dbg(sip->wpub, ESPWL_DBG_SIP, "%s: when sip stopped\n",
			  __func__);
		return 0;
	}

	/* wake rx work queue */
	skb_queue_tail(&sip->rxq, rx_skb);
	queue_work(sip->wpub->espwl_wq, &sip->rx_process_work);

_err:
	return err;
}

static void espwl_sip_irq_hdl(struct sdio_func *func)
{
	struct espwl_sdio *wpub_sdio = sdio_get_drvdata(func);
	struct espwl_sif_ctrl *sctrl = wpub_sdio->sifctrl;

	int retry_read = 20;
	int ret = 0;

	//static int dsr_cnt = 0, real_intr_cnt = 0;
	static int bogus_intr_cnt = 0;
	struct slc_host_regs *regs = &(sctrl->slc_regs);

	atomic_set(&sctrl->irq_handling, 1);
	sdio_release_host(func);

	espwl_sif_lock_bus(sctrl);
	do {
		memset(regs, 0x5a, sizeof(struct slc_host_regs));

		while (retry_read-- > 0) { // try read
			ret = espwl_common_read_with_addr(
				sctrl, SLC0HOST_TOKEN_RDATA, (u8 *)regs,
				sizeof(struct slc_host_regs), ESP_SIF_NOSYNC);
			if (ret == 0) {
				ret = espwl_common_checksum_reg_read(sctrl,
								     regs);
				if (ret) {
					pr_err("%s read reg check sum err  retry_read = %d\n",
					       __func__, retry_read);
				} else {
					break;
				}
			} else {
				pr_err("%s read reg err retry_read = %d\n",
				       __func__, retry_read);
				continue;
			}
		}

		if ((regs->intr_raw & SLC_HOST_RX_ST) && (ret == 0)) {
			struct espwl_sip *sip = sctrl->sip;

			//espwl_dbg(sip->wpub, ESPWL_DBG_SIP, "%s real intr cnt: %d tx_credit %d tx_reg_credit %d regs->intr_raw1 0x%08x\n",
			//        __func__, ++real_intr_cnt, atomic_read(&sip->tx_credits_fw), ((regs->slc0_token_rdata>>16) & 0xfff), regs->intr_raw1);

			atomic_set(&sip->tx_credits_fw,
				   ((regs->slc0_token_rdata >> 16) & 0xfff));

			if ((((atomic_read(&(sip->tx_credits_fw)) & 0xfff) -
			      (atomic_read(&(sip->tx_credits)) & 0xfff)) &
			     0xfff) > 400) {
				espwl_dbg(
					sip->wpub, ESPWL_DBG_SIP,
					"credits_debug credits err !! regs->intr_raw=0x%08x,regs->pkt_len=%d,HOSTSLC0_TOKEN1=%d. tx_credits_fw = %d, tx_credits = %d \n",
					regs->intr_raw, regs->pkt_len & 0xFFFFF,
					(regs->slc0_token_rdata >> 16) & 0xfff,
					atomic_read(&(sip->tx_credits_fw)) &
						0xfff,
					atomic_read(&(sip->tx_credits)) &
						0xfff);
			}

			if ((regs->intr_raw &
			     SLCHOST_SLC0_TOHOST_BIT6_INT_RAW)) {
				espwl_sip_trigger_txq_process(sip);
				espwl_dbg(
					sip->wpub, ESPWL_DBG_SIP,
					"%s credits_debug credit event 1 !!!!!!!\n",
					__func__);
			}

			espwl_sip_rx(sctrl->sip);

		} else if ((regs->intr_raw &
			    SLCHOST_SLC0_TOHOST_BIT6_INT_RAW) &&
			   (ret == 0)) {
			struct espwl_sip *sip = sctrl->sip;
			atomic_set(&sip->tx_credits_fw,
				   ((regs->slc0_token_rdata >> 16) & 0xfff));

			espwl_sip_trigger_txq_process(sip);

			espwl_dbg(sip->wpub, ESPWL_DBG_SIP,
				  "%s credits_debug credit event 2 !!!!!!!\n",
				  __func__);
		} else {
			struct espwl_sip *sip = sctrl->sip;
			espwl_dbg(
				sip->wpub, ESPWL_DBG_SIP,
				"%s bogus_intr_cnt %d intr_raw 0x%08x intr_raw1 0x%08x config_w1 0x%08x\n",
				__func__, ++bogus_intr_cnt, regs->intr_raw,
				regs->intr_raw1, regs->config_w1);
		}
	} while (0);
	espwl_sif_unlock_bus(sctrl);

	sdio_claim_host(func);
	atomic_set(&sctrl->irq_handling, 0);
}

static int espwl_sip_poll_bootup_event(struct espwl_sif_ctrl *sifctrl)
{
	int ret = 0;

	BUG_ON(!sifctrl || !sifctrl->sip);

	espwl_dbg(sifctrl->sip->wpub, ESPWL_DBG_BOOT,
		  "polling boot up event... 30\n");

	if (sifctrl->gl_bootup_cplx) {
		ret = wait_for_completion_timeout(sifctrl->gl_bootup_cplx,
						  30 * HZ);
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

int espwl_sdio_init_for_fw(struct espwl *wpub, struct espwl_sif_ctrl *sctrl)
{
	struct espwl_sip *sip = sctrl->sip;

	/* completion for boot up event poll */
	DECLARE_COMPLETION_ONSTACK(poll_complete);
	int ret = 0;
	u32 *t_buf = NULL;

	if (WARN_ON(!sctrl || !sctrl->sip))
		return -EINVAL;

	atomic_set(&sip->ps.state, ESPWL_PM_OFF);
	atomic_set(&sip->tx_credits, 0);
	atomic_set(&sip->tx_credits_fw, 0);

	t_buf = kzalloc(sizeof(u32), GFP_KERNEL);

	espwl_dbg(wpub, ESPWL_DBG_FW, "----- STITCH ------\n");

	sdio_claim_host(sctrl->func);

	//set stitch en
	if (espwl_common_read_reg_window(sctrl, SLCCONF1, (u8 *)t_buf) != 0) {
		ESSERT(0);
		espwl_dbg(wpub, ESPWL_DBG_FW, "err 1 SLCCONF1 = 0x%08x\n",
			  t_buf[0]);
	}

	*t_buf |= SLC_SLC0_RX_STITCH_EN | SLC_SLC0_TX_STITCH_EN;
	espwl_dbg(wpub, ESPWL_DBG_FW, "1 SLCCONF1 = 0x%08x\n", t_buf[0]);
	if (espwl_common_write_reg_window(sctrl, SLCCONF1, (u8 *)t_buf) != 0) {
		ESSERT(0);
		espwl_dbg(wpub, ESPWL_DBG_FW, "err 2 SLCCONF1 = 0x%08x\n",
			  t_buf[0]);
	}
	if (espwl_common_read_reg_window(sctrl, SLCCONF1, (u8 *)t_buf) != 0) {
		ESSERT(0);
		espwl_dbg(wpub, ESPWL_DBG_FW, "err 3 SLCCONF1 = 0x%08x\n",
			  t_buf[0]);
	}
	espwl_dbg(wpub, ESPWL_DBG_FW, "2SLCCONF1 = 0x%08x\n", t_buf[0]);

	//set tx packet load en
	if (espwl_common_read_reg_window(sctrl, SLC0_LEN_CONF, (u8 *)t_buf) !=
	    0) {
		ESSERT(0);
		espwl_dbg(wpub, ESPWL_DBG_FW, "SLC0_LEN_CONF = 0x%08x\n",
			  t_buf[0]);
	}

	*t_buf |= SLC_SLC0_TX_PACKET_LOAD_EN;
	espwl_dbg(wpub, ESPWL_DBG_FW, "SLC0_LEN_CONF = 0x%08x\n", t_buf[0]);
	if (espwl_common_write_reg_window(sctrl, SLC0_LEN_CONF, (u8 *)t_buf) !=
	    0) {
		ESSERT(0);
		espwl_dbg(wpub, ESPWL_DBG_FW, "SLC0_LEN_CONF = 0x%08x\n",
			  t_buf[0]);
	}
	if (espwl_common_read_reg_window(sctrl, SLC0_LEN_CONF, (u8 *)t_buf) !=
	    0) {
		ESSERT(0);
		espwl_dbg(wpub, ESPWL_DBG_FW, "SLC0_LEN_CONF = 0x%08x\n",
			  t_buf[0]);
	}

	sdio_release_host(sctrl->func);
	kfree(t_buf);

	espwl_sif_enable_target_interrupt(sctrl);

	/* download image and trigger run cmd */
	ret = espwl_run_firmware(wpub);
	if (ret) {
		espwl_dbg(wpub, ESPWL_DBG_FW, "could not run fw success(%d)\n",
			  ret);
		return ret;
	}

	sctrl->gl_bootup_cplx = &poll_complete;
	sip->wait_reset = 0;
	espwl_sif_enable_irq(sctrl, espwl_sip_irq_hdl); // install irq handler

	ret = espwl_sip_poll_bootup_event(sctrl);
	if (ret) {
		espwl_dbg(wpub, ESPWL_DBG_FW,
			  "espwl_sip_poll_bootup_event err\n");
		ret = 0;
	}

	sctrl->gl_bootup_cplx = NULL;
	if (boot_get_ate_config() == 1)
		ret = -EOPNOTSUPP;

	/* boot up will get mac */
	memcpy(wpub->mac_addr, sip->wifi_addr, ETH_ALEN);
	return ret;
}
