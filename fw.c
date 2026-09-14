// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */

#include <linux/netdevice.h>
#include <linux/etherdevice.h>
#include <linux/rtnetlink.h>
#include <linux/firmware.h>
#include <linux/sched.h>
#include <net/cfg80211.h>
#include <net/mac80211.h>
#include <linux/time.h>
#include <linux/moduleparam.h>
#include <linux/completion.h>

#include "core.h"
#include "debug.h"
#include "hw.h"
#include "fw.h"

static const struct firmware *espwl_fetch_firmware(struct espwl *wpub,
						   const char *filename)
{
	const struct firmware *fw;
	int ret;

	if (filename == NULL)
		return ERR_PTR(-ENOENT);

	ret = firmware_request_nowarn(&fw, filename, wpub->dev);
	espwl_dbg(wpub, ESPWL_DBG_FW, "boot fw request '%s', ret %d\n",
		  filename, ret);
	if (ret)
		return ERR_PTR(ret);

	return fw;
}

static int espwl_parser_firmware(struct espwl *wpub, const struct firmware *fw)
{
	int ret = 0;
	const struct esp_img_hdr *hdr;
	struct esp_img_blk *fwblk;
	struct esp_img_blk_hdr *fwhdr;
	uint32_t blk_cnt, offset;

	if (!fw->data || fw->size < sizeof(*hdr)) {
		espwl_err(wpub, "invalid firmware context\n");
		ret = -EINVAL;
		goto err_fw;
	}

	/* Parser the header */
	hdr = (const struct esp_img_hdr *)fw->data;
	espwl_dbg(wpub, ESPWL_DBG_FW,
		  "esp fw image: len %ld | blk_cnt %d | entry_addr 0x%08x\n",
		  fw->size, hdr->segment_count, hdr->entry_addr);

	if (hdr->magic != 0xE9) {
		espwl_err(wpub, "invalid firmware magic\n");
		ret = -EINVAL;
		goto err_fw;
	} else {
		wpub->fw.fw_magic = 0xDEADBEEF;
		wpub->fw.start_addr = le32_to_cpu(hdr->entry_addr);
		wpub->fw.fw_pieces = le32_to_cpu(hdr->segment_count);
	}

	WARN_ON(hdr->segment_count >= IMAGE_MAX_SEGMENTS);
	offset = BIN_FIRST_SEGMENT_OFFSET;
	for (blk_cnt = 0; blk_cnt < hdr->segment_count; blk_cnt++) {
		fwhdr = (struct esp_img_blk_hdr *)(&fw->data[offset]);
		offset += sizeof(struct esp_img_blk_hdr);
		fwblk = &wpub->fw.blocks[blk_cnt];
		fwblk->load_addr = fwhdr->addr;
		fwblk->data_len = fwhdr->len;
		fwblk->data =
			kmemdup(&fw->data[offset], fwblk->data_len, GFP_KERNEL);
		offset += fwhdr->len;
	}

err_fw:
	release_firmware(fw);
	return ret;
}

static int espwl_load_firmware(struct espwl *wpub)
{
	const struct firmware *fw;
	struct esp_img_blk *fwblk;
	u32 blocks;
	int seg, ret = 0;

	/* first fetch the firmware file (xxx.bin) */
	fw = espwl_fetch_firmware(wpub, wpub->hw_params.fw.file);
	if (IS_ERR(fw))
		return PTR_ERR(fw);

	ret = espwl_parser_firmware(wpub, fw);
	if (ret) {
		espwl_err(wpub, "failed to parser firmware file\n");
		goto err_fw;
	}

	wpub->fw_state = ESP_FW_LOADING;
	/* download block task */
	blocks = wpub->fw.fw_pieces;
	for (seg = 0; seg < blocks; seg++) {
		fwblk = &wpub->fw.blocks[seg];

		espwl_dbg(wpub, ESPWL_DBG_FW,
			  "fw suit: segment[%d] len %d to addr 0x%08x\n", seg,
			  fwblk->data_len, fwblk->load_addr);

		ret = wpub->trans_ops->load_fw_section(wpub, fwblk);
		if (ret) {
			espwl_err(wpub,
				  "failed to write fw block into target\n");
			ret = -ECOMM;
			goto err_fw;
		}

		/* free */
		if (fwblk->data) {
			kfree(fwblk->data);
			fwblk->data = NULL;
			fwblk->data_len = 0;
			fwblk->load_addr = 0;
		}
	}

	wpub->fw_state = ESP_FW_DL_DONE;
	return 0;

err_fw:
	return ret;
}

int espwl_run_firmware(struct espwl *wpub)
{
	int ret = 0;

	ret = espwl_init_hw_params(wpub);
	if (ret) {
		espwl_err(wpub, "could not get hw params (%d)\n", ret);
		return ret;
	}

	/* set firmware state before core register */
	wpub->fw_state = ESP_NO_FW;
	init_waitqueue_head(&wpub->fw_write_waitq);

	ret = espwl_load_firmware(wpub);
	if (ret) {
		espwl_err(wpub, "could not run firmware file (%d)\n", ret);
		return ret;
	}

	if (wpub->fw_state == ESP_FW_DL_DONE) {
		//init_complete(&wpub->fw_req_run);
		ret = wpub->trans_ops->start_fw(wpub, wpub->fw.fw_magic,
						wpub->fw.start_addr);
		if (ret) {
			espwl_err(wpub, "running fw '%s' failed.\n",
				  wpub->hw_params.fw.file);
			return ret;
		}
	}

	espwl_dbg(wpub, ESPWL_DBG_FW, "running fw '%s' success.\n",
		  wpub->hw_params.fw.file);
	return ret;
}
EXPORT_SYMBOL(espwl_run_firmware);
