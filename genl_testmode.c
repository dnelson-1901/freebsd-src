// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */

#include <net/netlink.h>
#include <linux/firmware.h>

#include <uapi/linux/genetlink.h>
#include <net/genetlink.h>

#include "core.h"
#include "debug.h"
#include "genl_testmode.h"
#include "sip.h"
#include <linux/kernel.h>
#include <linux/completion.h>
#include "compat.h"

#include <linux/printk.h>
#ifndef pr_fmt
#define pr_fmt(fmt) KBUILD_MODNAME ": testmode: " fmt
#endif

static struct espwl *wpub_genl = NULL;

/* Full line including trailing \\n; avoids espwl_dbg format-string newline BUILD_BUG for dynamic text. */
static void espwl_tm_dbg_puts(const char *s)
{
#ifdef CONFIG_ESPWL_DEBUG
	if (!wpub_genl || !s)
		return;
	if (espwl_have_debug_level(ESPWL_DBG_TESTMODE))
		dev_printk(KERN_DEBUG, wpub_genl->dev, "%s", s);
#else
	(void)s;
#endif
}
static struct genl_info info_need_reply;

static const struct nla_policy espwl_tm_genl_policy[ESPWL_TM_GENL_ATTR_MAX +
						    1] = {
	[ESPWL_TM_GENL_ATTR_CMD] = { .type = NLA_U32 },
	[ESPWL_TM_GENL_ATTR_LEN] = { .type = NLA_U32 },
	[ESPWL_TM_GENL_ATTR_DATA] = { .type = NLA_BINARY, .len = 5000 },
	[ESPWL_TM_GENL_ATTR_STR] = { .type = NLA_NUL_STRING, .len = 256 - 1 },
};

u32 connected_nl = 0;

static int espwl_tm_cmd_reply(struct genl_info *info, u32 cmd_type,
			      char *reply_info);
extern void wifi_show_rx_cfo(u32 cnt);
extern void wifi_get_rx_stats(struct espwl_sip *sip);
extern void wifi_enable_rx_stats(bool enable);
extern void wifi_clear_rx_stats(void);
extern void wifi_enable_tx_stats(bool enable);
extern void wifi_clear_tx_stats(struct espwl_sip *sip);
extern void wifi_get_tx_stats(struct espwl_sip *sip);

#define REGISTER_REPLY(info)                             \
	memcpy((char *)&info_need_reply, (char *)(info), \
	       sizeof(struct genl_info))

static int espwl_tm_sip_send_cmd(struct sk_buff *skb)
{
	wpub_genl->trans_ops->cmd_enqueue(wpub_genl, skb, ENQUEUE_PRIOR_TAIL,
					  false);
	return 0;
}

static int espwl_tm_cmd_get_version(struct sk_buff *skb, struct genl_info *info)
{
#if (LINUX_VERSION_CODE >= KERNEL_VERSION(3, 8, 0))
	connected_nl = info->snd_portid;
#else
	connected_nl = info->snd_pid;
#endif
	espwl_dbg(wpub_genl, ESPWL_DBG_TESTMODE, "testmode: get_version\n");
	char *version_info;
	version_info = nla_data(info->attrs[ESPWL_TM_GENL_ATTR_STR]);
	// fill version_info with driver version info
	char version_str[32];
	snprintf(version_str, sizeof(version_str), "ESPWL_DRV_VER: %d.%d", 1,
		 0); //TODO: add actual version info
	version_info = version_str;

	return espwl_tm_cmd_reply(info, ESPWL_TM_GENL_CMD_GET_VERSION,
				  version_info);
}

static int espwl_tm_cmd_get_mcs_stats(struct sk_buff *skb,
				      struct genl_info *info)
{
#if (LINUX_VERSION_CODE >= KERNEL_VERSION(3, 8, 0))
	connected_nl = info->snd_portid;
#else
	connected_nl = info->snd_pid;
#endif
	espwl_dbg(wpub_genl, ESPWL_DBG_TESTMODE, "testmode: get_mcs_stats\n");
	espwl_sip_print_rx_mcs_stats(wpub_genl);

	return 0;
}

