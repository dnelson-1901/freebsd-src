// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */
#ifndef __debugfs_h__
#define __debugfs_h__

#include <linux/types.h>

#ifdef CONFIG_ESPWL_DEBUGFS
int espwl_debugfs_register(struct espwl *wpub);
void espwl_debugfs_unregister(struct espwl *wpub);
#else
/*
 * Stubs must be `static inline` so that this header can be included by
 * multiple translation units without producing multiple definitions at
 * link time.
 */
static inline int espwl_debugfs_register(struct espwl *wpub)
{
	return 0;
}
static inline void espwl_debugfs_unregister(struct espwl *wpub)
{
}
#endif /* CONFIG_ESPWL_DEBUGFS */

#define ESPWL_DEBUGFS_READ_FILE_OPS(name)                                \
	static const struct file_operations espwl_dbgfs_##name##_ops = { \
		.read = espwl_dbgfs_##name##_read,                       \
		.open = simple_open,                                     \
		.llseek = generic_file_llseek,                           \
	}

#define ESPWL_DEBUGFS_WRITE_WRAPPER(name, argtype)                            \
	static ssize_t _espwl_dbgfs_##name##_write(                           \
		struct file *file, const char __user *user_buf, size_t count, \
		loff_t *ppos)                                                 \
	{                                                                     \
		argtype *arg = file->private_data;                            \
		char buf[32] = {};                                            \
		size_t buf_size = min(count, sizeof(buf) - 1);                \
                                                                              \
		if (copy_from_user(buf, user_buf, buf_size))                  \
			return -EFAULT;                                       \
                                                                              \
		return espwl_dbgfs_##name##_write(arg, buf, buf_size, ppos);  \
	}

#define _ESPWL_DEBUGFS_READ_WRITE_FILE_OPS(name, argtype)                \
	ESPWL_DEBUGFS_WRITE_WRAPPER(name, argtype)                       \
	static const struct file_operations espwl_dbgfs_##name##_ops = { \
		.write = _espwl_dbgfs_##name##_write,                    \
		.read = espwl_dbgfs_##name##_read,                       \
		.open = simple_open,                                     \
		.llseek = generic_file_llseek,                           \
	};

#define _ESPWL_DEBUGFS_WRITE_FILE_OPS(name, buflen, argtype)             \
	ESPWL_DEBUGFS_WRITE_WRAPPER(name, buflen, argtype)               \
	static const struct file_operations espwl_dbgfs_##name##_ops = { \
		.write = _espwl_dbgfs_##name##_write,                    \
		.open = simple_open,                                     \
		.llseek = generic_file_llseek,                           \
	};

#endif /* __debugfs_h__ */
