/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/eds.h"
gboolean cwc_calendar_export_series(ECalClient *, const gchar *, GFile *, GCancellable *, GError **);

gboolean cwc_calendar_export_all(ECalClient *, GFile *, guint *, GCancellable *, GError **);

/* Complete transport resources with response and syntax checks.
 * Callers validate domain constraints; returned components are owned. */
GPtrArray *cwc_calendar_read_resources(ECalClient *,GCancellable *,GError **);

GPtrArray *cwc_dav_read_components(ECalClient *,const gchar *,GCancellable *,GError **);
