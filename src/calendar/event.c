/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "calendar/event.h"
#include "calendar/layout.h"
#include <glib/gi18n-lib.h>
#include <stdio.h>

static void clear_empty_text_errors(ICalComponent *component) {
  g_autoptr(GPtrArray) remove=g_ptr_array_new_with_free_func(g_object_unref);
  const gchar *fields[]={"DESCRIPTION","LOCATION","SUMMARY","COMMENT","CONTACT","CATEGORIES","RESOURCES","URL"};
  for(ICalProperty *p=i_cal_component_get_first_property(component,I_CAL_XLICERROR_PROPERTY);p;p=i_cal_component_get_next_property(component,I_CAL_XLICERROR_PROPERTY)) {
    const gchar *message=i_cal_property_get_xlicerror(p);
    for(guint i=0;i<G_N_ELEMENTS(fields);i++) {
      g_autofree gchar *prefix=g_strdup_printf("No value for %s property. Removing entire property:",fields[i]);
      if(message && g_str_has_prefix(message,prefix)) {g_ptr_array_add(remove,g_object_ref(p));break;}
    }
    g_object_unref(p);
  }
  for(guint i=0;i<remove->len;i++) i_cal_component_remove_property(component,remove->pdata[i]);
  for(ICalComponent *child=i_cal_component_get_first_component(component,I_CAL_ANY_COMPONENT);child;child=i_cal_component_get_next_component(component,I_CAL_ANY_COMPONENT)) {clear_empty_text_errors(child);g_object_unref(child);}
}
ICalComponent *cwc_component_parse(const gchar *text) {
  ICalComponent *component=i_cal_component_new_from_string(text);
  if(component) clear_empty_text_errors(component);
  return component;
}

