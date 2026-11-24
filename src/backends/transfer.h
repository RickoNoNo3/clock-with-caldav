/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/outbox.h"
CwcPending *cwc_transfer_prepare(ECalClient *, const gchar *, const gchar *, gboolean, GCancellable *, GError **);
gboolean cwc_transfer_apply(ESourceRegistry *, ECalClient *, CwcPending *, const gchar *, GCancellable *, GError **);
gboolean cwc_transfer_confirm(ESourceRegistry *, ECalClient *, CwcPending *, GCancellable *, GError **);
