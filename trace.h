// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */

#if !defined(_TRACE_H_) || defined(TRACE_HEADER_MULTI_READ)
#define _TRACE_H_

#include <linux/tracepoint.h>

/* Create empty functions when tracing is disabled */
#if !defined(CONFIG_ESPWL_TRACING)
#undef TRACE_EVENT
#define TRACE_EVENT(name, proto, ...)                   \
	static inline void trace_##name(proto)          \
	{                                               \
	}                                               \
	static inline bool trace_##name##_enabled(void) \
	{                                               \
		return false;                           \
	}
#undef DECLARE_EVENT_CLASS
#define DECLARE_EVENT_CLASS(...)
#undef DEFINE_EVENT
#define DEFINE_EVENT(evt_class, name, proto, ...) \
	static inline void trace_##name(proto)    \
	{                                         \
	}
#endif /* !CONFIG_ESPWL_TRACING */

#undef TRACE_SYSTEM
#define TRACE_SYSTEM espwifi

#define ESPWL_MSG_MAX 400

DECLARE_EVENT_CLASS(espwl_msg_event, TP_PROTO(struct va_format *vaf),
		    TP_ARGS(vaf),
		    TP_STRUCT__entry(
#if (LINUX_VERSION_CODE >= KERNEL_VERSION(6, 0, 0))
			    __vstring(msg, vaf->fmt, vaf->va)
#else
			    __dynamic_array(char, msg, ESPWL_MSG_MAX)
#endif
				    ),
		    TP_fast_assign(
#if (LINUX_VERSION_CODE >= KERNEL_VERSION(6, 0, 0))
			    __assign_vstr(msg, vaf->fmt, vaf->va)
#else
			    WARN_ON_ONCE(vsnprintf(__get_dynamic_array(msg),
						   ESPWL_MSG_MAX, vaf->fmt,
						   *vaf->va) >= ESPWL_MSG_MAX);
#endif
				    ),
		    TP_printk("%s", __get_str(msg)));

DEFINE_EVENT(espwifi_msg_event, espwifi_err, TP_PROTO(struct va_format *vaf),
	     TP_ARGS(vaf));

DEFINE_EVENT(espwifi_msg_event, espwifi_warn, TP_PROTO(struct va_format *vaf),
	     TP_ARGS(vaf));

DEFINE_EVENT(espwifi_msg_event, espwifi_info, TP_PROTO(struct va_format *vaf),
	     TP_ARGS(vaf));

TRACE_EVENT(espwifi_dbg,
	    TP_PROTO(struct device *dev, u32 level, const char *function,
		     struct va_format *vaf),
	    TP_ARGS(dev, level, function, vaf),
	    TP_STRUCT__entry(__string(device, dev_name(dev)) __string(
		    driver, dev_driver_string(dev)) __field(u32, level)
				     __string(function, function)
#if (LINUX_VERSION_CODE >= KERNEL_VERSION(6, 0, 0))
					     __vstring(msg, vaf->fmt, vaf->va)
#else
					     __dynamic_array(char, msg,
							     ESPWL_MSG_MAX)
#endif
						     ),
	    TP_fast_assign(__assign_str(device, dev_name(dev));
			   __assign_str(driver, dev_driver_string(dev));
			   __entry->level = level;
			   __assign_str(function, function);
#if (LINUX_VERSION_CODE >= KERNEL_VERSION(6, 0, 0))
			   __assign_vstr(msg, vaf->fmt, vaf->va)
#else
			   WARN_ON_ONCE(vsnprintf(__get_dynamic_array(msg),
						  ESPWL_MSG_MAX, vaf->fmt,
						  *vaf->va) >= ESPWL_MSG_MAX);
#endif
				   ),
	    TP_printk("%s %s %s", __get_str(driver), __get_str(device),
		      __get_str(msg)));

#endif /* _TRACE_H_ || TRACE_HEADER_MULTI_READ*/

#undef TRACE_INCLUDE_PATH
#define TRACE_INCLUDE_PATH .
#undef TRACE_INCLUDE_FILE
#define TRACE_INCLUDE_FILE trace
/* This part must be outside protection */
#include <trace/define_trace.h>
