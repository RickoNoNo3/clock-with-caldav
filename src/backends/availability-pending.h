/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/outbox.h"
#include "backends/availability.h"
void cwc_availability_change_free(CwcAvailabilityChange *);
gboolean cwc_availability_pending_validate(CwcPending *,GError **);
gboolean cwc_availability_pending_decode(GKeyFile *,CwcPending *,GError **);
void cwc_availability_pending_encode(GKeyFile *,const CwcPending *);
CwcPending *cwc_availability_pending_new(ESourceRegistry *,ESource *,const CwcAvailabilityRemote *,const CwcAvailabilityResource *,gboolean,ICalComponent *,GError **);
/* The caller holds the operation lease while applying and removing a record. */
gboolean cwc_availability_pending_apply(ESourceRegistry *,const gchar *,CwcPending *,GCancellable *,GError **);
gboolean cwc_availability_pending_before_discard(ESourceRegistry *,CwcPending *,GCancellable *,GError **);
gchar *cwc_availability_pending_summary(const CwcPending *);
/* Persist before network I/O; an incomplete operation remains in the outbox. */
gboolean cwc_availability_submit(ESourceRegistry *,ESource *,const CwcAvailabilityRemote *,const CwcAvailabilityResource *,gboolean,ICalComponent *,gchar **,GCancellable *,GError **);
CwcAvailabilityRemote *cwc_availability_pending_current(ESourceRegistry *,CwcPending *,CwcAvailabilityResource **,GCancellable *,GError **);
gboolean cwc_availability_pending_rebase(CwcPending *,const CwcAvailabilityRemote *,const CwcAvailabilityResource *,GError **);
