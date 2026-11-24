/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/outbox.h"
gboolean cwc_future_prepare(ECalClient *, CwcPending *, const gchar *, GCancellable *, GError **);
gboolean cwc_future_apply(ECalClient *, CwcPending *, const gchar *, GCancellable *, GError **);
gboolean cwc_future_confirm(ECalClient *, CwcPending *, GCancellable *, GError **);
gboolean cwc_future_targets(const CwcPending *, ICalComponent **, ICalComponent **, GError **);
