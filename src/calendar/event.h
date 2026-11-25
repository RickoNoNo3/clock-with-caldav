/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "config.h"
#include <libecal/libecal.h>
#include "backends/eds-compat.h"
#if !HAVE_AUTOPTR_ICALCOMPONENT
G_DEFINE_AUTOPTR_CLEANUP_FUNC(ICalComponent, g_object_unref)
#endif
#if !HAVE_AUTOPTR_ICALTIME
G_DEFINE_AUTOPTR_CLEANUP_FUNC(ICalTime, g_object_unref)
#endif
#if !HAVE_AUTOPTR_ECALCLIENT
G_DEFINE_AUTOPTR_CLEANUP_FUNC(ECalClient, g_object_unref)
#endif
#if !HAVE_AUTOPTR_ICALPROPERTY
G_DEFINE_AUTOPTR_CLEANUP_FUNC(ICalProperty, g_object_unref)
#endif
#if !HAVE_AUTOPTR_ICALPARAMETER
G_DEFINE_AUTOPTR_CLEANUP_FUNC(ICalParameter, g_object_unref)
#endif
typedef struct {
  gchar *calendar_uid;
  gchar *revision;
  gchar *pending_id;
  gboolean pending_blocked;
  ICalComponent *component;
  gint64 start, end;
  gboolean all_day;
  ICalTimezone *start_zone, *end_zone;
} CwcEvent;
CwcEvent *cwc_event_new(const gchar *, ICalComponent *, gint64, gint64);
CwcEvent *cwc_event_copy(const CwcEvent *);
void cwc_event_free(CwcEvent *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcEvent, cwc_event_free)
/* RFC 5545 wall values use the first repeated occurrence and the pre-gap offset.
 * The supplied timezone definition remains immutable while cached. */
gint64 cwc_time_as_unix(ICalTime *, ICalTimezone *);
ICalTime *cwc_time_from_unix(gint64, gboolean, ICalTimezone *);
gboolean cwc_event_overlaps(const CwcEvent *, gint64, gint64);
/* DATE ranges use inclusive start and exclusive end, independent of a zone. */
gboolean cwc_event_date_range(const CwcEvent *, GDate *, GDate *);
gboolean cwc_event_on_date(const CwcEvent *, const GDate *, GTimeZone *);
ICalComponent *cwc_event_build(const gchar *, GDateTime *, GDateTime *, gboolean, GError **);
gboolean cwc_component_validate(ICalComponent *, GError **);
gboolean cwc_component_validate_with_zones(ICalComponent *, ICalTimezone *, ICalTimezone *, GError **);
gchar *cwc_component_rid(ICalComponent *);
void cwc_component_remove_properties(ICalComponent *, ICalPropertyKind);
gchar *cwc_component_timezone(ICalComponent *);
gchar *cwc_component_end_timezone(ICalComponent *);
gchar *cwc_component_time_text(ICalComponent *, gboolean);
/* Updates both properties atomically after validating their actual instants. */
gboolean cwc_component_set_zoned_times(ICalComponent *, const gchar *, const gchar *, const gchar *, const gchar *, gboolean, ICalTimezone *, ICalTimezone *, GError **);
gboolean cwc_component_set_times(ICalComponent *, const gchar *, const gchar *, const gchar *, gboolean, GError **);
ICalComponent *cwc_component_single_instance(ICalComponent *);
ICalTimezone *cwc_display_timezone(const gchar *);
ICalTimezone *cwc_timezone_copy(ICalTimezone *);
ICalProperty *cwc_property_clone(ICalProperty *);
ICalComponent *cwc_component_clone(ICalComponent *);
/* Empty optional text fields are valid server data on common CalDAV servers. */
ICalComponent *cwc_component_parse(const gchar *);

/* RFC 5545 text output preserving individual CATEGORIES values. */
gchar *cwc_component_serialize(ICalComponent *);

void cwc_component_remap_tzids(ICalComponent *, GHashTable *);
