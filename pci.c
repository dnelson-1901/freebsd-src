// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/of.h>
#include <linux/bitfield.h>
#include <linux/completion.h>
#include <linux/delay.h>

#include "core.h"
#include "hw.h"
#include "trans.h"

#include "pci.h"
#include "debug.h"
#include "sip.h"
#include "pci_stub.h"
#ifdef CONFIG_ESPWL_GENETLINK_TESTMODE
#include "genl_testmode.h"
#endif
#include "compat.h"

//transfer fw image to target via Device's DMA
/* Only 16 mailbox message registers are available. */
#define PLDA_PCIE_BAR2_MBX0_OFFSET (0)
#define MBX0_MESSAGE0_ADDRESS (PLDA_PCIE_BAR2_MBX0_OFFSET + 0x00)
#define MBX0_MESSAGE1_ADDRESS (PLDA_PCIE_BAR2_MBX0_OFFSET + 0x04)
#define MBX0_MESSAGE2_ADDRESS (PLDA_PCIE_BAR2_MBX0_OFFSET + 0x08)
#define MBX0_MESSAGE3_ADDRESS (PLDA_PCIE_BAR2_MBX0_OFFSET + 0x0C)
#define MBX0_MESSAGE4_ADDRESS (PLDA_PCIE_BAR2_MBX0_OFFSET + 0x10)
#define MBX0_MESSAGE5_ADDRESS (PLDA_PCIE_BAR2_MBX0_OFFSET + 0x14)
#define MBX0_MESSAGE6_ADDRESS (PLDA_PCIE_BAR2_MBX0_OFFSET + 0x18)
#define MBX0_MESSAGE7_ADDRESS (PLDA_PCIE_BAR2_MBX0_OFFSET + 0x1c)
#define MBX0_MESSAGE8_ADDRESS (PLDA_PCIE_BAR2_MBX0_OFFSET + 0x20)
#define MBX0_MESSAGE9_ADDRESS (PLDA_PCIE_BAR2_MBX0_OFFSET + 0x24)
#define MBX0_MESSAGE10_ADDRESS (PLDA_PCIE_BAR2_MBX0_OFFSET + 0x28)
#define MBX0_MESSAGE11_ADDRESS (PLDA_PCIE_BAR2_MBX0_OFFSET + 0x2c)
#define MBX0_MESSAGE12_ADDRESS (PLDA_PCIE_BAR2_MBX0_OFFSET + 0x30)
#define MBX0_MESSAGE13_ADDRESS (PLDA_PCIE_BAR2_MBX0_OFFSET + 0x34)
#define MBX0_MESSAGE14_ADDRESS (PLDA_PCIE_BAR2_MBX0_OFFSET + 0x38)

/* Firmware alive magic - must match firmware side definition */
#define FW_ALIVE_MAGIC 0xABCD1234

//MSIX Cause Registers
#define MSIX_INT_CAUSES_AD 0x2800
#define MSIX_INT_CAUSE_NO(x) (MSIX_INT_CAUSES_AD + ((x) * 4))

//MSIX Mask Registers
#define MSIX_INT_MASK_AD 0x200C
#define MSIX_INT_MASK_NO(x) (MSIX_INT_MASK_AD + ((x) * 0x10))

static int espwl_pcie_send_mailbox_msg(struct espwl *wpub, u32 cmd_id,
				       dma_addr_t phy_addr, u32 data_len);

/*
 * CHIP11.2 2x2 MIMO
 */
const struct espwl_chip_info esp32e22_chip_info = {
	.fw_name = "espressif/esp32e22.bin",
};

static const struct espwl_pci_info esp32e22_pci_info = {
	.tx_dma_ch_mask = GENMASK(18, 16),
};

static const struct espwl_driver_info esp32e22_info = {
	.chip = &esp32e22_chip_info,
	.bus = {
		.pci = &esp32e22_pci_info,
	},
};

static const struct pci_device_id espwl_hw_card_ids[] = {
	{
		PCI_DEVICE(0x20C4, 0x101F), //Espressif
		.driver_data = (kernel_ulong_t)&esp32e22_info,
	},
	{},
};
MODULE_DEVICE_TABLE(pci, espwl_hw_card_ids);

extern bool ps_enable;

/*
 * PCIe Functions
 */
static u8 espwl_pci_read8(struct espwl *wpub, u32 addr)
{
	struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);

	return readb(wpub_pci->pci_bars[ESPWL_PCI_MMIO_BAR].mem_addr + addr);
}

static u16 espwl_pci_read16(struct espwl *wpub, u32 addr)
{
	struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);

	return readw(wpub_pci->pci_bars[ESPWL_PCI_MMIO_BAR].mem_addr + addr);
}

static u32 espwl_pci_read32(struct espwl *wpub, u32 addr)
{
	struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);

	return readl(wpub_pci->pci_bars[ESPWL_PCI_MMIO_BAR].mem_addr + addr);
}

static void espwl_pci_write8(struct espwl *wpub, u32 addr, u8 value)
{
	struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);

	writeb(value, wpub_pci->pci_bars[ESPWL_PCI_MMIO_BAR].mem_addr + addr);
}

static void espwl_pci_write16(struct espwl *wpub, u32 addr, u16 value)
{
	struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);

	writew(value, wpub_pci->pci_bars[ESPWL_PCI_MMIO_BAR].mem_addr + addr);
}

static void espwl_pci_write32(struct espwl *wpub, u32 addr, u32 value)
{
	struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);

	writel(value, wpub_pci->pci_bars[ESPWL_PCI_MMIO_BAR].mem_addr + addr);
}

/*
 * PLDA IP Specific
 */
static u32 espwl_pci_config_read32(struct espwl *wpub, u32 addr)
{
	struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);

	return readl(wpub_pci->pci_bars[ESPWL_PCI_CONFIG_BAR].mem_addr + addr);
}

static void espwl_pci_config_write32(struct espwl *wpub, u32 addr, u32 value)
{
	struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);

	writel(value, wpub_pci->pci_bars[ESPWL_PCI_CONFIG_BAR].mem_addr + addr);
}

static void espwl_pci_handle_rom_dl_status(struct espwl *wpub)
{
	u32 status_raw;
	struct rom_dld_status status;
	struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);

	status_raw = espwl_pci_config_read32(wpub, MSIX_INT_CAUSE_NO(1));
	status.rom_dld_ifc = status_raw & 0xff;
	status.rom_dld_stg = (status_raw >> 8) & 0xff;
	status.rom_security_info = status_raw >> 16;
	status.chip_id = espwl_pci_config_read32(wpub, MSIX_INT_CAUSE_NO(2));
	status.eco_version =
		espwl_pci_config_read32(wpub, MSIX_INT_CAUSE_NO(3));
	wpub_pci->rom_dld_ifc = status.rom_dld_ifc;

	dev_info(
		wpub->dev,
		"ROM download status: stage=%u interface=%u security=0x%04x chip_id=%d eco_ver=%u\n",
		status.rom_dld_stg, status.rom_dld_ifc,
		status.rom_security_info, status.chip_id, status.eco_version);

	complete(&wpub_pci->rom_dl_status_completion);
}

/*
 * PLDA PCIE TO AXI
 */
#define ALIGN_UP(x, sz) (((x) + (sz) - 1) & ~(sz - 1))
#define ATR_ALIGN_SIZE (4096)
#define ATR_DEFAULT_SIZE (12) // Address translate register
#define PCIE2AXI_TLB_REG(_val) ((_val) * 0x20)
#define upper_32_bits(n) ((u32)(((n) >> 16) >> 16))

static u32 pcie_tbl_log(u32 size)
{
	if (size == 1)
		return 0;

	return 1 + pcie_tbl_log(size >> 1);
}

static u32 plda_high_addr(resource_size_t addr)
{
	return (sizeof(addr) > sizeof(u32) ? upper_32_bits(addr) : 0);
}

static void plda_pcie_tbl_pcie2axi_setup(struct espwl *wpub, u8 tbl_num,
					 resource_size_t pcie_addr,
					 u32 axi_addr, u32 size)
{
	uint32_t atr_size;
	uint32_t value;

// Table0 base
#define PCIE_PCIE2AXI_TBL0_PADDRL_REG 0x600
#define PCIE_PCIE2AXI_TBL0_PADDRU_REG 0x604
#define PCIE_PCIE2AXI_TBL0_XADDRL_REG 0x608
#define PCIE_PCIE2AXI_TBL0_XADDRU_REG 0x60C

	/* Align the table size (default 4KB: 2^(ATR_SIZE + 1)) */
	atr_size = ALIGN_UP(size, ATR_ALIGN_SIZE);
	atr_size = (pcie_tbl_log(atr_size) - 1) & 0x3F;

	// AXI Slave Address, maybe L2 MEM or AXI PCIE Space or others.
	espwl_pci_config_write32(
		wpub, PCIE_PCIE2AXI_TBL0_XADDRU_REG + PCIE2AXI_TLB_REG(tbl_num),
		plda_high_addr(axi_addr));
	espwl_pci_config_write32(
		wpub, PCIE_PCIE2AXI_TBL0_XADDRL_REG + PCIE2AXI_TLB_REG(tbl_num),
		(axi_addr & 0xFFFFF000));

	//config PCIE High Address
	espwl_pci_config_write32(
		wpub, PCIE_PCIE2AXI_TBL0_PADDRU_REG + PCIE2AXI_TLB_REG(tbl_num),
		plda_high_addr(pcie_addr));
	/* Config PCIE Low Address and Enable it */
	value = (u32)((pcie_addr & 0xFFFFF000) | ((atr_size & 0x3F) << 1) |
		      0x1);
	espwl_pci_config_write32(
		wpub, PCIE_PCIE2AXI_TBL0_PADDRL_REG + PCIE2AXI_TLB_REG(tbl_num),
		value);
}

/* Host to Target via mailbox */
/************* PCIE BAR2 SPACE (2M) ***************************/
/*| 4KB(Mailbox) | 4KB(Reserved) | 8KB (MAC) | ... |  1MB (DUMP Debug)  |*/
/**************************************************************/
static void plda_pcie2axi_mailbox_enable(struct espwl *wpub)
{
	struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);
	resource_size_t bar_mailbox_addr;

#define PCIE_MAILBOX_TBL_NUM (0)
#define AXI_ADDRESS_MAILBOX_START (0xC3017000)

	// PCIE2AXI Table 0 for Mailbox
	bar_mailbox_addr =
		(resource_size_t)(wpub_pci->pci_bars[ESPWL_PCI_MMIO_BAR]
					  .base_addr);
	plda_pcie_tbl_pcie2axi_setup(wpub, PCIE_MAILBOX_TBL_NUM,
				     bar_mailbox_addr,
				     AXI_ADDRESS_MAILBOX_START,
				     (1 << ATR_DEFAULT_SIZE));
	return;
}

static void plda_pcie2axi_mac_mapping_enable(struct espwl *wpub)
{
	struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);
	resource_size_t bar_mac_addr;

#define PCIE_MAC_TBL_NUM (1)
#define MAC_OFFSET (0x2000) /* 4KB mailbox + 4KB reserved */
#define MAC_HOST_REG_START_BASE (0xC3022000)
#define MAC_ATR_SIZE (8192) /* 8KB; ATR_DEFAULT_SIZE(12) is 4KB */

	// PCIE2AXI Table 1 for MAC
	bar_mac_addr = (resource_size_t)(wpub_pci->pci_bars[ESPWL_PCI_MMIO_BAR]
						 .base_addr +
					 MAC_OFFSET);
	plda_pcie_tbl_pcie2axi_setup(wpub, PCIE_MAC_TBL_NUM, bar_mac_addr,
				     MAC_HOST_REG_START_BASE, MAC_ATR_SIZE);
	return;
}

/* Free DRAM table */
static void plda_pcie_free_intr_table(struct espwl *wpub)
{
	struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);

	if (wpub_pci->intr_tbl) {
		dma_free_coherent(wpub->dev, INTR_SIZE, wpub_pci->intr_tbl,
				  wpub_pci->intr_tbl_dma);
		wpub_pci->intr_tbl = NULL;
		wpub_pci->intr_tbl_dma = 0;
	}
}