static int espwl_tm_cmd_clear_mcs_stats(struct sk_buff *skb,
					struct genl_info *info)
{
#if (LINUX_VERSION_CODE >= KERNEL_VERSION(3, 8, 0))
	connected_nl = info->snd_portid;
#else
	connected_nl = info->snd_pid;
#endif
	espwl_dbg(wpub_genl, ESPWL_DBG_TESTMODE, "testmode: clear_mcs_stats\n");
	espwl_sip_clear_rx_mcs_stats();
	if (wpub_genl)
		espwl_info(wpub_genl, "testmode: rx_mcs_stats cleared\n");

	return 0;
}

static int espwl_tm_cmd_get_tx_credits(struct sk_buff *skb,
				       struct genl_info *info)
{
#if (LINUX_VERSION_CODE >= KERNEL_VERSION(3, 8, 0))
	connected_nl = info->snd_portid;
#else
	connected_nl = info->snd_pid;
#endif
	espwl_dbg(wpub_genl, ESPWL_DBG_TESTMODE, "testmode: get_tx_credits\n");

	if (wpub_genl && wpub_genl->esp_sip) {
		struct espwl_sip *sip = wpub_genl->esp_sip;
		int tx_queue_fw = atomic_read(&sip->tx_queue_fw);
		int tx_credits = atomic_read(&sip->tx_credits);

		espwl_info(
			wpub_genl,
			"testmode: tx_credits tx_queue_fw=%d tx_credits=%d\n",
			tx_queue_fw, tx_credits);
	} else {
		pr_warn("get_tx_credits: wpub or esp_sip is NULL\n");
	}

	return 0;
}

/* Separate stack frames: switch cases would otherwise merge large locals in one frame. */
static noinline void
espwl_tm_debug_evt_handle_hex(struct sip_evt_debug *debug_evt, char *reply_str,
			      size_t reply_sz)
{
	char hex_buf[256] = { 0 };
	char line[384];
	int i;
	int hex_len = 0;

	for (i = 0; i < debug_evt->len && hex_len < (int)sizeof(hex_buf) - 3;
	     i++) {
		hex_len += snprintf(hex_buf + hex_len,
				    sizeof(hex_buf) - hex_len, "%02x ",
				    debug_evt->results[i]);
	}
	hex_buf[hex_len] = '\0';
	snprintf(line, sizeof(line),
		 "testmode: debug_evt cmd=%d len=%d data_hex=%s\n",
		 debug_evt->cmd, debug_evt->len, hex_buf);
	espwl_tm_dbg_puts(line);
	snprintf(reply_str, reply_sz, "cmd %d, len %d, data(hex): %s",
		 debug_evt->cmd, debug_evt->len, hex_buf);
}

static noinline void
espwl_tm_debug_evt_handle_string(struct sip_evt_debug *debug_evt,
				 char *reply_str, size_t reply_sz)
{
	char line[384];

	snprintf(line, sizeof(line),
		 "testmode: debug_evt cmd=%d len=%d data=%s\n", debug_evt->cmd,
		 debug_evt->len, debug_evt->results);
	espwl_tm_dbg_puts(line);
	snprintf(reply_str, reply_sz, "cmd %d, len %d, data %s", debug_evt->cmd,
		 debug_evt->len, debug_evt->results);
}

static noinline void
espwl_tm_debug_evt_handle_txset(struct sip_evt_debug *debug_evt,
				char *reply_str, size_t reply_sz)
{
	char line[384];
	size_t n = min_t(size_t, debug_evt->len, reply_sz - 1);

	snprintf(line, sizeof(line),
		 "testmode: debug_evt cmd=%d len=%d txset %.*s\n",
		 debug_evt->cmd, debug_evt->len, (int)n, debug_evt->results);
	espwl_tm_dbg_puts(line);

	if (debug_evt->len > 0) {
		snprintf(reply_str, reply_sz, "%.*s", (int)n,
			 debug_evt->results);
	} else {
		snprintf(reply_str, reply_sz, "txset err: empty fw evt");
	}
}

static noinline void
espwl_tm_debug_evt_handle_txrx(struct sip_evt_debug *debug_evt)
{
	char line[128];
	struct espwl_genl_txrx_stats_cmd *txrx_stats_cmd =
		(struct espwl_genl_txrx_stats_cmd *)debug_evt->results;

	snprintf(line, sizeof(line),
		 "testmode: debug_evt cmd=%d len=%d txrx_stats\n",
		 debug_evt->cmd, debug_evt->len);
	espwl_tm_dbg_puts(line);

	if (txrx_stats_cmd->type == ESPWL_TM_GENL_DEBUG_CMD_STATS_GET) {
		if (!wpub_genl || !wpub_genl->esp_sip) {
			pr_warn("testmode: txrx_stats wpub or esp_sip is NULL\n");
			return;
		}
		if (txrx_stats_cmd->txrx == ESPWL_TM_GENL_DEBUG_CMD_STATS_RX) {
			wifi_get_rx_stats(wpub_genl->esp_sip);
		} else if (txrx_stats_cmd->txrx ==
			   ESPWL_TM_GENL_DEBUG_CMD_STATS_TX) {
			wifi_get_tx_stats(wpub_genl->esp_sip);
		}
	}
}

