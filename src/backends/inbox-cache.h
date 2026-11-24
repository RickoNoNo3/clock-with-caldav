/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/inbox.h"
typedef struct { GPtrArray *messages; gint64 saved_at,requested_at; gchar *boot_id; } CwcInboxCopy;
void cwc_inbox_copy_free(CwcInboxCopy *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcInboxCopy,cwc_inbox_copy_free)
/* Copies belong to one source, collection URL and authentication username. */
gboolean cwc_inbox_cache_store(const gchar *,const gchar *,const gchar *,GPtrArray *,GCancellable *,GError **);
/* started is g_get_monotonic_time() captured before the network read. */
gboolean cwc_inbox_cache_store_started(const gchar *,const gchar *,const gchar *,GPtrArray *,gint64,GCancellable *,GError **);
CwcInboxCopy *cwc_inbox_cache_read(const gchar *,const gchar *,const gchar *,GCancellable *,GError **);
gboolean cwc_inbox_cache_forget(const gchar *,GCancellable *,GError **);