static int plda_pcie_alloc_intr_table(struct espwl *wpub)
{
	struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);

	/* allocated, just return */
	if (wpub_pci->intr_tbl)
		return 0;

	wpub_pci->intr_tbl = dma_alloc_coherent(
		wpub->dev, INTR_SIZE, &wpub_pci->intr_tbl_dma, GFP_KERNEL);
	if (!wpub_pci->intr_tbl)
		return -ENOMEM;

	/* guaranteed to be aligned */
	if (WARN_ON(wpub_pci->intr_tbl_dma & (INTR_SIZE - 1))) {
		plda_pcie_free_intr_table(wpub);
		return -EINVAL;
	}

	return 0;
}

/* Target to Host via MSIX Table Message */
static int plda_setup_msix_table(struct espwl *wpub)
{
	struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);
	int ret = 0;
	u32 value;

#define PCIE_AXI2PCIE_TBL1_XADDRL_REG 0x820
#define PCIE_AXI2PCIE_TBL1_XADDRU_REG 0x824
#define PCIE_AXI2PCIE_TBL1_PADDRL_REG 0x828
#define PCIE_AXI2PCIE_TBL1_PADDRU_REG 0x82C

	/* Alloc dram address for table */
	ret = plda_pcie_alloc_intr_table(wpub);
	if (ret) {
		pr_err("alloc dram for intr table error %d.\n", ret);
		return ret;
	}

	wpub_pci->intr_index = 0;

	//config PCIE High Address
	value = (u32)(wpub_pci->intr_tbl_dma >> 32);
	espwl_pci_config_write32(wpub, PCIE_AXI2PCIE_TBL1_PADDRU_REG, value);
	/* Config PCIE Low Address and Enable it */
	espwl_pci_config_write32(wpub, PCIE_AXI2PCIE_TBL1_PADDRL_REG,
				 (u32)(wpub_pci->intr_tbl_dma));
	//Enable Table
	value = espwl_pci_config_read32(wpub, PCIE_AXI2PCIE_TBL1_XADDRL_REG);
	espwl_pci_config_write32(wpub, PCIE_AXI2PCIE_TBL1_XADDRL_REG,
				 (u32)(value | 0x1));

	//checking
	espwl_dbg(wpub, ESPWL_DBG_PCI, "PLDA AXI2PCIE Config TBL1 Info:\n");
	value = espwl_pci_config_read32(wpub, PCIE_AXI2PCIE_TBL1_XADDRU_REG);
	espwl_dbg(wpub, ESPWL_DBG_PCI,
		  "PLDA PCIE_AXI2PCIE_TBL1_XADDRU_REG: 0x%x\n", value);
	value = espwl_pci_config_read32(wpub, PCIE_AXI2PCIE_TBL1_XADDRL_REG);
	espwl_dbg(wpub, ESPWL_DBG_PCI,
		  "PLDA PCIE_AXI2PCIE_TBL1_XADDRL_REG: 0x%x\n", value);
	value = espwl_pci_config_read32(wpub, PCIE_AXI2PCIE_TBL1_PADDRU_REG);
	espwl_dbg(wpub, ESPWL_DBG_PCI,
		  "PLDA PCIE_AXI2PCIE_TBL1_PADDRU_REG: 0x%x\n", value);
	value = espwl_pci_config_read32(wpub, PCIE_AXI2PCIE_TBL1_PADDRL_REG);
	espwl_dbg(wpub, ESPWL_DBG_PCI,
		  "PLDA PCIE_AXI2PCIE_TBL1_PADDRL_REG: 0x%x\n", value);

	return ret;
}

static int plda_free_msix_table(struct espwl *wpub)
{
	u32 value;

	value = espwl_pci_config_read32(wpub, PCIE_PCIE2AXI_TBL0_PADDRL_REG);
	//BIT[0] Disable
	espwl_pci_config_write32(wpub, PCIE_PCIE2AXI_TBL0_PADDRL_REG,
				 (value & 0x0));

	plda_pcie_free_intr_table(wpub);

	return 0;
}

/*
 * Claim PCIe Device
 */
static int espwl_pci_claim_device(struct espwl *wpub, struct pci_dev *pdev)
{
	struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);
	int ret;

	ret = pcim_enable_device(pdev);
	if (ret) {
		espwl_err(wpub, "failed to enable pci device\n");
		return ret;
	}

	pci_set_master(pdev);
	pci_set_drvdata(pdev, wpub);

	wpub_pci->pdev = pdev;

	return 0;
}

static void espwl_pci_declaim_device(struct espwl *wpub, struct pci_dev *pdev)
{
	pci_clear_master(pdev);
}

/*
 * PCIe Resource Mapping
 */
static int espwl_pci_request_regions(struct espwl *wpub, struct pci_dev *pdev)
{
	struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);
	int ret;
	unsigned long bar_mask;
	unsigned int bar_num;

	/* Find and map all the device's BARs */
	bar_mask = pci_select_bars(pdev, IORESOURCE_MEM) & ESPWL_BAR_MASK;

	/*
	 * pcim_iomap_regions_request_all() was removed in v6.13;
	 * pcim_iomap_regions() is available across all supported kernels and
	 * gives us request-region + iomap for the BARs we actually use. The
	 * driver does not need the extra "reserve unmapped BARs" behaviour
	 * that the *_request_all variant provided.
	 */
	ret = pcim_iomap_regions(pdev, bar_mask, pci_name(pdev));
	if (ret) {
		espwl_err(wpub, "failed to map pci regions.\n");
		return ret;
	}

	for_each_set_bit(bar_num, &bar_mask, PCI_STD_NUM_BARS) {
		struct espwl_pci_bar *bar = &wpub_pci->pci_bars[bar_num];

		bar->base_addr = pci_resource_start(pdev, bar_num);
		if (!bar->base_addr)
			break;
		bar->mem_len = pci_resource_len(pdev, bar_num);
		bar->mem_addr = pcim_iomap_table(pdev)[bar_num];

		espwl_info(
			wpub,
			"bar%d: mem_len %llx base_addr 0x%llx mem_addr 0x%p\n",
			bar_num, bar->mem_len, bar->base_addr, bar->mem_addr);
	}

	return 0;
}

static int espwl_pci_setup_mapping(struct espwl *wpub, struct pci_dev *pdev)
{
	int ret;

	ret = espwl_pci_request_regions(wpub, pdev);
	if (ret) {
		espwl_err(wpub, "failed to request pci regions\n");
		goto err;
	}

	/* DMA bit width */
	ret = dma_set_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(64));
	if (ret) {
		espwl_warn(wpub,
			   "failed to set dma mask to 64-bit, try 32bit.\n");
		ret = dma_set_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(32));
		if (ret) {
			espwl_err(wpub, "no suitable DMA available\n");
			goto err;
		}
	}

	return 0;

err:
	return ret;
}

/*
 * PCIe Resource Setup
 */
static int espwl_pci_setup_resource(struct espwl *wpub, struct pci_dev *pdev)
{
	//struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);
	int ret = 0;

	ret = espwl_pci_setup_mapping(wpub, pdev);
	if (ret) {
		espwl_err(wpub, "failed to setup pci mapping\n");
		goto err;
	}

err:
	return ret;
}

static void espwl_pci_release(struct espwl *wpub)
{
	struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);
	struct pci_dev *pdev = wpub_pci->pdev;

	/* Free TX stats non-coherent DMA buffer */
	if (wpub_pci->tx_stats.vaddr) {
		dma_free_coherent(wpub->dev, PCIE_TX_STATS_SIZE,
				  wpub_pci->tx_stats.vaddr,
				  wpub_pci->tx_stats.paddr);
		wpub_pci->tx_stats.vaddr = NULL;
		wpub_pci->tx_stats.paddr = 0;
		espwl_dbg(wpub, ESPWL_DBG_PCI,
			  "freed TX stats coherent DMA buffer\n");
	}

	/* Free dynamically allocated txbuff_recycle array */
	if (wpub_pci->txbuff_recycle) {
		kfree(wpub_pci->txbuff_recycle);
		wpub_pci->txbuff_recycle = NULL;
		wpub_pci->txbuff_recycle_size = 0;
	}

	pci_clear_master(pdev);
}

/*
 * Firmware download
 */
#define FW_CMD_VER 1

/* command group and subcmd */
enum plda_command_groups {
	FW_GROUP = 0x0,
};

enum plda_fw_opcode {
	/* ROM stage */
	FW_DL_SYNC = 0x0,
	FW_DL_FAIL = 0x1,
	FW_REQ_RUN = 0x2,
	/* Alive notify from the firmware */
	FW_ALIVE_NOTIFY = 0x3,
	/* ROM download request */
	FW_SIP_ROM_DL_STATUS = 0x4,

	/* Firmware stage */
	/* sip data notify */
	FW_SIP_CTRL_CMD = 0x10,
	FW_SIP_FROM_HOST = 0x11,
	FW_SIP_TO_HOST = 0x12,
	FW_ACTIVE_TIMER = 0x13,
	FW_SLEEP = 0x14,
	FW_WAKE = 0x15,
	FW_WOW_WAKEUP = 0x16,
	FW_WOW_SET_WOW_DONE = 0x17,
	FW_WOW_FW_WAKEUP_DONE = 0x18,
};
// version=1
#define PCIE_FW_DL_SYNC \
	((FW_DL_SYNC << 8) | (FW_GROUP << 16) | (FW_CMD_VER << 24))
#define PCIE_FW_DL_FAIL \
	((FW_DL_FAIL << 8) | (FW_GROUP << 16) | (FW_CMD_VER << 24))
#define PCIE_FW_REQ_RUN \
	((FW_REQ_RUN << 8) | (FW_GROUP << 16) | (FW_CMD_VER << 24))
#define PCIE_FW_ALIVE_NTFY \
	((FW_ALIVE_NOTIFY << 8) | (FW_GROUP << 16) | (FW_CMD_VER << 24))
#define PCIE_FW_TX_DATA \
	((FW_TX_DATA << 8) | (FW_GROUP << 16) | (FW_CMD_VER << 24))
#define PCIE_FW_CMD_ID \
	((FW_TX_CMD << 8) | (FW_GROUP << 16) | (FW_CMD_VER << 24))
#define PCIE_FW_SIP_ROM_DL_STATUS \
	((FW_SIP_ROM_DL_STATUS << 8) | (FW_GROUP << 16) | (FW_CMD_VER << 24))

#define PCIE_FW_SIP_CTRL_CMD \
	((FW_SIP_CTRL_CMD << 8) | (FW_GROUP << 16) | (FW_CMD_VER << 24))
#define PCIE_FW_SIP_FROM_HOST \
	((FW_SIP_FROM_HOST << 8) | (FW_GROUP << 16) | (FW_CMD_VER << 24))
#define PCIE_FW_SIP_TO_HOST \
	((FW_SIP_TO_HOST << 8) | (FW_GROUP << 16) | (FW_CMD_VER << 24))
#define PCIE_FW_ACTIVE_TIMER \
	((FW_ACTIVE_TIMER << 8) | (FW_GROUP << 16) | (FW_CMD_VER << 24))
#define PCIE_FW_SLEEP ((FW_SLEEP << 8) | (FW_GROUP << 16) | (FW_CMD_VER << 24))
#define PCIE_FW_WAKE ((FW_WAKE << 8) | (FW_GROUP << 16) | (FW_CMD_VER << 24))
#define PCIE_FW_WOW_WAKEUP \
	((FW_WOW_WAKEUP << 8) | (FW_GROUP << 16) | (FW_CMD_VER << 24))
#define PCIE_FW_WOW_SET_WOW_DONE \
	((FW_WOW_SET_WOW_DONE << 8) | (FW_GROUP << 16) | (FW_CMD_VER << 24))
#define PCIE_FW_WOW_FW_WAKEUP_DONE \
	((FW_WOW_FW_WAKEUP_DONE << 8) | (FW_GROUP << 16) | (FW_CMD_VER << 24))

#if !CONFIG_ESPWL_E22_ECO0
static int espwl_pcie_request_rom_dl_status(struct espwl *wpub)
{
	struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);
	unsigned long timeout;

	wpub_pci->rom_dld_ifc = ROM_DLD_IFC_NONE;
	reinit_completion(&wpub_pci->rom_dl_status_completion);
	espwl_pcie_send_mailbox_msg(wpub, PCIE_FW_SIP_ROM_DL_STATUS, 0, 0);

	timeout = wait_for_completion_timeout(
		&wpub_pci->rom_dl_status_completion, 3 * HZ);
	if (!timeout) {
		espwl_info(
			wpub,
			"timeout waiting ROM download status, skip firmware download\n");
		return 1;
	}

	if (wpub_pci->rom_dld_ifc != ROM_DLD_IFC_PCIE) {
		espwl_info(
			wpub,
			"firmware download is owned by interface %u, skip PCIe download\n",
			wpub_pci->rom_dld_ifc);
		return 1;
	}

	return 0;
}
#endif

