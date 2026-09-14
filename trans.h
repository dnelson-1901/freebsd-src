// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */
#ifndef __trans_h__
#define __trans_h__

#include <linux/ieee80211.h>
#include <linux/kernel.h>
#include "hw.h"
#include "fw.h"
#include "sip.h"

enum CMD_MODE {
	CMD_ASYNC = BIT(0),
	CMD_WANT_SKB = BIT(1),
};

enum espwl_trans_status {
	STATUS_SYNC_HCMD_ACTIVE,
};

#define WIDE_ID(group, opcode) (((group) << 8) | (opcode))
#define DEF_ID(opcode) ((1 << 8) | opcode)

#define SEQ_TO_QUEUE(s) (((s) >> 8) & 0x1f)
#define QUEUE_TO_SEQ(q) (((q) & 0x1f) << 8)
#define SEQ_TO_INDEX(s) ((s) & 0xff)
#define INDEX_TO_SEQ(i) ((i) & 0xff)

static inline u8 espwl_cmd_opcode(u32 cmd_id)
{
	return cmd_id & 0xFF;
}

static inline u8 espwl_cmd_groupid(u32 cmd_id)
{
	return ((cmd_id & 0xFF00) >> 8);
}

static inline u8 espwl_cmd_version(u32 cmd_id)
{
	return ((cmd_id & 0xFF0000) >> 16);
}

static inline u32 espwl_cmd_id(u8 opcode, u8 groupid, u8 version)
{
	return opcode + (groupid << 8) + (version << 16);
}

enum espwl_trans_command_groups {
	SYSTEM_GROUP = 0X0,
	MAC_CONF_GROUP = 0X1,
	PHY_OPS_GROUP = 0X2,
};

enum espwl_trans_cmds {
	FW_ALIVE_NOTICE = 0x1,
	REPLY_ERROR = 0x2,
	ECHO_CMD = 0x3,
	SHARED_MEM_CFG_CMD = 0x4,
};

/* command header format */
struct espwl_cmd_header {
	u8 cmd;
	u8 group_id;
	__le16 sequence;
	__le16 length;
	u8 reserved;
	u8 version;
} __packed;

#define DEF_CMD_PAYLOAD_SIZE 200

struct espwl_device_cmd {
	struct espwl_cmd_header hdr;
	u8 payload[DEF_CMD_PAYLOAD_SIZE];
} __packed;

struct espwl_device_tx_cmd {
	struct espwl_cmd_header hdr;
	u8 payload[];
} __packed;

struct espwl_dram_sec_info {
	__le32 pn_low;
	__le16 pn_high;
	__le16 aux_info;
} __packed;

struct espwl_tx_cmd {
	__le16 len;
	__le16 offload_assist;
	__le32 flags;
	struct espwl_dram_sec_info dram_info;
	__le32 rate_n_flags;
	struct ieee80211_hdr hdr[];
} __packed;

struct espwl_rx_packet {
	__le32 len_n_flags;
	struct espwl_cmd_header hdr;
	u8 data[];
} __packed;

/* Host command to the target */
struct espwl_host_cmd {
	const void *data;
	struct espwl_rx_packet *resp_pkt;
	unsigned long rx_page_addr;
	u32 rx_page_order;
	u32 flags;
	u32 id;
	u16 len;
	u8 dataflags;
};

static inline void espwl_free_resp(struct espwl_host_cmd *cmd)
{
	free_pages(cmd->rx_page_addr, cmd->rx_page_order);
}

/*
 * One Tx Queue
 */
struct espwl_cmd_metadata {
	/* only for SYNC commands, if the reply skb is wanted */
	struct espwl_host_cmd *source;
	u32 flags;
	u32 tbs;
};

#define ESPWL_NUM_TBS 25

struct espwl_tfd_tb {
	__le16 tb_len;
	__le64 addr;
} __packed;

struct espwl_pcie_tfd {
	__le16 num_tbs;
	struct espwl_tfd_tb tbs[ESPWL_NUM_TBS];
	__le32 __pad;
} __packed;

struct espwl_pcie_txq_entry {
	void *cmd;
	struct sk_buff *skb;
	/* buffer to free after command done */
	const void *free_buff;
	struct espwl_cmd_metadata meta;
};

struct espwl_txq {
	void *tfds;
	struct espwl_pcie_txq_entry *entries;
	/* lock for syncing changes on the queue */
	spinlock_t lock;

