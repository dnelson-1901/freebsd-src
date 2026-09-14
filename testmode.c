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
#include "testmode.h"

static const struct nla_policy espwl_tm_policy[ESPWL_TM_ATTR_MAX + 1] = {
	[ESPWL_TM_ATTR_CMD] = { .type = NLA_U32 },
	[ESPWL_TM_ATTR_DATA] = { .type = NLA_BINARY,
				 .len = ESPWL_TM_DATA_MAX_LEN },
	[ESPWL_TM_ATTR_WMI_CMDID] = { .type = NLA_U32 },
	[ESPWL_TM_ATTR_VERSION_MAJOR] = { .type = NLA_U32 },
	[ESPWL_TM_ATTR_VERSION_MINOR] = { .type = NLA_U32 },
};

static int espwl_tm_cmd_get_version(struct espwl *wpub, struct nlattr *tb[])
{
	struct sk_buff *skb;
	int ret;

	espwl_dbg(wpub, ESPWL_DBG_TESTMODE,
		  "testmode cmd get version_major %d version_minor %d\n",
		  ESPWL_TESTMODE_VERSION_MAJOR, ESPWL_TESTMODE_VERSION_MINOR);

	skb = cfg80211_testmode_alloc_reply_skb(wpub->hw->wiphy,
						nla_total_size(sizeof(u32)));
	if (!skb)
		return -ENOMEM;

	ret = nla_put_u32(skb, ESPWL_TM_ATTR_VERSION_MAJOR,
			  ESPWL_TESTMODE_VERSION_MAJOR);
	if (ret) {
		kfree_skb(skb);
		return ret;
	}

	ret = nla_put_u32(skb, ESPWL_TM_ATTR_VERSION_MINOR,
			  ESPWL_TESTMODE_VERSION_MINOR);
	if (ret) {
		kfree_skb(skb);
		return ret;
	}

	ret = nla_put_u32(skb, ESPWL_TM_ATTR_WMI_OP_VERSION,
			  wpub->normal_mode_fw.fw_file.wmi_op_version);
	if (ret) {
		kfree_skb(skb);
		return ret;
	}

	return cfg80211_testmode_reply(skb);
}

int espwl_tm_cmd(struct ieee80211_hw *hw, struct ieee80211_vif *vif, void *data,
		 int len)
{
	struct espwl *wpub = hw->priv;
	struct nlattr *tb[ESPWL_TM_ATTR_MAX + 1];
	int ret;

	ret = nla_parse_deprecated(tb, ESPWL_TM_ATTR_MAX, data, len,
				   espwl_tm_policy, NULL);
	if (ret)
		return ret;

	if (!tb[ESPWL_TM_ATTR_CMD])
		return -EINVAL;

	switch (nla_get_u32(tb[ESPWL_TM_ATTR_CMD])) {
	case ESPWL_TM_CMD_GET_VERSION:
		return espwl_tm_cmd_get_version(wpub, tb);
	case ESPWL_TM_CMD_UTF_START:
		return espwl_tm_cmd_utf_start(wpub, tb);
	case ESPWL_TM_CMD_UTF_STOP:
		return espwl_tm_cmd_utf_stop(wpub, tb);
	case ESPWL_TM_CMD_WMI:
		return espwl_tm_cmd_wmi(wpub, tb);
	default:
		return -EOPNOTSUPP;
	}
}

void espwl_testmode_destroy(struct espwl *wpub)
{
	mutex_lock(&wpub->conf_mutex);

	if (wpub->state != ESPWL_TRANS_FW_UTF) {
		/* UT firmware is not running, nothing to do */
		goto out;
	}

	__espwl_tm_cmd_utf_stop(wpub);

out:
	mutex_unlock(&wpub->conf_mutex);
}
