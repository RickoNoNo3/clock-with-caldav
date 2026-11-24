/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "calendar/recurrence.h"
#include <glib/gi18n-lib.h>
#include <stdlib.h>
#if !HAVE_AUTOPTR_ICALDATETIMEPERIOD
G_DEFINE_AUTOPTR_CLEANUP_FUNC(ICalDatetimeperiod,g_object_unref)
#endif
#if !HAVE_AUTOPTR_ICALPERIOD
G_DEFINE_AUTOPTR_CLEANUP_FUNC(ICalPeriod,g_object_unref)
#endif

typedef struct {
  ICalComponent *component;
  gint64 rid, start, end;
  gboolean range_future, range_prior;
} Detached;
typedef struct {
  ECalClient *client;
  GHashTable *zones,*period_ends;
  ICalTimezone *zone;
  GPtrArray *events, *detached;
  GArray *periods;
  ICalComponent *master;
  ICalDuration *duration; ICalTimezone *duration_zone; gint64 exact_duration;gboolean exact_end,date_start;
  gint64 from, to;
} Expansion;
static ICalTimezone *lookup_zone(const gchar *id,gpointer data,GCancellable *cancel,GError **error) {
  Expansion *e=data;ICalTimezone *zone=e->zones ? g_hash_table_lookup(e->zones,id):NULL;
  if(zone) return zone;
  if(e->client) return e_cal_client_tzlookup_cb(id,e->client,cancel,error);
  zone=i_cal_timezone_get_builtin_timezone(id);return zone ?: i_cal_timezone_get_builtin_timezone_from_tzid(id);
}
static ICalTimezone *property_zone(Expansion *e,ICalProperty *property,ICalTime *time) {
  if(time && i_cal_time_is_utc(time)) return i_cal_timezone_get_utc_timezone();
  g_autoptr(ICalParameter) id=property ? i_cal_property_get_first_parameter(property,I_CAL_TZID_PARAMETER):NULL;
  ICalTimezone *zone=id ? lookup_zone(i_cal_parameter_get_tzid(id),e,NULL,NULL):NULL;if(zone) return zone;
  zone=time ? i_cal_time_get_timezone(time):NULL;return zone ?: e->zone;
}
static ICalTimezone *zone_for(Expansion *e,ICalComponent *comp,ICalPropertyKind kind,ICalTime *time) {
  g_autoptr(ICalProperty) property=i_cal_component_get_first_property(comp,kind);
  if(kind==I_CAL_DTEND_PROPERTY && !property) {g_autoptr(ICalTime) start=i_cal_component_get_dtstart(comp);return zone_for(e,comp,I_CAL_DTSTART_PROPERTY,start);}
  return property_zone(e,property,time);
}
static gint64 as_unix(Expansion *e, ICalComponent *comp, ICalPropertyKind kind, ICalTime *time) {
  return cwc_time_as_unix(time, zone_for(e, comp, kind, time));
}
gboolean cwc_recurrence_duration_end(gint64 from,ICalTimezone *zone,ICalDuration *duration,gint64 *to) {
  if(!duration || i_cal_duration_is_neg(duration)) return FALSE;
  guint64 days=(guint64)i_cal_duration_get_weeks(duration)*7+i_cal_duration_get_days(duration);
  guint64 seconds=(guint64)i_cal_duration_get_hours(duration)*3600+(guint64)i_cal_duration_get_minutes(duration)*60+i_cal_duration_get_seconds(duration);
  if(days>3660000) return FALSE;
  zone=zone ?: i_cal_timezone_get_utc_timezone();g_autoptr(ICalTime) utc=i_cal_time_new_from_timet_with_zone(from,FALSE,i_cal_timezone_get_utc_timezone());gint daylight=0;
  gint offset=i_cal_timezone_get_utc_offset_of_utc_time(zone,utc,&daylight);
  g_autoptr(ICalTime) local=i_cal_time_new_from_timet_with_zone(from+offset,FALSE,i_cal_timezone_get_utc_timezone());i_cal_time_set_timezone(local,NULL);i_cal_time_adjust(local,days,0,0,0);
  if(!i_cal_time_is_valid_time(local) || i_cal_time_get_year(local)<1 || i_cal_time_get_year(local)>9999) return FALSE;
  gint64 base=days ? cwc_time_as_unix(local,zone):from;if(base>G_MAXINT64-(gint64)seconds) return FALSE;*to=base+seconds;return *to>=from;
}
static gboolean period_ends(Expansion *e,GError **error) {
  ICalProperty *property=i_cal_component_get_first_property(e->master,I_CAL_RDATE_PROPERTY);
  while(property) {
    g_autoptr(ICalDatetimeperiod) value=i_cal_property_get_rdate(property);g_autoptr(ICalPeriod) period=value ? i_cal_datetimeperiod_get_period(value):NULL;
    if(period && !i_cal_period_is_null_period(period)) {
      g_autoptr(ICalTime) start=i_cal_period_get_start(period),end=i_cal_period_get_end(period);gboolean valid=start && i_cal_time_is_valid_time(start) && !i_cal_time_is_null_time(start);
      gint64 a=valid ? cwc_time_as_unix(start,property_zone(e,property,start)):0,b=a;
      if(end && !i_cal_time_is_null_time(end)) {valid=valid && i_cal_time_is_valid_time(end);if(valid) b=cwc_time_as_unix(end,property_zone(e,property,end));}
      else {ICalDuration *duration=i_cal_period_get_duration(period);valid=valid && cwc_recurrence_duration_end(a,property_zone(e,property,start),duration,&b);g_clear_object(&duration);}
      gint64 *prior=g_hash_table_lookup(e->period_ends,&a);valid=valid && b>a && (!prior || *prior==b);
      if(!valid) {g_object_unref(property);g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("Use valid RDATE periods with one duration for each recurrence start."));return FALSE;}
      gint64 *key=g_new(gint64,1),*value_end=g_new(gint64,1);*key=a;*value_end=b;g_hash_table_replace(e->period_ends,key,value_end);
    }g_object_unref(property);property=i_cal_component_get_next_property(e->master,I_CAL_RDATE_PROPERTY);
  }return TRUE;
}
static void component_times(Expansion *e, ICalComponent *comp, gint64 *from, gint64 *to) {
  g_autoptr(ICalTime) start = i_cal_component_get_dtstart(comp), end = i_cal_component_get_dtend(comp);
  *from = as_unix(e, comp, I_CAL_DTSTART_PROPERTY, start); *to = *from;
  g_autoptr(ICalProperty) duration=i_cal_component_get_first_property(comp,I_CAL_DURATION_PROPERTY);
  if(duration) {ICalDuration *span=i_cal_property_get_duration(duration);cwc_recurrence_duration_end(*from,zone_for(e,comp,I_CAL_DTSTART_PROPERTY,start),span,to);g_clear_object(&span);}
  else if (end && !i_cal_time_is_null_time(end)) *to = as_unix(e, comp, I_CAL_DTEND_PROPERTY, end);
  else if (i_cal_time_is_date(start)) {
    g_autoptr(ICalTime) next = i_cal_time_clone(start); i_cal_time_adjust(next, 1, 0, 0, 0);
    *to = as_unix(e, comp, I_CAL_DTSTART_PROPERTY, next);
  }
}
static void append(Expansion *e, ICalComponent *comp, gint64 start, gint64 end) {
  CwcEvent range = {.start=start, .end=end};
  if (!cwc_event_overlaps(&range, e->from, e->to)) return;
  if(e->periods) {CwcRecurrencePeriod period={MAX(start,e->from),MIN(end,e->to)};g_array_append_val(e->periods,period);return;}
  const gchar *calendar = e->client ? e_source_get_uid(e_client_get_source(E_CLIENT(e->client))):"availability-preview";
  CwcEvent *event = cwc_event_new(calendar, comp, start, end);
  g_autoptr(ICalTime) st = i_cal_component_get_dtstart(comp), en = i_cal_component_get_dtend(comp);
  event->start_zone = cwc_timezone_copy(zone_for(e, comp, I_CAL_DTSTART_PROPERTY, st));
  event->end_zone = cwc_timezone_copy(zone_for(e, comp, I_CAL_DTEND_PROPERTY, en));
  g_ptr_array_add(e->events, event);
}
static ICalTime *time_at(Expansion *e, ICalComponent *comp, ICalPropertyKind kind, gint64 value, gboolean date) {
  g_autoptr(ICalTime) original = kind == I_CAL_DTSTART_PROPERTY ? i_cal_component_get_dtstart(comp) : i_cal_component_get_dtend(comp);
  if(!date && original && i_cal_time_is_utc(original)) return i_cal_time_new_from_timet_with_zone(value,FALSE,i_cal_timezone_get_utc_timezone());
  ICalTime *time = cwc_time_from_unix(value, date, zone_for(e, comp, kind, original));
  g_autoptr(ICalProperty) property=i_cal_component_get_first_property(comp,kind);
  if(!property && kind==I_CAL_DTEND_PROPERTY) property=i_cal_component_get_first_property(comp,I_CAL_DTSTART_PROPERTY);
  g_autoptr(ICalParameter) id=property ? i_cal_property_get_first_parameter(property,I_CAL_TZID_PARAMETER):NULL;
  /* The property retains TZID; local fields do not retain a borrowed zone. */
  if(!i_cal_time_is_utc(time) && (date || id || !original || !i_cal_time_is_utc(original))) i_cal_time_set_timezone(time,NULL);
  return time;
}
static void instance_id(Expansion *e,ICalComponent *comp,ICalComponent *master,ICalTime *start,gint64 slot) {
  cwc_component_remove_properties(comp,I_CAL_RECURRENCEID_PROPERTY);
  g_autofree gchar *zone=cwc_component_timezone(master);
  g_autoptr(ICalTime) rid=i_cal_time_is_date(start) ? i_cal_time_clone(start):g_strcmp0(zone,"floating") ?
    i_cal_time_new_from_timet_with_zone(slot,FALSE,i_cal_timezone_get_utc_timezone()):
    cwc_time_from_unix(slot,i_cal_time_is_date(start),zone_for(e,master,I_CAL_DTSTART_PROPERTY,start));
  i_cal_component_set_recurrenceid(comp,rid);
}
static gint date_delta(ICalTime *a, ICalTime *b) {
  GDate da, db;
  g_date_clear(&da, 1); g_date_clear(&db, 1);
  g_date_set_dmy(&da, i_cal_time_get_day(a), i_cal_time_get_month(a), i_cal_time_get_year(a));
  g_date_set_dmy(&db, i_cal_time_get_day(b), i_cal_time_get_month(b), i_cal_time_get_year(b));
  return (gint)g_date_get_julian(&db) - (gint)g_date_get_julian(&da);
}
static void put_time(ICalComponent *comp, ICalComponent *source, ICalPropertyKind kind, ICalTime *time) {
  g_autoptr(ICalProperty) old = i_cal_component_get_first_property(source, kind);
  g_autoptr(ICalProperty) property = old ? cwc_property_clone(old)
    : kind == I_CAL_DTSTART_PROPERTY ? i_cal_property_new_dtstart(time) : i_cal_property_new_dtend(time);
  if (kind == I_CAL_DTSTART_PROPERTY) i_cal_property_set_dtstart(property, time);
  else i_cal_property_set_dtend(property, time);
  if (i_cal_time_is_date(time) || i_cal_time_is_utc(time)) i_cal_property_remove_parameter_by_kind(property, I_CAL_TZID_PARAMETER);
  else if (!old) {
    g_autoptr(ICalProperty) start = i_cal_component_get_first_property(source, I_CAL_DTSTART_PROPERTY);
    g_autoptr(ICalParameter) zone = start ? i_cal_property_get_first_parameter(start, I_CAL_TZID_PARAMETER) : NULL;
    if (zone) i_cal_property_add_parameter(property, zone);
  }
  cwc_component_remove_properties(comp, kind); i_cal_component_add_property(comp, property);
}
static gboolean generated(ICalComponent *master, ICalTime *start, ICalTime *end, gpointer data,
                           GCancellable *cancel G_GNUC_UNUSED, GError **error G_GNUC_UNUSED) {
  Expansion *e = data;
  if(!e->client && (e->periods ? e->periods->len:e->events->len)>=100000) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NO_SPACE,_("The availability recurrence produces too many instances."));return FALSE;}
  gint64 slot = as_unix(e, master, I_CAL_DTSTART_PROPERTY, start);
  /* DATE recurrence identity follows civil fields even where a zone skips
   * an entire day and two dates map to the same instant. */
  gint64 identity=e->date_start ? i_cal_time_as_timet_with_zone(start,i_cal_timezone_get_utc_timezone()):slot;
  Detached *range = NULL;
  for (guint i = 0; i < e->detached->len; i++) {
    Detached *d = e->detached->pdata[i];
    if (!d->range_future && !d->range_prior && d->rid == identity) return TRUE;
    if ((d->range_future && identity >= d->rid) || (d->range_prior && identity <= d->rid)) {
      if (!range || llabs(identity - d->rid) < llabs(identity - range->rid)) range = d;
    }
  }
  g_autoptr(ICalComponent) comp = e->periods ? NULL:cwc_component_clone(range ? range->component : master);
  gint64 from = slot, to = as_unix(e, master, I_CAL_DTEND_PROPERTY, end);
  if(!e->date_start) {
    if(e->duration) {if(!cwc_recurrence_duration_end(slot,e->duration_zone,e->duration,&to)) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The recurrence duration is outside the supported date range."));return FALSE;}}
    else if(e->exact_end) to=slot+e->exact_duration;
  }
  gint64 *period_end=e->period_ends ? g_hash_table_lookup(e->period_ends,&slot):NULL;if(period_end) to=*period_end;
  if (range) {
    g_autoptr(ICalTime) date_from=NULL,date_to=NULL;
    g_autoptr(ICalTime) ds = i_cal_component_get_dtstart(range->component);
    if (i_cal_time_is_date(start) && i_cal_time_is_date(ds)) {
      g_autoptr(ICalTime) rid = i_cal_component_get_recurrenceid(range->component), de = i_cal_component_get_dtend(range->component);
      g_autoptr(ICalTime) shifted = i_cal_time_clone(start);
      i_cal_time_adjust(shifted, date_delta(rid, ds), 0, 0, 0);
      date_from=i_cal_time_clone(shifted);
      from = as_unix(e, range->component, I_CAL_DTSTART_PROPERTY, shifted);
      i_cal_time_adjust(shifted, de && !i_cal_time_is_null_time(de) ? date_delta(ds, de) : 1, 0, 0, 0);
      date_to=i_cal_time_clone(shifted);
      to = as_unix(e, range->component, I_CAL_DTEND_PROPERTY, shifted);
    } else {
      from = slot + range->start - range->rid; to = from + range->end - range->start;
      g_autoptr(ICalProperty) duration=i_cal_component_get_first_property(range->component,I_CAL_DURATION_PROPERTY);
      if(duration) {ICalDuration *span=i_cal_property_get_duration(duration);gboolean valid=cwc_recurrence_duration_end(from,zone_for(e,range->component,I_CAL_DTSTART_PROPERTY,ds),span,&to);g_clear_object(&span);if(!valid) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The recurrence duration is outside the supported date range."));return FALSE;}}
    }
    if(comp) {
    g_autoptr(ICalTime) new_start = date_from ? i_cal_time_clone(date_from):time_at(e, range->component, I_CAL_DTSTART_PROPERTY, from, i_cal_time_is_date(ds));
    g_autoptr(ICalTime) new_end = date_to ? i_cal_time_clone(date_to):time_at(e, range->component, I_CAL_DTEND_PROPERTY, to, i_cal_time_is_date(ds));
    cwc_component_remove_properties(comp, I_CAL_DURATION_PROPERTY);
    put_time(comp, range->component, I_CAL_DTSTART_PROPERTY, new_start);
    put_time(comp, range->component, I_CAL_DTEND_PROPERTY, new_end);
    }
  } else if(comp) {
    /* DATE fields retain their civil identity across skipped days. Timed
     * values retain the source representation, including floating values. */
    g_autoptr(ICalTime) begin=e->date_start ? i_cal_time_clone(start):time_at(e,e->master,I_CAL_DTSTART_PROPERTY,from,FALSE);
    put_time(comp,e->master,I_CAL_DTSTART_PROPERTY,begin);
    if (e->exact_end || period_end) {g_autoptr(ICalTime) finish=e->date_start && !period_end ? i_cal_time_clone(end):time_at(e,e->master,I_CAL_DTEND_PROPERTY,to,e->date_start);if(period_end) cwc_component_remove_properties(comp,I_CAL_DURATION_PROPERTY);put_time(comp,e->master,I_CAL_DTEND_PROPERTY,finish);}
    else if(e->duration) {g_autoptr(ICalProperty) original=i_cal_component_get_first_property(e->master,I_CAL_DURATION_PROPERTY),copy=cwc_property_clone(original);cwc_component_remove_properties(comp,I_CAL_DTEND_PROPERTY);cwc_component_remove_properties(comp,I_CAL_DURATION_PROPERTY);i_cal_component_add_property(comp,copy);}
  }
  if (comp && e_cal_util_component_has_recurrences(master)) instance_id(e,comp,master,start,slot);
  append(e, comp, from, to); return TRUE;
}
static gboolean validate_expansion(Expansion *e,ICalComponent *comp,GError **error) {
  if(!e->zones || i_cal_component_isa(comp)!=I_CAL_VEVENT_COMPONENT) return cwc_component_validate(comp,error);
  g_autoptr(ICalTime) start=i_cal_component_get_dtstart(comp),end=i_cal_component_get_dtend(comp);
  if(!start || i_cal_time_is_null_time(start) || !i_cal_time_is_valid_time(start) || i_cal_time_is_date(start) || (end && !i_cal_time_is_null_time(end) && (!i_cal_time_is_valid_time(end) || i_cal_time_is_date(end)))) return cwc_component_validate(comp,error);
  g_autoptr(ICalComponent) normalized=cwc_component_clone(comp);g_autoptr(ICalTime) utc_start=i_cal_time_new_from_timet_with_zone(as_unix(e,comp,I_CAL_DTSTART_PROPERTY,start),FALSE,i_cal_timezone_get_utc_timezone());
  cwc_component_remove_properties(normalized,I_CAL_DTSTART_PROPERTY);i_cal_component_set_dtstart(normalized,utc_start);
  if(i_cal_component_count_properties(comp,I_CAL_DTEND_PROPERTY) && end) {g_autoptr(ICalTime) utc_end=i_cal_time_new_from_timet_with_zone(as_unix(e,comp,I_CAL_DTEND_PROPERTY,end),FALSE,i_cal_timezone_get_utc_timezone());cwc_component_remove_properties(normalized,I_CAL_DTEND_PROPERTY);i_cal_component_set_dtend(normalized,utc_end);}
  return cwc_component_validate(normalized,error);
}
static gboolean expand(ECalClient *client,GHashTable *zones,const GPtrArray *objects,gint64 from,gint64 to,
                                GPtrArray *events,GArray *periods,GCancellable *cancel,GError **error) {
  g_autoptr(GPtrArray) detached = g_ptr_array_new_with_free_func(g_free);
  g_autoptr(GHashTable) ends=g_hash_table_new_full(g_int64_hash,g_int64_equal,g_free,g_free);
  Expansion e = {.client=client,.zones=zones,.period_ends=ends,.zone=client ? e_cal_client_get_default_timezone(client):i_cal_timezone_get_utc_timezone(), .events=events,.periods=periods,
    .detached=detached, .from=from, .to=to};
  gint64 max_forward = 0, min_backward = 0, duration_extension = 0;
  gboolean date_range = FALSE;
  for (guint i = 0; i < objects->len; i++) {
    ICalComponent *comp = objects->pdata[i];
    if (!validate_expansion(&e,comp,error)) return FALSE;
    if (!e_cal_util_component_is_instance(comp)) { e.master = comp; continue; }
    Detached *d = g_new0(Detached, 1); d->component = comp;
    g_autoptr(ICalTime) rid = i_cal_component_get_recurrenceid(comp);
    d->rid = i_cal_time_is_date(rid) ? i_cal_time_as_timet_with_zone(rid,i_cal_timezone_get_utc_timezone()):as_unix(&e, comp, I_CAL_RECURRENCEID_PROPERTY, rid);
    component_times(&e, comp, &d->start, &d->end);
    g_autoptr(ICalProperty) prop = i_cal_component_get_first_property(comp, I_CAL_RECURRENCEID_PROPERTY);
    g_autoptr(ICalParameter) range = i_cal_property_get_first_parameter(prop, I_CAL_RANGE_PARAMETER);
    if (range) {
      d->range_future = i_cal_parameter_get_range(range) == I_CAL_RANGE_THISANDFUTURE;
      d->range_prior = i_cal_parameter_get_range(range) == I_CAL_RANGE_THISANDPRIOR;
    }
    if (d->range_future || d->range_prior) {
      date_range |= i_cal_time_is_date(rid);
      g_autoptr(ICalTime) moved=i_cal_component_get_dtstart(comp);
      gint64 displacement=i_cal_time_is_date(rid) ? (gint64)date_delta(rid,moved)*86400:d->start-d->rid;
      max_forward = MAX(max_forward, displacement); min_backward = MIN(min_backward, displacement);
      duration_extension = MAX(duration_extension, d->end - d->start);
    }
    g_ptr_array_add(detached, d);
  }
  if (e.master) {
    if(!period_ends(&e,error)) return FALSE;
    g_autoptr(ICalTime) original_start=i_cal_component_get_dtstart(e.master);e.date_start=i_cal_time_is_date(original_start);e.exact_end=i_cal_component_count_properties(e.master,I_CAL_DTEND_PROPERTY)>0;
    gint64 first,last;component_times(&e,e.master,&first,&last);e.exact_duration=last-first;e.duration_zone=zone_for(&e,e.master,I_CAL_DTSTART_PROPERTY,original_start);
    g_autoptr(ICalProperty) duration=i_cal_component_get_first_property(e.master,I_CAL_DURATION_PROPERTY);g_autoptr(GObject) span=duration ? G_OBJECT(i_cal_property_get_duration(duration)):NULL;e.duration=(ICalDuration *)span;
    g_autoptr(ICalComponent) template=cwc_component_clone(e.master);
    /* Expand enough original slots to include shifted ranges and longer occurrences. */
    gint64 margin = date_range ? 2*86400 : 0;
    g_autoptr(ICalTime) start = i_cal_time_new_from_timet_with_zone(from - max_forward - duration_extension - margin, FALSE, i_cal_timezone_get_utc_timezone());
    g_autoptr(ICalTime) end = i_cal_time_new_from_timet_with_zone(to - min_backward + margin, FALSE, i_cal_timezone_get_utc_timezone());
    if (!e_cal_recur_generate_instances_sync(template, start, end, generated, &e, lookup_zone,
        &e, e.zone, cancel, error)) return FALSE;
  }
  for (guint i = 0; i < detached->len; i++) {
    if(!client && (periods ? periods->len:events->len)>=100000) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NO_SPACE,_("The availability recurrence produces too many instances."));return FALSE;}
    Detached *d = detached->pdata[i];
    if ((!d->range_future && !d->range_prior) || !e.master) append(&e, d->component, d->start, d->end);
  }
  return TRUE;
}
gboolean cwc_recurrence_expand_with_zones(ECalClient *client,GHashTable *zones,const GPtrArray *objects,gint64 from,gint64 to,GPtrArray *events,GCancellable *cancel,GError **error) {
  return expand(client,zones,objects,from,to,events,NULL,cancel,error);
}
gboolean cwc_recurrence_periods_with_zones(GHashTable *zones,const GPtrArray *objects,gint64 from,gint64 to,GArray *periods,GCancellable *cancel,GError **error) {
  return expand(NULL,zones,objects,from,to,NULL,periods,cancel,error);
}
gboolean cwc_recurrence_expand(ECalClient *client,const GPtrArray *objects,gint64 from,gint64 to,GPtrArray *events,GCancellable *cancel,GError **error) {
  return cwc_recurrence_expand_with_zones(client,NULL,objects,from,to,events,cancel,error);
}
ICalComponent *cwc_recurrence_find(ECalClient *client, const GPtrArray *family, ICalComponent *identity, GCancellable *cancel, GError **error) {
  Expansion e = {.client = client, .zone = e_cal_client_get_default_timezone(client)};
  g_autoptr(ICalTime) rid = i_cal_component_get_recurrenceid(identity);
  if (!rid || i_cal_time_is_null_time(rid)) return NULL;
  gint64 slot = as_unix(&e, identity, I_CAL_RECURRENCEID_PROPERTY, rid), margin = 2*86400;
  for (guint i = 0; i < family->len; i++) {
    ICalComponent *comp = family->pdata[i]; g_autoptr(ICalTime) other = i_cal_component_get_recurrenceid(comp);
    if (!other || i_cal_time_is_null_time(other)) continue;
    gint64 start, end; component_times(&e, comp, &start, &end);
    margin = MAX(margin, llabs(start - as_unix(&e, comp, I_CAL_RECURRENCEID_PROPERTY, other)) + 2*86400);
  }
  g_autoptr(GPtrArray) events = g_ptr_array_new_with_free_func((GDestroyNotify)cwc_event_free);
  if (!cwc_recurrence_expand(client, family, slot - margin, slot + margin, events, cancel, error)) return NULL;
  for (guint i = 0; i < events->len; i++) {
    CwcEvent *event = events->pdata[i]; g_autoptr(ICalTime) current = i_cal_component_get_recurrenceid(event->component);
    if (current && !i_cal_time_is_null_time(current) && i_cal_time_is_date(current) == i_cal_time_is_date(rid) &&
        as_unix(&e, event->component, I_CAL_RECURRENCEID_PROPERTY, current) == slot) return cwc_component_clone(event->component);
  }
  return NULL;
}