	int write_ptr;
	int read_ptr;
	dma_addr_t dma_addr;
	int n_window;
	u32 id;
	int low_mark;
	int high_mark;
};

/*
 * Transport Tx Queues
 */
#define ESPWL_MAX_TXQS 32

struct espwl_trans_txqs {
	unsigned long queue_used[BITS_TO_LONGS(ESPWL_MAX_TXQS)];
	unsigned long queue_stopped[BITS_TO_LONGS(ESPWL_MAX_TXQS)];
	struct espwl_txq *txq[ESPWL_MAX_TXQS];

	struct {
		u8 fifo;
		u8 q_id;
		unsigned int wdg_timeout;
	} cmd;

	struct {
		u8 max_tbs;
		u16 size;
		u8 addr_size;
	} tfd;
};

/*
 * Transport Ops - transport layer over HIF interface
 */
struct espwl_trans_ops {
	int (*send_cmd)(struct espwl *wpub, struct espwl_host_cmd *cmd);
	int (*tx)(struct espwl *wpub, struct sk_buff *skb,
		  struct espwl_device_tx_cmd *dev_cmd, int queue);
	void (*reclaim)(struct espwl *wpub, int queue, int ssn,
			struct sk_buff_head *skbs);
	int (*start_hw)(struct espwl *wpub);
	void (*stop_hw)(struct espwl *wpub);
	int (*load_fw_section)(struct espwl *wpub, struct esp_img_blk *block);
	int (*start_fw)(struct espwl *wpub, u32 magic, u32 app_addr);
	int (*send_sip_cmd)(struct espwl *wpub, enum sip_cmd_id cmd_id,
			    u8 *cmd_buf, u16 cmd_len);
	int (*cmd_enqueue)(struct espwl *wpub, struct sk_buff *skb, int prior,
			   bool force_espwl_wq);
	void (*tx_pkt_enqueue)(struct espwl *wpub, struct sk_buff *skb);
	struct sk_buff *(*alloc_ctrl_skb)(struct espwl *wpub, u16 len, u32 cid);
	void (*reclaim_tx_credits)(struct espwl *wpub);
	int (*poll_bootup_evt)(struct espwl_sif_ctrl *sifctrl);
	void (*active_timer_fw_msg)(struct espwl *wpub);
	bool (*rxfifo_ring1_rptr_wptr_equal_timeout)(struct espwl *wpub,
						     unsigned int timeout_ms);
};

enum espwl_trans_state {
	ESPWL_TRANS_NO_FW,
	ESPWL_TRANS_FW_STARTED,
	ESPWL_TRANS_FW_ALIVE,
	ESPWL_TRANS_FW_UTF,
};

/*
 * HIF - Host Interface for bus HAL (pci, sdio, usb, ...)
 */
struct espwl_hif_ops {
	u8 (*read8)(struct espwl *wpub, u32 address);
	u16 (*read16)(struct espwl *wpub, u32 address);
	u32 (*read32)(struct espwl *wpub, u32 address);
	void (*write8)(struct espwl *wpub, u32 address, u8 value);
	void (*write16)(struct espwl *wpub, u32 address, u16 value);
	void (*write32)(struct espwl *wpub, u32 address, u32 value);
	bool (*alloc_txbuff)(struct espwl *wpub,
			     struct sip_txbuff_addr *tx_addr,
			     struct sk_buff *tx_skb);
	void (*free_txbuff)(struct espwl *wpub,
			    struct sip_txbuff_addr *tx_addr);
	int (*common_write)(struct espwl_sip *sip, u8 *buf, u32 len, int sync);

	int (*suspend)(struct espwl *wpub);
	int (*resume)(struct espwl *wpub);
};

struct espwl;
void espwl_trans_write32(struct espwl *wpub, u32 ofs, u32 val);
void espwl_trans_write64(struct espwl *wpub, u64 ofs, u64 val);
u32 espwl_trans_read32(struct espwl *wpub, u32 ofs);
int espwl_trans_poll_bit(struct espwl *wpub, u32 addr, u32 bits, u32 mask,
			 int timeout);
const char *espwl_get_cmd_string(struct espwl *wpub, u32 id);
int espwl_trans_txq_send_hcmd(struct espwl *wpub, struct espwl_host_cmd *cmd);
int espwl_trans_send_cmd(struct espwl *wpub, struct espwl_host_cmd *cmd);
void espwl_get_shared_mem_conf(struct espwl *wpub);

#endif /* __trans_h__ */