/*
 * MSI-X Table and Setup
 */
static irqreturn_t espwl_pcie_msix_isr(int irq, void *data)
{
	return IRQ_WAKE_THREAD;
}

static struct espwl_pci *espwl_pcie_get_wpub_pci(struct msix_entry *entry)
{
	u8 queue = entry->entry;
	struct msix_entry *entries = entry - queue;

	return container_of(entries, struct espwl_pci, msix_entries[0]);
}

static int __fifo_init(struct espwl_pci *dev, struct espwl_pci_dma_fifo *fifo,
		       u32 size)
{
	/* size must be a power of 2 */
	//BUG_ON(size & (size - 1));

	fifo->buffer = fifo->vaddr;
	fifo->size = size;
	fifo->in = fifo->out = 0;
	fifo->dev = dev;

	return 0;
}

/* slave to host */
unsigned int __fifo_get(struct espwl_pci_dma_fifo *fifo, unsigned char *buffer,
			unsigned int len)
{
	unsigned int l;
	struct espwl_pci *wpub_pci = fifo->dev;

	fifo->in = readl(wpub_pci->pci_bars[ESPWL_PCI_MMIO_BAR].mem_addr +
			 MBX0_MESSAGE3_ADDRESS);
	//fifo->out =  readl(wpub_pci->pci_bars[ESPWL_PCI_MMIO_BAR].mem_addr + MBX0_MESSAGE4_ADDRESS);

	len = min(len, fifo->in - fifo->out);

	/* first get the data from fifo->out until the end of the buffer */
	l = min(len, fifo->size - (fifo->out & (fifo->size - 1)));

	/* do cache invalidate for cpu */
	dma_sync_single_for_cpu(wpub_pci->dev,
				fifo->paddr + (fifo->out & (fifo->size - 1)), l,
				DMA_FROM_DEVICE);

	memcpy(buffer, fifo->buffer + (fifo->out & (fifo->size - 1)), l);

	if ((len - l) > 0) {
		/* do cache invalidate for cpu */
		dma_sync_single_for_cpu(wpub_pci->dev, fifo->paddr, len - l,
					DMA_FROM_DEVICE);

		/* then get the rest (if any) from the beginning of the buffer */
		memcpy(buffer + l, fifo->buffer, len - l);
	}

	fifo->out += len;
	writel(fifo->out, wpub_pci->pci_bars[ESPWL_PCI_MMIO_BAR].mem_addr +
				  MBX0_MESSAGE4_ADDRESS);

	return len;
}

/* host to slave */
unsigned int __fifo_put(struct espwl_pci_dma_fifo *fifo, unsigned char *buffer,
			unsigned int len)
{
	unsigned int l;
	struct espwl_pci *wpub_pci = fifo->dev;

	//fifo->in =  readl(wpub_pci->pci_bars[ESPWL_PCI_MMIO_BAR].mem_addr + MBX0_MESSAGE1_ADDRESS);
	fifo->out = readl(wpub_pci->pci_bars[ESPWL_PCI_MMIO_BAR].mem_addr +
			  MBX0_MESSAGE2_ADDRESS);

	len = min(len, fifo->size - fifo->in + fifo->out);

	/* first put the data starting from fifo->in to buffer end */
	l = min(len, fifo->size - (fifo->in & (fifo->size - 1)));
	memcpy(fifo->buffer + (fifo->in & (fifo->size - 1)), buffer, l);
	/* do cache invalidate for device */
	dma_sync_single_for_device(wpub_pci->dev,
				   fifo->paddr + (fifo->in & (fifo->size - 1)),
				   l, DMA_TO_DEVICE);

	if ((len - l) > 0) {
		/* then put the rest (if any) at the beginning of the buffer */
		memcpy(fifo->buffer, buffer + l, len - l);
		/* do cache invalidate for device */
		dma_sync_single_for_device(wpub_pci->dev, fifo->paddr, len - l,
					   DMA_TO_DEVICE);
	}

	fifo->in += len;
	writel(fifo->in, wpub_pci->pci_bars[ESPWL_PCI_MMIO_BAR].mem_addr +
				 MBX0_MESSAGE1_ADDRESS);

	return len;
}

/* slave to host */
unsigned int tx_recycle_fifo_get(struct espwl_pci_dma_fifo *fifo,
				 unsigned char *buffer, unsigned int len)
{
	unsigned int l;
	struct espwl_pci *wpub_pci = fifo->dev;

	fifo->in = readl(wpub_pci->pci_bars[ESPWL_PCI_MMIO_BAR].mem_addr +
			 MBX0_MESSAGE5_ADDRESS);

	len = min(len, fifo->in - fifo->out);

	/* first get the data from fifo->out until the end of the buffer */
	l = min(len, fifo->size - (fifo->out & (fifo->size - 1)));

	/* do cache invalidate for cpu */
	dma_sync_single_for_cpu(wpub_pci->dev,
				fifo->paddr + (fifo->out & (fifo->size - 1)), l,
				DMA_FROM_DEVICE);

	memcpy(buffer, fifo->buffer + (fifo->out & (fifo->size - 1)), l);

	if ((len - l) > 0) {
		/* do cache invalidate for cpu */
		dma_sync_single_for_cpu(wpub_pci->dev, fifo->paddr, len - l,
					DMA_FROM_DEVICE);
		/* then get the rest (if any) from the beginning of the buffer */
		memcpy(buffer + l, fifo->buffer, len - l);
	}

	fifo->out += len;
	writel(fifo->out, wpub_pci->pci_bars[ESPWL_PCI_MMIO_BAR].mem_addr +
				  MBX0_MESSAGE6_ADDRESS);

	return len;
}

static unsigned int __fifo_tx_remain(struct espwl_pci_dma_fifo *fifo)
{
	uint32_t data_len = 0;
	struct espwl_pci *wpub_pci = fifo->dev;

	//fifo->in =  readl(wpub_pci->pci_bars[ESPWL_PCI_MMIO_BAR].mem_addr + MBX0_MESSAGE1_ADDRESS);
	fifo->out = readl(wpub_pci->pci_bars[ESPWL_PCI_MMIO_BAR].mem_addr +
			  MBX0_MESSAGE2_ADDRESS);

	data_len = fifo->size - (fifo->in - fifo->out);

	return data_len;
}

static __maybe_unused unsigned int
__fifo_rx_remain(struct espwl_pci_dma_fifo *fifo)
{
	uint32_t data_len = 0;
	struct espwl_pci *wpub_pci = fifo->dev;

	fifo->in = readl(wpub_pci->pci_bars[ESPWL_PCI_MMIO_BAR].mem_addr +
			 MBX0_MESSAGE3_ADDRESS);
	fifo->out = readl(wpub_pci->pci_bars[ESPWL_PCI_MMIO_BAR].mem_addr +
			  MBX0_MESSAGE4_ADDRESS);

	data_len = fifo->size - (fifo->in - fifo->out);

	return data_len;
}

static inline void espwl_pcie_enable_irq(struct espwl_pci *wpub_pci, int queue)
{
	struct espwl *wpub;
	u32 mask_data;

	if (wpub_pci)
		wpub = espwl_pci_get_espwl(wpub_pci);

	mask_data = espwl_pci_config_read32(wpub, MSIX_INT_MASK_NO(queue));
	rmb();
	espwl_pci_config_write32(wpub_pci->wpub, MSIX_INT_MASK_NO(queue),
				 (mask_data & ~0x1));
}

static inline void espwl_pcie_clear_irq(struct espwl_pci *wpub_pci, int queue)
{
	struct espwl *wpub;
	u32 mask_data;

	if (wpub_pci)
		wpub = espwl_pci_get_espwl(wpub_pci);

	mask_data = espwl_pci_config_read32(wpub, MSIX_INT_MASK_NO(queue));
	rmb();
	espwl_pci_config_write32(wpub_pci->wpub, MSIX_INT_MASK_NO(queue),
				 (mask_data | 0x1));
}

static uint32_t _multofup(uint32_t x, uint32_t y)
{
	return ((x + (y - 1)) / y);
}

static void espwl_pcie_reclaim_tx_credits(struct espwl *wpub)
{
	struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);
	struct espwl_sif_ctrl *sctrl =
		(struct espwl_sif_ctrl *)wpub_pci->sifctrl;
	uint32_t tx_fifo_remain = 0;
	uint32_t tx_credit = 0;

	/* get tx fifo remain len */
	tx_fifo_remain = __fifo_tx_remain(&wpub_pci->tx_fifo);
	tx_credit = tx_fifo_remain / sctrl->sip->tx_blksz;

	atomic_set(&(sctrl->sip->tx_credits), tx_credit);
}

static int espwl_pcie_rxq_tx_recycle_handle(struct espwl_pci *wpub_pci,
					    int budget)
{
	struct espwl *wpub;
	struct espwl_sip *sip;
	uint32_t in = 0, out = 0;
	uint32_t handled = 0, space = 0;
	struct sip_hdr *shdr;
	u8 *tx_recycle_buf;

	if (wpub_pci)
		wpub = espwl_pci_get_espwl(wpub_pci);

	sip = wpub_pci->sifctrl->sip;
	struct espwl_vif *evif = (struct espwl_vif *)wpub->vif->drv_priv;

	struct sk_buff *tx_recycle_skb =
		__dev_alloc_skb(PCIE_TX_RECYCLE_INFO_LEN, GFP_ATOMIC);
	if (unlikely(!tx_recycle_skb)) {
		return -ENOMEM;
	}

	tx_recycle_buf = skb_put(tx_recycle_skb, PCIE_TX_RECYCLE_INFO_LEN);
	if (unlikely(!tx_recycle_buf)) {
		kfree_skb(tx_recycle_skb);
		return -ENOMEM;
	}

tx_recycle_restart:
	if (tx_recycle_fifo_get(&wpub_pci->tx_recycle_fifo, tx_recycle_buf,
				PCIE_TX_RECYCLE_INFO_LEN) == 0) {
		kfree_skb(tx_recycle_skb);
		return 0;
	}

	shdr = (struct sip_hdr *)tx_recycle_buf;
	skb_trim(tx_recycle_skb, shdr->len);

	/* recycle txbuff here */
	if (SIP_HDR_IS_TXDESC(shdr)) {
		struct sip_txbuff_addr txaddr;
		uint32_t i, recycle_bit, recycle_cnt;
		if (shdr->len != LLDESC_RX_MBLK_SIZE) {
			espwl_err(sip->wpub, "!!!! error sip hdr len\n");
			espwl_show_buf(sip->wpub, ESPWL_DBG_PCI, "sip_hdr",
				       shdr, 16);
			kfree_skb(tx_recycle_skb);
			return 0;
		}
		recycle_cnt = shdr->u.recycled_credits;
		spin_lock_bh(&wpub->bitmap_lock);
		for (i = 0; i < recycle_cnt; i++) {
			memcpy(&recycle_bit,
			       tx_recycle_buf + sizeof(struct sip_hdr) +
				       i * sizeof(uint32_t),
			       sizeof(uint32_t));
			txaddr.curr_bit = recycle_bit;
			//espwl_tx_status_report(sip, espwl_bitmap_get_skb(wpub_pci, recycle_bit), true);
			wpub->hif.ops->free_txbuff(wpub, &txaddr);
			/* fw credit */
			sip->tx_recycle_cnt++;
			//atomic_inc(&sip->tx_queue_fw);
		}
		spin_unlock_bh(&wpub->bitmap_lock);
	}

	handled++;

	if (handled < budget) {
		in = espwl_pci_read32(wpub, MBX0_MESSAGE5_ADDRESS);
		out = wpub_pci->tx_recycle_fifo.out;
		space = (in > out) ? (in - out) : (out - in);
		if (space)
			goto tx_recycle_restart;
	}
	kfree_skb(tx_recycle_skb);

	//printk("%s: recv tx_recycle handled %d\n", __func__, sip->tx_recycle_cnt);
	if (sip->tx_recycle_cnt) {
		/* fw credit */
		atomic_add(sip->tx_recycle_cnt, &sip->tx_queue_fw);
		if (ps_enable &&
		    atomic_read(&sip->tx_queue_fw) == tx_buff_num_record) {
			espwl_restart_tx_rx_idle_timer(evif);
		}
		sip->tx_recycle_cnt = 0;
	}

	wpub->napi_budget_countdown -= handled;

	if (atomic_read(&wpub->txq_stopped)) {
		// update tx_credits
		espwl_pcie_reclaim_tx_credits(wpub);
	}

	espwl_sip_trigger_txq_process(sip);

	return handled;
}

