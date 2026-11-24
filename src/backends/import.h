/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/outbox.h"
gboolean cwc_import_set_resource(CwcPending *, ICalComponent *, GError **);
CwcPending *cwc_import_pending(const gchar *, ICalComponent *, GError **);
gboolean cwc_import_apply(ECalClient *, CwcPending *, GCancellable *, GError **);
gboolean cwc_import_confirm(ECalClient *, CwcPending *, GCancellable *, GError **);
