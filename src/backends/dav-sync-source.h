/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/dav-sync-state.h"
typedef struct {gchar *source,*binding,*collection;ICalComponentKind kind;} CwcDavSyncContext;
void cwc_dav_sync_context_free(CwcDavSyncContext *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcDavSyncContext,cwc_dav_sync_context_free)
ICalComponentKind cwc_dav_sync_source_kind(ESource *);
CwcDavSyncContext *cwc_dav_sync_context_new(ESourceRegistry *,ESource *,GError **);
gboolean cwc_dav_sync_context_check(ESourceRegistry *,const CwcDavSyncContext *,GError **);
typedef struct {gboolean changed,fallback;guint resources,downloaded;} CwcDavSyncResult;
/* Runs in a worker. Keeps the source lease through cache confirmation and commit. */
CwcDavSyncResult *cwc_dav_sync_source(ESourceRegistry *,ESource *,GCancellable *,GError **);