static int espwl_pcie_rxq_handle(struct espwl_pci *wpub_pci, int budget)
{
	struct espwl *wpub;
	struct espwl_sip *sip;
	uint32_t in = 0;
	uint32_t out = 0;
	uint32_t nblks = 0;
	uint32_t i;

	if (wpub_pci)
		wpub = espwl_pci_get_espwl(wpub_pci);

	sip = wpub_pci->sifctrl->sip;

	in = espwl_pci_read32(wpub, MBX0_MESSAGE3_ADDRESS);
	//out = espwl_pci_read32(wpub, MBX0_MESSAGE4_ADDRESS);
	out = wpub_pci->rx_fifo.out;

	nblks = _multofup((in - out), LLDESC_RX_MBLK_SIZE);
	nblks = nblks > budget ? budget : nblks;

	for (i = 0; i < nblks; i++) {
		espwl_sip_pci_rx(sip);
	}

	return nblks;
}

/* RX DMA napi handle */
static void espwl_pci_rx_dma_desc_recycle(struct espwl_pci_dma_ring *rx_ring,
					  u32 first_index, u32 nblks)
{
	struct espwl_pci_dma_rx_desc *rx_desc;
	u32 index;
	int n;

	for (n = 0; n < nblks; n++) {
		index = (first_index + n) % PCIE_RX_DESC_NUM;
		rx_desc = (struct espwl_pci_dma_rx_desc
				   *)(rx_ring->ring_head +
				      (sizeof(struct espwl_pci_dma_rx_desc) *
				       index));
		rx_desc->buffer_size = PCIE_RX_BUFF_SIZE;
		rx_desc->buffer_len = 0;
		rx_desc->rsvd = 0;
		rx_desc->eof = 0;
		rx_desc->owner = 1; //for hw
	}
}

static int espwl_pcie_rx_dma_handle(struct espwl_pci *wpub_pci, int budget)
{
	struct espwl *wpub;
	struct espwl_sip *sip;
	struct espwl_pci_dma_ring *rx_ring = &wpub_pci->rx_ring;
	struct espwl_pci_dma_rx_desc *rx_desc;
	u32 reg_val, reg1_val, nblks, handle_blks;
	u32 in, out, in_revse, out_revse;
	u32 first_index = 0;
	uint32_t i;

	wpub = espwl_pci_get_espwl(wpub_pci);
	sip = wpub_pci->sifctrl->sip;

	/* RX DMA reg info */
	reg_val = espwl_pci_read32(wpub, RXDMA_RING1_CFG);
	reg1_val = espwl_pci_read32(wpub, RXDMA_RING1_CFG5);
	in = FIELD_GET(RXDMA_RING1_WPTR_MASK, reg_val);
	out = FIELD_GET(RXDMA_RING1_RPTR_MASK, reg_val);
	in_revse = FIELD_GET(RXDMA_RING1_WPTR_REVSE, reg_val);
	out_revse = FIELD_GET(RXDMA_RING1_RPTR_REVSE, reg_val);
	nblks = FIELD_GET(RXDMA_RING1_BLK_MASK, reg1_val);

	if (in_revse != out_revse) {
		handle_blks = (nblks - (out - in));
	} else {
		handle_blks = (in - out);
	}

	handle_blks = handle_blks > budget ? budget : handle_blks;

	for (i = 0; i < handle_blks; i++) {
		rx_desc = (struct espwl_pci_dma_rx_desc
				   *)(rx_ring->ring_head +
				      (sizeof(struct espwl_pci_dma_rx_desc) *
				       out));

		if (rx_desc->eof == 0)
			rx_ring->frag_num++;

		if (rx_desc->eof == 1) {
			first_index =
				(out >= rx_ring->frag_num) ?
					(out - rx_ring->frag_num) :
					(nblks - (rx_ring->frag_num - out));
			espwl_sip_pci_rx_dma(sip, first_index,
					     rx_ring->frag_num + 1);
			espwl_pci_rx_dma_desc_recycle(rx_ring, first_index,
						      rx_ring->frag_num + 1);
			rx_ring->frag_num = 0;
		}

		out++;
		if (out == nblks) {
			reg_val ^= RXDMA_RING1_RPTR_REVSE;
			out = 0;
		}
	}
	reg_val &= ~RXDMA_RING1_RPTR_MASK;
	reg_val |= FIELD_PREP(RXDMA_RING1_RPTR_MASK, out);
	espwl_pci_write32(wpub, RXDMA_RING1_CFG, reg_val);
	/* wake rx work queue */
	queue_work(sip->wpub->espwl_wq, &sip->rx_dma_process_work);

	return handle_blks;
}

/* NAPI poll */
int espwl_pcie_napi_poll(struct napi_struct *napi, int budget)
{
	struct espwl *wpub = container_of(napi, struct espwl, napi);
	struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);
	unsigned long flags;
	int work_done;

	wpub->napi_budget_countdown = budget;
	/* tx recycle */
	work_done = espwl_pcie_rxq_tx_recycle_handle(
		wpub_pci, wpub->napi_budget_countdown);
	if (work_done == budget)
		return budget;

	/* rxq for sip_send evt */
	work_done +=
		espwl_pcie_rxq_handle(wpub_pci, wpub->napi_budget_countdown);

	if (work_done < budget && napi_complete_done(napi, work_done)) {
		int irq_line = 0; // MSI-X[0]
		spin_lock_irqsave(&wpub_pci->irq_lock, flags);
		espwl_pcie_enable_irq(wpub_pci, irq_line);
		spin_unlock_irqrestore(&wpub_pci->irq_lock, flags);
	}

	return work_done;
}

/* RX DMA NAPI poll */
int espwl_pcie_rx_dma_napi_poll(struct napi_struct *rx_napi, int budget)
{
	struct espwl *wpub = container_of(rx_napi, struct espwl, rx_napi);
	struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);
	unsigned long flags;
	int work_done;

	work_done = espwl_pcie_rx_dma_handle(wpub_pci, budget);

	if (work_done < budget) {
		int irq_line = 1; // MSI-X[1]
		spin_lock_irqsave(&wpub_pci->irq_lock, flags);
		espwl_pcie_enable_irq(wpub_pci, irq_line);
		spin_unlock_irqrestore(&wpub_pci->irq_lock, flags);

		napi_complete_done(rx_napi, work_done);
	}

	return work_done;
}

static irqreturn_t espwl_pcie_irq_msix_handler(int irq, void *dev_id)
{
	struct msix_entry *entry = dev_id;
	u32 inta_data;
	unsigned long flags;
	u32 val = entry->entry;

	struct espwl *wpub;
	struct espwl_pci *wpub_pci = espwl_pcie_get_wpub_pci(entry);

	if (wpub_pci)
		wpub = espwl_pci_get_espwl(wpub_pci);

	//dev_info(wpub->dev, "Got MSIX[%d] interrupt\n", val);

	//spin_lock_bh(&wpub_pci->irq_lock);
	spin_lock_irqsave(&wpub_pci->irq_lock, flags);
	inta_data = espwl_pci_config_read32(wpub, MSIX_INT_CAUSE_NO(val));
	//spin_unlock_bh(&pldadev_pci->irq_lock);
	spin_unlock_irqrestore(&wpub_pci->irq_lock, flags);

	//dev_info(wpub->dev, "ISR[%d] inta_data 0x%08x\n", entry->entry, inta_data);

	if (unlikely(!inta_data)) {
		dev_info(wpub->dev, "Ignore interrupt, inta data == 0\n");
		return IRQ_NONE;
	}

	if (inta_data == PCIE_FW_SIP_TO_HOST) {
		local_bh_disable();
		if (napi_schedule_prep(&wpub->napi)) {
			__napi_schedule(&wpub->napi);
		} else {
			espwl_pcie_clear_irq(wpub_pci, entry->entry);
		}
		local_bh_enable();
	}

	if (inta_data == PCIE_FW_DL_SYNC) {
		/* Wake up fw load routine*/
		wpub->fw_write_complete = true;
		wake_up(&wpub->fw_write_waitq);
		//wake_up_interruptible(&pldadev_pci->fw_write_waitq);
		dev_info(wpub->dev, "Got fw download sync\n");
	}

	if (inta_data == PCIE_FW_DL_FAIL) {
		//wake_up(&pldadev_pci->fw_write_waitq);
		//wake_up_interruptible(&pldadev_pci->fw_write_waitq);
		dev_info(wpub->dev, "Got fw download fail\n");
	}

	if (inta_data == PCIE_FW_ALIVE_NTFY) {
		wpub->fw_state = ESP_FW_ALIVE;
		dev_info(wpub->dev, "Got fw alive notify\n");
	}

	if (inta_data == PCIE_FW_SIP_ROM_DL_STATUS)
		espwl_pci_handle_rom_dl_status(wpub);

	if (inta_data ==
	    PCIE_FW_SLEEP) { // TODO: remind host that the fw is going to sleep
	}

	if (inta_data ==
	    PCIE_FW_WAKE) { // TODO:remind host that the fw is waking up
	}
	if (inta_data == PCIE_FW_WOW_WAKEUP) {
		dev_dbg(wpub->dev, "Got wow wakeup!\n");
	}

	if (inta_data == PCIE_FW_WOW_SET_WOW_DONE) {
		wpub->wow_set_done_complete = true;
		wake_up(&wpub->wow_set_done_waitq);
		dev_dbg(wpub->dev, "WOW set done from firmware\n");
	}

	if (inta_data == PCIE_FW_WOW_FW_WAKEUP_DONE) {
		wpub->wakeup_completed = true;
		wake_up(&wpub->wakeup_completed_waitq);
		dev_dbg(wpub->dev, "WOW FW wakeup completed from firmware\n");
	}

	return IRQ_HANDLED;
}

static irqreturn_t espwl_pcie_irq_rx_msix_handler(int irq, void *dev_id)
{
	struct msix_entry *entry = dev_id;
	//u32 val = entry->entry;

	struct espwl *wpub;
	struct espwl_pci *wpub_pci = espwl_pcie_get_wpub_pci(entry);

	if (wpub_pci)
		wpub = espwl_pci_get_espwl(wpub_pci);

	//dev_info(wpub->dev, "Got MSIX[%d] interrupt\n", val);

	local_bh_disable();
	if (napi_schedule_prep(&wpub->rx_napi)) {
		__napi_schedule(&wpub->rx_napi);
	} else {
		espwl_pcie_clear_irq(wpub_pci, entry->entry);
	}
	local_bh_enable();

	return IRQ_HANDLED;
}

static inline const char *
espwl_pcie_msix_name(struct device *dev, struct espwl_pci *wpub_pci, int i)
{
	if (i == 0)
		return DRV_NAME ":default_queue";
	if (i == wpub_pci->alloc_vecs - 1)
		return DRV_NAME ":exception";

	return devm_kasprintf(dev, GFP_KERNEL, DRV_NAME ":queue_%d", i);
}

static int espwl_pcie_msix_setup(struct espwl_pci *wpub_pci)
{
	struct espwl *wpub = espwl_pci_get_espwl(wpub_pci);
	int ret, i = 0;
	int hw_num_vecs, max_irqs, num_irqs;
	struct pci_dev *pdev = wpub_pci->pdev;

	hw_num_vecs = pci_msix_vec_count(pdev);
	if (hw_num_vecs <= 0) {
		espwl_warn(wpub,
			   "MSI-X not supported, running in polled mode\n");
		return -EPERM;
	}
	espwl_info(wpub, "MSI-X supported, hw num_vecs = %d\n", hw_num_vecs);

	max_irqs = min_t(u32, num_online_cpus() + 2, hw_num_vecs);
	for (i = 0; i < max_irqs; i++) {
		wpub_pci->msix_entries[i].entry = i;
	}

	num_irqs = pci_alloc_irq_vectors(wpub_pci->pdev, 2, max_irqs,
					 PCI_IRQ_MSIX | PCI_IRQ_AFFINITY);
	if (num_irqs < 0) {
		espwl_err(wpub, "error enabling MSI-X (%d)\n", num_irqs);
		goto enable_msi;
	} else {
		espwl_dbg(wpub, ESPWL_DBG_PCI, "enabled MSI-X %d vectors\n",
			  num_irqs);
	}

	wpub_pci->alloc_vecs = num_irqs;
	wpub_pci->msix_enabled = true;

	return 0;

enable_msi:
	ret = pci_enable_msi(pdev);
	if (ret) {
		dev_err(&pdev->dev, "pci_enable_msi failed - %d\n", ret);
	}
	return ret;
}