static noinline void
espwl_tm_debug_evt_handle_default(struct sip_evt_debug *debug_evt,
				  char *reply_str, size_t reply_sz)
{
	char line[128];
	size_t n;

	snprintf(line, sizeof(line),
		 "testmode: debug_evt cmd=%d len=%d default\n", debug_evt->cmd,
		 debug_evt->len);
	espwl_tm_dbg_puts(line);
	n = min_t(size_t, debug_evt->len, reply_sz - 1);
	memcpy(reply_str, debug_evt->results, n);
	reply_str[n] = '\0';
}

int espwl_tm_debug_evt_process(struct sip_evt_debug *debug_evt)
{
	char reply_str[512] = { 0 };

	switch (debug_evt->cmd) {
	case DEBUG_CMD_HEX:
		espwl_tm_debug_evt_handle_hex(debug_evt, reply_str,
					      sizeof(reply_str));
		break;
	case DEBUG_CMD_STRING:
		espwl_tm_debug_evt_handle_string(debug_evt, reply_str,
						 sizeof(reply_str));
		break;
	case DEBUG_CMD_TXRX_STATS:
		espwl_tm_debug_evt_handle_txrx(debug_evt);
		break;
	case DEBUG_CMD_TXSET:
		espwl_tm_debug_evt_handle_txset(debug_evt, reply_str,
						sizeof(reply_str));
		break;
	default:
		espwl_tm_debug_evt_handle_default(debug_evt, reply_str,
						  sizeof(reply_str));
		break;
	}
	espwl_tm_cmd_reply(&info_need_reply, info_need_reply.genlhdr->cmd,
			   reply_str);
	return 0;
}

