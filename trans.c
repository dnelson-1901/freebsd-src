// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */

#include "core.h"
#include "debug.h"
#include "trans.h"

void espwl_trans_write32(struct espwl *wpub, u32 ofs, u32 val)
{
	//trace_espwl_trans_iowrite32()
	espwl_hif_write32(wpub, ofs, val);
}
EXPORT_SYMBOL(espwl_trans_write32);

void espwl_trans_write64(struct espwl *wpub, u64 ofs, u64 val)
{
	espwl_trans_write32(wpub, ofs, lower_32_bits(val));
	espwl_trans_write32(wpub, ofs + 4, upper_32_bits(val));
}
EXPORT_SYMBOL(espwl_trans_write64);

u32 espwl_trans_read32(struct espwl *wpub, u32 ofs)
{
	u32 val = espwl_hif_read32(wpub, ofs);
	//trance_espwl_trans_ioread32()

	return val;
}
EXPORT_SYMBOL(espwl_trans_read32);

#define ESPWL_POLL_INTERVAL 10 /* microseconds */

int espwl_trans_poll_bit(struct espwl *wpub, u32 addr, u32 bits, u32 mask,
			 int timeout)
{
	int t = 0;

	do {
		if ((espwl_trans_read32(wpub, addr) & mask) == (bits & mask))
			return t;
		udelay(ESPWL_POLL_INTERVAL);
		t += ESPWL_POLL_INTERVAL;
	} while (t < timeout);

	return -ETIMEDOUT;
}
EXPORT_SYMBOL(espwl_trans_poll_bit);

const char *espwl_get_cmd_string(struct espwl *wpub, u32 id)
{
	return "UNKNOWN";
}
EXPORT_SYMBOL(espwl_get_cmd_string);

#define HOST_COMPLETE_TIMEOUT (2 * HZ)

static int espwl_trans_txq_send_hcmd_sync(struct espwl *wpub,
					  struct espwl_host_cmd *cmd)
{
	const char *cmd_str = espwl_get_cmd_string(wpub, cmd->id);
	struct espwl_txq *txq = wpub->txqs.txq[wpub->txqs.cmd.q_id];
	int cmd_idx;
	int ret;

	espwl_info(wpub, "Sending sync command %s\n", cmd_str);

	if (WARN(test_and_set_bit(STATUS_SYNC_HCMD_ACTIVE, &wpub->status),
		 "Command %s: a command is already active!\n", cmd_str))
		return -EIO;

	espwl_info(wpub, "Setting HCMD_ACTIVE for command %s\n", cmd_str);

	cmd_idx = wpub->trans_ops->send_cmd(wpub, cmd);
	if (cmd_idx < 0) {
		ret = cmd_idx;
		clear_bit(STATUS_SYNC_HCMD_ACTIVE, &wpub->status);
		espwl_err(wpub, "Error sending %s: enqueue_hcmd failed: %d\n",
			  cmd_str, ret);
		return ret;
	}

	ret = wait_event_timeout(wpub->wait_command_queue,
				 !test_bit(STATUS_SYNC_HCMD_ACTIVE,
					   &wpub->status),
				 HOST_COMPLETE_TIMEOUT);
	if (!ret) {
		espwl_err(wpub, "Error sending %s: timeout after %dms.\n",
			  cmd_str, ret);
		clear_bit(STATUS_SYNC_HCMD_ACTIVE, &wpub->status);
		ret = -ETIMEDOUT;
		goto cancel;
	}

	if ((cmd->flags & CMD_WANT_SKB) && !cmd->resp_pkt) {
		espwl_err(wpub, "Error: Response NULL in '%s'\n", cmd_str);
		ret = -EIO;
		goto cancel;
	}
	return 0;

cancel:
	if (cmd->flags & CMD_WANT_SKB) {
		txq->entries[cmd_idx].meta.flags &= ~CMD_WANT_SKB;
	}

	if (cmd->resp_pkt) {
		espwl_free_resp(cmd);
		cmd->resp_pkt = NULL;
	}
	return ret;
}

int espwl_trans_txq_send_hcmd(struct espwl *wpub, struct espwl_host_cmd *cmd)
{
	if (cmd->flags & CMD_ASYNC) {
		int ret;
		/* An asynchronous command can not expect an SKB to be set */
		if (WARN_ON(cmd->flags & CMD_WANT_SKB))
			return -EINVAL;

		ret = wpub->trans_ops->send_cmd(wpub, cmd);
		if (ret < 0) {
			espwl_err(wpub,
				  "Error sending %s: enqueue hcmd failed: %d\n",
				  espwl_get_cmd_string(wpub, cmd->id), ret);
			return ret;
		}
		return 0;
	}

	return espwl_trans_txq_send_hcmd_sync(wpub, cmd);
}

int espwl_trans_send_cmd(struct espwl *wpub, struct espwl_host_cmd *cmd)
{
	int ret;

	if (!(cmd->flags & CMD_ASYNC))
		lock_map_acquire_read(&wpub->sync_cmd_lockdep_map);

	ret = espwl_trans_txq_send_hcmd(wpub, cmd);

	if (!(cmd->flags & CMD_ASYNC))
		lock_map_release(&wpub->sync_cmd_lockdep_map);

	if (WARN_ON((cmd->flags & CMD_WANT_SKB) && !ret && !cmd->resp_pkt))
		return -EIO;

	return ret;
}

static void espwl_parse_shared_mem(struct espwl *wpub,
				   struct espwl_rx_packet *pkt)
{
}

void espwl_get_shared_mem_conf(struct espwl *wpub)
{
	struct espwl_host_cmd cmd = {
		.flags = CMD_WANT_SKB,
		.data = NULL,
		.len = 0,
	};
	struct espwl_rx_packet *pkt;
	int ret;

	cmd.id = WIDE_ID(SYSTEM_GROUP, SHARED_MEM_CFG_CMD);

	ret = espwl_trans_send_cmd(wpub, &cmd);

	if (ret) {
		espwl_err(wpub, "Could not send the SMEM command: %d\n", ret);
		return;
	}

	pkt = cmd.resp_pkt;
	espwl_parse_shared_mem(wpub, pkt);
	espwl_dbg(wpub, ESPWL_DBG_TRANS,
		  "SHARED MEM CFG: got memory offsets/sizes\n");
	espwl_free_resp(&cmd);
}
EXPORT_SYMBOL(espwl_get_shared_mem_conf);
