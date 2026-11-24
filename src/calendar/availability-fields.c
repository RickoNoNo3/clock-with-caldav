/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "calendar/availability-fields.h"
#include "calendar/revision.h"
#include "calendar/repeat.h"
#include <glib/gi18n-lib.h>
#include <stdio.h>
#include <string.h>
#if !HAVE_AUTOPTR_ICALVALUE
G_DEFINE_AUTOPTR_CLEANUP_FUNC(ICalValue,g_object_unref)
#endif
#if !HAVE_AUTOPTR_ICALDURATION
G_DEFINE_AUTOPTR_CLEANUP_FUNC(ICalDuration,g_object_unref)
#endif
void cwc_availability_fields_free(CwcAvailabilityFields *f) {
  if(!f) return;
  g_free(f->summary);g_free(f->description);g_free(f->location);g_free(f->url);g_free(f->classification);g_free(f->busy);g_free(f->start);g_free(f->end);g_free(f->start_zone);g_free(f->end_zone);g_free(f->duration);g_free(f->rule);g_free(f->recurrence);g_free(f->recurrence_zone);g_free(f->recurrence_range);g_free(f);
}
static ICalComponent *part(ICalComponent *calendar,gint index,GError **error) {
  g_autoptr(ICalComponent) profile=i_cal_component_get_first_component(calendar,I_CAL_VAVAILABILITY_COMPONENT);
  if(profile && index==-1) return g_steal_pointer(&profile);
  ICalComponent *item=profile && index>=0 ? i_cal_component_get_first_component(profile,I_CAL_XAVAILABLE_COMPONENT):NULL;
  for(gint i=0;item && i<index;i++) {g_object_unref(item);item=i_cal_component_get_next_component(profile,I_CAL_XAVAILABLE_COMPONENT);}
  if(!item) g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("The selected availability component no longer exists"));
  return item;
}
static gchar *value(ICalComponent *c,ICalPropertyKind kind,const gchar *fallback) {
  g_autoptr(ICalProperty) p=i_cal_component_get_first_property(c,kind);
  if(!p) return g_strdup(fallback);
  if(kind==I_CAL_SUMMARY_PROPERTY) return g_strdup(i_cal_property_get_summary(p));
  if(kind==I_CAL_DESCRIPTION_PROPERTY) return g_strdup(i_cal_property_get_description(p));
  if(kind==I_CAL_LOCATION_PROPERTY) return g_strdup(i_cal_property_get_location(p));
  if(kind==I_CAL_URL_PROPERTY) return g_strdup(i_cal_property_get_url(p));
  return i_cal_property_get_value_as_string(p);
}
static void time_read(ICalComponent *c,ICalPropertyKind kind,gchar **text,gchar **zone) {
  g_autoptr(ICalProperty) p=i_cal_component_get_first_property(c,kind);
  if(!p) {*text=g_strdup("");*zone=g_strdup("UTC");return;}
  g_autoptr(ICalTime) t=kind==I_CAL_DTSTART_PROPERTY ? i_cal_property_get_dtstart(p):kind==I_CAL_RECURRENCEID_PROPERTY ? i_cal_property_get_recurrenceid(p):i_cal_property_get_dtend(p);
  *text=g_strdup_printf("%04d-%02d-%02d %02d:%02d:%02d",i_cal_time_get_year(t),i_cal_time_get_month(t),i_cal_time_get_day(t),i_cal_time_get_hour(t),i_cal_time_get_minute(t),i_cal_time_get_second(t));
  g_autoptr(ICalParameter) id=i_cal_property_get_first_parameter(p,I_CAL_TZID_PARAMETER);*zone=g_strdup(id ? i_cal_parameter_get_tzid(id):"UTC");
}
CwcAvailabilityFields *cwc_availability_fields_read(ICalComponent *calendar,gint index,CwcAvailabilityFlags flags,GError **error) {
  if(!cwc_availability_validate(calendar,flags | CWC_AVAILABILITY_SINGLE,error)) return NULL;
  g_autoptr(ICalComponent) c=part(calendar,index,error);if(!c) return NULL;
  CwcAvailabilityFields *f=g_new0(CwcAvailabilityFields,1);
  f->summary=value(c,I_CAL_SUMMARY_PROPERTY,"");f->description=value(c,I_CAL_DESCRIPTION_PROPERTY,"");f->location=value(c,I_CAL_LOCATION_PROPERTY,"");f->url=value(c,I_CAL_URL_PROPERTY,"");f->classification=value(c,I_CAL_CLASS_PROPERTY,"");f->busy=value(c,I_CAL_BUSYTYPE_PROPERTY,"BUSY-UNAVAILABLE");g_autoptr(ICalProperty) priority=i_cal_component_get_first_property(c,I_CAL_PRIORITY_PROPERTY);f->priority=priority ? i_cal_property_get_priority(priority):0;
  time_read(c,I_CAL_DTSTART_PROPERTY,&f->start,&f->start_zone);time_read(c,I_CAL_DTEND_PROPERTY,&f->end,&f->end_zone);f->duration=value(c,I_CAL_DURATION_PROPERTY,"");f->rule=value(c,I_CAL_RRULE_PROPERTY,"");time_read(c,I_CAL_RECURRENCEID_PROPERTY,&f->recurrence,&f->recurrence_zone);g_autoptr(ICalProperty) rid=i_cal_component_get_first_property(c,I_CAL_RECURRENCEID_PROPERTY);g_autoptr(ICalParameter) range=rid ? i_cal_property_get_first_parameter(rid,I_CAL_RANGE_PARAMETER):NULL;g_autofree gchar *range_wire=range ? i_cal_parameter_as_ical_string(range):NULL;f->recurrence_range=g_strdup(range_wire && strchr(range_wire,'=') ? strchr(range_wire,'=')+1:"");return f;
}
static gboolean failure(GError **error,const gchar *message) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,message);return FALSE;}
static gboolean token(const gchar *s) {for(;*s;s++) if(!g_ascii_isalnum(*s) && *s!='-') return FALSE;return TRUE;}
static gboolean replace(ICalComponent *c,ICalPropertyKind kind,const gchar *before,const gchar *after,GError **error) {
  if(!g_strcmp0(before,after)) return TRUE;
  if(kind==I_CAL_RRULE_PROPERTY) return cwc_repeat_set_rule(c,after,error);
  g_autoptr(ICalProperty) old=i_cal_component_get_first_property(c,kind),fresh=NULL;
  if(!after || !*after) {if(old) i_cal_component_remove_property(c,old);return TRUE;}
  if(kind==I_CAL_SUMMARY_PROPERTY) fresh=i_cal_property_new_summary(after);
  else if(kind==I_CAL_DESCRIPTION_PROPERTY) fresh=i_cal_property_new_description(after);
  else if(kind==I_CAL_LOCATION_PROPERTY) fresh=i_cal_property_new_location(after);
  else if(kind==I_CAL_URL_PROPERTY) {if(strchr(after,'\r') || strchr(after,'\n')) return failure(error,_("Enter a valid availability URL"));fresh=i_cal_property_new_url(after);}
  else {
    if((kind==I_CAL_CLASS_PROPERTY || kind==I_CAL_BUSYTYPE_PROPERTY) && !token(after)) return failure(error,_("Enter a valid availability classification or busy type"));
    if(strchr(after,'\r') || strchr(after,'\n')) return failure(error,_("Enter one recurrence rule or duration value"));
    g_autofree gchar *wire=g_strdup_printf("%s:%s",i_cal_property_kind_to_string(kind),after);fresh=i_cal_property_new_from_string(wire);
    if(!fresh || i_cal_property_isa(fresh)!=kind) return failure(error,_("Enter one recurrence rule or duration value"));
  }
  /* Setting only the value preserves parameters on the stored property. */
  if(old) {
    g_autoptr(ICalValue) v=i_cal_property_get_value(fresh);g_autofree gchar *encoded=i_cal_property_get_value_as_string(fresh);
    if(!v || !encoded) return failure(error,_("Enter one recurrence rule or duration value"));
    /* Parse an independent value so extension enum strings survive copying. */
    g_autoptr(ICalValue) copy=i_cal_value_new_from_string(i_cal_value_isa(v),encoded);
    if(!copy) return failure(error,_("Enter one recurrence rule or duration value"));
    i_cal_property_set_value(old,copy);
  }else i_cal_component_add_property(c,fresh);
  return TRUE;
}
static gboolean ensure_zone(ICalComponent *calendar,const gchar **chosen,GError **error) {
  const gchar *name=*chosen;
  if(!g_strcmp0(name,"UTC")) return TRUE;
  ICalComponent *definition=i_cal_component_get_first_component(calendar,I_CAL_VTIMEZONE_COMPONENT);
  while(definition) {g_autoptr(ICalProperty) tzid=i_cal_component_get_first_property(definition,I_CAL_TZID_PROPERTY);const gchar *id=tzid ? i_cal_property_get_tzid(tzid):NULL;gboolean match=!g_strcmp0(id,name);g_object_unref(definition);if(match) return TRUE;definition=i_cal_component_get_next_component(calendar,I_CAL_VTIMEZONE_COMPONENT);}
  ICalTimezone *zone=i_cal_timezone_get_builtin_timezone(name);if(!zone) zone=i_cal_timezone_get_builtin_timezone_from_tzid(name);
  if(!zone) return failure(error,_("Choose a known time zone or a time zone defined in this calendar"));
  if(zone==i_cal_timezone_get_utc_timezone()) {*chosen="UTC";return TRUE;}
  g_autoptr(ICalComponent) original=i_cal_timezone_get_component(zone),copy=cwc_component_clone(original);g_autoptr(ICalProperty) tzid=i_cal_component_get_first_property(copy,I_CAL_TZID_PROPERTY);i_cal_property_set_tzid(tzid,name);i_cal_component_add_component(calendar,copy);return TRUE;
}
static gboolean time_apply(ICalComponent *calendar,ICalComponent *c,ICalPropertyKind kind,const gchar *before,const gchar *before_zone,const gchar *after,const gchar *zone,GError **error) {
  if(!g_strcmp0(before,after) && (!after || !*after || !g_strcmp0(before_zone,zone))) return TRUE;
  g_autoptr(ICalProperty) p=i_cal_component_get_first_property(c,kind);
  if(!after || !*after) {if(p) i_cal_component_remove_property(c,p);return TRUE;}
  guint y,m,d,h,n,s;gchar extra=0;
  if(strlen(after)!=19 || sscanf(after,"%4u-%2u-%2u %2u:%2u:%2u%c",&y,&m,&d,&h,&n,&s,&extra)!=6 || !g_date_valid_dmy(d,m,y) || h>23 || n>59 || s>60 || !zone || !*zone || !ensure_zone(calendar,&zone,error)) {if(!error || !*error) failure(error,_("Enter date-times as YYYY-MM-DD HH:MM:SS and choose their time zones"));return FALSE;}
  g_autofree gchar *wire=g_strdup_printf("%04u%02u%02uT%02u%02u%02u%s",y,m,d,h,n,s,!g_strcmp0(zone,"UTC") ? "Z":"");g_autoptr(ICalTime) t=i_cal_time_new_from_string(wire);
  if(!p) {p=kind==I_CAL_DTSTART_PROPERTY ? i_cal_property_new_dtstart(t):kind==I_CAL_RECURRENCEID_PROPERTY ? i_cal_property_new_recurrenceid(t):i_cal_property_new_dtend(t);i_cal_component_add_property(c,p);}else if(kind==I_CAL_DTSTART_PROPERTY) i_cal_property_set_dtstart(p,t);else if(kind==I_CAL_RECURRENCEID_PROPERTY) i_cal_property_set_recurrenceid(p,t);else i_cal_property_set_dtend(p,t);
  i_cal_property_remove_parameter_by_kind(p,I_CAL_TZID_PARAMETER);if(g_strcmp0(zone,"UTC")) {g_autoptr(ICalParameter) id=i_cal_parameter_new_tzid(zone);i_cal_property_add_parameter(p,id);}return TRUE;
}
static gboolean recurrence_apply(ICalComponent *calendar,ICalComponent *c,const CwcAvailabilityFields *before,const CwcAvailabilityFields *after,GError **error) {
  if(!time_apply(calendar,c,I_CAL_RECURRENCEID_PROPERTY,before->recurrence,before->recurrence_zone,after->recurrence,after->recurrence_zone,error)) return FALSE;
  if(!g_strcmp0(before->recurrence_range,after->recurrence_range)) return TRUE;
  g_autoptr(ICalProperty) p=i_cal_component_get_first_property(c,I_CAL_RECURRENCEID_PROPERTY);
  if(after->recurrence_range && *after->recurrence_range && (!p || strcmp(after->recurrence_range,"THISANDFUTURE"))) return failure(error,_("Use THISANDFUTURE with a recurrence identifier, or leave the range empty"));
  if(p) {i_cal_property_remove_parameter_by_kind(p,I_CAL_RANGE_PARAMETER);if(after->recurrence_range && *after->recurrence_range) {g_autoptr(ICalParameter) range=i_cal_parameter_new_range(I_CAL_RANGE_THISANDFUTURE);i_cal_property_add_parameter(p,range);}}return TRUE;
}
static void stamp(ICalComponent *c) {
  g_autoptr(ICalTime) now=i_cal_time_new_current_with_zone(i_cal_timezone_get_utc_timezone());i_cal_component_set_dtstamp(c,now);
  g_autoptr(ICalProperty) modified=i_cal_component_get_first_property(c,I_CAL_LASTMODIFIED_PROPERTY);if(modified) i_cal_property_set_lastmodified(modified,now);else {modified=i_cal_property_new_lastmodified(now);i_cal_component_add_property(c,modified);}
}
ICalComponent *cwc_availability_fields_apply(ICalComponent *calendar,gint index,const CwcAvailabilityFields *f,CwcAvailabilityFlags flags,GError **error) {
  if(!f) {failure(error,_("Enter availability details before applying changes"));return NULL;}
  g_autoptr(CwcAvailabilityFields) before=cwc_availability_fields_read(calendar,index,flags,error);if(!before) return NULL;
  g_autoptr(ICalComponent) copy=cwc_component_clone(calendar),c=part(copy,index,error);if(!c) return NULL;
  if(!replace(c,I_CAL_SUMMARY_PROPERTY,before->summary,f->summary,error) || !replace(c,I_CAL_DESCRIPTION_PROPERTY,before->description,f->description,error) || !replace(c,I_CAL_LOCATION_PROPERTY,before->location,f->location,error) || !replace(c,I_CAL_URL_PROPERTY,before->url,f->url,error) || !replace(c,I_CAL_CLASS_PROPERTY,before->classification,f->classification,error) || !time_apply(copy,c,I_CAL_DTSTART_PROPERTY,before->start,before->start_zone,f->start,f->start_zone,error) || !time_apply(copy,c,I_CAL_DTEND_PROPERTY,before->end,before->end_zone,f->end,f->end_zone,error) || !replace(c,I_CAL_DURATION_PROPERTY,before->duration,f->duration,error)) return NULL;
  if(index<0) {
    if(f->priority<0 || f->priority>9) {failure(error,_("Availability priority must be between 0 and 9"));return NULL;}
    if(f->priority!=before->priority) {g_autofree gchar *old=g_strdup_printf("%d",before->priority),*next=g_strdup_printf("%d",f->priority);if(!replace(c,I_CAL_PRIORITY_PROPERTY,old,next,error)) return NULL;}
    if(!replace(c,I_CAL_BUSYTYPE_PROPERTY,before->busy,f->busy,error)) return NULL;
  } else if(!replace(c,I_CAL_RRULE_PROPERTY,before->rule,f->rule,error) || !recurrence_apply(copy,c,before,f,error)) return NULL;
  if(!cwc_availability_validate(copy,flags | CWC_AVAILABILITY_SINGLE,error)) return NULL;
  if(!cwc_component_content_equal(calendar,copy)) stamp(c);
  return g_steal_pointer(&copy);
}

