/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/dav-collections.h"
typedef struct _CwcDavLock CwcDavLock;
/* The caller binds the operation to its saved connection identity. Lock intent
 * is durable before LOCK; a lost response can be recovered by its owner UUID. */
CwcDavLock *cwc_dav_lock_acquire(ESourceRegistry *,ESource *,const gchar *,const gchar *,GCancellable *,GError **);
const gchar *cwc_dav_lock_token(const CwcDavLock *);
gboolean cwc_dav_lock_release(CwcDavLock *,GCancellable *,GError **);
/* Freeing releases the local lease; HTTP release is explicit and retryable. */
void cwc_dav_lock_free(CwcDavLock *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcDavLock,cwc_dav_lock_free)
gboolean cwc_dav_lock_recover(ESourceRegistry *,ESource *,const gchar *,const gchar *,GCancellable *,GError **);
gboolean cwc_dav_lock_saved(const gchar *);
