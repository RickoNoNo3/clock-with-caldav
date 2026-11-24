/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "calendar/event.h"
gchar *cwc_family_revision(const GPtrArray *);
gchar *cwc_family_revision_for_source(ESource *, const GPtrArray *);
ICalComponent *cwc_component_merge_changes(ICalComponent *, ICalComponent *, ICalComponent *);
gboolean cwc_component_content_equal(ICalComponent *, ICalComponent *);
gboolean cwc_component_changes_conflict(ICalComponent *, ICalComponent *, ICalComponent *);
gboolean cwc_component_changes_applied(ICalComponent *, ICalComponent *, ICalComponent *);