ICalProperty *cwc_property_clone(ICalProperty *source) {
  ICalProperty *copy = i_cal_property_clone(source);
  if (i_cal_property_isa(source) == I_CAL_CATEGORIES_PROPERTY && i_cal_property_get_categories(source)) {
    /* The parsed property represents one list member, including literal commas. */
    i_cal_property_set_categories(copy, i_cal_property_get_categories(source)); return copy;
  }
  g_autofree gchar *before = i_cal_property_get_value_as_string(source);
  g_autofree gchar *after = i_cal_property_get_value_as_string(copy);
  if (g_strcmp0(before, after)) {
    /* Some libical versions omit extension strings for enumerated values. */
    g_autofree gchar *line = i_cal_property_as_ical_string(source);
    ICalProperty *restored = i_cal_property_new_from_string(line);
    if (restored) { g_object_unref(copy); copy = restored; }
  }
  return copy;
}
static void restore_values(ICalComponent *source, ICalComponent *copy) {
  g_autoptr(ICalProperty) property_cursor = i_cal_component_get_current_property(source);
  g_autoptr(ICalComponent) child_cursor = i_cal_component_get_current_component(source);
  g_autoptr(GPtrArray) old = g_ptr_array_new_with_free_func(g_object_unref);
  g_autoptr(GPtrArray) replacements = g_ptr_array_new_with_free_func(g_object_unref);
  ICalProperty *property = i_cal_component_get_first_property(source, I_CAL_ANY_PROPERTY);
  ICalProperty *cloned = i_cal_component_get_first_property(copy, I_CAL_ANY_PROPERTY);
  while (property && cloned) {
    g_autofree gchar *before = i_cal_property_get_value_as_string(property), *after = i_cal_property_get_value_as_string(cloned);
    if (i_cal_property_isa(property) == I_CAL_CATEGORIES_PROPERTY && i_cal_property_get_categories(property))
      i_cal_property_set_categories(cloned, i_cal_property_get_categories(property));
    else if (g_strcmp0(before, after)) { g_ptr_array_add(old, g_object_ref(cloned)); g_ptr_array_add(replacements, cwc_property_clone(property)); }
    g_object_unref(property); g_object_unref(cloned);
    property = i_cal_component_get_next_property(source, I_CAL_ANY_PROPERTY); cloned = i_cal_component_get_next_property(copy, I_CAL_ANY_PROPERTY);
  }
  g_clear_object(&property); g_clear_object(&cloned);
  for (guint i = 0; i < old->len; i++) { i_cal_component_remove_property(copy, old->pdata[i]); i_cal_component_add_property(copy, replacements->pdata[i]); }
  g_autoptr(GPtrArray) cloned_children = g_ptr_array_new_with_free_func(g_object_unref);
  ICalComponent *cloned_child = i_cal_component_get_first_component(copy, I_CAL_ANY_COMPONENT);
  while (cloned_child) { g_ptr_array_add(cloned_children, cloned_child); cloned_child = i_cal_component_get_next_component(copy, I_CAL_ANY_COMPONENT); }
  ICalComponent *child = i_cal_component_get_first_component(source, I_CAL_ANY_COMPONENT);
  guint child_index = 0;
  while (child && child_index < cloned_children->len) {
    ICalComponent *match = cloned_children->pdata[child_index];
    /* Calendar cloning can reorder VTIMEZONE children. Their TZID identifies
     * which definition receives restored property values. */
    if (i_cal_component_isa(child) == I_CAL_VTIMEZONE_COMPONENT) {
      g_autoptr(ICalProperty) id = i_cal_component_get_first_property(child, I_CAL_TZID_PROPERTY);
      if (id) for (guint j = 0; j < cloned_children->len; j++) {
        ICalComponent *candidate = cloned_children->pdata[j];
        if (i_cal_component_isa(candidate) != I_CAL_VTIMEZONE_COMPONENT) continue;
        g_autoptr(ICalProperty) candidate_id = i_cal_component_get_first_property(candidate, I_CAL_TZID_PROPERTY);
        if (candidate_id && !g_strcmp0(i_cal_property_get_tzid(id), i_cal_property_get_tzid(candidate_id))) { match = candidate; break; }
      }
    }
    restore_values(child, match); g_object_unref(child); child_index++;
    child = i_cal_component_get_next_component(source, I_CAL_ANY_COMPONENT);
  }
  g_clear_object(&child);
  /* Preserve callers' iteration positions, including nested recurrence work. */
  property = i_cal_component_get_first_property(source, I_CAL_ANY_PROPERTY);
  while (property && (!property_cursor || i_cal_object_get_native(I_CAL_OBJECT(property)) != i_cal_object_get_native(I_CAL_OBJECT(property_cursor)))) {
    g_object_unref(property); property = i_cal_component_get_next_property(source, I_CAL_ANY_PROPERTY);
  }
  g_clear_object(&property);
  child = i_cal_component_get_first_component(source, I_CAL_ANY_COMPONENT);
  while (child && (!child_cursor || i_cal_object_get_native(I_CAL_OBJECT(child)) != i_cal_object_get_native(I_CAL_OBJECT(child_cursor)))) {
    g_object_unref(child); child = i_cal_component_get_next_component(source, I_CAL_ANY_COMPONENT);
  }
  g_clear_object(&child);
}
ICalComponent *cwc_component_clone(ICalComponent *source) {
  ICalComponent *copy = i_cal_component_clone(source);
  if (copy) restore_values(source, copy);
  return copy;
}

