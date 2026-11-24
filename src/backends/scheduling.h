/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/eds.h"
#include "calendar/free-busy.h"
typedef struct {
  gchar *principal,*inbox,*outbox;
  GPtrArray *addresses; /* mailto identities supported by the meeting editor */
  GPtrArray *other_addresses; /* other advertised absolute CAL-ADDRESS URIs */
  gboolean automatic,legacy,availability;
} CwcScheduling;
void cwc_scheduling_free(CwcScheduling *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcScheduling,cwc_scheduling_free)
CwcScheduling *cwc_scheduling_discover(ECalClient *,GCancellable *,GError **);
CwcScheduling *cwc_scheduling_discover_for_source(ESourceRegistry *,ESource *,GCancellable *,GError **);
/* Addresses are normalized bare mailboxes. Identity is an advertised calendar
 * address, or NULL to use the account's single advertised identity. */
GPtrArray *cwc_scheduling_free_busy(ECalClient *,const CwcScheduling *,const gchar *,const GPtrArray *,gint64,gint64,GCancellable *,GError **);
