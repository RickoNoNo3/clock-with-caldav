/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/dav-sync.h"
typedef struct _CwcDavSyncState CwcDavSyncState;
void cwc_dav_sync_state_free(CwcDavSyncState *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcDavSyncState,cwc_dav_sync_state_free)
/* Holds an exclusive, cancellable per-source lease until freed. binding is a
 * SHA-256 of the connection identity. A missing/damaged cache starts empty;
 * damaged data is replaced only by a successful inventory commit. */
CwcDavSyncState *cwc_dav_sync_state_open(const gchar *source,const gchar *binding,const gchar *collection,GCancellable *,GError **);
const CwcDavDelta *cwc_dav_sync_state_snapshot(CwcDavSyncState *);
gboolean cwc_dav_sync_state_recovered(CwcDavSyncState *);
/* The caller confirms backend/cache application before committing the token.
 * Token and inventory are one atomic, durable record. */
gboolean cwc_dav_sync_state_commit(CwcDavSyncState *,const CwcDavDelta *,GCancellable *,GError **);
/* Leaves a removal marker, so workers retaining old source objects stay fenced. */
gboolean cwc_dav_sync_state_forget(const gchar *source,GCancellable *,GError **);
/* Status records share the source lease and connection binding. Readers use an
 * atomic file snapshot without waiting for a network synchronization lease. */
gboolean cwc_dav_sync_state_set_error(CwcDavSyncState *,const GError *,GCancellable *,GError **);
GError *cwc_dav_sync_state_dup_error(const gchar *,const gchar *,const gchar *);
gint64 cwc_dav_sync_state_last_success(const gchar *,const gchar *,const gchar *);