ICalComponent *cwc_availability_fields_insert(ICalComponent *calendar,gint *index,CwcAvailabilityFlags flags,GError **error) {
  if(!cwc_availability_validate(calendar,flags | CWC_AVAILABILITY_SINGLE,error)) return NULL;
  g_autoptr(ICalComponent) copy=cwc_component_clone(calendar),profile=part(copy,-1,error),child=i_cal_component_new(I_CAL_XAVAILABLE_COMPONENT);
  g_autoptr(ICalProperty) anchor=i_cal_component_get_first_property(profile,I_CAL_DTSTART_PROPERTY);
  g_autoptr(ICalTime) start=anchor ? i_cal_property_get_dtstart(anchor):i_cal_time_new_current_with_zone(i_cal_timezone_get_utc_timezone()),end=i_cal_time_clone(start),now=i_cal_time_new_current_with_zone(i_cal_timezone_get_utc_timezone());i_cal_time_adjust(end,0,1,0,0);
  g_autoptr(ICalProperty) from=i_cal_property_new_dtstart(start),to=i_cal_property_new_dtend(end);g_autoptr(ICalParameter) zone=anchor ? i_cal_property_get_first_parameter(anchor,I_CAL_TZID_PARAMETER):NULL;
  if(zone) {g_autoptr(ICalParameter) a=i_cal_parameter_new_tzid(i_cal_parameter_get_tzid(zone)),b=i_cal_parameter_new_tzid(i_cal_parameter_get_tzid(zone));i_cal_property_add_parameter(from,a);i_cal_property_add_parameter(to,b);}
  g_autofree gchar *uid=g_uuid_string_random();i_cal_component_set_uid(child,uid);i_cal_component_set_dtstamp(child,now);i_cal_component_add_property(child,from);i_cal_component_add_property(child,to);
  if(index) *index=i_cal_component_count_components(profile,I_CAL_XAVAILABLE_COMPONENT);
  i_cal_component_add_component(profile,child);
  if(!cwc_availability_validate(copy,flags | CWC_AVAILABILITY_SINGLE,error)) return NULL;
  stamp(profile);return g_steal_pointer(&copy);
}
ICalComponent *cwc_availability_fields_remove(ICalComponent *calendar,gint index,CwcAvailabilityFlags flags,GError **error) {
  if(index<0) {failure(error,_("Select an available period to remove"));return NULL;}
  if(!cwc_availability_validate(calendar,flags | CWC_AVAILABILITY_SINGLE,error)) return NULL;
  g_autoptr(ICalComponent) copy=cwc_component_clone(calendar),profile=part(copy,-1,error),chosen=part(copy,index,error);if(!chosen) return NULL;
  g_autoptr(ICalProperty) recurrence=i_cal_component_get_first_property(chosen,I_CAL_RECURRENCEID_PROPERTY);g_autofree gchar *uid=g_strdup(i_cal_component_get_uid(chosen));
  g_autoptr(GPtrArray) removals=g_ptr_array_new_with_free_func(g_object_unref);
  ICalComponent *child=i_cal_component_get_first_component(profile,I_CAL_XAVAILABLE_COMPONENT);gint current=0;
  while(child) {if((recurrence && current==index) || (!recurrence && !g_strcmp0(uid,i_cal_component_get_uid(child)))) g_ptr_array_add(removals,child);else g_object_unref(child);current++;child=i_cal_component_get_next_component(profile,I_CAL_XAVAILABLE_COMPONENT);}
  for(guint i=0;i<removals->len;i++) i_cal_component_remove_component(profile,removals->pdata[i]);
  if(!cwc_availability_validate(copy,flags | CWC_AVAILABILITY_SINGLE,error)) return NULL;
  stamp(profile);return g_steal_pointer(&copy);
}