ICalTimezone *cwc_timezone_copy(ICalTimezone *source) {
  if (!source) return NULL;
  g_autoptr(ICalComponent) component = i_cal_timezone_get_component(source);
  if (!component) return i_cal_timezone_copy(source);
  /* Own the definition so dates beyond a source client's cached coverage work. */
  ICalTimezone *copy = i_cal_timezone_new(); g_autoptr(ICalComponent) definition = cwc_component_clone(component);
  if (!i_cal_timezone_set_component(copy, definition)) { g_object_unref(copy); return NULL; }
  return copy;
}
CwcEvent *cwc_event_new(const gchar *calendar, ICalComponent *comp, gint64 start, gint64 end) {
  CwcEvent *event = g_new0(CwcEvent, 1);
  event->calendar_uid = g_strdup(calendar);
  event->component = cwc_component_clone(comp);
  event->start = start;
  event->end = end;
  g_autoptr(ICalTime) dt = i_cal_component_get_dtstart(comp);
  event->all_day = dt && i_cal_time_is_date(dt);
  return event;
}
CwcEvent *cwc_event_copy(const CwcEvent *event) {
  CwcEvent *copy = cwc_event_new(event->calendar_uid, event->component, event->start, event->end);
  copy->revision = g_strdup(event->revision);
  copy->pending_id = g_strdup(event->pending_id); copy->pending_blocked = event->pending_blocked;
  copy->start_zone = cwc_timezone_copy(event->start_zone);
  copy->end_zone = cwc_timezone_copy(event->end_zone);
  return copy;
}
void cwc_event_free(CwcEvent *event) {
  if (!event) return;
  g_free(event->calendar_uid);
  g_free(event->revision);
  g_free(event->pending_id);
  g_clear_object(&event->component);
  g_clear_object(&event->start_zone); g_clear_object(&event->end_zone);
  g_free(event);
}
gboolean cwc_event_overlaps(const CwcEvent *event, gint64 start, gint64 end) {
  return event->end == event->start ? event->start >= start && event->start < end
    : event->start < end && event->end > start;
}
static gboolean date_value(ICalTime *time,GDate *date) {
  if(!time || i_cal_time_is_null_time(time) || !i_cal_time_is_date(time)) return FALSE;
  gint y=i_cal_time_get_year(time),m=i_cal_time_get_month(time),d=i_cal_time_get_day(time);
  if(y<1 || y>9999 || !g_date_valid_dmy(d,m,y)) return FALSE;
  g_date_clear(date,1);g_date_set_dmy(date,d,m,y);return TRUE;
}
gboolean cwc_event_date_range(const CwcEvent *event,GDate *start,GDate *end) {
  if(!event->all_day) return FALSE;
  g_autoptr(ICalTime) from=i_cal_component_get_dtstart(event->component),to=i_cal_component_get_dtend(event->component);
  if(!date_value(from,start)) return FALSE;
  if(date_value(to,end)) return g_date_compare(start,end)<0;
  guint64 days=1;
  g_autoptr(ICalProperty) property=i_cal_component_get_first_property(event->component,I_CAL_DURATION_PROPERTY);
  if(property) {
    ICalDuration *duration=i_cal_property_get_duration(property);
    days=(guint64)i_cal_duration_get_weeks(duration)*7+i_cal_duration_get_days(duration);
    gboolean valid=!i_cal_duration_is_neg(duration) && days>0 && !i_cal_duration_get_hours(duration) && !i_cal_duration_get_minutes(duration) && !i_cal_duration_get_seconds(duration);
    g_object_unref(duration);if(!valid) return FALSE;
  }
  GDate maximum;g_date_clear(&maximum,1);g_date_set_dmy(&maximum,31,12,9999);
  if(days>g_date_get_julian(&maximum)-g_date_get_julian(start)) return FALSE;
  *end=*start;g_date_add_days(end,days);return TRUE;
}
gboolean cwc_event_on_date(const CwcEvent *event,const GDate *date,GTimeZone *zone) {
  g_return_val_if_fail(event && date && g_date_valid(date) && zone,FALSE);
  if(event->all_day) {
    GDate start,end;if(!cwc_event_date_range(event,&start,&end)) return FALSE;
    return g_date_compare(date,&start)>=0 && g_date_compare(date,&end)<0;
  }
  g_autoptr(GArray) pieces=cwc_layout_day_pieces(zone,date,event->start,event->end);
  return pieces->len>0;
}
gchar *cwc_component_rid(ICalComponent *comp) {
  g_autoptr(ICalTime) rid = i_cal_component_get_recurrenceid(comp);
  return rid && !i_cal_time_is_null_time(rid) ? i_cal_time_as_ical_string(rid) : NULL;
}
ICalTimezone *cwc_display_timezone(const gchar *identifier) {
  ICalTimezone *zone = identifier ? i_cal_timezone_get_builtin_timezone(identifier) : NULL;
  if (!zone && identifier) zone = i_cal_timezone_get_builtin_timezone_from_tzid(identifier);
  if (!zone) zone = e_cal_util_get_system_timezone();
  return zone ? zone : i_cal_timezone_get_utc_timezone();
}
/* Timezone definitions used by calendar snapshots are immutable. Keep the
 * possible offsets with that definition and resolve each wall value against
 * the UTC offset in effect at its candidate instant. */
