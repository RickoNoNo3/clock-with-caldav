/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/outbox.h"
typedef struct { guint completed, failed, blocked, busy; } CwcReplayResult;
/* Absolute Unix deadline from Retry-After; zero for absent/invalid values. */
gint64 cwc_retry_after(const gchar *,gint64);
gboolean cwc_pending_retryable(const GError *);
void cwc_pending_set_failure(CwcPending *, const GError *);
CwcReplayResult *cwc_replay_batch(ESourceRegistry *, const gchar *, GCancellable *, GError **);
gboolean cwc_pending_apply_in_store(ECalClient *,CwcPending *,const gchar *,GCancellable *,GError **);
gboolean cwc_pending_apply(ECalClient *, CwcPending *, GCancellable *, GError **);
gboolean cwc_pending_confirm(ECalClient *, CwcPending *, GCancellable *, GError **);
