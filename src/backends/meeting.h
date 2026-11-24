/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/outbox.h"
gboolean cwc_meeting_authorize(ECalClient *,const CwcPending *,GCancellable *,GError **);

gboolean cwc_meeting_uses_tag(const CwcPending *);
gboolean cwc_meeting_applied(const CwcPending *, ICalComponent *);
gboolean cwc_meeting_wait(ECalClient *,const CwcPending *,GCancellable *,GError **);
gboolean cwc_meeting_save(ECalClient *, CwcPending *, GCancellable *, GError **);
gboolean cwc_meeting_simple_edit(const CwcPending *);
gboolean cwc_meeting_future_range(const CwcPending *);
gboolean cwc_meeting_range_components(ECalClient *,GPtrArray *,const CwcPending *,GCancellable *,GError **);
gboolean cwc_meeting_range_confirm(ECalClient *,CwcPending *,GCancellable *,GError **);
/* Recurrence ordering uses DATE civil days or a zoned/floating instant. */
gboolean cwc_meeting_recurrence_slot(ECalClient *,ICalComponent *,gint64 *,GCancellable *,GError **);