static __maybe_unused void
espwl_pcie_irq_set_affinity(struct espwl_pci *wpub_pci)
{
	int iter_rx_q, i, ret, cpu, offset;

	i = 1; // skip 0
	iter_rx_q = wpub_pci->alloc_vecs - 1 + i;
	offset = 1 + i;
	for (; i < iter_rx_q; i++) {
		cpu = cpumask_next(i - offset, cpu_online_mask);
		cpumask_set_cpu(cpu, &wpub_pci->affinity_mask[i]);
		ret = irq_set_affinity_hint(wpub_pci->msix_entries[i].vector,
					    &wpub_pci->affinity_mask[i]);
		if (ret)
			pr_err("failed to set affinity mask for IRQ %d\n",
			       wpub_pci->msix_entries[i].vector);
	}
}

static int espwl_pcie_init_msix_handler(struct espwl_pci *wpub_pci)
{
	struct pci_dev *pdev = wpub_pci->pdev;
	int i;

	for (i = 0; i < wpub_pci->alloc_vecs; i++) {
		int ret;
		struct msix_entry *msix_entry;
		const char *qname =
			espwl_pcie_msix_name(&pdev->dev, wpub_pci, i);
		if (!qname)
			return -ENOMEM;

		msix_entry = &wpub_pci->msix_entries[i];
		ret = devm_request_threaded_irq(
			&pdev->dev,
			pci_irq_vector(pdev, i), //msix_entry->vector,
			espwl_pcie_msix_isr,
			(i == 0) ? espwl_pcie_irq_msix_handler :
				   espwl_pcie_irq_rx_msix_handler,
			IRQF_SHARED, qname, msix_entry);
		if (ret) {
			pr_err("Error setup MSI-X intr %d vector handler(%d)\n",
			       i, ret);
			return ret;
		}
	}
	/* set irq affinity */
	//plda_pcie_irq_set_affinity(pldadev_pci);

	return 0;
}

static __maybe_unused void
plda_pcie_free_msix_handler(struct espwl_pci *wpub_pci)
{
	struct pci_dev *pdev = wpub_pci->pdev;
	struct msix_entry *msix_entry;
	int i;

	if (wpub_pci->msix_enabled) {
		for (i = 0; i < wpub_pci->alloc_vecs; i++) {
			irq_set_affinity_hint(wpub_pci->msix_entries[i].vector,
					      NULL);
			msix_entry = &wpub_pci->msix_entries[i];
			//devm_free_irq(&pdev->dev, msix_entry->vector, msix_entry);
			devm_free_irq(&pdev->dev, pci_irq_vector(pdev, i),
				      msix_entry);
		}
	}
}

static void espwl_pcie_msix_teardown(struct espwl *wpub)
{
	struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);
	struct pci_dev *pdev = wpub_pci->pdev;
	int i;

	if (wpub_pci->msix_enabled) {
		for (i = 0; i < wpub_pci->alloc_vecs; i++) {
			struct msix_entry *msix_entry;
			msix_entry = &wpub_pci->msix_entries[i];
			//devm_free_irq(&pdev->dev, pci_irq_vector(pdev, i), msix_entry);
			synchronize_irq(msix_entry->vector);
			irq_set_affinity_hint(msix_entry->vector, NULL);
		}

		pci_disable_msix(pdev);
		//pci_free_irq_vectors(wpub_pci->pdev);
		wpub_pci->msix_enabled = false;
	}
}

/*
 * HIF Interface Ops
 */
static int espwl_pci_hif_suspend(struct espwl *wpub)
{
	/* Nothing to do; the important stuff is in the driver suspend. */
	return 0;
}

static int espwl_pci_hif_resume(struct espwl *wpub)
{
	/* Nothing to do; the important stuff is in the driver resume. */
	return 0;
}

/*
 * PCIe Tx/Rx Queues mechanism
 */
int espwl_txq_space(struct espwl *wpub, const struct espwl_txq *q)
{
	unsigned int max;
	unsigned int used;

	if (q->n_window > 256)
		max = q->n_window;
	else
		max = 256 - 1;

	used = (q->write_ptr - q->read_ptr) & (256 - 1);
	if (WARN_ON(used > max))
		return 0;

	return max - used;
}

static int espwl_pcie_enqueue_hcmd(struct espwl *wpub,
				   struct espwl_host_cmd *cmd)
{
	struct espwl_device_cmd *out_cmd;
	struct espwl_cmd_metadata *out_meta;
	int idx;
	u16 cmd_size;
	unsigned long flags;
	struct espwl_pcie_tfd *tfd;

	struct espwl_txq *txq = wpub->txqs.txq[wpub->txqs.cmd.q_id];
	cmd_size = sizeof(struct espwl_cmd_header);

	spin_lock_irqsave(&txq->lock, flags);

	idx = espwl_txq_get_cmd_index(txq, txq->write_ptr);
	tfd = espwl_txq_get_tfd(wpub, txq, txq->write_ptr);
	memset(tfd, 0, sizeof(*tfd));

	if (espwl_txq_space(wpub, txq) < ((cmd->flags & CMD_ASYNC) ? 2 : 1)) {
		spin_unlock_irqrestore(&txq->lock, flags);
		espwl_err(wpub, "No space in command queue\n");
		idx = -ENOSPC;
		goto free_dup_buf;
	}

	cmd_size += cmd->len;
	out_cmd = txq->entries[idx].cmd;
	out_meta = &txq->entries[idx].meta;

	/* re-init meta */
	memset(out_meta, 0, sizeof(*out_meta));
	if (cmd->flags & CMD_WANT_SKB)
		out_meta->source = cmd;

	/* setup the header */
	out_cmd->hdr.cmd = espwl_cmd_opcode(cmd->id);
	out_cmd->hdr.group_id = espwl_cmd_groupid(cmd->id);
	out_cmd->hdr.version = espwl_cmd_version(cmd->id);
	out_cmd->hdr.length =
		cpu_to_le16(cmd_size - sizeof(struct espwl_cmd_header));
	out_cmd->hdr.reserved = 0;
	out_cmd->hdr.sequence = cpu_to_le16(QUEUE_TO_SEQ(wpub->txqs.cmd.q_id) |
					    INDEX_TO_SEQ(txq->write_ptr));

free_dup_buf:

	return 0;
}

static int espwl_pcie_tx(struct espwl *wpub, struct sk_buff *skb,
			 struct espwl_device_tx_cmd *dev_cmd, int txq_id)
{
	//TODO
	return 0;
}

static __maybe_unused void espwl_pcie_txq_reclaim(struct espwl *wpub,
						  int txq_id, int ssn,
						  struct sk_buff_head *skbs)
{
	//TODO
}

static int espwl_pcie_start_hw(struct espwl *wpub)
{
	//TODO
	espwl_info(wpub, "starting hw\n");

	return 0;
}

static void espwl_pcie_stop_hw(struct espwl *wpub)
{
	//TODO
	espwl_info(wpub, "stopping hw\n");
}

void espwl_pci_init_txbuff(struct espwl_sip *sip, uint32_t tx_buff_num)
{
	/* Allocate txbuff_recycle array dynamically based on tx_buff_num */
	struct espwl_pci *wpub_pci = espwl_pci_priv(sip->wpub);
	/* Free existing allocation if any */
	if (wpub_pci->txbuff_recycle) {
		pr_warn("%s: txbuff_recycle is already allocated\n", __func__);
	} else {
		wpub_pci->txbuff_recycle = kzalloc(
			sizeof(struct txbuff_skb) * tx_buff_num, GFP_KERNEL);
		if (!wpub_pci->txbuff_recycle) {
			pr_warn("%s: Failed to allocate txbuff_recycle array\n",
				__func__);
			return;
		}
		wpub_pci->txbuff_recycle_size = tx_buff_num;
		/* Initialize the array */
		int i;
		for (i = 0; i < tx_buff_num; i++) {
			wpub_pci->txbuff_recycle[i].bmap_state = 0;
			wpub_pci->txbuff_recycle[i].diliver_skb = NULL;
		}
		atomic_set(&sip->tx_queue_fw, tx_buff_num);
		tx_buff_num_record = tx_buff_num;
		printk("Set tx_queue_fw:%d, tx_buff_num_record:%d\n",
		       atomic_read(&sip->tx_queue_fw), tx_buff_num_record);
	}
}

static bool espwl_pci_alloc_txbuff(struct espwl *wpub,
				   struct sip_txbuff_addr *tx_addr,
				   struct sk_buff *tx_skb)
{
	struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);
	int found_bit;

	found_bit = espwl_bitmap_find_first_free(wpub_pci);
	if (found_bit == -1) {
		espwl_err(wpub, "not find free pages\n");
		return false;
	}

	tx_addr->curr_bit = found_bit; //free pages found
	tx_addr->vaddr =
		wpub_pci->tx_buff.vaddr + (found_bit * LLDESC_TXBUFF_MBLK_SIZE);
	tx_addr->paddr =
		wpub_pci->tx_buff.paddr + (found_bit * LLDESC_TXBUFF_MBLK_SIZE);

	/* convert to axiaddr */
	//TODO
	//tx_addr->paddr

	/* occur this bit */
	espwl_bitmap_set_state(wpub_pci, tx_addr->curr_bit, 1,
			       tx_skb); //set busy
	return true;
}

static void espwl_pci_free_txbuff(struct espwl *wpub,
				  struct sip_txbuff_addr *tx_addr)
{
	struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);

	if (espwl_bitmap_get_state(wpub_pci, tx_addr->curr_bit))
		espwl_bitmap_set_state(wpub_pci, tx_addr->curr_bit, 0,
				       NULL); //set free
}

static int espwl_pci_common_write(struct espwl_sip *sip, u8 *buf, u32 length,
				  int sync)
{
	struct espwl *wpub = sip->wpub;
	struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);
	uint32_t write_len = 0;

	//length = roundup(length, sctrl->sip->tx_blksz);
	length = roundup(length, LLDESC_TX_MBLK_SIZE);
	write_len = __fifo_put(&wpub_pci->tx_fifo, buf, length);
	/* notify the slave that data write done */
	espwl_pci_write32(wpub, MBX0_MESSAGE0_ADDRESS,
			  PCIE_FW_SIP_FROM_HOST); //CMD ID

	if (write_len < length) {
		espwl_err(wpub,
			  "pci_common_write() error: write_len %d length %d\n",
			  write_len, length);
		return -1;
	}

	return 0;
}

/*
 * Firmware download
 */

static inline u32 get_dma_hi_addr(dma_addr_t addr)
{
	return (sizeof(addr) > sizeof(u32) ? upper_32_bits(addr) : 0);
}

static void espwl_pcie_load_fw_chunk_msg(struct espwl *wpub, u32 dst_addr,
					 dma_addr_t phy_addr, u32 byte_cnt)
{
#if CONFIG_ESPWL_E22_ECO0
	if (get_dma_hi_addr(phy_addr) == 0)
		espwl_pci_write32(wpub, MBX0_MESSAGE1_ADDRESS, phy_addr);

	espwl_pci_write32(wpub, MBX0_MESSAGE2_ADDRESS, dst_addr);
	espwl_pci_write32(wpub, MBX0_MESSAGE3_ADDRESS, byte_cnt);
#else
	uint32_t src_hi, src_lo;

	src_hi = get_dma_hi_addr(phy_addr);
	espwl_pci_write32(wpub, MBX0_MESSAGE1_ADDRESS, src_hi);
	src_lo = lower_32_bits(phy_addr);
	espwl_pci_write32(wpub, MBX0_MESSAGE2_ADDRESS, src_lo);

	espwl_pci_write32(wpub, MBX0_MESSAGE3_ADDRESS, dst_addr);
	espwl_pci_write32(wpub, MBX0_MESSAGE4_ADDRESS, byte_cnt);
#endif

	espwl_pci_write32(wpub, MBX0_MESSAGE0_ADDRESS,
			  PCIE_FW_DL_SYNC); //CMD ID
}

static int espwl_pcie_load_fw_chunk(struct espwl *wpub, u32 dst_addr,
				    dma_addr_t phy_addr, u32 byte_cnt)
{
	int ret;

	wpub->fw_write_complete = false;

	espwl_pcie_load_fw_chunk_msg(wpub, dst_addr, phy_addr, byte_cnt);

	ret = wait_event_timeout(wpub->fw_write_waitq, wpub->fw_write_complete,
				 5 * HZ);
	if (!ret) {
		espwl_err(wpub, "failed to load firmware chunk\n");
		return -ETIMEDOUT;
	}

	return 0;
}

