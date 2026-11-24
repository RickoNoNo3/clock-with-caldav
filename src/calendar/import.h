/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "calendar/event.h"
GPtrArray *cwc_ical_import_parse(const gchar *, gsize, GError **);
gboolean cwc_ical_resource_validate(ICalComponent *, const gchar *, GError **);
ICalComponent *cwc_ical_resource_identity(ICalComponent *);
void cwc_ical_resource_set_uid(ICalComponent *, const gchar *);
ICalComponent *cwc_ical_resource_preview(ECalClient *, ICalComponent *, const gchar *);
