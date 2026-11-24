/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/records.h"
#include "backends/outbox.h"
CwcPending *cwc_records_pending_new(ECalClient *,ICalComponentKind,ICalComponent *,const CwcRecord *,GError **);
gboolean cwc_records_pending_validate(CwcPending *,GError **);
gboolean cwc_records_pending_apply(ECalClient *,CwcPending *,GCancellable *,GError **);
gboolean cwc_records_pending_confirm(ECalClient *,CwcPending *,GCancellable *,GError **);
gboolean cwc_records_resource_equal(ICalComponent *,ICalComponent *);
typedef struct { gboolean queued; gchar *message; } CwcRecordsSubmitInfo;
void cwc_records_submit_info_clear(CwcRecordsSubmitInfo *);
gboolean cwc_records_submit(ECalClient *,ICalComponentKind,ICalComponent *,const CwcRecord *,CwcRecordsSubmitInfo *,GCancellable *,GError **);
gboolean cwc_records_overlay(const gchar *,ICalComponentKind,GPtrArray *,GError **);
gboolean cwc_records_pending_discard(const gchar *,guint64,GError **);
