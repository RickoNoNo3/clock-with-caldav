/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/availability.h"
typedef struct {CwcAvailabilityRemote *remote;GPtrArray *resources;gchar *boot_id;gint64 saved_at,requested_at;} CwcAvailabilityCopy;
void cwc_availability_copy_free(CwcAvailabilityCopy *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcAvailabilityCopy,cwc_availability_copy_free)
/* Complete successful snapshots only; raw malformed content remains inspectable. */
gboolean cwc_availability_cache_store(ESourceRegistry *,ESource *,const CwcAvailabilityRemote *,GPtrArray *,gint64,GCancellable *,GError **);
CwcAvailabilityCopy *cwc_availability_cache_read(ESourceRegistry *,ESource *,const gchar *,GCancellable *,GError **);
gboolean cwc_availability_cache_forget(const gchar *,GCancellable *,GError **);
/* Last successfully loaded target, scoped to the configured connection. */
gboolean cwc_availability_target_store(ESourceRegistry *,ESource *,const CwcAvailabilityRemote *,GCancellable *,GError **);
gchar *cwc_availability_target_read(ESourceRegistry *,ESource *,GCancellable *,GError **);
