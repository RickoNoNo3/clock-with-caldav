/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "calendar/availability.h"
#include "calendar/recurrence.h"
#include <glib/gi18n-lib.h>
#include <stdio.h>
#if !HAVE_AUTOPTR_ICALVALUE
G_DEFINE_AUTOPTR_CLEANUP_FUNC(ICalValue,g_object_unref)
#endif
#if !HAVE_AUTOPTR_ICALDURATION
G_DEFINE_AUTOPTR_CLEANUP_FUNC(ICalDuration,g_object_unref)
#endif
static gboolean invalid(GError **error) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("Use valid VAVAILABILITY profiles with unique identifiers, UTC or zoned date-times, and valid AVAILABLE recurrence families."));return FALSE;}
static GHashTable *zones_for(ICalComponent *calendar) {
  GHashTable *zones=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,g_object_unref);
  ICalComponent *part=i_cal_component_get_first_component(calendar,I_CAL_VTIMEZONE_COMPONENT);
  while(part) {
    g_autoptr(ICalProperty) id=i_cal_component_get_first_property(part,I_CAL_TZID_PROPERTY);
    if(id && (i_cal_component_count_components(part,I_CAL_XSTANDARD_COMPONENT) || i_cal_component_count_components(part,I_CAL_XDAYLIGHT_COMPONENT))) {g_autoptr(ICalComponent) definition=cwc_component_clone(part);ICalTimezone *zone=i_cal_timezone_new();if(i_cal_timezone_set_component(zone,definition)) g_hash_table_replace(zones,g_strdup(i_cal_property_get_tzid(id)),zone);else g_object_unref(zone);}
    g_object_unref(part);part=i_cal_component_get_next_component(calendar,I_CAL_VTIMEZONE_COMPONENT);
  }return zones;
}
static gboolean date_time(ICalProperty *property,GHashTable *zones,gboolean references,gint64 *epoch,ICalTimezone **resolved) {
  g_autoptr(ICalValue) value=i_cal_property_get_value(property);if(!value || i_cal_value_isa(value)!=I_CAL_DATETIME_VALUE) return FALSE;
  g_autoptr(ICalTime) time=i_cal_value_get_datetime(value);if(!time || i_cal_time_is_null_time(time) || !i_cal_time_is_valid_time(time) || i_cal_time_is_date(time)) return FALSE;
  g_autoptr(ICalParameter) id=i_cal_property_get_first_parameter(property,I_CAL_TZID_PARAMETER);
  ICalTimezone *zone=i_cal_time_is_utc(time) ? i_cal_timezone_get_utc_timezone():id ? g_hash_table_lookup(zones,i_cal_parameter_get_tzid(id)):NULL;
  if(!zone && id && references) {zone=i_cal_timezone_get_builtin_timezone(i_cal_parameter_get_tzid(id));if(!zone) zone=i_cal_timezone_get_builtin_timezone_from_tzid(i_cal_parameter_get_tzid(id));}
  if(!zone || (i_cal_time_is_utc(time) && id)) return FALSE;
  if(resolved) *resolved=zone;
  *epoch=cwc_time_as_unix(time,zone);return TRUE;
}
static gboolean range(ICalComponent *comp,GHashTable *zones,gboolean references,gint64 *from,gint64 *to,gboolean required) {
  g_autoptr(ICalProperty) start=i_cal_component_get_first_property(comp,I_CAL_DTSTART_PROPERTY),end=i_cal_component_get_first_property(comp,I_CAL_DTEND_PROPERTY),duration=i_cal_component_get_first_property(comp,I_CAL_DURATION_PROPERTY);
  if((required && !start) || (end && duration) || (duration && !start)) return FALSE;
  ICalTimezone *zone=NULL;
  if(start && !date_time(start,zones,references,from,&zone)) return FALSE;
  if(end && !date_time(end,zones,references,to,NULL)) return FALSE;
  if(duration) {g_autoptr(ICalDuration) span=i_cal_property_get_duration(duration);if(!cwc_recurrence_duration_end(*from,zone,span,to)) return FALSE;}
  else if(required && !end) *to=*from;
  return !start || !end || *to>=*from;
}
static gboolean once(ICalComponent *comp,const ICalPropertyKind *kinds,guint count) {for(guint i=0;i<count;i++) if(i_cal_component_count_properties(comp,kinds[i])>1) return FALSE;return TRUE;}
static gboolean stamp_uid(ICalComponent *comp) {
  const gchar *uid=i_cal_component_get_uid(comp);g_autoptr(ICalTime) stamp=i_cal_component_get_dtstamp(comp);
  return uid && *uid && i_cal_component_count_properties(comp,I_CAL_UID_PROPERTY)==1 && i_cal_component_count_properties(comp,I_CAL_DTSTAMP_PROPERTY)==1 && stamp && i_cal_time_is_valid_time(stamp) && !i_cal_time_is_null_time(stamp) && !i_cal_time_is_date(stamp) && i_cal_time_is_utc(stamp);
}
gboolean cwc_availability_validate(ICalComponent *calendar,CwcAvailabilityFlags flags,GError **error) {
  if(!calendar || i_cal_component_isa(calendar)!=I_CAL_VCALENDAR_COMPONENT || i_cal_component_count_errors(calendar)) return invalid(error);
  gboolean references=flags & CWC_AVAILABILITY_ZONE_REFERENCES;
  g_autoptr(ICalProperty) version=i_cal_component_get_first_property(calendar,I_CAL_VERSION_PROPERTY),product=i_cal_component_get_first_property(calendar,I_CAL_PRODID_PROPERTY);
  if(!version || !product || g_strcmp0(i_cal_property_get_version(version),"2.0") || (!i_cal_property_get_prodid(product) || !*i_cal_property_get_prodid(product)) || i_cal_component_count_properties(calendar,I_CAL_VERSION_PROPERTY)!=1 || i_cal_component_count_properties(calendar,I_CAL_PRODID_PROPERTY)!=1 || ((flags & CWC_AVAILABILITY_SINGLE) && i_cal_component_count_properties(calendar,I_CAL_METHOD_PROPERTY))) return invalid(error);
  g_autoptr(GHashTable) zone_ids=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
  g_autoptr(GHashTable) zones=zones_for(calendar),uids=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
  const ICalPropertyKind common[]={I_CAL_DTSTART_PROPERTY,I_CAL_DTEND_PROPERTY,I_CAL_DURATION_PROPERTY,I_CAL_CREATED_PROPERTY,I_CAL_LASTMODIFIED_PROPERTY,I_CAL_SUMMARY_PROPERTY,I_CAL_DESCRIPTION_PROPERTY,I_CAL_LOCATION_PROPERTY};
  guint count=0;ICalComponent *profile=i_cal_component_get_first_component(calendar,I_CAL_ANY_COMPONENT);gboolean valid=TRUE;
  while(profile && valid) {
    ICalComponentKind kind=i_cal_component_isa(profile);
    if(kind==I_CAL_VTIMEZONE_COMPONENT) {g_autoptr(ICalProperty) id=i_cal_component_get_first_property(profile,I_CAL_TZID_PROPERTY);valid=id && i_cal_component_count_properties(profile,I_CAL_TZID_PROPERTY)==1 && !g_hash_table_contains(zone_ids,i_cal_property_get_tzid(id)) && g_hash_table_contains(zones,i_cal_property_get_tzid(id));if(valid) g_hash_table_add(zone_ids,g_strdup(i_cal_property_get_tzid(id)));}
    else if(kind!=I_CAL_VAVAILABILITY_COMPONENT) valid=FALSE;
    else {
      const gchar *uid=i_cal_component_get_uid(profile);gint64 from=G_MININT64,to=G_MAXINT64;
      valid=stamp_uid(profile) && once(profile,common,G_N_ELEMENTS(common)) && !g_hash_table_contains(uids,uid) && range(profile,zones,references,&from,&to,FALSE);
      const ICalPropertyKind singular[]={I_CAL_BUSYTYPE_PROPERTY,I_CAL_PRIORITY_PROPERTY,I_CAL_CLASS_PROPERTY,I_CAL_ORGANIZER_PROPERTY,I_CAL_SEQUENCE_PROPERTY,I_CAL_URL_PROPERTY};
      const ICalPropertyKind forbidden[]={I_CAL_RECURRENCEID_PROPERTY,I_CAL_RRULE_PROPERTY,I_CAL_RDATE_PROPERTY,I_CAL_EXDATE_PROPERTY,I_CAL_STATUS_PROPERTY};
      valid=valid && once(profile,singular,G_N_ELEMENTS(singular));for(guint i=0;i<G_N_ELEMENTS(forbidden);i++) valid&=i_cal_component_count_properties(profile,forbidden[i])==0;
      g_autoptr(ICalProperty) priority=i_cal_component_get_first_property(profile,I_CAL_PRIORITY_PROPERTY),busy=i_cal_component_get_first_property(profile,I_CAL_BUSYTYPE_PROPERTY);
      if(priority) valid&=i_cal_property_get_priority(priority)>=0 && i_cal_property_get_priority(priority)<=9;
      if(busy) {g_autofree gchar *text=i_cal_property_get_value_as_string(busy);valid&=text && *text && g_ascii_strcasecmp(text,"FREE");for(const gchar *c=text;c && *c;c++) valid&=g_ascii_isalnum(*c) || *c=='-';}
      if(valid) {g_hash_table_add(uids,g_strdup(uid));count++;}
      g_autoptr(GHashTable) families=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
      ICalComponent *available=valid ? i_cal_component_get_first_component(profile,I_CAL_ANY_COMPONENT):NULL;
      while(available && valid) {
        gint64 a=0,b=G_MAXINT64;g_autofree gchar *rid=cwc_component_rid(available);
        const gchar *id=i_cal_component_get_uid(available);g_autofree gchar *key=id ? g_strdup_printf("%zu:%s%s",strlen(id),id,rid ?: ""):NULL;
        const ICalPropertyKind one[]={I_CAL_RRULE_PROPERTY,I_CAL_RECURRENCEID_PROPERTY};
        valid=i_cal_component_isa(available)==I_CAL_XAVAILABLE_COMPONENT && stamp_uid(available) && once(available,common,G_N_ELEMENTS(common)) && once(available,one,G_N_ELEMENTS(one)) && !i_cal_component_count_components(available,I_CAL_ANY_COMPONENT) && range(available,zones,references,&a,&b,TRUE) && key && !g_hash_table_contains(families,key);
        if(valid && rid) {g_autoptr(ICalProperty) property=i_cal_component_get_first_property(available,I_CAL_RECURRENCEID_PROPERTY);gint64 ignored=0;valid=date_time(property,zones,references,&ignored,NULL);}
        if(valid) g_hash_table_add(families,g_strdup(key));
        g_object_unref(available);available=valid ? i_cal_component_get_next_component(profile,I_CAL_ANY_COMPONENT):NULL;
      }g_clear_object(&available);
    }
    g_object_unref(profile);profile=valid ? i_cal_component_get_next_component(calendar,I_CAL_ANY_COMPONENT):NULL;
  }g_clear_object(&profile);if(!valid || !count || ((flags & CWC_AVAILABILITY_SINGLE) && count!=1)) return invalid(error);return TRUE;
}
static void time_property(ICalComponent *comp,ICalPropertyKind kind,const gchar *date,guint minute,const gchar *zone) {
  guint y,m,d;sscanf(date,"%u-%u-%u",&y,&m,&d);g_autofree gchar *wire=g_strdup_printf("%04u%02u%02uT%02u%02u00%s",y,m,d,minute/60,minute%60,!g_strcmp0(zone,"UTC") ? "Z":"");g_autoptr(ICalTime) value=i_cal_time_new_from_string(wire);
  g_autoptr(ICalProperty) property=kind==I_CAL_DTSTART_PROPERTY ? i_cal_property_new_dtstart(value):i_cal_property_new_dtend(value);
  if(g_strcmp0(zone,"UTC")) {g_autoptr(ICalParameter) id=i_cal_parameter_new_tzid(zone);i_cal_property_add_parameter(property,id);}i_cal_component_add_property(comp,property);
}
ICalComponent *cwc_availability_weekly(const gchar *zone,const gchar *date,guint days,guint start,guint end,GError **error) {
  guint y=0,m=0,d=0;gchar extra=0;ICalTimezone *tz=zone && !g_strcmp0(zone,"UTC") ? i_cal_timezone_get_utc_timezone():zone ? i_cal_timezone_get_builtin_timezone(zone):NULL;
  if(!tz || !date || strlen(date)!=10 || sscanf(date,"%4u-%2u-%2u%c",&y,&m,&d,&extra)!=3 || !g_date_valid_dmy(d,m,y) || !days || days>127 || start>=end || start>=1440 || end-start>1440) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Choose a valid time zone, start date, weekdays, and a start time before the end time."));return NULL;}
  if(tz==i_cal_timezone_get_utc_timezone()) zone="UTC";
  g_autoptr(ICalComponent) calendar=i_cal_component_new_vcalendar(),profile=i_cal_component_new(I_CAL_VAVAILABILITY_COMPONENT),available=i_cal_component_new(I_CAL_XAVAILABLE_COMPONENT);
  g_autoptr(ICalProperty) version=i_cal_property_new_version("2.0"),product=i_cal_property_new_prodid("-//Clock with CalDAV//EN");i_cal_component_add_property(calendar,version);i_cal_component_add_property(calendar,product);
  if(g_strcmp0(zone,"UTC")) {g_autoptr(ICalComponent) original=i_cal_timezone_get_component(tz),definition=cwc_component_clone(original);g_autoptr(ICalProperty) id=i_cal_component_get_first_property(definition,I_CAL_TZID_PROPERTY);i_cal_property_set_tzid(id,zone);i_cal_component_add_component(calendar,definition);}
  g_autoptr(ICalTime) now=i_cal_time_new_current_with_zone(i_cal_timezone_get_utc_timezone());g_autofree gchar *uid=g_uuid_string_random(),*child=g_uuid_string_random();i_cal_component_set_uid(profile,uid);i_cal_component_set_uid(available,child);i_cal_component_set_dtstamp(profile,now);i_cal_component_set_dtstamp(available,now);
  time_property(profile,I_CAL_DTSTART_PROPERTY,date,0,zone);GDate day;g_date_clear(&day,1);g_date_set_dmy(&day,d,m,y);while(!(days & (1u<<(g_date_get_weekday(&day)-1)))) g_date_add_days(&day,1);
  g_autofree gchar *first=g_strdup_printf("%04u-%02u-%02u",g_date_get_year(&day),g_date_get_month(&day),g_date_get_day(&day));time_property(available,I_CAL_DTSTART_PROPERTY,first,start,zone);if(end>=1440) g_date_add_days(&day,1);g_autofree gchar *finish=g_strdup_printf("%04u-%02u-%02u",g_date_get_year(&day),g_date_get_month(&day),g_date_get_day(&day));time_property(available,I_CAL_DTEND_PROPERTY,finish,end%1440,zone);
  const gchar *names[]={"MO","TU","WE","TH","FR","SA","SU"};g_autoptr(GString) rule=g_string_new("RRULE:FREQ=WEEKLY;BYDAY=");for(guint i=0;i<7;i++) if(days & (1u<<i)) {if(rule->str[rule->len-1]!='=') g_string_append_c(rule,',');g_string_append(rule,names[i]);}
  g_autoptr(ICalProperty) recur=i_cal_property_new_from_string(rule->str);i_cal_component_add_property(available,recur);i_cal_component_add_component(profile,available);i_cal_component_add_component(calendar,profile);
  if(!cwc_availability_validate(calendar,CWC_AVAILABILITY_SINGLE,error)) return NULL;
  return g_steal_pointer(&calendar);
}
typedef struct {ICalComponent *component;GHashTable *zones;} Profile;
static void profile_free(gpointer data) {Profile *p=data;g_object_unref(p->component);g_hash_table_unref(p->zones);g_free(p);}
typedef struct {gint64 start,end;guint priority;CwcBusyKind busy;GArray *events,*free;guint cursor;} Layer;
static void layer_free(gpointer data) {Layer *l=data;g_array_unref(l->events);g_array_unref(l->free);g_free(l);}
static gint time_order(gconstpointer a,gconstpointer b) {gint64 x=*(const gint64 *)a,y=*(const gint64 *)b;return x<y ? -1:x>y;}
static gint period_order(gconstpointer a,gconstpointer b) {return time_order(&((const CwcBusyPeriod *)a)->start,&((const CwcBusyPeriod *)b)->start);}
static gint severity(CwcBusyKind kind) {return kind==CWC_BUSY_BUSY || kind==CWC_BUSY_OTHER ? 3:kind==CWC_BUSY_UNAVAILABLE ? 2:kind==CWC_BUSY_TENTATIVE ? 1:0;}
static GArray *uncovered(Layer *layer,const GPtrArray *profiles) {
  g_autoptr(GArray) covered=g_array_new(FALSE,FALSE,sizeof(CwcRecurrencePeriod));GArray *holes=g_array_new(FALSE,FALSE,sizeof(CwcRecurrencePeriod));
  if(layer->start>=layer->end) return holes;
  for(guint i=0;i<profiles->len;i++) {Profile *entry=profiles->pdata[i];ICalComponent *profile=entry->component;g_autoptr(ICalProperty) priority=i_cal_component_get_first_property(profile,I_CAL_PRIORITY_PROPERTY);gint rank=priority ? i_cal_property_get_priority(priority):0;if((guint)(rank ?: 10)>=layer->priority) continue;
    gint64 from=layer->start,to=layer->end;range(profile,entry->zones,TRUE,&from,&to,FALSE);CwcRecurrencePeriod period={MAX(from,layer->start),MIN(to,layer->end)};if(period.start<period.end) g_array_append_val(covered,period);
  }
  g_array_sort(covered,time_order);gint64 cursor=layer->start;
  for(guint i=0;i<covered->len;i++) {CwcRecurrencePeriod period=g_array_index(covered,CwcRecurrencePeriod,i);if(period.start>cursor) {CwcRecurrencePeriod gap={cursor,period.start};g_array_append_val(holes,gap);}cursor=MAX(cursor,period.end);}
  if(cursor<layer->end) {CwcRecurrencePeriod gap={cursor,layer->end};g_array_append_val(holes,gap);}return holes;
}
GArray *cwc_availability_periods_many(const GPtrArray *calendars,gint64 from,gint64 to,GCancellable *cancel,GError **error) {
  if(from>=to || (guint64)to-(guint64)from>366*86400ULL) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Preview an availability range of at most one year."));return NULL;}
  if(!calendars || !calendars->len || calendars->len>256) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Select between 1 and 256 availability configurations"));return NULL;}
  g_autoptr(GPtrArray) layers=g_ptr_array_new_with_free_func(layer_free);g_autoptr(GArray) points=g_array_new(FALSE,FALSE,sizeof(gint64));g_array_append_val(points,from);g_array_append_val(points,to);
  g_autoptr(GPtrArray) profiles=g_ptr_array_new_with_free_func(profile_free);g_autoptr(GHashTable) uids=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
  for(guint i=0;i<calendars->len;i++) {
    if(g_cancellable_set_error_if_cancelled(cancel,error)) return NULL;
    ICalComponent *calendar=calendars->pdata[i];if(!cwc_availability_validate(calendar,CWC_AVAILABILITY_ZONE_REFERENCES,error)) return NULL;
    g_autoptr(GHashTable) zones=zones_for(calendar);ICalComponent *part=i_cal_component_get_first_component(calendar,I_CAL_VAVAILABILITY_COMPONENT);
    while(part) {
      const gchar *uid=i_cal_component_get_uid(part);
      if(g_hash_table_contains(uids,uid)) {g_object_unref(part);g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("Select one availability configuration for each UID"));return NULL;}
      g_hash_table_add(uids,g_strdup(uid));Profile *entry=g_new0(Profile,1);entry->component=part;entry->zones=g_hash_table_ref(zones);g_ptr_array_add(profiles,entry);part=i_cal_component_get_next_component(calendar,I_CAL_VAVAILABILITY_COMPONENT);
    }
  }
  if(profiles->len>256) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NO_SPACE,_("Preview at most 256 availability profiles at a time."));return NULL;}
  guint total=0;
  for(guint profile_index=0;profile_index<profiles->len;profile_index++) {Profile *entry=profiles->pdata[profile_index];ICalComponent *profile=entry->component;GHashTable *zones=entry->zones;
    if(cancel && g_cancellable_set_error_if_cancelled(cancel,error)) {return NULL;}
    Layer *l=g_new0(Layer,1);l->start=from;l->end=to;l->busy=CWC_BUSY_UNAVAILABLE;l->events=g_array_new(FALSE,FALSE,sizeof(CwcRecurrencePeriod));l->free=g_array_new(FALSE,FALSE,sizeof(CwcBusyPeriod));range(profile,zones,TRUE,&l->start,&l->end,FALSE);l->start=MAX(from,l->start);l->end=MIN(to,l->end);
    g_autoptr(ICalProperty) priority=i_cal_component_get_first_property(profile,I_CAL_PRIORITY_PROPERTY),busy=i_cal_component_get_first_property(profile,I_CAL_BUSYTYPE_PROPERTY);gint rank=priority ? i_cal_property_get_priority(priority):0;l->priority=rank ? rank:10;
    if(busy) {g_autofree gchar *name=i_cal_property_get_value_as_string(busy);l->busy=!g_ascii_strcasecmp(name,"BUSY-TENTATIVE") ? CWC_BUSY_TENTATIVE:!g_ascii_strcasecmp(name,"BUSY-UNAVAILABLE") ? CWC_BUSY_UNAVAILABLE:CWC_BUSY_BUSY;}
    g_ptr_array_add(layers,l);
    g_autoptr(GArray) holes=uncovered(l,profiles);
    if(l->start<l->end && holes->len) {
      g_array_append_val(points,l->start);g_array_append_val(points,l->end);g_autoptr(GHashTable) families=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,(GDestroyNotify)g_ptr_array_unref);
      ICalComponent *part=i_cal_component_get_first_component(profile,I_CAL_XAVAILABLE_COMPONENT);
      while(part) {const gchar *uid=i_cal_component_get_uid(part);GPtrArray *family=g_hash_table_lookup(families,uid);if(!family) {family=g_ptr_array_new_with_free_func(g_object_unref);g_hash_table_insert(families,g_strdup(uid),family);}ICalComponent *event=i_cal_component_new_vevent();ICalProperty *p=i_cal_component_get_first_property(part,I_CAL_ANY_PROPERTY);while(p) {g_autoptr(ICalProperty) copy=cwc_property_clone(p);i_cal_component_add_property(event,copy);g_object_unref(p);p=i_cal_component_get_next_property(part,I_CAL_ANY_PROPERTY);}g_ptr_array_add(family,event);g_object_unref(part);part=i_cal_component_get_next_component(profile,I_CAL_XAVAILABLE_COMPONENT);}
      GHashTableIter iter;gpointer family;g_hash_table_iter_init(&iter,families);while(g_hash_table_iter_next(&iter,NULL,&family)) for(guint h=0;h<holes->len;h++) {CwcRecurrencePeriod hole=g_array_index(holes,CwcRecurrencePeriod,h);if(!cwc_recurrence_periods_with_zones(zones,family,hole.start,hole.end,l->events,cancel,error)) return NULL;}
      total+=l->events->len;
      if(total>100000) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NO_SPACE,_("The availability recurrence produces too many instances."));return NULL;}
      for(guint i=0;i<l->events->len;i++) {CwcRecurrencePeriod event=g_array_index(l->events,CwcRecurrencePeriod,i);gint64 a=MAX(l->start,event.start),b=MIN(l->end,event.end);if(a<b) {g_array_append_val(points,a);g_array_append_val(points,b);CwcBusyPeriod period={a,b,CWC_BUSY_FREE};g_array_append_val(l->free,period);}}
    }
    g_array_sort(l->free,period_order);guint merged=0;for(guint i=0;i<l->free->len;i++) {CwcBusyPeriod period=g_array_index(l->free,CwcBusyPeriod,i);if(merged && g_array_index(l->free,CwcBusyPeriod,merged-1).end>=period.start) g_array_index(l->free,CwcBusyPeriod,merged-1).end=MAX(g_array_index(l->free,CwcBusyPeriod,merged-1).end,period.end);else g_array_index(l->free,CwcBusyPeriod,merged++)=period;}g_array_set_size(l->free,merged);

  }
  g_array_sort(points,time_order);GArray *result=g_array_new(FALSE,FALSE,sizeof(CwcBusyPeriod));
  for(guint i=1;i<points->len;i++) {if((i%256)==0 && cancel && g_cancellable_set_error_if_cancelled(cancel,error)) {g_array_unref(result);return NULL;}gint64 a=g_array_index(points,gint64,i-1),b=g_array_index(points,gint64,i);if(a==b) continue;guint highest=11;gboolean free=FALSE;CwcBusyKind kind=CWC_BUSY_FREE;
    for(guint j=0;j<layers->len;j++) {Layer *l=layers->pdata[j];if(l->start>a || l->end<=a || l->priority>highest) continue;if(l->priority<highest) {highest=l->priority;free=FALSE;kind=CWC_BUSY_FREE;}if(severity(l->busy)>severity(kind)) kind=l->busy;
      while(l->cursor<l->free->len && g_array_index(l->free,CwcBusyPeriod,l->cursor).end<=a) l->cursor++;
      if(l->cursor<l->free->len && g_array_index(l->free,CwcBusyPeriod,l->cursor).start<=a) free=TRUE;
    }if(free) kind=CWC_BUSY_FREE;
    if(result->len) {CwcBusyPeriod *last=&g_array_index(result,CwcBusyPeriod,result->len-1);if(last->end==a && last->kind==kind) {last->end=b;continue;}}
    CwcBusyPeriod period={a,b,kind};g_array_append_val(result,period);
  }return result;
}