typedef struct {Expansion expansion;const GPtrArray *family;gint64 cut;ICalComponent *identity;gboolean stopped;} NextSlot;
static gboolean next_slot(ICalComponent *master,ICalTime *start,ICalTime *end G_GNUC_UNUSED,gpointer data,GCancellable *cancel G_GNUC_UNUSED,GError **error G_GNUC_UNUSED) {
  NextSlot *next=data;gint64 at=as_unix(&next->expansion,master,I_CAL_DTSTART_PROPERTY,start);
  if(at<=next->cut) return TRUE;
  gboolean explicit=FALSE;
  for(guint i=0;i<next->family->len;i++) {
    ICalComponent *comp=next->family->pdata[i];if(!e_cal_util_component_is_instance(comp)) continue;
    g_autoptr(ICalTime) rid=i_cal_component_get_recurrenceid(comp);
    if(as_unix(&next->expansion,comp,I_CAL_RECURRENCEID_PROPERTY,rid)!=at) continue;
    g_autoptr(ICalProperty) id=i_cal_component_get_first_property(comp,I_CAL_RECURRENCEID_PROPERTY);g_autoptr(ICalParameter) range=i_cal_property_get_first_parameter(id,I_CAL_RANGE_PARAMETER);
    if(range && i_cal_parameter_get_range(range)==I_CAL_RANGE_THISANDFUTURE) {next->stopped=TRUE;return FALSE;}
    explicit=TRUE;
  }
  if(explicit) return TRUE;
  next->identity=cwc_component_clone(master);instance_id(&next->expansion,next->identity,master,start,at);next->stopped=TRUE;return FALSE;
}
gboolean cwc_recurrence_preserve_range(ECalClient *client,GPtrArray *objects,ICalComponent *identity,GCancellable *cancel,GError **error) {
  if(!e_cal_util_component_is_instance(identity)) return TRUE;
  Expansion e={.client=client,.zone=e_cal_client_get_default_timezone(client)};
  g_autoptr(ICalTime) selected=i_cal_component_get_recurrenceid(identity);gint64 cut=as_unix(&e,identity,I_CAL_RECURRENCEID_PROPERTY,selected);
  g_autoptr(GPtrArray) family=g_ptr_array_new();ICalComponent *root=NULL,*boundary=NULL;
  const gchar *uid=i_cal_component_get_uid(identity);
  for(guint i=0;i<objects->len;i++) {
    ICalComponent *comp=objects->pdata[i];if(g_strcmp0(uid,i_cal_component_get_uid(comp))) continue;g_ptr_array_add(family,comp);
    if(!e_cal_util_component_is_instance(comp)) {root=comp;continue;}
    g_autoptr(ICalTime) rid=i_cal_component_get_recurrenceid(comp);g_autoptr(ICalProperty) id=i_cal_component_get_first_property(comp,I_CAL_RECURRENCEID_PROPERTY);g_autoptr(ICalParameter) range=i_cal_property_get_first_parameter(id,I_CAL_RANGE_PARAMETER);
    if(range && i_cal_parameter_get_range(range)==I_CAL_RANGE_THISANDFUTURE && as_unix(&e,comp,I_CAL_RECURRENCEID_PROPERTY,rid)==cut) boundary=comp;
  }
  if(!boundary) return TRUE;
  g_autoptr(ICalComponent) continuation=NULL;
  if(root) {
    NextSlot next={.expansion=e,.family=family,.cut=cut};
    g_autoptr(ICalTime) from=i_cal_time_new_from_timet_with_zone(cut,FALSE,i_cal_timezone_get_utc_timezone()),to=i_cal_time_new_from_string("99991231T235959Z");
    gboolean generated=e_cal_recur_generate_instances_sync(root,from,to,next_slot,&next,lookup_zone,&next.expansion,e.zone,cancel,error);
    g_autoptr(ICalComponent) candidate=next.identity;
    if((error && *error) || (!generated && !next.stopped)) return FALSE;
    if(candidate) {
      continuation=cwc_recurrence_find(client,family,candidate,cancel,error);if(!continuation) return FALSE;
      g_autoptr(ICalProperty) rid=i_cal_component_get_first_property(continuation,I_CAL_RECURRENCEID_PROPERTY);i_cal_property_remove_parameter_by_kind(rid,I_CAL_RANGE_PARAMETER);g_autoptr(ICalParameter) range=i_cal_parameter_new_range(I_CAL_RANGE_THISANDFUTURE);i_cal_property_add_parameter(rid,range);
      const ICalPropertyKind kinds[]={I_CAL_RRULE_PROPERTY,I_CAL_RDATE_PROPERTY,I_CAL_EXRULE_PROPERTY,I_CAL_EXDATE_PROPERTY};for(guint k=0;k<G_N_ELEMENTS(kinds);k++) cwc_component_remove_properties(continuation,kinds[k]);
    }
  }
  for(guint i=objects->len;i>0;i--) if(objects->pdata[i-1]==boundary) g_ptr_array_remove_index(objects,i-1);
  if(continuation) g_ptr_array_add(objects,g_steal_pointer(&continuation));
  return TRUE;
}
