/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "calendar/revision.h"
#include "calendar/meeting.h"
#include <libical/ical.h>
static gchar *canonical(ICalComponent *comp,gboolean semantic) {
  g_autoptr(ICalComponent) copy = cwc_component_clone(comp);
  ICalProperty *property = i_cal_component_get_first_property(copy, I_CAL_ANY_PROPERTY);
  while (property) {
    i_cal_property_remove_parameter_by_name(property, E_CAL_EVOLUTION_ENDDATE_PARAMETER);
    if(semantic) cwc_meeting_strip_delivery_status(property);
    g_autoptr(ICalParameter) tzid = i_cal_property_get_first_parameter(property, I_CAL_TZID_PARAMETER);
    if (tzid) {
      ICalTimezone *zone = i_cal_timezone_get_builtin_timezone_from_tzid(i_cal_parameter_get_tzid(tzid));
      const gchar *location = zone ? i_cal_timezone_get_location(zone) : NULL;
      if (location && *location) i_cal_parameter_set_tzid(tzid, location);
      /* EDS can return an explicit UTC TZID with or without a trailing Z.
       * Compare these representations as UTC while retaining every other
       * parameter and keeping revision fingerprints sensitive to wire data. */
      const gchar *id = i_cal_parameter_get_tzid(tzid);
      if (semantic && (!g_strcmp0(id, "UTC") || !g_strcmp0(id, "Etc/UTC"))) {
        icalproperty *native = i_cal_object_get_native(I_CAL_OBJECT(property));
        icalvalue *value = icalproperty_get_value(native);
        if (value && icalvalue_isa(value) == ICAL_DATETIME_VALUE) {
          struct icaltimetype time = icalvalue_get_datetime(value);
          if (!icaltime_is_null_time(time) && !icaltime_is_date(time)) {
            icaltime_set_timezone(&time, icaltimezone_get_utc_timezone());
            icalvalue_set_datetime(value, time);
            i_cal_property_remove_parameter_by_name(property, "TZID");
          }
        }
      }
    }
    g_object_unref(property); property = i_cal_component_get_next_property(copy, I_CAL_ANY_PROPERTY);
  }
  icalcomponent_normalize(i_cal_object_get_native(I_CAL_OBJECT(copy)));
  return cwc_component_serialize(copy);
}
static gint text_order(gconstpointer a, gconstpointer b) { return g_strcmp0(*(gchar *const *)a, *(gchar *const *)b); }
gchar *cwc_family_revision(const GPtrArray *family) {
  g_autoptr(GPtrArray) objects = g_ptr_array_new_with_free_func(g_free);
  for (guint i = 0; i < family->len; i++) g_ptr_array_add(objects, canonical(family->pdata[i],FALSE));
  g_ptr_array_sort(objects, text_order);
  GChecksum *sum = g_checksum_new(G_CHECKSUM_SHA256);
  for (guint i = 0; i < objects->len; i++) {
    const gchar *text = objects->pdata[i]; g_checksum_update(sum, (const guchar *)text, strlen(text));
    g_checksum_update(sum, (const guchar *)"\0", 1);
  }
  gchar *revision = g_strdup(g_checksum_get_string(sum)); g_checksum_free(sum); return revision;
}
gchar *cwc_family_revision_for_source(ESource *source, const GPtrArray *family) {
  if (e_source_has_extension(source, E_SOURCE_EXTENSION_CALENDAR) &&
      !g_strcmp0(e_source_backend_get_backend_name(e_source_get_extension(source, E_SOURCE_EXTENSION_CALENDAR)), "caldav")) {
    g_autofree gchar *etag = NULL;
    gboolean consistent = family->len > 0;
    for (guint i = 0; i < family->len; i++) {
      g_autofree gchar *value = e_cal_util_component_dup_x_property(family->pdata[i], "X-EVOLUTION-CALDAV-ETAG");
      if (value) e_webdav_session_util_maybe_dequote(value);
      if (!value || (etag && g_strcmp0(etag, value))) consistent = FALSE;
      if (!etag) etag = g_strdup(value);
    }
    if (consistent && etag) return g_strconcat("caldav:", etag, NULL);
  }
  return cwc_family_revision(family);
}
static gchar *property_key(ICalProperty *prop) {
  ICalPropertyKind kind = i_cal_property_isa(prop);
  if (kind == I_CAL_X_PROPERTY) return g_strconcat("X:", i_cal_property_get_x_name(prop), NULL);
  return g_strdup(i_cal_property_kind_to_string(kind));
}
static gboolean metadata(ICalProperty *prop) {
  ICalPropertyKind kind = i_cal_property_isa(prop);
  return kind == I_CAL_UID_PROPERTY || kind == I_CAL_RECURRENCEID_PROPERTY || kind == I_CAL_CREATED_PROPERTY ||
    kind == I_CAL_LASTMODIFIED_PROPERTY || kind == I_CAL_DTSTAMP_PROPERTY || kind == I_CAL_SEQUENCE_PROPERTY ||
    (kind == I_CAL_X_PROPERTY && (!g_ascii_strcasecmp(i_cal_property_get_x_name(prop), "X-EVOLUTION-CALDAV-ETAG") ||
      !g_ascii_strcasecmp(i_cal_property_get_x_name(prop), "X-CWC-OPERATION-ID")));
}
static gchar *group(ICalComponent *comp, const gchar *key) {
  g_autoptr(ICalComponent) selected = i_cal_component_new(I_CAL_VEVENT_COMPONENT);
  ICalProperty *prop = i_cal_component_get_first_property(comp, I_CAL_ANY_PROPERTY);
  while (prop) {
    g_autofree gchar *name = property_key(prop);
    if (!g_strcmp0(key, name)) { g_autoptr(ICalProperty) copy = cwc_property_clone(prop); i_cal_component_add_property(selected, copy); }
    g_object_unref(prop); prop = i_cal_component_get_next_property(comp, I_CAL_ANY_PROPERTY);
  }
  return canonical(selected,TRUE);
}
static void replace_group(ICalComponent *result, ICalComponent *draft, const gchar *key) {
  GPtrArray *remove = g_ptr_array_new_with_free_func(g_object_unref);
  ICalProperty *prop = i_cal_component_get_first_property(result, I_CAL_ANY_PROPERTY);
  while (prop) {
    g_autofree gchar *name = property_key(prop);
    if (!g_strcmp0(key, name)) g_ptr_array_add(remove, prop); else g_object_unref(prop);
    prop = i_cal_component_get_next_property(result, I_CAL_ANY_PROPERTY);
  }
  for (guint i = 0; i < remove->len; i++) i_cal_component_remove_property(result, remove->pdata[i]);
  g_ptr_array_unref(remove);
  prop = i_cal_component_get_first_property(draft, I_CAL_ANY_PROPERTY);
  while (prop) {
    g_autofree gchar *name = property_key(prop);
    if (!g_strcmp0(key, name)) { g_autoptr(ICalProperty) copy = cwc_property_clone(prop); i_cal_component_add_property(result, copy); }
    g_object_unref(prop); prop = i_cal_component_get_next_property(draft, I_CAL_ANY_PROPERTY);
  }
}
static gchar *alarms(ICalComponent *comp) {
  g_autoptr(ICalComponent) selected = i_cal_component_new(I_CAL_VEVENT_COMPONENT);
  ICalComponent *alarm = i_cal_component_get_first_component(comp, I_CAL_VALARM_COMPONENT);
  while (alarm) {
    g_autoptr(ICalComponent) copy = cwc_component_clone(alarm);
    e_cal_util_component_remove_x_property(copy, "X-EVOLUTION-ALARM-UID");
    i_cal_component_add_component(selected, copy); g_object_unref(alarm);
    alarm = i_cal_component_get_next_component(comp, I_CAL_VALARM_COMPONENT);
  }
  return canonical(selected,TRUE);
}
ICalComponent *cwc_component_merge_changes(ICalComponent *base, ICalComponent *draft, ICalComponent *current) {
  ICalComponent *result = cwc_component_clone(current);
  g_autoptr(GHashTable) keys = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  ICalComponent *inputs[] = {base, draft};
  for (guint i = 0; i < G_N_ELEMENTS(inputs); i++) {
    ICalProperty *prop = i_cal_component_get_first_property(inputs[i], I_CAL_ANY_PROPERTY);
    while (prop) {
      if (!metadata(prop)) g_hash_table_add(keys, property_key(prop));
      g_object_unref(prop); prop = i_cal_component_get_next_property(inputs[i], I_CAL_ANY_PROPERTY);
    }
  }
  g_autoptr(GHashTable) changed = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  GHashTableIter iter; gpointer key; g_hash_table_iter_init(&iter, keys);
  while (g_hash_table_iter_next(&iter, &key, NULL)) {
    g_autofree gchar *before = group(base, key), *after = group(draft, key);
    if (g_strcmp0(before, after)) g_hash_table_add(changed, g_strdup(key));
  }
  /* Time bounds and recurrence sets are each edited as one logical field. */
  const gchar *groups[][5] = {{"DTSTART", "DTEND", "DURATION", NULL}, {"RRULE", "RDATE", "EXRULE", "EXDATE", NULL}};
  for (guint i = 0; i < G_N_ELEMENTS(groups); i++) {
    gboolean any = FALSE;
    for (guint j = 0; groups[i][j]; j++) any |= g_hash_table_contains(changed, groups[i][j]);
    if (any) for (guint j = 0; groups[i][j]; j++) g_hash_table_add(changed, g_strdup(groups[i][j]));
  }
  g_hash_table_iter_init(&iter, changed);
  while (g_hash_table_iter_next(&iter, &key, NULL)) replace_group(result, draft, key);
  g_autofree gchar *old_alarms = alarms(base), *draft_alarms = alarms(draft);
  if (g_strcmp0(old_alarms, draft_alarms)) {
    ICalComponent *alarm;
    while ((alarm = i_cal_component_get_first_component(result, I_CAL_VALARM_COMPONENT))) { i_cal_component_remove_component(result, alarm); g_object_unref(alarm); }
    alarm = i_cal_component_get_first_component(draft, I_CAL_VALARM_COMPONENT);
    while (alarm) {
      g_autoptr(ICalComponent) copy = cwc_component_clone(alarm); i_cal_component_add_component(result, copy); g_object_unref(alarm);
      alarm = i_cal_component_get_next_component(draft, I_CAL_VALARM_COMPONENT);
    }
  }
  return result;
}
static gchar *content(ICalComponent *comp) {
  g_autoptr(ICalComponent) copy = cwc_component_clone(comp);
  const ICalPropertyKind kinds[] = {I_CAL_CREATED_PROPERTY, I_CAL_LASTMODIFIED_PROPERTY, I_CAL_DTSTAMP_PROPERTY, I_CAL_SEQUENCE_PROPERTY};
  for (guint i = 0; i < G_N_ELEMENTS(kinds); i++) cwc_component_remove_properties(copy, kinds[i]);
  e_cal_util_component_remove_x_property(copy, "X-EVOLUTION-CALDAV-ETAG");
  e_cal_util_component_remove_x_property(copy, "X-CWC-OPERATION-ID");
  if (i_cal_component_isa(copy) == I_CAL_VALARM_COMPONENT) e_cal_util_component_remove_x_property(copy, "X-EVOLUTION-ALARM-UID");
  ICalComponent *alarm = i_cal_component_get_first_component(copy, I_CAL_VALARM_COMPONENT);
  while (alarm) {
    e_cal_util_component_remove_x_property(alarm, "X-EVOLUTION-ALARM-UID"); g_object_unref(alarm);
    alarm = i_cal_component_get_next_component(copy, I_CAL_VALARM_COMPONENT);
  }
  return canonical(copy,TRUE);
}
gboolean cwc_component_content_equal(ICalComponent *a, ICalComponent *b) {
  g_autofree gchar *left = content(a), *right = content(b); return !g_strcmp0(left, right);
}
gboolean cwc_component_changes_conflict(ICalComponent *base, ICalComponent *draft, ICalComponent *current) {
  g_autoptr(ICalComponent) user_last = cwc_component_merge_changes(base, draft, current);
  g_autoptr(ICalComponent) server_last = cwc_component_merge_changes(base, current, draft);
  return !cwc_component_content_equal(user_last, server_last);
}
gboolean cwc_component_changes_applied(ICalComponent *base, ICalComponent *draft, ICalComponent *current) {
  g_autoptr(ICalComponent) applied = cwc_component_merge_changes(base, draft, current);
  return cwc_component_content_equal(applied, current);
}