GArray *cwc_availability_periods(ICalComponent *calendar,gint64 from,gint64 to,GCancellable *cancel,GError **error) {
  g_autoptr(GPtrArray) inputs=g_ptr_array_new();g_ptr_array_add(inputs,calendar);return cwc_availability_periods_many(inputs,from,to,cancel,error);
}
typedef struct {gint64 at;gint delta;CwcBusyKind kind;} Sweep;
static gint sweep_order(gconstpointer a,gconstpointer b) {return time_order(&((const Sweep *)a)->at,&((const Sweep *)b)->at);}
GArray *cwc_availability_overlay(const GArray *availability,const CwcFreeBusy *scheduled,gint64 from,gint64 to,GCancellable *cancel,GError **error) {
  if(!availability || !availability->len || !scheduled || !scheduled->complete || scheduled->start!=from || scheduled->end!=to || from>=to) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_PARTIAL_INPUT,_("Complete calendar availability is required for the preview range"));return NULL;}
  g_autoptr(GArray) result=NULL,changes=g_array_new(FALSE,FALSE,sizeof(Sweep));gint64 cursor=from;
  for(guint i=0;i<availability->len;i++) {CwcBusyPeriod p=g_array_index(availability,CwcBusyPeriod,i);if(p.start!=cursor || p.end<=p.start || p.end>to || p.kind>CWC_BUSY_OTHER || p.kind<CWC_BUSY_FREE) goto invalid;Sweep point={p.start,0,CWC_BUSY_FREE};g_array_append_val(changes,point);cursor=p.end;}
  if(cursor!=to) goto invalid;
  Sweep last={to,0,CWC_BUSY_FREE};g_array_append_val(changes,last);
  if(scheduled->periods->len>100000) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NO_SPACE,_("The calendar has too many busy periods for this preview"));return NULL;}
  for(guint i=0;i<scheduled->periods->len;i++) {if((i%256)==0 && g_cancellable_set_error_if_cancelled(cancel,error)) return NULL;CwcBusyPeriod p=g_array_index(scheduled->periods,CwcBusyPeriod,i);if(p.start>=p.end || p.kind>CWC_BUSY_OTHER || p.kind<CWC_BUSY_FREE) goto invalid;if(p.kind==CWC_BUSY_FREE) continue;gint64 start=MAX(from,p.start),end=MIN(to,p.end);if(start>=end) continue;Sweep a={start,1,p.kind},b={end,-1,p.kind};g_array_append_val(changes,a);g_array_append_val(changes,b);}
  g_array_sort(changes,sweep_order);result=g_array_new(FALSE,FALSE,sizeof(CwcBusyPeriod));gint active[5]={0};guint profile=0;
  for(guint i=0;i<changes->len;) {
    if(g_cancellable_set_error_if_cancelled(cancel,error)) return NULL;
    gint64 a=g_array_index(changes,Sweep,i).at;while(i<changes->len && g_array_index(changes,Sweep,i).at==a) {Sweep p=g_array_index(changes,Sweep,i++);active[p.kind]+=p.delta;}
    if(i==changes->len) break;
    gint64 b=g_array_index(changes,Sweep,i).at;while(profile<availability->len && g_array_index(availability,CwcBusyPeriod,profile).end<=a) profile++;
    CwcBusyKind kind=g_array_index(availability,CwcBusyPeriod,profile).kind;
    for(guint k=1;k<=CWC_BUSY_OTHER;k++) if(active[k]>0 && (severity(k)>severity(kind) || (k==CWC_BUSY_BUSY && kind==CWC_BUSY_OTHER))) kind=k;
    if(result->len && g_array_index(result,CwcBusyPeriod,result->len-1).kind==kind) g_array_index(result,CwcBusyPeriod,result->len-1).end=b;
    else {CwcBusyPeriod p={a,b,kind};g_array_append_val(result,p);}
  }
  return g_steal_pointer(&result);
invalid:
  g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The preview contains invalid or incomplete time periods"));return NULL;
}
