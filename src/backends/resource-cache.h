/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gio/gio.h>
typedef struct _CwcResourceCache CwcResourceCache;
typedef struct { gchar *text, *etag; gint64 saved_at; guint64 generation; gboolean deleted; } CwcSavedResource;
/* A lease serializes readers, writers and source removal across processes. */
CwcResourceCache *cwc_resource_cache_open(const gchar *source_uid, const gchar *url, const gchar *user, const gchar *event_uid, GCancellable *, GError **);
void cwc_resource_cache_close(CwcResourceCache *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcResourceCache, cwc_resource_cache_close)
void cwc_saved_resource_free(CwcSavedResource *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcSavedResource, cwc_saved_resource_free)
/* NULL ETag selects the latest valid version; missing/corrupt entries return NOT_FOUND. */
CwcSavedResource *cwc_resource_cache_read(CwcResourceCache *, const gchar *etag, GError **);
gboolean cwc_resource_cache_store(CwcResourceCache *, const gchar *etag, const gchar *text, GError **);
gboolean cwc_resource_cache_deleted_hint(const gchar *source_uid, const gchar *url, const gchar *user, const gchar *event_uid);
gboolean cwc_resource_cache_store_deleted(CwcResourceCache *, const gchar *etag, GError **);
gboolean cwc_resource_cache_clear(CwcResourceCache *, GError **);
gboolean cwc_resource_cache_forget(const gchar *source_uid, GCancellable *, GError **);