void cwc_availability_date_free(CwcAvailabilityDate *d) {if(!d) return;g_free(d->start);g_free(d->zone);g_free(d->end);g_free(d->duration);g_free(d->wire);g_free(d);}
static ICalProperty *date_property(ICalComponent *c,gint row) {
  ICalProperty *p=i_cal_component_get_first_property(c,I_CAL_ANY_PROPERTY);while(p) {ICalPropertyKind kind=i_cal_property_isa(p);if((kind==I_CAL_RDATE_PROPERTY || kind==I_CAL_EXDATE_PROPERTY) && row--==0) return p;g_object_unref(p);p=i_cal_component_get_next_property(c,I_CAL_ANY_PROPERTY);}return NULL;
}
static gchar *wall_time(ICalTime *t) {return g_strdup_printf("%04d-%02d-%02d %02d:%02d:%02d",i_cal_time_get_year(t),i_cal_time_get_month(t),i_cal_time_get_day(t),i_cal_time_get_hour(t),i_cal_time_get_minute(t),i_cal_time_get_second(t));}
GPtrArray *cwc_availability_dates_read(ICalComponent *calendar,gint index,CwcAvailabilityFlags flags,GError **error) {
  if(index<0 || !cwc_availability_validate(calendar,flags | CWC_AVAILABILITY_SINGLE,error)) {if(!error || !*error) failure(error,_("Select an available period to edit recurrence dates"));return NULL;}
  g_autoptr(ICalComponent) c=part(calendar,index,error);if(!c) return NULL;GPtrArray *rows=g_ptr_array_new_with_free_func((GDestroyNotify)cwc_availability_date_free);
  for(ICalProperty *cursor=i_cal_component_get_first_property(c,I_CAL_ANY_PROPERTY);cursor;) {
    g_autoptr(ICalProperty) p=cursor;cursor=i_cal_component_get_next_property(c,I_CAL_ANY_PROPERTY);if(i_cal_property_isa(p)!=I_CAL_RDATE_PROPERTY && i_cal_property_isa(p)!=I_CAL_EXDATE_PROPERTY) continue;CwcAvailabilityDate *d=g_new0(CwcAvailabilityDate,1);d->wire=i_cal_property_as_ical_string(p);d->kind=CWC_AVAIL_DATE_ADVANCED;g_autoptr(ICalParameter) id=i_cal_property_get_first_parameter(p,I_CAL_TZID_PARAMETER);d->zone=g_strdup(id ? i_cal_parameter_get_tzid(id):"UTC");g_autofree gchar *v=i_cal_property_get_value_as_string(p);g_auto(GStrv) pieces=g_strsplit(v ?: "","/",-1);g_autoptr(ICalTime) start=pieces[0] ? i_cal_time_new_from_string(pieces[0]):NULL;
    if(start && i_cal_time_is_valid_time(start) && !i_cal_time_is_null_time(start) && !i_cal_time_is_date(start) && (i_cal_time_is_utc(start) || id) && !strchr(pieces[0],',')) {
      d->start=wall_time(start);
      if(!pieces[1]) d->kind=i_cal_property_isa(p)==I_CAL_EXDATE_PROPERTY ? CWC_AVAIL_EXDATE:CWC_AVAIL_DATE;
      else if(!pieces[2] && i_cal_property_isa(p)==I_CAL_RDATE_PROPERTY) {if(*pieces[1]=='P') {d->duration=g_strdup(pieces[1]);d->kind=CWC_AVAIL_PERIOD_DURATION;}else {g_autoptr(ICalTime) end=i_cal_time_new_from_string(pieces[1]);if(end && i_cal_time_is_valid_time(end) && !i_cal_time_is_null_time(end) && !i_cal_time_is_date(end)) {d->end=wall_time(end);d->kind=CWC_AVAIL_PERIOD_END;}}}
    }
    g_ptr_array_add(rows,d);
  }return rows;
}
ICalComponent *cwc_availability_dates_apply(ICalComponent *calendar,gint index,gint row,const CwcAvailabilityDate *date,CwcAvailabilityFlags flags,GError **error) {
  if(index<0 || row< -1 || !cwc_availability_validate(calendar,flags | CWC_AVAILABILITY_SINGLE,error)) {if(!error || !*error) failure(error,_("Select an available period to edit recurrence dates"));return NULL;}
  g_autoptr(ICalComponent) copy=cwc_component_clone(calendar),c=part(copy,index,error);if(!c) return NULL;g_autoptr(ICalProperty) old=row>=0 ? date_property(c,row):NULL;
  if(row>=0 && !old) {failure(error,_("The selected recurrence date no longer exists"));return NULL;}
  if(!date) {if(!old) {failure(error,_("Select a recurrence date to remove"));return NULL;}i_cal_component_remove_property(c,old);stamp(c);return g_steal_pointer(&copy);}
  if(date->kind<CWC_AVAIL_DATE || date->kind>CWC_AVAIL_PERIOD_DURATION) {failure(error,_("Choose an additional date, excluded date, or additional period"));return NULL;}
  g_autoptr(ICalComponent) holder=i_cal_component_new_vevent();if(!time_apply(copy,holder,I_CAL_DTSTART_PROPERTY,"","UTC",date->start,date->zone,error)) return NULL;g_autoptr(ICalTime) start=i_cal_component_get_dtstart(holder);
  if(!start || i_cal_time_is_null_time(start)) {failure(error,_("Enter a recurrence date and its time zone"));return NULL;}
  g_autofree gchar *from=i_cal_time_as_ical_string(start),*finish=NULL;
  if(date->kind==CWC_AVAIL_PERIOD_END) {
    if(!time_apply(copy,holder,I_CAL_DTEND_PROPERTY,"","UTC",date->end,date->zone,error)) return NULL;
    g_autoptr(ICalTime) end=i_cal_component_get_dtend(holder);if(!end || i_cal_time_is_null_time(end) || i_cal_time_compare(end,start)<=0) {failure(error,_("Choose an end after the start"));return NULL;}finish=i_cal_time_as_ical_string(end);
  }else if(date->kind==CWC_AVAIL_PERIOD_DURATION) {
    g_autoptr(ICalDuration) span=i_cal_duration_new_from_string(date->duration ?: "");if(!span || !g_regex_match_simple("^P([0-9]+W|([0-9]+D)?(T([0-9]+H)?([0-9]+M)?([0-9]+S)?)?)$",date->duration ?: "",0,0) || i_cal_duration_is_bad_duration(span) || cwc_ical_duration_seconds(span)<=0 || !date->duration || *date->duration!='P' || strchr(date->duration,'\r') || strchr(date->duration,'\n')) {failure(error,_("Enter a positive recurrence period duration"));return NULL;}finish=g_strdup(date->duration);
  }
  const gchar *name=date->kind==CWC_AVAIL_EXDATE ? "EXDATE":"RDATE";g_autofree gchar *wire=g_strdup_printf("%s%s:%s%s%s",name,finish ? ";VALUE=PERIOD":"",from,finish ? "/":"",finish ?: "");g_autoptr(ICalProperty) fresh=i_cal_property_new_from_string(wire);if(!fresh) {failure(error,_("Enter a valid recurrence date or period"));return NULL;}
  if(old) {ICalParameter *param=i_cal_property_get_first_parameter(old,I_CAL_ANY_PARAMETER);while(param) {ICalParameterKind kind=i_cal_parameter_isa(param);if(kind!=I_CAL_TZID_PARAMETER && kind!=I_CAL_VALUE_PARAMETER) {g_autoptr(ICalParameter) cloned=i_cal_parameter_clone(param);i_cal_property_add_parameter(fresh,cloned);}g_object_unref(param);param=i_cal_property_get_next_parameter(old,I_CAL_ANY_PARAMETER);}}
  g_autoptr(ICalProperty) start_property=i_cal_component_get_first_property(holder,I_CAL_DTSTART_PROPERTY);g_autoptr(ICalParameter) zone=i_cal_property_get_first_parameter(start_property,I_CAL_TZID_PARAMETER);if(zone) {g_autoptr(ICalParameter) independent=i_cal_parameter_clone(zone);i_cal_property_add_parameter(fresh,independent);}
  if(old) {g_autofree gchar *a=i_cal_property_as_ical_string(old),*b=i_cal_property_as_ical_string(fresh);if(!strcmp(a,b)) return g_steal_pointer(&copy);i_cal_component_remove_property(c,old);}i_cal_component_add_property(c,fresh);
  if(!cwc_availability_validate(copy,flags | CWC_AVAILABILITY_SINGLE,error)) return NULL;
  stamp(c);return g_steal_pointer(&copy);
}
ICalComponent *cwc_availability_exception_insert(ICalComponent *calendar,gint index,const gchar *when,const gchar *zone,const gchar *range,gint *created,CwcAvailabilityFlags flags,GError **error) {
  if(index<0 || !cwc_availability_validate(calendar,flags | CWC_AVAILABILITY_SINGLE,error)) {if(!error || !*error) failure(error,_("Select an available period for the exception"));return NULL;}
  g_autoptr(ICalComponent) copy=cwc_component_clone(calendar),profile=part(copy,-1,error),selected=part(copy,index,error);if(!selected) return NULL;g_autoptr(ICalComponent) child=cwc_component_clone(selected);const ICalPropertyKind remove[]={I_CAL_RRULE_PROPERTY,I_CAL_RDATE_PROPERTY,I_CAL_EXDATE_PROPERTY,I_CAL_RECURRENCEID_PROPERTY};for(guint i=0;i<G_N_ELEMENTS(remove);i++) cwc_component_remove_properties(child,remove[i]);
  CwcAvailabilityFields before={.recurrence="",.recurrence_zone="UTC",.recurrence_range=""},after={.recurrence=(gchar *)when,.recurrence_zone=(gchar *)zone,.recurrence_range=(gchar *)(range ?: "")};if(!when || !*when || !recurrence_apply(copy,child,&before,&after,error)) {if(!error || !*error) failure(error,_("Enter the original occurrence date for this exception"));return NULL;}stamp(child);if(created) *created=i_cal_component_count_components(profile,I_CAL_XAVAILABLE_COMPONENT);i_cal_component_add_component(profile,child);if(!cwc_availability_validate(copy,flags | CWC_AVAILABILITY_SINGLE,error)) return NULL;stamp(profile);return g_steal_pointer(&copy);
}