int espwl_tm_reg_evt_process(struct sip_evt_reg *reg_evt)
{
	char reply_str[100] = { 0 };
	snprintf(reply_str, sizeof(reply_str),
		 "REG %s: addr 0x%08x, value 0x%08x",
		 reg_evt->cmd == SIP_CMD_READ_REG ? "READ" : "WRITE",
		 reg_evt->addr, reg_evt->val);
	espwl_tm_cmd_reply(&info_need_reply, info_need_reply.genlhdr->cmd,
			   reply_str);
	return 0;
}
static int espwl_tm_cmd_debug(struct sk_buff *skb, struct genl_info *info)
{
#if (LINUX_VERSION_CODE >= KERNEL_VERSION(3, 8, 0))
	connected_nl = info->snd_portid;
#else
	connected_nl = info->snd_pid;
#endif
	DECLARE_COMPLETION(cmd_debug_completion);
	struct espwl_sif_ctrl *sctrl = wpub_genl->esp_sip->sctrl;
	sctrl->gl_tm_debug_cplx = &cmd_debug_completion;

	espwl_dbg(wpub_genl, ESPWL_DBG_TESTMODE, "testmode: cmd_debug\n");
	struct sip_cmd_debug *dbgcmd;
	u32 data_len = 0;

	// Get data length first
	if (info->attrs[ESPWL_TM_GENL_ATTR_LEN]) {
		data_len = nla_get_u32(info->attrs[ESPWL_TM_GENL_ATTR_LEN]);
	}

	skb = wpub_genl->trans_ops->alloc_ctrl_skb(
		wpub_genl,
		sizeof(struct sip_cmd_debug) + data_len +
			sizeof(struct sip_hdr),
		SIP_CMD_DEBUG);
	if (!skb) {
		return -1;
	}
	dbgcmd = (struct sip_cmd_debug *)(skb->data + sizeof(struct sip_hdr));

	if (info->attrs[ESPWL_TM_GENL_ATTR_CMD]) {
		dbgcmd->cmd = nla_get_u32(info->attrs[ESPWL_TM_GENL_ATTR_CMD]);
	}

	if (info->attrs[ESPWL_TM_GENL_ATTR_LEN]) {
		dbgcmd->len = nla_get_u32(info->attrs[ESPWL_TM_GENL_ATTR_LEN]);
	}

	if (info->attrs[ESPWL_TM_GENL_ATTR_DATA] && data_len > 0) {
		memcpy(dbgcmd->data,
		       nla_data(info->attrs[ESPWL_TM_GENL_ATTR_DATA]),
		       data_len);
	}

	if (dbgcmd->cmd == DEBUG_CMD_HEX) {
		char line[384];
		int pos = 0;
		unsigned int i;

		pos = snprintf(line, sizeof(line),
			       "testmode: cmd_debug cmd=%u len=%u data_hex=",
			       dbgcmd->cmd, dbgcmd->len);
		if (pos < 0)
			pos = 0;
		for (i = 0; i < dbgcmd->len && pos < (int)sizeof(line) - 4; i++)
			pos += snprintf(line + pos, sizeof(line) - pos, "%02x ",
					dbgcmd->data[i]);
		snprintf(line + pos, sizeof(line) - pos, "\n");
		espwl_tm_dbg_puts(line);
	} else if (dbgcmd->cmd == DEBUG_CMD_STRING) {
		char line[512];

		snprintf(line, sizeof(line),
			 "testmode: cmd_debug cmd=%u len=%u data=%.*s\n",
			 dbgcmd->cmd, dbgcmd->len, (int)dbgcmd->len,
			 dbgcmd->data);
		espwl_tm_dbg_puts(line);
	} else if (dbgcmd->cmd == DEBUG_CMD_TXRX_STATS) {
		struct espwl_genl_txrx_stats_cmd *txrx_stats_cmd =
			(struct espwl_genl_txrx_stats_cmd *)dbgcmd->data;

		if (txrx_stats_cmd->type == ESPWL_TM_GENL_DEBUG_CMD_STATS_GET) {
			/* tx/rx stats are printed in feedback event handler */
		} else if (txrx_stats_cmd->type ==
			   ESPWL_TM_GENL_DEBUG_CMD_STATS_SET) {
			if (txrx_stats_cmd->txrx ==
			    ESPWL_TM_GENL_DEBUG_CMD_STATS_RX) {
				if (txrx_stats_cmd->type ==
				    ESPWL_TM_GENL_DEBUG_CMD_STATS_SET) {
					if (txrx_stats_cmd->action ==
					    ESPWL_TM_GENL_DEBUG_CMD_STATS_ON) {
						wifi_enable_rx_stats(true);
					} else if (txrx_stats_cmd->action ==
						   ESPWL_TM_GENL_DEBUG_CMD_STATS_OFF) {
						wifi_enable_rx_stats(false);
					} else if (txrx_stats_cmd->action ==
						   ESPWL_TM_GENL_DEBUG_CMD_STATS_CLEAR) {
						wifi_clear_rx_stats();
					}
				}
			} else if (txrx_stats_cmd->txrx ==
				   ESPWL_TM_GENL_DEBUG_CMD_STATS_TX) {
				if (txrx_stats_cmd->action ==
				    ESPWL_TM_GENL_DEBUG_CMD_STATS_ON) {
					wifi_enable_tx_stats(true);
				} else if (txrx_stats_cmd->action ==
					   ESPWL_TM_GENL_DEBUG_CMD_STATS_OFF) {
					wifi_enable_tx_stats(false);
				} else if (txrx_stats_cmd->action ==
					   ESPWL_TM_GENL_DEBUG_CMD_STATS_CLEAR) {
					wifi_clear_tx_stats(wpub_genl->esp_sip);
				}
			}
		}
	} else if (dbgcmd->cmd == DEBUG_CMD_CFO) {
		struct espwl_genl_cfo_cmd *cfo_cmd =
			(struct espwl_genl_cfo_cmd *)dbgcmd->data;
		if (cfo_cmd->cnt > 0) {
			wifi_show_rx_cfo(cfo_cmd->cnt);
		}
	} else {
		char line[128];

		snprintf(line, sizeof(line),
			 "testmode: cmd_debug cmd=%u len=%u data_u32=0x%x\n",
			 dbgcmd->cmd, dbgcmd->len, *((u32 *)dbgcmd->data));
		espwl_tm_dbg_puts(line);
	}

	espwl_tm_sip_send_cmd(skb);

	//save info_need_reply for reply event
	REGISTER_REPLY(info);

	if (wait_for_completion_timeout(&cmd_debug_completion, 3 * HZ) == 0) {
		if (wpub_genl)
			espwl_warn(
				wpub_genl,
				"testmode: debug_completion status=timeout\n");
		else
			pr_warn("debug_completion status=timeout\n");
		espwl_tm_cmd_reply(info, info->genlhdr->cmd,
				   "cmd reply timeout");
	} else {
		espwl_dbg(wpub_genl, ESPWL_DBG_TESTMODE,
			  "testmode: debug_completion status=ok\n");
	}
	sctrl->gl_tm_debug_cplx = NULL;
	return 0;
}

