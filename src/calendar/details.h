/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "calendar/event.h"
gchar *cwc_detail_value(ICalComponent *, ICalPropertyKind);
gboolean cwc_detail_set(ICalComponent *, ICalPropertyKind, const gchar *, GError **);