#define MEM_TLB_MAX_LENGTH (0x00020000) //128KB

static int espwl_pcie_load_section(struct espwl *wpub,
				   struct esp_img_blk *block)
{
	u32 offset, chunk_sz = min_t(u32, MEM_TLB_MAX_LENGTH, block->data_len);
	dma_addr_t paddr;
	u8 *vaddr;
	int ret = 0;

	espwl_info(wpub, "fw segment being downloaded...\n");
	vaddr = dma_alloc_coherent(wpub->dev, chunk_sz, &paddr,
				   GFP_KERNEL | __GFP_NOWARN);
	if (!vaddr) {
		espwl_warn(wpub, "falling back to small chunks of DMA\n");
		chunk_sz = PAGE_SIZE;
		vaddr = dma_alloc_coherent(wpub->dev, chunk_sz, &paddr,
					   GFP_KERNEL);
		if (!vaddr)
			return -ENOMEM;
	}

	for (offset = 0; offset < block->data_len; offset += chunk_sz) {
		u32 copy_size, dst_addr;

		copy_size = min_t(u32, chunk_sz, block->data_len - offset);
		dst_addr = block->load_addr + offset;

		memcpy(vaddr, (const u8 *)block->data + offset, copy_size);
		ret = espwl_pcie_load_fw_chunk(wpub, dst_addr, paddr,
					       copy_size);
		if (ret) {
			espwl_err(wpub, "could not load the segment\n");
			break;
		}
	}

	dma_free_coherent(wpub->dev, chunk_sz, vaddr, paddr);
	espwl_info(wpub, "fw download done.\n");
	return ret;
}

static void espwl_pcie_active_timer_msg_fw(struct espwl *wpub)
{
	espwl_pci_write32(wpub, MBX0_MESSAGE7_ADDRESS, PCIE_FW_ACTIVE_TIMER);
}

static int espwl_pcie_run_fw_msg(struct espwl *wpub, u32 magic, u32 app_addr)
{
	espwl_pci_write32(wpub, MBX0_MESSAGE1_ADDRESS, magic);
#if CONFIG_ESPWL_E22_ECO0
	espwl_pci_write32(wpub, MBX0_MESSAGE2_ADDRESS, app_addr);
#else
	espwl_pci_write32(wpub, MBX0_MESSAGE3_ADDRESS, app_addr);
#endif
	espwl_pci_write32(wpub, MBX0_MESSAGE0_ADDRESS,
			  PCIE_FW_REQ_RUN); //CMD ID

	//wait_for_completion(&wpub->fw_req_run);
	return 0;
}

/**
 * espwl_pcie_fw_is_alive - Check if firmware is already running
 * @wpub: driver context
 *
 * Read mailbox7 register to check if firmware has written the alive magic.
 * This is used to skip firmware download on driver reload (rmmod/insmod).
 *
 * Return: true if firmware is alive, false otherwise
 */
static bool espwl_pcie_fw_is_alive(struct espwl *wpub)
{
	u32 magic = espwl_pci_read32(wpub, MBX0_MESSAGE7_ADDRESS);
	espwl_info(wpub, "firmware alive magic: 0x%08X (expected: 0x%08X)\n",
		   magic, FW_ALIVE_MAGIC);
	return (magic == FW_ALIVE_MAGIC);
}

static int espwl_pcie_init_for_fw(struct espwl *wpub, struct espwl_pci *dev)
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

static int espwl_pcie_send_mailbox_msg(struct espwl *wpub, u32 cmd_id,
				       dma_addr_t phy_addr, u32 data_len)
{
	espwl_pci_write32(wpub, MBX0_MESSAGE0_ADDRESS, cmd_id); //CMD ID

	return 0;
}

static int espwl_pcie_alloc_dma_buffer(struct espwl_pci *wpub_pci,
				       struct espwl_pci_dma_fifo *fifo,
				       u32 length, u32 align_size, u32 caps)
{
	u32 chunk_sz = length;
	dma_addr_t paddr;
	u8 *vaddr = NULL;
	size_t align =
		align_size; //align to xM since pcie mapping align required
	size_t size = chunk_sz + align - 1;
	int ret = 0;

	if (caps == DMA_BIDIRECTIONAL)
		vaddr = dma_alloc_noncoherent(wpub_pci->dev, size, &paddr,
					      DMA_TO_DEVICE, GFP_KERNEL);

	if (caps == DMA_TO_DEVICE)
		vaddr = dma_alloc_attrs(wpub_pci->dev, size, &paddr,
					GFP_KERNEL | __GFP_ZERO,
					DMA_ATTR_FORCE_CONTIGUOUS);

	if (caps == DMA_FROM_DEVICE)
		vaddr = dma_alloc_noncoherent(wpub_pci->dev, size, &paddr,
					      DMA_FROM_DEVICE, GFP_KERNEL);

	if (!vaddr) {
		dev_err(wpub_pci->dev, "failed alloc chunks of DMA\n");
		return -ENOMEM;
	}
	dev_info(wpub_pci->dev, "pcie alloc DMA buffer(size:0x%08x)\n",
		 chunk_sz);

	/* init the paddr and vaddr to espwl_pci dev */
	fifo->paddr = ALIGN(paddr, align);
	fifo->vaddr = vaddr + (fifo->paddr - paddr);

	dev_info(wpub_pci->dev, "alloc dma buffer align paddr=%llx, vaddr=%p",
		 fifo->paddr, fifo->vaddr);

	return ret;
}

/* Allocate coherent DMA buffer for TX stats - target writes, host reads */
static int espwl_pcie_alloc_txstats_buffer(struct espwl_pci *wpub_pci,
					   struct espwl_pci_dma_buf *buf,
					   u32 chunk_sz, u32 align_size)
{
	dma_addr_t paddr = 0;
	void *vaddr = NULL;
	size_t align =
		align_size; //align to xM since pcie mapping align required
	size_t size = chunk_sz + align - 1;

	vaddr = dma_alloc_coherent(wpub_pci->dev, size, &paddr, GFP_KERNEL);

	if (!vaddr) {
		dev_err(wpub_pci->dev,
			"failed to alloc TX stats coherent DMA buffer\n");
		return -ENOMEM;
	}
	dev_info(wpub_pci->dev,
		 "pcie alloc TX stats coherent DMA buffer(size:0x%08x)\n",
		 chunk_sz);

	/* Store addresses directly - dma_alloc_coherent provides proper alignment */
	buf->paddr = ALIGN(paddr, align);
	buf->vaddr = vaddr + (buf->paddr - paddr);

	dev_info(wpub_pci->dev, "TX stats coherent DMA: paddr=%llx, vaddr=%p",
		 buf->paddr, buf->vaddr);

	return 0;
}

static int espwl_pci_desc_init(struct espwl *wpub,
			       struct espwl_pci_dma_rx_desc *desc)
{
	struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);
	struct espwl_pci_dma_ring *rx_ring = &wpub_pci->rx_ring;
	struct espwl_pci_dma_rx_desc *rx_desc = NULL;
	int idx;

	for (idx = 0; idx < PCIE_RX_DESC_NUM; idx++) {
		rx_desc = (struct espwl_pci_dma_rx_desc
				   *)(rx_ring->ring_head +
				      idx * rx_ring->desc_size);
		rx_desc->buffer_size = PCIE_RX_BUFF_SIZE;
		rx_desc->buffer_len = 0;
		rx_desc->rsvd = 0;
		rx_desc->eof = 0;
		rx_desc->owner = 1;
		rx_desc->buff = (u32)(PCIE_RXADDR_BUF_START +
				      (idx * PCIE_RX_BUFF_SIZE));
	}

	return 0;
}

static int espwl_pci_ring_init(struct espwl *wpub,
			       struct espwl_pci_dma_ring *rx_ring)
{
	spin_lock_init(&rx_ring->lock);

	rx_ring->ring_head = (u8 *)(rx_ring->vaddr);
	rx_ring->ring_head_dma = (dma_addr_t)(rx_ring->paddr);
	rx_ring->desc_size = sizeof(struct espwl_pci_dma_rx_desc);
	rx_ring->len = sizeof(struct espwl_pci_dma_rx_desc) * PCIE_RX_DESC_NUM;
	rx_ring->frag_num = 0;

	return 0;
}

static int espwl_pci_alloc_rx_desc_buffer(struct espwl *wpub,
					  struct espwl_pci_dma_ring *rx_ring,
					  u32 length, u32 align_size)
{
	u32 chunk_sz = length;
	dma_addr_t paddr;
	u8 *vaddr = NULL;
	size_t align =
		align_size; //align to xM since pcie mapping align required
	size_t size = chunk_sz + align - 1;
	int ret = 0;

	vaddr = dma_alloc_coherent(wpub->dev, size, &paddr, GFP_KERNEL);

	if (!vaddr) {
		espwl_warn(wpub, "failed alloc chunks of DMA\n");
		return -ENOMEM;
	}
	espwl_info(wpub, "pcie alloc DMA buffer(size:0x%08x)\n", chunk_sz);

	rx_ring->paddr = ALIGN(paddr, align);
	rx_ring->vaddr = vaddr + (rx_ring->paddr - paddr);

	return ret;
}

static int espwl_pci_alloc_rx_dma_buffer(struct espwl *wpub,
					 struct espwl_pci_dma_buf *rx_dma_buf,
					 u32 length, u32 align_size)
{
	u32 chunk_sz = length;
	dma_addr_t paddr;
	u8 *vaddr = NULL;
	size_t align =
		align_size; //align to xM since pcie mapping align required
	size_t size = chunk_sz + align - 1;
	int ret = 0;

	vaddr = dma_alloc_noncoherent(wpub->dev, size, &paddr, DMA_FROM_DEVICE,
				      GFP_KERNEL);

	if (!vaddr) {
		espwl_warn(wpub, "failed alloc chunks of DMA\n");
		return -ENOMEM;
	}
	espwl_info(wpub, "pcie alloc DMA buffer(size:0x%08x)\n", chunk_sz);

	rx_dma_buf->paddr = ALIGN(paddr, align);
	rx_dma_buf->vaddr = vaddr + (rx_dma_buf->paddr - paddr);

	return ret;
}

int espwl_pci_rx_dma_init(struct espwl *wpub)
{
	struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);
	struct espwl_pci_dma_ring *rx_ring = &wpub_pci->rx_ring;
	struct espwl_pci_dma_buf *rx_dma_buf = &wpub_pci->rx_dma_buf;
	struct espwl_pci_dma_rx_desc *rx_desc = NULL;

	espwl_pci_alloc_rx_desc_buffer(wpub, rx_ring, (PCIE_RX_DMA_DESC_SIZE),
				       (1 << 21));
	espwl_pci_alloc_rx_dma_buffer(wpub, rx_dma_buf,
				      (PCIE_RX_DMA_BUFFER_SIZE), (1 << 21));

	espwl_pci_ring_init(wpub, rx_ring);
	espwl_pci_desc_init(wpub, rx_desc);

	return 0;
}

static int espwl_pcie_poll_target_on_evt(struct espwl_sif_ctrl *sifctrl)
{
	int ret = 0;

	BUG_ON(!sifctrl || !sifctrl->sip);
	espwl_dbg(sifctrl->sip->wpub, ESPWL_DBG_BOOT,
		  "polling target on event... 5\n");

	if (sifctrl->gl_target_on_cplx) {
		ret = wait_for_completion_timeout(sifctrl->gl_target_on_cplx,
						  5 * HZ);
	}

	espwl_dbg(sifctrl->sip->wpub, ESPWL_DBG_BOOT,
		  "******time remain****** = [%d]\n", ret);
	if (ret <= 0) {
		espwl_err(sifctrl->sip->wpub, "target on event timeout\n");
		return -ETIMEDOUT;
	}

#ifdef CONFIG_ESPWL_GENETLINK_TESTMODE
	int ret2;
	ret2 = espwl_tm_genl_init(sifctrl->sip->wpub);
	if (ret2) {
		espwl_err(sifctrl->sip->wpub,
			  "failed to init netlink testmode\n");
	}
#endif

	espwl_dbg(sifctrl->sip->wpub, ESPWL_DBG_BOOT,
		  "target on event received\n");
	return 0;
}

static int espwl_pcie_poll_bootup_evt(struct espwl_sif_ctrl *sifctrl)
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
	return 0;
}