static int espwl_tm_cmd_reg_read(struct sk_buff *skb, struct genl_info *info)
{
#if (LINUX_VERSION_CODE >= KERNEL_VERSION(3, 8, 0))
	connected_nl = info->snd_portid;
#else
	connected_nl = info->snd_pid;
#endif
	DECLARE_COMPLETION(cmd_reg_read_completion);
	struct espwl_sif_ctrl *sctrl = wpub_genl->esp_sip->sctrl;
	sctrl->gl_tm_debug_cplx = &cmd_reg_read_completion;
	u32 reg_addr = 0;

	// Get register address from data
	if (info->attrs[ESPWL_TM_GENL_ATTR_DATA]) {
		reg_addr =
			*(u32 *)nla_data(info->attrs[ESPWL_TM_GENL_ATTR_DATA]);
		espwl_dbg(wpub_genl, ESPWL_DBG_TESTMODE,
			  "testmode: reg_read addr=0x%08x\n", reg_addr);
	} else {
		if (wpub_genl)
			espwl_err(wpub_genl,
				  "testmode: reg_read invalid address attr\n");
		else
			pr_err("reg_read invalid address attr\n");
		return espwl_tm_cmd_reply(info, ESPWL_TM_GENL_CMD_REG_READ,
					  "Error: invalid register address");
	}

	skb = wpub_genl->trans_ops->alloc_ctrl_skb(
		wpub_genl, sizeof(u32) + sizeof(struct sip_hdr),
		SIP_CMD_READ_REG);
	if (!skb) {
		if (wpub_genl)
			espwl_err(wpub_genl,
				  "testmode: reg_read skb alloc failed\n");
		else
			pr_err("reg_read skb alloc failed\n");
		return espwl_tm_cmd_reply(info, ESPWL_TM_GENL_CMD_REG_READ,
					  "Error: failed to allocate memory");
	}

	*(u32 *)(skb->data + sizeof(struct sip_hdr)) = reg_addr;

	espwl_tm_sip_send_cmd(skb);

	REGISTER_REPLY(info);

	if (wait_for_completion_timeout(&cmd_reg_read_completion, 3 * HZ) ==
	    0) {
		if (wpub_genl)
			espwl_warn(
				wpub_genl,
				"testmode: reg_read_completion status=timeout\n");
		else
			pr_warn("reg_read_completion status=timeout\n");
		espwl_tm_cmd_reply(info, info->genlhdr->cmd,
				   "cmd reply timeout");
	}
	sctrl->gl_tm_debug_cplx = NULL;

	return 0;
}

