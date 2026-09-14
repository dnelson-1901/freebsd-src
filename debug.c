// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */
#include <linux/export.h>
#include <linux/device.h>
#include <linux/types.h>
#include <linux/spinlock.h>
#include <linux/gfp.h>
#include <linux/version.h>
#include <linux/vmalloc.h>
#include <linux/kernel.h>

#include "debug.h"
#include "trace.h"
#include <linux/printk.h>

#define __espwl_fn(fn)                                              \
	void __espwl_##fn(struct device *dev, const char *fmt, ...) \
	{                                                           \
		struct va_format vaf = {                            \
			.fmt = fmt,                                 \
		};                                                  \
		va_list args1, args2;                               \
		va_start(args1, fmt);                               \
		va_copy(args2, args1);                              \
		vaf.va = &args2;                                    \
		dev_##fn(dev, "%pV", &vaf);                         \
		va_end(args2);                                      \
		vaf.va = &args1;                                    \
		trace_espwifi_##fn(&vaf);                           \
		va_end(args1);                                      \
	}

__espwl_fn(info) EXPORT_SYMBOL(__espwl_info);
__espwl_fn(warn) EXPORT_SYMBOL(__espwl_warn);
__espwl_fn(err) EXPORT_SYMBOL(__espwl_err);

void espwl_show_buf(struct espwl *wpub, u32 level, const char *tag,
		    const void *buf, size_t len)
{
#ifdef CONFIG_ESPWL_DEBUG
	if (!wpub || !buf || !len)
		return;
	if (!espwl_have_debug_level(level))
		return;
	if (tag && tag[0])
		espwl_dbg(wpub, level, "hex: tag=%s len=%zu\n", tag, len);
	else
		espwl_dbg(wpub, level, "hex: len=%zu\n", len);
	espwl_print_hex_dump(level, buf, len);
#else
	(void)wpub;
	(void)level;
	(void)tag;
	(void)buf;
	(void)len;
#endif
}
EXPORT_SYMBOL(espwl_show_buf);

#if defined(CONFIG_ESPWL_DEBUG) || defined(CONFIG_ESPWL_TRACING)
void __espwl_dbg(struct device *dev, u32 level, bool limit,
		 const char *function, const char *fmt, ...)
{
	struct va_format vaf = {
		.fmt = fmt,
	};
	va_list args;

	va_start(args, fmt);

	if (espwl_have_debug_level(level) && (!limit || net_ratelimit())) {
		va_list args2;

		va_copy(args2, args);
		vaf.va = &args2;
		dev_printk(KERN_DEBUG, dev, "%pV", &vaf);
		va_end(args2);
	}

	vaf.va = &args;
	trace_espwifi_dbg(dev, level, function, &vaf);
	va_end(args);
}
EXPORT_SYMBOL(__espwl_dbg);
#endif

#ifdef CONFIG_ESPWL_DEBUG
int espwl_debug_create(struct espwl *wpub)
{
	return 0;
}
#endif /* CONFIG_ESPWL_DEBUG */