static int espwl_axi2pcie_address_mapping(struct espwl *wpub)
{
	struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);

	/* Pass host DMA buffer addresses to firmware for AXI-to-PCIe mapping. */
	espwl_pci_write32(wpub, MBX0_MESSAGE1_ADDRESS,
			  upper_32_bits(wpub_pci->tx_buff.paddr));
	espwl_pci_write32(wpub, MBX0_MESSAGE2_ADDRESS,
			  lower_32_bits(wpub_pci->tx_buff.paddr));
	espwl_pci_write32(wpub, MBX0_MESSAGE3_ADDRESS,
			  upper_32_bits(wpub_pci->tx_fifo.paddr));
	espwl_pci_write32(wpub, MBX0_MESSAGE4_ADDRESS,
			  lower_32_bits(wpub_pci->tx_fifo.paddr));
	espwl_pci_write32(wpub, MBX0_MESSAGE5_ADDRESS,
			  upper_32_bits(wpub_pci->rx_fifo.paddr));
	espwl_pci_write32(wpub, MBX0_MESSAGE6_ADDRESS,
			  lower_32_bits(wpub_pci->rx_fifo.paddr));
	espwl_pci_write32(wpub, MBX0_MESSAGE7_ADDRESS,
			  upper_32_bits(wpub_pci->rx_ring.paddr));
	espwl_pci_write32(wpub, MBX0_MESSAGE8_ADDRESS,
			  lower_32_bits(wpub_pci->rx_ring.paddr));
	espwl_pci_write32(wpub, MBX0_MESSAGE9_ADDRESS,
			  upper_32_bits(wpub_pci->rx_dma_buf.paddr));
	espwl_pci_write32(wpub, MBX0_MESSAGE10_ADDRESS,
			  lower_32_bits(wpub_pci->rx_dma_buf.paddr));
	espwl_pci_write32(wpub, MBX0_MESSAGE11_ADDRESS,
			  upper_32_bits(wpub_pci->tx_recycle_fifo.paddr));
	espwl_pci_write32(wpub, MBX0_MESSAGE12_ADDRESS,
			  lower_32_bits(wpub_pci->tx_recycle_fifo.paddr));
	espwl_pci_write32(wpub, MBX0_MESSAGE13_ADDRESS,
			  upper_32_bits(wpub_pci->tx_stats.paddr));
	espwl_pci_write32(wpub, MBX0_MESSAGE14_ADDRESS,
			  lower_32_bits(wpub_pci->tx_stats.paddr));

	/* Debug: verify TX stats address was written correctly */
	espwl_info(wpub, "Mailbox 13/14 (TX stats): wrote paddr=0x%llx\n",
		   (unsigned long long)wpub_pci->tx_stats.paddr);

	espwl_pcie_send_mailbox_msg(wpub, PCIE_FW_SIP_CTRL_CMD, 0, 0);

	return 0;
}

static int espwl_pci_device_new(struct espwl *wpub)
{
	int ret = 0;
	uint32_t reg_val = 0;
	struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);
	struct espwl_sif_ctrl *sctrl = wpub->esp_sip->sctrl;

	/* completion for target on event poll */
	init_completion(&wpub_pci->target_on_completion);
	sctrl->gl_target_on_cplx = &wpub_pci->target_on_completion;

	/* completion for boot up event poll */
	init_completion(&wpub_pci->bootup_completion);
	sctrl->gl_bootup_cplx = &wpub_pci->bootup_completion;

#if !CONFIG_ESPWL_E22_ECO0
	/* completion for ROM download status poll */
	init_completion(&wpub_pci->rom_dl_status_completion);
#endif

	/* Tx FIFO to carry tx desc */
	espwl_pcie_alloc_dma_buffer(wpub_pci, &wpub_pci->tx_fifo,
				    PCIE_DMA_TX_SIZE, (1 << 20),
				    DMA_BIDIRECTIONAL);
	/* Tx Buff to carry mpdu */
	espwl_pcie_alloc_dma_buffer(wpub_pci, &wpub_pci->tx_buff,
				    PCIE_DMA_TXBUFF_SIZE, (1 << 21),
				    DMA_TO_DEVICE);

	/* Tx Buff Bitmap */
	spin_lock_init(&wpub->bitmap_lock);
	/* txbuff_recycle will be allocated dynamically in espwl_sip_parse_events
	 * when SIP_EVT_TARGET_ON event is received */
	wpub_pci->txbuff_recycle = NULL;
	wpub_pci->txbuff_recycle_size = 0;
	wpub->mapaddr_start = PCIE_AXI_TXBUFF_START;
	wpub->mapaddr_mask = (PCIE_DMA_TXBUFF_SIZE - 1);

	/* Rx Buff for sip evt */
	espwl_pcie_alloc_dma_buffer(wpub_pci, &wpub_pci->rx_fifo,
				    PCIE_DMA_RX_SIZE, (1 << 20),
				    DMA_FROM_DEVICE);

	/* Rx buffer for tx complete recycle */
	espwl_pcie_alloc_dma_buffer(wpub_pci, &wpub_pci->tx_recycle_fifo,
				    PCIE_TXCYCLE_FIFO_SIZE,
				    PCIE_TXCYCLE_FIFO_SIZE, DMA_FROM_DEVICE);

	ret = espwl_pcie_alloc_txstats_buffer(wpub_pci, &wpub_pci->tx_stats,
					      PCIE_TX_STATS_SIZE,
					      PCIE_TX_STATS_SIZE);
	if (ret) {
		espwl_err(wpub, "failed to allocate TX stats buffer: %d\n",
			  ret);
		goto error;
	}
	espwl_info(
		wpub,
		"TX stats buffer allocated: paddr=0x%llx vaddr=%p size=%dKB (coherent DMA)\n",
		(unsigned long long)wpub_pci->tx_stats.paddr,
		wpub_pci->tx_stats.vaddr, PCIE_TX_STATS_SIZE / 1024);

	__fifo_init(wpub_pci, &wpub_pci->tx_fifo, PCIE_DMA_TX_SIZE);
	__fifo_init(wpub_pci, &wpub_pci->rx_fifo, PCIE_DMA_RX_SIZE);
	__fifo_init(wpub_pci, &wpub_pci->tx_recycle_fifo,
		    PCIE_TXCYCLE_FIFO_SIZE); //32KB

	/* alloc RX DMA ring and buf init */
	espwl_pci_rx_dma_init(wpub);

	/* setup mailbox mapping table */
	plda_pcie2axi_mailbox_enable(wpub);
	/* setup mac mapping table */
	plda_pcie2axi_mac_mapping_enable(wpub);
	espwl_info(wpub, "pcie2axi address mapping setup\n");
	reg_val = espwl_pci_read32(wpub, MBX0_MESSAGE0_ADDRESS);
	if (reg_val == 0xFFFFFFFF) {
		espwl_err(
			wpub,
			"WARNING: pcie access path is unavailable! Please reboot on PC or Power Reset on RPI5!\n");
		ret = -EIO;
		goto error;
	}

	/* firmware state */
	wpub->fw_state = ESP_NO_FW;
	init_waitqueue_head(&wpub->fw_write_waitq);
	init_waitqueue_head(&wpub->wow_set_done_waitq);
	init_waitqueue_head(&wpub->wakeup_completed_waitq);

	/* init interrupt, maybe MSI-X */
	spin_lock_init(&wpub_pci->irq_lock);

	ret = espwl_pcie_msix_setup(wpub_pci);
	if (ret) {
		espwl_err(wpub, "failed to setup msix interrupts, err %d\n",
			  ret);
		goto error;
	}

	/* register interrupt handler */
	if (wpub_pci->msix_enabled) {
		ret = espwl_pcie_init_msix_handler(wpub_pci);
		if (ret) {
			espwl_err(wpub, "failed to init msix handler: %d\n",
				  ret);
			goto error;
		}
	} else {
		/* setup msix interrupt table */
		plda_setup_msix_table(wpub);
	}

	espwl_sip_pci_state(wpub_pci->sifctrl);

	/* Check if firmware is already running (e.g., after rmmod/insmod) */
	bool fw_alive = false;
	if (espwl_pcie_fw_is_alive(wpub)) {
		wpub->fw_state = ESP_FW_ALIVE;
		espwl_info(wpub, "firmware already running, skip download\n");
		espwl_init_hw_params(wpub);
		fw_alive = true;
	}

	/* firmware download */
	if (!fw_alive) {
#if CONFIG_ESPWL_E22_ECO0
		if (espwl_pcie_init_for_fw(wpub, wpub_pci))
			goto error;
#else
		/* download request with pcie interface */
		if (espwl_pcie_request_rom_dl_status(wpub) == 0) {
			espwl_pcie_init_for_fw(wpub, wpub_pci);
		} else {
			espwl_init_hw_params(wpub);
			espwl_info(
				wpub,
				"firmware already downloading, skip download\n");
		}
#endif
	}

	/* waiting for chip boot up */
	msleep(1000);
	/* fw boot up then config address mapping information */
	espwl_axi2pcie_address_mapping(wpub);

	if (fw_alive) {
		msleep(100); //waiting for address mapping done
		espwl_sip_get_mac_addr(wpub->esp_sip);
	}
	/* waiting for target on evt */
	if (espwl_pcie_poll_target_on_evt(sctrl)) {
		espwl_dbg(wpub, ESPWL_DBG_FW,
			  "espwl_pcie_poll_target_on_evt err\n");
	}

	memcpy(wpub->mac_addr, wpub->esp_sip->wifi_addr, ETH_ALEN);

	return 0;

error:
	return ret ? ret : -ENOMEM;
}

static int espwl_pci_sip_init(struct espwl *wpub)
{
	int retval = 0;
	struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);

	wpub_pci->shmem = (struct espwl_share_mem *)kzalloc(
		sizeof(struct espwl_share_mem), GFP_KERNEL);
	if (!wpub_pci->shmem) {
		espwl_dbg(wpub, ESPWL_DBG_BOOT,
			  "espwl share mem create failed\n");
		retval = -ENOMEM;
		goto err_alloc_mem;
	}

	/* init something about share mem */
	spin_lock_init(&wpub_pci->shmem->lock);
	atomic_set(&wpub_pci->shmem->ref, 0);
	wpub_pci->shmem->boot_state = 0;
	wpub_pci->shmem->download_flag = false;
	//wpub_pci->shmem->boot_state = BOOT_STATE_ALL_IDLE;
	wpub_pci->shmem->sip = NULL;
	wpub_pci->shmem->prev_sctrl = NULL;

	/* init sif ctrl */
	if (likely(wpub_pci->shmem)) {
		wpub_pci->sifctrl =
			kzalloc(sizeof(struct espwl_sif_ctrl), GFP_KERNEL);
		if (!wpub_pci->sifctrl) {
			retval = -ENOMEM;
			goto err_alloc_mem;
		}
		wpub_pci->sifctrl->shmem = wpub_pci->shmem;

		if (!wpub_pci->sifctrl->sip) {
			wpub_pci->shmem->sip = wpub_pci->sifctrl->sip =
				espwl_sip_attach(wpub_pci->sifctrl);
			if (likely(wpub_pci->sifctrl->sip)) {
				espwl_dbg(wpub, ESPWL_DBG_BOOT,
					  "sip->rxseq = %d\n",
					  wpub_pci->sifctrl->sip->rxseq);
			}
			if (!wpub_pci->sifctrl->sip) {
				espwl_dbg(wpub, ESPWL_DBG_BOOT,
					  "sip alloc error\n");
				retval = -ENOMEM;
				goto err_alloc_mem;
			}
			/* loop pointer for each other */
			wpub->esp_sip = wpub_pci->sifctrl->sip;
			wpub_pci->sifctrl->sip->wpub = wpub;
		}

		/* temp buffer reserved for un-dma-able request */
		wpub_pci->sifctrl->dma_buffer = kzalloc(2048, GFP_KERNEL);
		if (!wpub_pci->sifctrl->dma_buffer) {
			espwl_err(wpub, "sifctrl alloc dma error\n");
			retval = -ENOMEM;
			goto err_alloc_mem;
		}

		if (wpub_pci->shmem->prev_sctrl) {
			wpub_pci->shmem->prev_sctrl->next = wpub_pci->sifctrl;
			wpub_pci->sifctrl->prev = wpub_pci->shmem->prev_sctrl;
		} else {
			wpub_pci->sifctrl->prev = NULL;
		}
		wpub_pci->sifctrl->next = NULL;
		wpub_pci->shmem->prev_sctrl = wpub_pci->sifctrl;
		wpub_pci->sifctrl->slc_blk_sz = 512; //todo
		//wpub_pci->sifctrl->func = func;
		//wpub_pci->sifctrl->id = id;
		wpub_pci->sifctrl->off = true;
	}

	return 0;