static GMutex time_offsets_lock;
static void add_offset(GArray *values,gint offset) {
  for(guint i=0;i<values->len;i++) if(g_array_index(values,gint,i)==offset) return;
  g_array_append_val(values,offset);
}
static gint utc_offset(ICalTimezone *zone,gint64 stamp) {
  g_autoptr(ICalTime) utc=i_cal_time_new_from_timet_with_zone(stamp,FALSE,i_cal_timezone_get_utc_timezone());gint daylight=0;
  return i_cal_timezone_get_utc_offset_of_utc_time(zone,utc,&daylight);
}
static GArray *timezone_offsets(ICalTimezone *zone) {
  g_mutex_lock(&time_offsets_lock);GArray *values=g_object_get_data(G_OBJECT(zone),"cwc-wall-offsets");
  if(!values) {
    values=g_array_new(FALSE,FALSE,sizeof(gint));g_autoptr(ICalComponent) source=i_cal_timezone_get_component(zone);
    g_autoptr(ICalComponent) definition=source ? cwc_component_clone(source):NULL;
    ICalComponent *part=definition ? i_cal_component_get_first_component(definition,I_CAL_ANY_COMPONENT):NULL;
    while(part) {
      ICalComponentKind kind=i_cal_component_isa(part);
      if(kind==I_CAL_XSTANDARD_COMPONENT || kind==I_CAL_XDAYLIGHT_COMPONENT) {
        g_autoptr(ICalProperty) from=i_cal_component_get_first_property(part,I_CAL_TZOFFSETFROM_PROPERTY),to=i_cal_component_get_first_property(part,I_CAL_TZOFFSETTO_PROPERTY);
        if(from) add_offset(values,i_cal_property_get_tzoffsetfrom(from));
        if(to) add_offset(values,i_cal_property_get_tzoffsetto(to));
      }
      g_object_unref(part);part=i_cal_component_get_next_component(definition,I_CAL_ANY_COMPONENT);
    }
    if(!values->len) add_offset(values,utc_offset(zone,0));
    g_object_set_data_full(G_OBJECT(zone),"cwc-wall-offsets",values,(GDestroyNotify)g_array_unref);
  }
  g_array_ref(values);g_mutex_unlock(&time_offsets_lock);return values;
}
static ICalTime *wall_fields(ICalTime *time,gboolean utc) {
  g_autofree gchar *text=i_cal_time_is_date(time) && !utc ? g_strdup_printf("%04d%02d%02d",i_cal_time_get_year(time),i_cal_time_get_month(time),i_cal_time_get_day(time)):
    g_strdup_printf("%04d%02d%02dT%02d%02d%02d%s",i_cal_time_get_year(time),i_cal_time_get_month(time),i_cal_time_get_day(time),i_cal_time_get_hour(time),i_cal_time_get_minute(time),i_cal_time_get_second(time),utc ? "Z":"");
  return i_cal_time_new_from_string(text);
}
gint64 cwc_time_as_unix(ICalTime *time,ICalTimezone *zone) {
  g_return_val_if_fail(time,0);
  ICalTimezone *utc=i_cal_timezone_get_utc_timezone();if(i_cal_time_is_utc(time)) return i_cal_time_as_timet_with_zone(time,utc);
  zone=zone ?: utc;
  g_autoptr(ICalTime) wall=wall_fields(time,TRUE);
  gint64 nominal=i_cal_time_as_timet_with_zone(wall,utc),chosen=G_MAXINT64;
  g_autoptr(GArray) offsets=timezone_offsets(zone);
  for(guint i=0;i<offsets->len;i++) {
    gint offset=g_array_index(offsets,gint,i);gint64 candidate=nominal-offset;
    if(utc_offset(zone,candidate)==offset) chosen=MIN(chosen,candidate);
  }
  /* RFC 5545 3.3.5 chooses the first occurrence of a repeated wall time. */
  if(chosen!=G_MAXINT64) return chosen;
  /* A missing wall time uses the offset immediately before the forward jump. */
  for(guint i=0;i<offsets->len;i++) {
    gint before=g_array_index(offsets,gint,i);gint64 candidate=nominal-before;gint after=utc_offset(zone,candidate);
    if(after>before && utc_offset(zone,nominal-after)==before) chosen=MIN(chosen,candidate);
  }
  return chosen!=G_MAXINT64 ? chosen:i_cal_time_as_timet_with_zone(time,zone);
}
ICalTime *cwc_time_from_unix(gint64 stamp,gboolean date,ICalTimezone *zone) {
  zone=zone ?: i_cal_timezone_get_utc_timezone();
  g_autoptr(ICalTime) shifted=i_cal_time_new_from_timet_with_zone(stamp+utc_offset(zone,stamp),date,i_cal_timezone_get_utc_timezone());
  ICalTime *local=wall_fields(shifted,FALSE);
  /* UTC expresses the second occurrence of a repeated clock value exactly. */
  if(!date && cwc_time_as_unix(local,zone)!=stamp) {g_object_unref(local);return i_cal_time_new_from_timet_with_zone(stamp,FALSE,i_cal_timezone_get_utc_timezone());}
  return local;
}
static gboolean timezone_named(ICalTimezone *zone,const gchar *id) {
  return zone && (!g_strcmp0(i_cal_timezone_get_tzid(zone),id) || !g_strcmp0(i_cal_timezone_get_location(zone),id));
}
static ICalTimezone *validation_zone(ICalComponent *comp,ICalPropertyKind kind,ICalTime *time,ICalTimezone *provided,ICalTimezone *other) {
  if(i_cal_time_is_utc(time)) return i_cal_timezone_get_utc_timezone();
  g_autoptr(ICalProperty) property=i_cal_component_get_first_property(comp,kind);
  g_autoptr(ICalParameter) parameter=property ? i_cal_property_get_first_parameter(property,I_CAL_TZID_PARAMETER):NULL;
  if(!parameter) return provided ?: cwc_display_timezone(NULL);
  const gchar *id=i_cal_parameter_get_tzid(parameter);
  if(timezone_named(provided,id)) return provided;
  if(timezone_named(other,id)) return other;
  ICalTimezone *zone=i_cal_timezone_get_builtin_timezone(id);return zone ?: i_cal_timezone_get_builtin_timezone_from_tzid(id);
}
gboolean cwc_component_validate(ICalComponent *comp,GError **error) {return cwc_component_validate_with_zones(comp,NULL,NULL,error);}
gboolean cwc_component_validate_with_zones(ICalComponent *comp,ICalTimezone *start_zone,ICalTimezone *end_zone,GError **error) {
  if (!comp || i_cal_component_isa(comp) != I_CAL_VEVENT_COMPONENT) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("Expected a VEVENT component"));
    return FALSE;
  }
  if (i_cal_component_count_errors(comp)) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("Correct the iCalendar syntax errors")); return FALSE;
  }
  if (!i_cal_component_get_uid(comp) || !*i_cal_component_get_uid(comp)) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("A valid event UID is required")); return FALSE;
  }
  g_autoptr(ICalTime) start = i_cal_component_get_dtstart(comp);
  g_autoptr(ICalTime) end = i_cal_component_get_dtend(comp);
  if (!start || i_cal_time_is_null_time(start) || !i_cal_time_is_valid_time(start)) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("A valid start is required"));
    return FALSE;
  }
  gint comparison=0;
  if(end && !i_cal_time_is_null_time(end)) {
    comparison=i_cal_time_compare(end,start);
    if(!i_cal_time_is_date(start) && !i_cal_time_is_date(end)) {
      ICalTimezone *a=validation_zone(comp,I_CAL_DTSTART_PROPERTY,start,start_zone,end_zone),*b=validation_zone(comp,I_CAL_DTEND_PROPERTY,end,end_zone,start_zone);
      if(a && b) {gint64 from=cwc_time_as_unix(start,a),to=cwc_time_as_unix(end,b);comparison=to<from ? -1:to>from ? 1:0;}
    }
  }
  if (end && !i_cal_time_is_null_time(end) &&
      (i_cal_time_is_date(start) != i_cal_time_is_date(end) || comparison < (i_cal_time_is_date(start) ? 1 : 0))) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("End must follow start with the same value type"));
    return FALSE;
  }
  if (i_cal_component_count_properties(comp, I_CAL_DTEND_PROPERTY) &&
      i_cal_component_count_properties(comp, I_CAL_DURATION_PROPERTY)) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("Choose an end time or a duration"));
    return FALSE;
  }
  return TRUE;
}
void cwc_component_remove_properties(ICalComponent *comp, ICalPropertyKind kind) {
  ICalProperty *property;
  while ((property = i_cal_component_get_first_property(comp, kind))) {
    i_cal_component_remove_property(comp, property); g_object_unref(property);
  }
}
static gchar *property_timezone(ICalComponent *comp,ICalPropertyKind kind) {
  g_autoptr(ICalProperty) property=i_cal_component_get_first_property(comp,kind);
  if(!property && kind==I_CAL_DTEND_PROPERTY) return property_timezone(comp,I_CAL_DTSTART_PROPERTY);
  g_autoptr(ICalParameter) parameter=property ? i_cal_property_get_first_parameter(property,I_CAL_TZID_PARAMETER):NULL;
  if(parameter) return g_strdup(i_cal_parameter_get_tzid(parameter));
  g_autoptr(ICalTime) time=property ? (kind==I_CAL_DTSTART_PROPERTY ? i_cal_property_get_dtstart(property):i_cal_property_get_dtend(property)):NULL;
  return g_strdup(time && i_cal_time_is_utc(time) ? "UTC":"floating");
}
gchar *cwc_component_timezone(ICalComponent *comp) {return property_timezone(comp,I_CAL_DTSTART_PROPERTY);}
gchar *cwc_component_end_timezone(ICalComponent *comp) {return property_timezone(comp,I_CAL_DTEND_PROPERTY);}
gchar *cwc_component_time_text(ICalComponent *comp, gboolean end) {
  g_autoptr(ICalTime) time = end ? i_cal_component_get_dtend(comp) : i_cal_component_get_dtstart(comp);
  if (!time || i_cal_time_is_null_time(time)) return g_strdup("");
  return g_strdup_printf("%04d-%02d-%02d %02d:%02d:%02d", i_cal_time_get_year(time),
    i_cal_time_get_month(time), i_cal_time_get_day(time), i_cal_time_get_hour(time),
    i_cal_time_get_minute(time), i_cal_time_get_second(time));
}
static ICalTime *parse_wall(const gchar *text, const gchar *tzid, gboolean all_day, GError **error) {
  gsize length = strlen(text);
  gboolean shape = length == 19 || (all_day && length == 10);
  for (guint i = 0; shape && i < length; i++) {
    if (i == 4 || i == 7) shape = text[i] == '-';
    else if (i == 10) shape = text[i] == ' ';
    else if (i == 13 || i == 16) shape = text[i] == ':';
    else shape = g_ascii_isdigit(text[i]);
  }
  if (!shape) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, _("Enter dates as YYYY-MM-DD HH:MM:SS")); return NULL;
  }
  gint y, m, d, h = 0, min = 0, sec = 0; char extra;
  gint count = sscanf(text, "%d-%d-%d %d:%d:%d%c", &y, &m, &d, &h, &min, &sec, &extra);
  if ((count != 6 && !(all_day && count == 3)) || y < 1 || y > 9999 ||
      !g_date_valid_dmy(d, m, y) || h < 0 || h > 23 || min < 0 || min > 59 || sec < 0 || sec > 59) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, _("Enter dates as YYYY-MM-DD HH:MM:SS")); return NULL;
  }
  g_autofree gchar *ical = all_day ? g_strdup_printf("%04d%02d%02d", y, m, d)
    : g_strdup_printf("%04d%02d%02dT%02d%02d%02d%s", y, m, d, h, min, sec, !g_strcmp0(tzid, "UTC") ? "Z" : "");
  ICalTime *time = i_cal_time_new_from_string(ical);
  if (!all_day && g_strcmp0(tzid, "floating") && g_strcmp0(tzid, "UTC")) {
    ICalTimezone *zone = i_cal_timezone_get_builtin_timezone(tzid);
    if (zone) i_cal_time_set_timezone(time, zone);
  }
  return time;
}
static gboolean usable_zone(const gchar *id,const gchar *original,ICalTimezone *known,ICalTimezone *other,gboolean date) {
  return id && *id && (date || !g_strcmp0(id,"UTC") || !g_strcmp0(id,"floating") ||
    i_cal_timezone_get_builtin_timezone(id) || i_cal_timezone_get_builtin_timezone_from_tzid(id) ||
    !g_strcmp0(id,original) || timezone_named(known,id) || timezone_named(other,id));
}
static ICalProperty *time_property(ICalComponent *comp,ICalPropertyKind kind,ICalTime *time,const gchar *zone,gboolean date) {
  ICalProperty *fresh=kind==I_CAL_DTSTART_PROPERTY ? i_cal_property_new_dtstart(time):i_cal_property_new_dtend(time);
  g_autoptr(ICalProperty) source=i_cal_component_get_first_property(comp,kind),old=source ? cwc_property_clone(source):NULL;
  ICalParameter *parameter=old ? i_cal_property_get_first_parameter(old,I_CAL_ANY_PARAMETER):NULL;
  while(parameter) {
    ICalParameterKind type=i_cal_parameter_isa(parameter);
    if(type!=I_CAL_TZID_PARAMETER && type!=I_CAL_VALUE_PARAMETER) {g_autoptr(ICalParameter) copy=i_cal_parameter_clone(parameter);i_cal_property_add_parameter(fresh,copy);}
    g_object_unref(parameter);parameter=i_cal_property_get_next_parameter(old,I_CAL_ANY_PARAMETER);
  }
  if(!date && g_strcmp0(zone,"UTC") && g_strcmp0(zone,"floating")) {g_autoptr(ICalParameter) id=i_cal_parameter_new_tzid(zone);i_cal_property_add_parameter(fresh,id);}
  return fresh;
}
gboolean cwc_component_set_zoned_times(ICalComponent *comp,const gchar *start,const gchar *end,const gchar *start_id,const gchar *end_id,gboolean all_day,ICalTimezone *start_zone,ICalTimezone *end_zone,GError **error) {
  g_autofree gchar *old_start=cwc_component_timezone(comp),*old_end=cwc_component_end_timezone(comp);
  if(!usable_zone(start_id,old_start,start_zone,end_zone,all_day) || !usable_zone(end_id,old_end,end_zone,start_zone,all_day)) {
    g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Use an IANA time zone, UTC, or floating"));return FALSE;
  }
  g_autoptr(ICalTime) from=parse_wall(start,start_id,all_day,error);if(!from) return FALSE;
  g_autoptr(ICalTime) to=parse_wall(end,end_id,all_day,error);if(!to) return FALSE;
  g_autoptr(ICalProperty) sp=time_property(comp,I_CAL_DTSTART_PROPERTY,from,start_id,all_day),ep=time_property(comp,I_CAL_DTEND_PROPERTY,to,end_id,all_day);
  g_autoptr(ICalComponent) candidate=cwc_component_clone(comp);
  cwc_component_remove_properties(candidate,I_CAL_DTSTART_PROPERTY);cwc_component_remove_properties(candidate,I_CAL_DTEND_PROPERTY);cwc_component_remove_properties(candidate,I_CAL_DURATION_PROPERTY);
  i_cal_component_add_property(candidate,sp);i_cal_component_add_property(candidate,ep);
  if(!all_day && (!validation_zone(candidate,I_CAL_DTSTART_PROPERTY,from,start_zone,end_zone) || !validation_zone(candidate,I_CAL_DTEND_PROPERTY,to,end_zone,start_zone))) {
    g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The event time zone is unavailable. Reload the event before choosing a time."));return FALSE;
  }
  if(!cwc_component_validate_with_zones(candidate,start_zone,end_zone,error)) return FALSE;
  cwc_component_remove_properties(comp,I_CAL_DTSTART_PROPERTY);cwc_component_remove_properties(comp,I_CAL_DTEND_PROPERTY);cwc_component_remove_properties(comp,I_CAL_DURATION_PROPERTY);
  g_autoptr(ICalProperty) saved_start=cwc_property_clone(sp),saved_end=cwc_property_clone(ep);
  i_cal_component_add_property(comp,saved_start);i_cal_component_add_property(comp,saved_end);return TRUE;
}
gboolean cwc_component_set_times(ICalComponent *comp,const gchar *start,const gchar *end,const gchar *tzid,gboolean all_day,GError **error) {
  return cwc_component_set_zoned_times(comp,start,end,tzid,tzid,all_day,NULL,NULL,error);
}
ICalComponent *cwc_component_single_instance(ICalComponent *comp) {
  ICalComponent *copy = cwc_component_clone(comp);
  if (e_cal_util_component_is_instance(copy)) {
    cwc_component_remove_properties(copy, I_CAL_RRULE_PROPERTY);
    cwc_component_remove_properties(copy, I_CAL_RDATE_PROPERTY);
    cwc_component_remove_properties(copy, I_CAL_EXRULE_PROPERTY);
    cwc_component_remove_properties(copy, I_CAL_EXDATE_PROPERTY);
  }
  return copy;
}
static ICalProperty *datetime_property(ICalComponent *comp,ICalPropertyKind kind,GDateTime *value,gboolean all_day) {
  if(all_day) {
    g_autofree gchar *date=g_date_time_format(value,"%Y%m%d");g_autoptr(ICalTime) time=i_cal_time_new_from_string(date);
    return time_property(comp,kind,time,"floating",TRUE);
  }
  const gchar *id=g_time_zone_get_identifier(g_date_time_get_timezone(value));ICalTimezone *zone=NULL;
  if(!g_strcmp0(id,"/etc/localtime") || !g_strcmp0(id,"local")) {
    zone=cwc_display_timezone(NULL);id=i_cal_timezone_get_location(zone) ?: "UTC";
  } else {zone=i_cal_timezone_get_builtin_timezone(id);if(!zone) zone=i_cal_timezone_get_builtin_timezone_from_tzid(id);}
  gint64 stamp=g_date_time_to_unix(value);
  /* UTC retains fixed offsets and a repeated clock value's second occurrence. */
  if(!zone) {zone=i_cal_timezone_get_utc_timezone();id="UTC";}
  g_autoptr(ICalTime) time=!g_strcmp0(id,"UTC") ? i_cal_time_new_from_timet_with_zone(stamp,FALSE,i_cal_timezone_get_utc_timezone()):cwc_time_from_unix(stamp,FALSE,zone);
  return time_property(comp,kind,time,i_cal_time_is_utc(time) ? "UTC":id,FALSE);
}
ICalComponent *cwc_event_build(const gchar *summary,GDateTime *start,GDateTime *end,gboolean all_day,GError **error) {
  g_autoptr(ICalComponent) comp=i_cal_component_new(I_CAL_VEVENT_COMPONENT);
  g_autofree gchar *uid=g_uuid_string_random();i_cal_component_set_uid(comp,uid);
  if(summary && *summary) i_cal_component_set_summary(comp,summary);
  g_autoptr(ICalProperty) from=datetime_property(comp,I_CAL_DTSTART_PROPERTY,start,all_day),to=datetime_property(comp,I_CAL_DTEND_PROPERTY,end,all_day);
  i_cal_component_add_property(comp,from);i_cal_component_add_property(comp,to);
  g_autoptr(ICalTime) now=i_cal_time_new_current_with_zone(i_cal_timezone_get_utc_timezone());i_cal_component_set_dtstamp(comp,now);
  if(!cwc_component_validate(comp,error)) return NULL;
  return g_steal_pointer(&comp);
}

void cwc_component_remap_tzids(ICalComponent *comp, GHashTable *ids) {
  ICalProperty *property=i_cal_component_get_first_property(comp,I_CAL_ANY_PROPERTY);
  while(property) {
    g_autoptr(ICalParameter) tzid=i_cal_property_get_first_parameter(property,I_CAL_TZID_PARAMETER);
    const gchar *id=tzid ? g_hash_table_lookup(ids,i_cal_parameter_get_tzid(tzid)) : NULL;
    if(id) i_cal_parameter_set_tzid(tzid,id);
    g_object_unref(property); property=i_cal_component_get_next_property(comp,I_CAL_ANY_PROPERTY);
  }
  ICalComponent *child=i_cal_component_get_first_component(comp,I_CAL_ANY_COMPONENT);
  while(child) { cwc_component_remap_tzids(child,ids); g_object_unref(child); child=i_cal_component_get_next_component(comp,I_CAL_ANY_COMPONENT); }
}