static int espwl_tm_cmd_reg_write(struct sk_buff *skb, struct genl_info *info)
{
#if (LINUX_VERSION_CODE >= KERNEL_VERSION(3, 8, 0))
	connected_nl = info->snd_portid;
#else
	connected_nl = info->snd_pid;
#endif
	DECLARE_COMPLETION(cmd_reg_write_completion);
	struct espwl_sif_ctrl *sctrl = wpub_genl->esp_sip->sctrl;
	sctrl->gl_tm_debug_cplx = &cmd_reg_write_completion;

	espwl_dbg(wpub_genl, ESPWL_DBG_TESTMODE, "testmode: reg_write\n");

	struct sip_cmd_write_reg *cmd;
	u32 data_len = 0;
	if (!info->attrs[ESPWL_TM_GENL_ATTR_DATA]) {
		if (wpub_genl)
			espwl_err(wpub_genl,
				  "testmode: reg_write invalid data attr\n");
		else
			pr_err("reg_write invalid data attr\n");
		return espwl_tm_cmd_reply(
			info, ESPWL_TM_GENL_CMD_REG_WRITE,
			"Error: invalid register address and value");
	}

	if (info->attrs[ESPWL_TM_GENL_ATTR_LEN]) {
		data_len = nla_get_u32(info->attrs[ESPWL_TM_GENL_ATTR_LEN]);
	}

	skb = wpub_genl->trans_ops->alloc_ctrl_skb(
		wpub_genl,
		sizeof(struct sip_cmd_write_reg) + sizeof(struct sip_hdr),
		SIP_CMD_WRITE_REG);
	if (!skb) {
		if (wpub_genl)
			espwl_err(wpub_genl,
				  "testmode: reg_write skb alloc failed\n");
		else
			pr_err("reg_write skb alloc failed\n");
		return espwl_tm_cmd_reply(info, ESPWL_TM_GENL_CMD_REG_WRITE,
					  "Error: failed to allocate memory");
	}

	cmd = (struct sip_cmd_write_reg *)(skb->data + sizeof(struct sip_hdr));

	if (info->attrs[ESPWL_TM_GENL_ATTR_DATA] && data_len > 0) {
		memcpy((void *)cmd,
		       nla_data(info->attrs[ESPWL_TM_GENL_ATTR_DATA]),
		       data_len);
	}
	struct {
		u32 addr;
		u32 val;
		// u32 bit_value;
	} *regcmd = (void *)cmd;

	espwl_dbg(wpub_genl, ESPWL_DBG_TESTMODE,
		  "testmode: reg_write addr=0x%x val=0x%x\n", regcmd->addr,
		  regcmd->val);

	espwl_tm_sip_send_cmd(skb);

	REGISTER_REPLY(info);
	if (wait_for_completion_timeout(&cmd_reg_write_completion, 3 * HZ) ==
	    0) {
		if (wpub_genl)
			espwl_warn(
				wpub_genl,
				"testmode: reg_write_completion status=timeout\n");
		else
			pr_warn("reg_write_completion status=timeout\n");
		espwl_tm_cmd_reply(info, info->genlhdr->cmd,
				   "cmd reply timeout");
	} else {
		espwl_dbg(wpub_genl, ESPWL_DBG_TESTMODE,
			  "testmode: reg_write_completion status=ok\n");
	}
	sctrl->gl_tm_debug_cplx = NULL;
	return 0;
}

static int espwl_tm_cmd_wifi(struct sk_buff *skb, struct genl_info *info)
{
#if (LINUX_VERSION_CODE >= KERNEL_VERSION(3, 8, 0))
	connected_nl = info->snd_portid;
#else
	connected_nl = info->snd_pid;
#endif
	DECLARE_COMPLETION(cmd_wifi_completion);
	struct espwl_sif_ctrl *sctrl = wpub_genl->esp_sip->sctrl;
	sctrl->gl_tm_debug_cplx = &cmd_wifi_completion;

	espwl_dbg(wpub_genl, ESPWL_DBG_TESTMODE, "testmode: wifi_cmd\n");

	struct sip_cmd_debug *cmd;
	u32 data_len = 0;
	u32 sub_cmd = 0;

	if (!info->attrs[ESPWL_TM_GENL_ATTR_DATA]) {
		if (wpub_genl)
			espwl_err(wpub_genl,
				  "testmode: wifi_cmd invalid data attr\n");
		else
			pr_err("wifi_cmd invalid data attr\n");
		return espwl_tm_cmd_reply(info, ESPWL_TM_GENL_CMD_WIFI,
					  "Error: invalid data");
	}

	if (info->attrs[ESPWL_TM_GENL_ATTR_CMD]) {
		sub_cmd = nla_get_u32(info->attrs[ESPWL_TM_GENL_ATTR_CMD]);
	}

	if (info->attrs[ESPWL_TM_GENL_ATTR_LEN]) {
		data_len = nla_get_u32(info->attrs[ESPWL_TM_GENL_ATTR_LEN]);
	}

	skb = wpub_genl->trans_ops->alloc_ctrl_skb(
		wpub_genl,
		sizeof(struct sip_cmd_debug) + data_len +
			sizeof(struct sip_hdr),
		SIP_CMD_WIFI);
	if (!skb) {
		if (wpub_genl)
			espwl_err(wpub_genl,
				  "testmode: wifi_cmd skb alloc failed\n");
		else
			pr_err("wifi_cmd skb alloc failed\n");
		return espwl_tm_cmd_reply(info, ESPWL_TM_GENL_CMD_WIFI,
					  "Error: failed to allocate memory");
	}

	cmd = (struct sip_cmd_debug *)(skb->data + sizeof(struct sip_hdr));

	cmd->cmd = sub_cmd;
	cmd->len = data_len;

	if (info->attrs[ESPWL_TM_GENL_ATTR_DATA] && data_len > 0) {
		memcpy(cmd->data,
		       nla_data(info->attrs[ESPWL_TM_GENL_ATTR_DATA]),
		       data_len);
	}

	if (sub_cmd == WIFI_CMD_TX_POWER) {
		struct {
			s32 mcs;
			u8 rate; // espwl_phy_rate_t
			s32 power;
			s32 bw;
		} *tx_pwr = (void *)cmd->data;
		espwl_dbg(
			wpub_genl, ESPWL_DBG_TESTMODE,
			"testmode: wifi_cmd tx_power mcs=%d rate=0x%02x power=%d bw=%d\n",
			tx_pwr->mcs, tx_pwr->rate, tx_pwr->power, tx_pwr->bw);
	}

	espwl_tm_sip_send_cmd(skb);

	REGISTER_REPLY(info);
	if (wait_for_completion_timeout(&cmd_wifi_completion, 3 * HZ) == 0) {
		if (wpub_genl)
			espwl_warn(
				wpub_genl,
				"testmode: wifi_completion status=timeout\n");
		else
			pr_warn("wifi_completion status=timeout\n");
		espwl_tm_cmd_reply(info, info->genlhdr->cmd,
				   "cmd reply timeout");
	} else {
		espwl_dbg(wpub_genl, ESPWL_DBG_TESTMODE,
			  "testmode: wifi_completion status=ok\n");
	}
	sctrl->gl_tm_debug_cplx = NULL;
	return 0;
}

