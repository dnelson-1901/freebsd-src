// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */
#ifndef __pci_h__
#define __pci_h__

#include "hw.h"
#include "core.h"
#include "sip.h"

struct espwl_pci_info {
	u32 tx_dma_ch_mask;
};

enum espwl_pci_irq_mode {
	ESPWL_PCI_IRQ_AUTO = 0,
	ESPWL_PCI_IRQ_LEGACY = 1,
	ESPWL_PCI_IRQ_MSI = 2,
	ESPWL_PCI_IRQ_MSIX = 3,
};

enum {
	ESPWL_PCI_CONFIG_BAR = 0,
	ESPWL_PCI_DMA_BAR = 1,
	ESPWL_PCI_MMIO_BAR = 2,
	ESPWL_PCI_BAR_MAX,
};

#define ESPWL_BAR_MASK (BIT(ESPWL_PCI_CONFIG_BAR) | BIT(ESPWL_PCI_MMIO_BAR))
#define PCILINK_RX_BUFFER_SIZE (8192)

// E22 ECO1 ROM download interface
#define ROM_DLD_IFC_NONE 0
#define ROM_DLD_IFC_UART 1
#define ROM_DLD_IFC_SDIO 2
#define ROM_DLD_IFC_USBOTG 3
#define ROM_DLD_IFC_PCIE 4

// E22 ECO1 ROM download stage status
#define ROM_DLD_STG_WAIT 0
#define ROM_DLD_STG_DLD 1
#define ROM_DLD_STG_BOOT 2

// E22 ECO1 ROM download security info
#define ROM_SECURITY_INFO_FLAG_SECURE_BOOT_EN (1 << 0)
#define ROM_SECURITY_INFO_FLAG_SECURE_BOOT_AGGRESSIVE_REVOKE (1 << 1)
#define ROM_SECURITY_INFO_FLAG_SECURE_BOOT_KEY_REVOKE0 (1 << 2)
#define ROM_SECURITY_INFO_FLAG_SECURE_BOOT_KEY_REVOKE1 (1 << 3)
#define ROM_SECURITY_INFO_FLAG_SECURE_BOOT_KEY_REVOKE2 (1 << 4)
#define ROM_SECURITY_INFO_FLAG_SOFT_DIS_JTAG (1 << 5)
#define ROM_SECURITY_INFO_FLAG_HARD_DIS_JTAG (1 << 6)
#define ROM_SECURITY_INFO_FLAG_DIS_USB_DEVICE (1 << 7)
#define ROM_SECURITY_INFO_FLAG_DIS_USB_OTG (1 << 8)
#define ROM_SECURITY_INFO_FLAG_DIS_PCIE (1 << 9)

struct rom_dld_status {
	u8 rom_dld_ifc;
	u8 rom_dld_stg;
	u16 rom_security_info;
	u32 chip_id;
	u32 eco_version;
};

//#define LLDESC_TX_MBLK_SIZE 1600
/*
 * Tx Each Block size
 */
#define LLDESC_TX_MBLK_SIZE 1024
#define LLDESC_TXBUFF_MBLK_SIZE (3 * PAGE_SIZE) //12K
#define LLDESC_RX_MBLK_SIZE 1728

// TXCYCLE SIZE
#define PCIE_TXCYCLE_FIFO_SIZE (0x8000) // 32KB
#define PCIE_TX_RECYCLE_INFO_LEN (2048)

/* 32M Layout
*+-----------+------------+------------+----------+-----------+--------------+
*| TxBuf(2M) | TxFIFO(1M) | RxFIFO(1M) | Desc(2M) | RxBuf(2M) | Recylce(32K) |
*+-----------+------------+------------+----------+-----------+--------------+
*/
#define PCIE_DMA_TX_SIZE (1 << 20) //1MB
#define PCIE_DMA_TXBUFF_SIZE (1 << 21) //2MB
#define PCIE_DMA_TXBUFF_BITS ((PCIE_DMA_TXBUFF_SIZE / LLDESC_TXBUFF_MBLK_SIZE))
#define PCIE_DMA_RX_SIZE (1 << 20) //1MB
#define PCIE_AXI_TXBUFF_START (0xCA000000)

/* RX DMA RING */
#define PCIE_RX_DESC_NUM 85
#define PCIE_RX_BUFF_SIZE (2048 * 6)
#define PCIE_RXADDR_DESC_START (0xCA400000)
#define PCIE_RX_DMA_DESC_SIZE (1 << 21) //2MB
#define PCIE_RXADDR_BUF_START (PCIE_RXADDR_DESC_START + PCIE_RX_DMA_DESC_SIZE)
#define PCIE_RX_DMA_BUFFER_SIZE (1 << 21) //2MB
#define LLDESC_TX_DMA_MBLK_SIZE 2048
#define LLDESC_RX_DMA_MBLK_SIZE (2048 * 6)

