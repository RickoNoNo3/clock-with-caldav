/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/records.h"
typedef struct { GPtrArray *records; gchar *boot_id; gint64 saved_at,requested_at; gboolean readonly; } CwcRecordsCopy;
void cwc_records_copy_free(CwcRecordsCopy *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcRecordsCopy,cwc_records_copy_free)
gboolean cwc_records_cache_store(const gchar *,const gchar *,const gchar *,ICalComponentKind,GPtrArray *,gboolean,gint64,GCancellable *,GError **);
CwcRecordsCopy *cwc_records_cache_read(const gchar *,const gchar *,const gchar *,ICalComponentKind,GCancellable *,GError **);
gboolean cwc_records_cache_forget(const gchar *,GCancellable *,GError **);