//Generic Netlink Operations
static struct genl_ops espwl_tm_ops[] = {
	{
		.cmd = ESPWL_TM_GENL_CMD_GET_VERSION, //cmd id from 1
		// .validate = GENL_DONT_VALIDATE_STRICT, //strict validation, allow attribute mismatch policy(
		//will report error at net/netlink/genetlink.c:383 genl_register_family)
		.doit = espwl_tm_cmd_get_version,
		.flags = GENL_ADMIN_PERM |
			 GENL_CMD_CAP_DO, //this command need admin permission
	},
	{
		.cmd = ESPWL_TM_GENL_CMD_DEBUG,
		.doit = espwl_tm_cmd_debug,
		.flags = GENL_ADMIN_PERM | GENL_CMD_CAP_DO,
	},
	{
		.cmd = ESPWL_TM_GENL_CMD_REG_READ,
		.doit = espwl_tm_cmd_reg_read,
		.flags = GENL_ADMIN_PERM | GENL_CMD_CAP_DO,
	},
	{
		.cmd = ESPWL_TM_GENL_CMD_REG_WRITE,
		.doit = espwl_tm_cmd_reg_write,
		.flags = GENL_ADMIN_PERM | GENL_CMD_CAP_DO,
	},
	{
		.cmd = ESPWL_TM_GENL_CMD_GET_MCS_STATS,
		.doit = espwl_tm_cmd_get_mcs_stats,
		.flags = GENL_ADMIN_PERM | GENL_CMD_CAP_DO,
	},
	{
		.cmd = ESPWL_TM_GENL_CMD_CLEAR_MCS_STATS,
		.doit = espwl_tm_cmd_clear_mcs_stats,
		.flags = GENL_ADMIN_PERM | GENL_CMD_CAP_DO,
	},
	{
		.cmd = ESPWL_TM_GENL_CMD_GET_TX_CREDITS,
		.doit = espwl_tm_cmd_get_tx_credits,
		.flags = GENL_ADMIN_PERM | GENL_CMD_CAP_DO,
	},
	{
		.cmd = ESPWL_TM_GENL_CMD_WIFI,
		.doit = espwl_tm_cmd_wifi,
		.flags = GENL_ADMIN_PERM | GENL_CMD_CAP_DO,
	}
	// {
	// 	.cmd = ESPWL_TM_CMD_UTF_STOP,
	// 	// .doit = espwl_tm_cmd_utf_stop,
	// 	.flags = GENL_ADMIN_PERM | GENL_CMD_CAP_DO,
	// },
	// {
	// 	.cmd = ESPWL_TM_CMD_WMI,
	// 	// .doit = espwl_tm_cmd_wmi,
	// 	.flags = GENL_ADMIN_PERM | GENL_CMD_CAP_DO,
	// },
};