/* TX Statistics Accounting DDR (mailbox 7) */
#define PCIE_TX_STATS_SIZE (512 * 1024) //512KB

//MAC RING1

/************* PCIE BAR2 SPACE (2M) **************************************/
/*| 4KB(Mailbox) | 4KB(Reserved) | 8KB (MAC) | ... |  1MB (DUMP Debug)  |*/
/*************************************************************************/

/*
 * MAC: ATR maps BAR+0x2000.. to AXI 0xC3022000 (8KB). Registers at AXI
 * 0xC3023000 + off (e.g. RXDMA_RING1_CFG5 @ +0xC08). Then
 *   BAR_off - 0x2000 = 0xC3023000 + off - 0xC3022000 = 0x1000 + off,
 *   BAR_off = 0x2000 + 0x1000 + off = 0x2000 + (0x1000 + off).
 */
#define RXDMA_RING1_CFG5 ((0x2000) + 0x1C08)
#define RXDMA_RING1_BLK_MASK GENMASK(12, 0)

#define RXDMA_RING1_CFG ((0x2000) + 0x1C0C)
#define RXDMA_RING1_RPTR_REVSE BIT(28)
#define RXDMA_RING1_RPTR_MASK GENMASK(27, 16)
#define RXDMA_RING1_WPTR_REVSE BIT(12)
#define RXDMA_RING1_WPTR_MASK GENMASK(11, 0)

#define WDEVHOST_DATE_VALUE ((0x2000) + 0x1FFC)

#define RXFIFO_RING1_DIAG ((0x2000) + 0x02C8)
#define RXFIFO_RIGN1_RPTP GENMASK(10, 0)
#define RXFIFO_RIGN1_RPTP_S 12
#define RXFIFO_RIGN1_WPTP GENMASK(10, 0)
#define RXFIFO_RIGN1_WPTP_S 0

struct espwl_pci_bar {
	resource_size_t base_addr;
	void __iomem *mem_addr;
	resource_size_t mem_len;
};

struct txbuff_skb {
	int bmap_state;
	struct sk_buff *diliver_skb;
};

struct espwl_pci_dma_fifo {
	u8 *buffer;
	u32 size;
	u32 in;
	u32 out;

	dma_addr_t paddr;
	u8 *vaddr;

	struct espwl_pci *dev;
};

struct espwl_pci_dma_rx_desc {
	u32 buffer_size : 14;
	u32 buffer_len : 14;
	u32 rsvd : 2;
	u32 eof : 1;
	u32 owner : 1;
	u32 buff;
} __packed __aligned(4);

struct espwl_pci_dma_ring {
	void *ring_head;
	dma_addr_t ring_head_dma;
	void *ring_buff;
	dma_addr_t ring_buff_dma;
	u32 frag_num;
	u32 desc_size;
	u32 len;
	u32 nblks;

	dma_addr_t paddr;
	u8 *vaddr;

	spinlock_t lock;
};

struct espwl_pci_dma_buf {
	dma_addr_t paddr;
	u8 *vaddr;

	spinlock_t lock;
};

struct espwl_pci {
	/* PCIe bus related data */
	struct pci_dev *pdev;
	struct device *dev;
	struct espwl *wpub;

	/* SIP data */
	struct espwl_share_mem *shmem;
	struct espwl_sif_ctrl *sifctrl;

	int is_alive;

	/* PCI Device Information */
	u16 vendor_name;
	u16 device_name;

	/* PCI Resources */
	struct espwl_pci_bar pci_bars[ESPWL_PCI_BAR_MAX];

	/* Tx FIFO */
	struct espwl_pci_dma_fifo tx_fifo;
	/* Tx Buff */
	struct espwl_pci_dma_fifo tx_buff;
	/* Tx Buff Skb Bitmap */
	struct txbuff_skb *txbuff_recycle;
	u32 txbuff_recycle_size;
	/* Tx Cycle Rx FIFO */
	struct espwl_pci_dma_fifo tx_recycle_fifo;
	/* Rx Buff */
	struct espwl_pci_dma_fifo rx_fifo;

	/* PCI RX DMA */
	struct espwl_pci_dma_ring rx_ring;
	struct espwl_pci_dma_buf rx_dma_buf;

