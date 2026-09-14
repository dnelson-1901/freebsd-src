// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */

#include <linux/module.h>
#include <linux/debugfs.h>
#include <linux/pci.h>

#include "core.h"
#include "modparams.h"
#include "debug.h"
#include "debugfs.h"
#include "pci.h"

#ifdef CONFIG_ESPWL_DEBUG

static ssize_t espwl_dbgfs_debug_level_read(struct file *file,
					    char __user *user_buf, size_t count,
					    loff_t *ppos)
{
	int sz;
	char wbuf[512];

	sz = snprintf(
		wbuf, sizeof(wbuf),
		"current_mask=0x%x\n"
		"module_param: debug=0x<hex> (same bitmask)\n"
		"bits: BOOT=0x1 FW=0x2 PCI=0x4 MAC=0x8 MGMT=0x10 DATA=0x20 "
		"TESTMODE=0x40 PCI_PS=0x80 SDIO=0x100 STA=0x200 BEACON=0x400 "
		"TX=0x800 TRANS=0x1000 SIP=0x2000 SIP_EVT=0x4000 SIP_PKT=0x8000 "
		"ANY=0xffffffff\n",
		espwl_modparams.debug_level);
	if (sz < 0 || sz >= (int)sizeof(wbuf))
		sz = sizeof(wbuf) - 1;
	wbuf[sz] = '\0';

	return simple_read_from_buffer(user_buf, count, ppos, wbuf, sz);
}

static ssize_t espwl_dbgfs_debug_level_write(struct espwl *wpub, char *buf,
					     size_t count, loff_t *ppos)
{
	int ret;
	unsigned long mask;

	ret = kstrtoul(buf, 0, &mask);
	if (ret)
		return ret;

	espwl_warn(wpub, "debugfs: setting debug mask new=0x%lx old=0x%x\n",
		   mask, espwl_modparams.debug_level);
	espwl_modparams.debug_level = mask;
	return count;
}

#define ESPWL_DEBUGFS_WRITE_FILE_OPS(name) \
	_ESPWL_DEBUGFS_WRITE_FILE_OPS(name, struct espwl)
#define ESPWL_DEBUGFS_READ_WRITE_FILE_OPS(name) \
	_ESPWL_DEBUGFS_READ_WRITE_FILE_OPS(name, struct espwl)
#define ESPWL_DEBUGFS_ADD_FILE(name, parent, mode)              \
	do {                                                    \
		debugfs_create_file(#name, mode, parent, wpub,  \
				    &espwl_dbgfs_##name##_ops); \
	} while (0)

ESPWL_DEBUGFS_READ_WRITE_FILE_OPS(debug_level);

#endif /* CONFIG_ESPWL_DEBUG */

static ssize_t espwl_dbgfs_tx_stats_read(struct file *file,
					 char __user *user_buf, size_t count,
					 loff_t *ppos)
{
	struct espwl *wpub = file->private_data;
	struct espwl_pci *wpub_pci = espwl_pci_priv(wpub);
	void *stats_buffer;
	ssize_t ret;

	if (!wpub_pci || !wpub_pci->tx_stats.vaddr) {
		return -EINVAL;
	}

	stats_buffer = espwl_pci_get_txstats_addr(wpub_pci);

	ret = simple_read_from_buffer(user_buf, count, ppos, stats_buffer,
				      PCIE_TX_STATS_SIZE);

	return ret;
}

static ssize_t espwl_dbgfs_tx_stats_write(struct file *file,
					  const char __user *user_buf,
					  size_t count, loff_t *ppos)
{
	return count;
}

static const struct file_operations espwl_dbgfs_tx_stats_ops = {
	.read = espwl_dbgfs_tx_stats_read,
	.write = espwl_dbgfs_tx_stats_write,
	.open = simple_open,
	.llseek = default_llseek,
};

int espwl_debugfs_register(struct espwl *wpub)
{
	/* Create the root of espwifi debugfs subsystem */
	wpub->debugfs_drv_root = debugfs_create_dir(DRV_NAME, NULL);

	espwl_info(wpub, "create espwifi debugfs subsystem.\n");

	if (IS_ERR_OR_NULL(wpub->debugfs_drv_root)) {
		if (IS_ERR(wpub->debugfs_drv_root))
			return PTR_ERR(wpub->debugfs_drv_root);

		return -ENOMEM;
	}

#ifdef CONFIG_ESPWL_DEBUG
	ESPWL_DEBUGFS_ADD_FILE(debug_level, wpub->debugfs_drv_root, 0600);
#endif
	debugfs_create_file("tx_stats", 0600, wpub->debugfs_drv_root, wpub,
			    &espwl_dbgfs_tx_stats_ops);
	//ESPWL_DEBUGFS_ADD_FILE(mem_read, wpub->debugfs_drv_root, 0400);

	return 0;
}

void espwl_debugfs_unregister(struct espwl *wpub)
{
	if (wpub->debugfs_drv_root)
		debugfs_remove_recursive(wpub->debugfs_drv_root);
}
