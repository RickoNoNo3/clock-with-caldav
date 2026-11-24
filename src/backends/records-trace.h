/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <glib.h>
/* Stage names contain no calendar content, source addresses or credentials.
 * Nested stages on the same worker can be correlated by the thread pointer. */
typedef struct { const gchar *name; gint64 started; } CwcRecordsTrace;
static inline CwcRecordsTrace cwc_records_trace_begin(const gchar *name) {
  CwcRecordsTrace trace={name,g_get_monotonic_time()};
  g_log("clock-with-caldav",G_LOG_LEVEL_DEBUG,"records stage=%s phase=begin thread=%p",name,(void *)g_thread_self());
  return trace;
}
static inline void cwc_records_trace_end(CwcRecordsTrace *trace) {
  g_log("clock-with-caldav",G_LOG_LEVEL_DEBUG,"records stage=%s phase=end thread=%p elapsed-us=%" G_GINT64_FORMAT,trace->name,(void *)g_thread_self(),g_get_monotonic_time()-trace->started);
}
G_DEFINE_AUTO_CLEANUP_CLEAR_FUNC(CwcRecordsTrace,cwc_records_trace_end)