	/* TX Statistics Accounting (512KB DDR via mailbox 7) */
	struct espwl_pci_dma_buf tx_stats;

	/* MSI-X Interrupts */
	struct msix_entry msix_entries[16]; // 16 MSIX
	bool msix_enabled;
	u32 alloc_vecs;
	spinlock_t irq_lock;
	cpumask_t affinity_mask[64];

	/* MSI-X Interrupt Table */
#define INTR_SHIFT 12
#define INTR_SIZE (1 << INTR_SHIFT)
#define INTR_COUNT (INTR_SIZE / sizeof(u32))
	__le32 *intr_tbl;
	dma_addr_t intr_tbl_dma;
	int intr_index;

	/* Boot up completion */
	struct completion bootup_completion;
	/* Target on completion */
	struct completion target_on_completion;
	/* ROM download status completion */
	struct completion rom_dl_status_completion;
	u8 rom_dld_ifc;

	/* NAPI */
};

// 0 - free, 1 - busy
static inline void espwl_bitmap_set_state(struct espwl_pci *wpub_pci, int index,
					  int state, struct sk_buff *skb)
{
	if (!wpub_pci->txbuff_recycle) {
		pr_warn("%s: txbuff_recycle is not allocated\n", __func__);
		return;
	}
	if (state) {
		wpub_pci->txbuff_recycle[index].bmap_state = 1; // set busy (1)
	} else {
		wpub_pci->txbuff_recycle[index].bmap_state = 0; // set free (0)
	}
	wpub_pci->txbuff_recycle[index].diliver_skb = skb;
}

static inline int espwl_bitmap_get_state(struct espwl_pci *wpub_pci, int index)
{
	if (!wpub_pci->txbuff_recycle) {
		pr_warn("%s: txbuff_recycle is not allocated\n", __func__);
		return -1;
	}
	return wpub_pci->txbuff_recycle[index].bmap_state;
}

static inline struct sk_buff *espwl_bitmap_get_skb(struct espwl_pci *wpub_pci,
						   int index)
{
	if (!wpub_pci->txbuff_recycle) {
		pr_warn("%s: txbuff_recycle is not allocated\n", __func__);
		return NULL;
	}
	return wpub_pci->txbuff_recycle[index].diliver_skb;
}

static inline int espwl_bitmap_find_first_free(struct espwl_pci *wpub_pci)
{
	int i;
	if (!wpub_pci->txbuff_recycle) {
		pr_warn("%s: txbuff_recycle is not allocated\n", __func__);
		return -1;
	}
	for (i = 0; i < wpub_pci->txbuff_recycle_size; i++) {
		if (wpub_pci->txbuff_recycle[i].bmap_state == 0)
			return i;
	}
	return -1;
}

static inline struct espwl_pci *espwl_pci_priv(struct espwl *wpub)
{
	return (struct espwl_pci *)wpub->drv_priv;
}

static inline struct espwl *espwl_pci_get_espwl(struct espwl_pci *wpub_pci)
{
	return container_of((void *)wpub_pci, struct espwl, drv_priv);
}

static inline void *espwl_pci_get_txstats_addr(struct espwl_pci *wpub_pci)
{
	return wpub_pci->tx_stats.vaddr;
}

static inline dma_addr_t espwl_pci_get_txstats_paddr(struct espwl_pci *wpub_pci)
{
	return wpub_pci->tx_stats.paddr;
}

int __must_check espwl_pci_register_driver(void);
void espwl_pci_unregister_driver(void);
void espwl_pci_init_txbuff(struct espwl_sip *sip, uint32_t tx_buff_num);

unsigned int __fifo_get(struct espwl_pci_dma_fifo *fifo, unsigned char *buffer,
			unsigned int len);
unsigned int __fifo_put(struct espwl_pci_dma_fifo *fifo, unsigned char *buffer,
			unsigned int len);
unsigned int tx_recycle_fifo_get(struct espwl_pci_dma_fifo *fifo,
				 unsigned char *buffer, unsigned int len);
int espwl_pcie_napi_poll(struct napi_struct *napi, int budget);
int espwl_pcie_rx_dma_napi_poll(struct napi_struct *rx_napi, int budget);
int espwl_txq_space(struct espwl *wpub, const struct espwl_txq *q);
int espwl_pci_rx_dma_init(struct espwl *wpub);
bool espwl_pci_rxfifo_ring1_rptr_wptr_equal_timeout(struct espwl *wpub,
						    unsigned int timeout_ms);

#endif /* __PCI_H__ */