err_alloc_mem:
	if (wpub_pci->sifctrl->dma_buffer)
		kfree(wpub_pci->sifctrl->dma_buffer);
	if (wpub_pci->sifctrl)
		kfree(wpub_pci->sifctrl);
	if (wpub_pci->shmem)
		kfree(wpub_pci->shmem);

	return retval;
}

static bool espwl_pci_rxfifo_ring1_rptr_wptr_match(struct espwl *wpub)
{
	u32 reg = espwl_pci_read32(wpub, RXFIFO_RING1_DIAG);
	u32 rptr = (reg >> RXFIFO_RIGN1_RPTP_S) & RXFIFO_RIGN1_RPTP;
	u32 wptr = reg & RXFIFO_RIGN1_WPTP;

	return rptr == wptr;
}

bool espwl_pci_rxfifo_ring1_rptr_wptr_equal_timeout(struct espwl *wpub,
						    unsigned int timeout_ms)
{
	unsigned long deadline = jiffies + msecs_to_jiffies(timeout_ms);

	while (true) {
		if (espwl_pci_rxfifo_ring1_rptr_wptr_match(wpub))
			return true;
		if (time_after_eq(jiffies, deadline))
			return false;
		usleep_range(50, 100);
	}
}

/*
 * Probe main function
 */
static int espwl_pci_probe(struct pci_dev *pdev,
			   const struct pci_device_id *pci_dev)
{
	static const struct espwl_hif_ops espwl_pci_hif_ops = {
		.read8 = espwl_pci_read8,
		.read16 = espwl_pci_read16,
		.read32 = espwl_pci_read32,
		.write8 = espwl_pci_write8,
		.write16 = espwl_pci_write16,
		.write32 = espwl_pci_write32,
		.alloc_txbuff = espwl_pci_alloc_txbuff,
		.free_txbuff = espwl_pci_free_txbuff,
		.common_write = espwl_pci_common_write,
		.suspend = espwl_pci_hif_suspend,
		.resume = espwl_pci_hif_resume,
	};
	static const struct espwl_trans_ops espwl_pci_trans_ops = {
		.send_cmd = espwl_pcie_enqueue_hcmd,
		.tx = espwl_pcie_tx,
		.start_hw = espwl_pcie_start_hw,
		.stop_hw = espwl_pcie_stop_hw,
		.load_fw_section = espwl_pcie_load_section,
		.start_fw = espwl_pcie_run_fw_msg,
		.send_sip_cmd = espwl_send_sip_cmd,
		.cmd_enqueue = espwl_sip_cmd_enqueue,
		.tx_pkt_enqueue = espwl_sip_tx_data_pkt_enqueue,
		.alloc_ctrl_skb = espwl_sip_alloc_ctrl_skbuf,
		.reclaim_tx_credits = espwl_pcie_reclaim_tx_credits,
		.poll_bootup_evt = espwl_pcie_poll_bootup_evt,
		.active_timer_fw_msg = espwl_pcie_active_timer_msg_fw,
		.rxfifo_ring1_rptr_wptr_equal_timeout =
			espwl_pci_rxfifo_ring1_rptr_wptr_equal_timeout,
	};

	struct espwl *wpub;
	struct espwl_pci *wpub_pci;
	int ret = -ENOMEM;

	dev_info(&pdev->dev, "espwl: pci probe device_id=0x%x\n",
		 pci_dev->device);

	wpub = espwl_core_create(sizeof(*wpub_pci), &pdev->dev, ESPWL_BUS_PCI,
				 &espwl_pci_hif_ops, &espwl_pci_trans_ops);
	if (!wpub) {
		dev_err(&pdev->dev, "failed to allocate core\n");
		return -ENOMEM;
	}

	espwl_dbg(wpub, ESPWL_DBG_PCI, "pci probe %04x:%04x %04x:%04x\n",
		  pdev->vendor, pdev->device, pdev->subsystem_vendor,
		  pdev->subsystem_device);

	/* set up the wpub_pci information */
	wpub_pci = espwl_pci_priv(wpub);
	wpub_pci->pdev = pdev;
	wpub_pci->dev = &pdev->dev;
	wpub_pci->wpub = wpub;

	/* pdev info */
	wpub->id.vendor = pdev->vendor;
	wpub->id.device = pdev->device;
	wpub->id.subsystem_vendor = pdev->subsystem_vendor;
	wpub->id.subsystem_device = pdev->subsystem_device;

	ret = espwl_pci_claim_device(wpub, pdev);
	if (ret) {
		espwl_err(wpub, "failed to claim device: %d\n", ret);
		goto err_core_destroy;
	}

	ret = espwl_pci_setup_resource(wpub, pdev);
	if (ret) {
		espwl_err(wpub, "failed to setup resource: %d\n", ret);
		goto err_device;
	}

	/* Check Device */
	pci_read_config_word(pdev, PCI_VENDOR_ID, &wpub_pci->vendor_name);
	pci_read_config_word(pdev, PCI_DEVICE_ID, &wpub_pci->device_name);
	espwl_info(wpub, "Vendor 0x%x, Device 0x%x\n", wpub_pci->vendor_name,
		   wpub_pci->device_name);

	/* init sip data */
	ret = espwl_pci_sip_init(wpub);
	if (ret)
		goto err_device;

	/*
	 * NAPI: both napi_dev and rx_napi_dev are PCI-specific dummy
	 * netdevs. Use the dummy-netdev compat wrapper since
	 * init_dummy_netdev() was removed in v6.13.
	 */
	wpub->napi_dev = espwl_alloc_dummy_netdev();
	if (!wpub->napi_dev) {
		ret = -ENOMEM;
		goto err_device;
	}
	wpub->rx_napi_dev = espwl_alloc_dummy_netdev();
	if (!wpub->rx_napi_dev) {
		espwl_free_dummy_netdev(wpub->napi_dev);
		wpub->napi_dev = NULL;
		ret = -ENOMEM;
		goto err_device;
	}
	netif_napi_add_compat(wpub->napi_dev, &wpub->napi,
			      espwl_pcie_napi_poll);
	netif_napi_add_compat(wpub->rx_napi_dev, &wpub->rx_napi,
			      espwl_pcie_rx_dma_napi_poll);
	napi_enable(&wpub->napi);
	napi_enable(&wpub->rx_napi);

	/* init pcie addr mapping and interrupt */
	ret = espwl_pci_device_new(wpub);
	if (ret)
		goto err_free_napi;

	/* register the mac80211 core */
	ret = espwl_core_register(wpub);
	if (ret) {
		espwl_err(wpub, "failed to register driver core: %d\n", ret);
		goto err_free_irq;
	}

	return ret;

err_free_irq:
	espwl_pcie_msix_teardown(wpub);

err_free_napi:
	napi_disable(&wpub->rx_napi);
	napi_disable(&wpub->napi);
	netif_napi_del(&wpub->rx_napi);
	netif_napi_del(&wpub->napi);
	espwl_free_dummy_netdev(wpub->rx_napi_dev);
	wpub->rx_napi_dev = NULL;
	espwl_free_dummy_netdev(wpub->napi_dev);
	wpub->napi_dev = NULL;

err_device:
	espwl_pci_declaim_device(wpub, pdev);

err_core_destroy:
	espwl_core_destory(wpub);

	return ret;
}

static void espwl_pci_remove(struct pci_dev *pdev)
{
	struct espwl *wpub = pci_get_drvdata(pdev);
	struct espwl_pci *wpub_pci;

	if (!wpub)
		return;

	espwl_dbg(wpub, ESPWL_DBG_PCI, "espwl pci remove\n");

	wpub_pci = espwl_pci_priv(wpub);
	if (!wpub_pci)
		return;

	espwl_core_unregister(wpub);

	//espwl_pcie_msix_teardown(wpub);
	//TODO
#if CONFIG_ESPWL_GENETLINK_TESTMODE
	espwl_tm_genl_exit();
#endif
	plda_free_msix_table(wpub);

	/* Release PCI resources and disable device */
	espwl_pci_release(wpub);
	espwl_pci_declaim_device(wpub, pdev);
	napi_disable(&wpub->rx_napi);
	napi_disable(&wpub->napi);
	netif_napi_del(&wpub->rx_napi);
	netif_napi_del(&wpub->napi);
	espwl_free_dummy_netdev(wpub->rx_napi_dev);
	wpub->rx_napi_dev = NULL;
	espwl_free_dummy_netdev(wpub->napi_dev);
	wpub->napi_dev = NULL;
	espwl_core_destory(wpub);
	pci_set_drvdata(pdev, NULL);
}

/* Power Management */
#ifdef CONFIG_PM_SLEEP
static __maybe_unused int espwl_pci_suspend(struct espwl *wpub)
{
	return 0;
}
static __maybe_unused int espwl_pci_resume(struct espwl *wpub)
{
	return 0;
}

static __maybe_unused int espwl_pci_pm_suspend(struct device *dev)
{
	struct espwl *wpub = dev_get_drvdata(dev);
	int ret;

	ret = espwl_pci_suspend(wpub);
	if (ret)
		espwl_warn(wpub, "failed to suspend hif: %d\n", ret);

	return ret;
}

static __maybe_unused int espwl_pci_pm_resume(struct device *dev)
{
	struct espwl *wpub = dev_get_drvdata(dev);
	int ret;

	ret = espwl_pci_resume(wpub);
	if (ret)
		espwl_warn(wpub, "failed to resume hif: %d\n", ret);

	return ret;
}

static SIMPLE_DEV_PM_OPS(espwl_pci_pm_ops, espwl_pci_pm_suspend,
			 espwl_pci_pm_resume);

#define ESPWL_PCI_PM_OPS (&espwl_pci_pm_ops)
#else
#define ESPWL_PCI_PM_OPS NULL
#endif

/*
 * PCI Error Handlers
 */
static pci_ers_result_t espwl_pcie_error_detected(struct pci_dev *pdev,
						  pci_channel_state_t state)
{
	//TODO
	return PCI_ERS_RESULT_NEED_RESET;
}

static pci_ers_result_t espwl_pcie_slot_reset(struct pci_dev *pdev)
{
	//TODO
	return PCI_ERS_RESULT_RECOVERED;
}

static void espwl_pcie_error_resume(struct pci_dev *pdev)
{
	//TODO
}

static void espwl_pcie_reset_prepare(struct pci_dev *pdev)
{
	//TODO
}

static void espwl_pcie_reset_done(struct pci_dev *pdev)
{
	//TODO
}

static const struct pci_error_handlers espwl_pci_err_handlers = {
	.error_detected = espwl_pcie_error_detected,
	.slot_reset = espwl_pcie_slot_reset,
	.resume = espwl_pcie_error_resume,
	.reset_prepare = espwl_pcie_reset_prepare,
	.reset_done = espwl_pcie_reset_done,
};

static struct pci_driver espwl_pci_driver = {
	.name = "espwl_pci",
	.id_table = espwl_hw_card_ids,
	.probe = espwl_pci_probe,
	.remove = espwl_pci_remove,
	.err_handler = &espwl_pci_err_handlers,
	.driver.pm = ESPWL_PCI_PM_OPS,
};

int __must_check espwl_pci_register_driver(void)
{
	int ret;
	ret = pci_register_driver(&espwl_pci_driver);
	if (ret)
		pr_err("Unable to initialize PCI module\n");

	return ret;
}
EXPORT_SYMBOL(espwl_pci_register_driver);

void espwl_pci_unregister_driver(void)
{
	pci_unregister_driver(&espwl_pci_driver);
}
EXPORT_SYMBOL(espwl_pci_unregister_driver);

static int __init espwl_pci_init(void)
{
	int err = 0;

	pr_info(DRV_DESCRIPTION "\n");

	err = espwl_pci_register_driver();
	if (err) {
		pr_err("failed to register espwifi pci driver\n");
	}

	return err;
}
module_init(espwl_pci_init);

static void __exit espwl_pci_exit(void)
{
	espwl_pci_unregister_driver();
}
module_exit(espwl_pci_exit);

MODULE_AUTHOR("Espressif Systems (Shanghai) CO LTD");
MODULE_DESCRIPTION("Espressif 802.11ax Wireless driver for PCIe devices");
MODULE_LICENSE("Dual BSD/GPL");

/* esp32e22 firmware files */
MODULE_FIRMWARE(ESP32E22_HW_FW_FILE);