//Generic Netlink Family
static struct genl_family espwl_tm_genl_family = {
	.hdrsize = 0,
	.name = "espwl_testmode",
	.version = 1,
	.maxattr = ESPWL_TM_GENL_ATTR_MAX,
	//.id = GENL_ID_GENERATE,
	.ops = espwl_tm_ops,
	.n_ops = ARRAY_SIZE(espwl_tm_ops),
	ESPWL_GENL_RESV_OP(0).policy = espwl_tm_genl_policy,
};

int espwl_tm_cmd_reply_event(char *reply_str)
{
	if (wpub_genl)
		espwl_dbg(wpub_genl, ESPWL_DBG_TESTMODE,
			  "testmode: reply_event cmd=%d str=%s\n",
			  info_need_reply.genlhdr->cmd, reply_str);
	espwl_tm_cmd_reply(&info_need_reply, info_need_reply.genlhdr->cmd,
			   reply_str);
	return 0;
}

static int espwl_tm_cmd_reply(struct genl_info *info, u32 cmd_type,
			      char *reply_info)
{
	struct sk_buff *skb;
	void *hdr;

	/*directly send ask_info to target, and waiting for report*/
	skb = nlmsg_new(NLMSG_DEFAULT_SIZE, GFP_KERNEL);
	if (skb == NULL)
		goto out;

#if (LINUX_VERSION_CODE >= KERNEL_VERSION(3, 8, 0))
	hdr = genlmsg_put(skb, info->snd_portid, info->snd_seq,
			  &espwl_tm_genl_family, 0, cmd_type);
#else
	hdr = genlmsg_put(skb, info->snd_pid, info->snd_seq,
			  &espwl_tm_genl_family, 0, cmd_type);
#endif
	if (hdr == NULL)
		goto nla_put_failure;

#if (LINUX_VERSION_CODE >= KERNEL_VERSION(3, 6, 0))
	nla_put_string(skb, ESPWL_TM_GENL_ATTR_STR, reply_info);
#else
	NLA_PUT_STRING(skb, ESPWL_TM_GENL_ATTR_STR, reply_info);
#endif

	genlmsg_end(skb, hdr);
	genlmsg_reply(skb, info); //send reply
	return 0;

nla_put_failure:
	nlmsg_free(skb);
out:
	// OUT_DONE();
	return -EINVAL;
}

static int espwl_tm_netlink_notify(struct notifier_block *nb,
				   unsigned long state, void *_notify)
{
	struct netlink_notify *notify = _notify;

	if (state != NETLINK_URELEASE)
		return NOTIFY_DONE;
#if (LINUX_VERSION_CODE >= KERNEL_VERSION(3, 8, 0))
	if (notify->portid == connected_nl)
#else
	if (notify->pid == connected_nl)
#endif
	{
		connected_nl = 0;
	}
	return NOTIFY_DONE;
}

static struct notifier_block espwl_tm_netlink_notifier = {
	.notifier_call = espwl_tm_netlink_notify,
};

int espwl_tm_genl_init(struct espwl *wpub)
{
	int rc;

	wpub_genl = wpub;

	connected_nl = 0;

	rc = genl_register_family(&espwl_tm_genl_family);
	if (rc)
		goto failure;

	rc = netlink_register_notifier(&espwl_tm_netlink_notifier);
	if (rc)
		goto failure;

	espwl_info(wpub, "testmode: netlink initialized\n");
	espwl_dbg(wpub, ESPWL_DBG_TESTMODE, "testmode: netlink ready\n");
	return 0;

failure:
	if (wpub_genl)
		espwl_err(wpub_genl, "testmode: init failed in %s rc=%d\n",
			  __func__, rc);
	else
		pr_err("init failed in %s rc=%d\n", __func__, rc);
	return -EINVAL;
}

void espwl_tm_genl_exit(void)
{
	int ret;

	netlink_unregister_notifier(&espwl_tm_netlink_notifier);

	ret = genl_unregister_family(&espwl_tm_genl_family);
	if (ret && wpub_genl)
		espwl_warn(wpub_genl, "testmode: unregister family ret=%d\n",
			   ret);

	if (wpub_genl)
		espwl_info(wpub_genl, "testmode: netlink closing\n");
	if (wpub_genl)
		espwl_dbg(wpub_genl, ESPWL_DBG_TESTMODE,
			  "testmode: netlink closed\n");
}
