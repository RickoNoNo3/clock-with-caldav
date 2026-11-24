/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "calendar/import.h"
#include "calendar/people.h"
#include <glib/gi18n-lib.h>
#include <string.h>
static gboolean invalid(GError **error, const gchar *message) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,message); return FALSE; }
/* Unfold before checking boundaries so the parser cannot silently recover a
 * truncated document or ignore a second calendar following the first one. */
static gchar *framed(const gchar *text, gsize length, GError **error) {
  if (!text || !length || memchr(text,0,length) || !g_utf8_validate(text,length,NULL)) { invalid(error,_("Choose one complete UTF-8 VCALENDAR file")); return NULL; }
  g_autofree gchar *input=g_strndup(text,length); const gchar *begin=input;
  if (g_str_has_prefix(begin,"\357\273\277")) begin+=3;
  g_auto(GStrv) lines=g_strsplit(begin,"\n",-1); g_autoptr(GPtrArray) unfolded=g_ptr_array_new_with_free_func(g_free);
  g_autoptr(GPtrArray) stack=g_ptr_array_new_with_free_func(g_free); g_autoptr(GString) normalized=g_string_new(NULL); guint roots=0;
  for (guint i=0;lines[i];i++) {
    gchar *line=lines[i]; gsize size=strlen(line); if(size && line[size-1]=='\r') line[--size]=0;
    if(strchr(line,'\r')) goto malformed;
    if(*line==' ' || *line=='\t') {
      if(!unfolded->len) goto malformed;
      gchar *previous=unfolded->pdata[unfolded->len-1]; unfolded->pdata[unfolded->len-1]=g_strconcat(previous,line+1,NULL); g_free(previous);
    } else if(*line) g_ptr_array_add(unfolded,g_strdup(line));
  }
  for(guint i=0;i<unfolded->len;i++) {
    const gchar *line=unfolded->pdata[i];
    if(!g_ascii_strncasecmp(line,"BEGIN:",6)) {
      if(!stack->len && (++roots!=1 || g_ascii_strcasecmp(line+6,"VCALENDAR"))) goto malformed;
      if(!line[6]) goto malformed;
      g_ptr_array_add(stack,g_ascii_strup(line+6,-1));
    } else if(!g_ascii_strncasecmp(line,"END:",4)) {
      if(!stack->len || g_ascii_strcasecmp(line+4,stack->pdata[stack->len-1])) goto malformed;
      g_ptr_array_remove_index(stack,stack->len-1);
    } else if(!stack->len) goto malformed;
    g_string_append(normalized,line); g_string_append(normalized,"\r\n");
  }
  if(roots!=1 || stack->len) goto malformed;
  return g_string_free(g_steal_pointer(&normalized),FALSE);
malformed:
  invalid(error,_("Choose one complete UTF-8 VCALENDAR file")); return NULL;
}
ICalComponent *cwc_ical_resource_identity(ICalComponent *calendar) {
  if(!calendar || i_cal_component_isa(calendar)!=I_CAL_VCALENDAR_COMPONENT) return NULL;
  ICalComponent *first=NULL, *component=i_cal_component_get_first_component(calendar,I_CAL_VEVENT_COMPONENT);
  while(component) {
    if(!first) first=g_object_ref(component);
    if(!e_cal_util_component_is_instance(component)) { g_clear_object(&first); return component; }
    g_object_unref(component); component=i_cal_component_get_next_component(calendar,I_CAL_VEVENT_COMPONENT);
  }
  return first;
}
static gboolean valid_zone(ICalComponent *zone) {
  guint count=0; ICalComponent *part=i_cal_component_get_first_component(zone,I_CAL_ANY_COMPONENT);
  while(part) {
    if(i_cal_component_isa(part)==I_CAL_XSTANDARD_COMPONENT || i_cal_component_isa(part)==I_CAL_XDAYLIGHT_COMPONENT) {
      count++; g_autoptr(ICalTime) start=i_cal_component_get_dtstart(part);
      gboolean valid=start && !i_cal_time_is_null_time(start) && i_cal_time_is_valid_time(start) && !i_cal_time_is_date(start) && !i_cal_time_is_utc(start) &&
        i_cal_component_count_properties(part,I_CAL_DTSTART_PROPERTY)==1 && i_cal_component_count_properties(part,I_CAL_TZOFFSETFROM_PROPERTY)==1 && i_cal_component_count_properties(part,I_CAL_TZOFFSETTO_PROPERTY)==1;
      if(!valid) { g_object_unref(part); return FALSE; }
    }
    g_object_unref(part); part=i_cal_component_get_next_component(zone,I_CAL_ANY_COMPONENT);
  }
  return count>0;
}
static gboolean known_zones(ICalComponent *calendar, ICalComponent *component, GError **error) {
  ICalProperty *property=i_cal_component_get_first_property(component,I_CAL_ANY_PROPERTY);
  while(property) {
    g_autoptr(ICalParameter) parameter=i_cal_property_get_first_parameter(property,I_CAL_TZID_PARAMETER);
    if(parameter) {
      const gchar *id=i_cal_parameter_get_tzid(parameter); ICalTimezone *custom=i_cal_component_get_timezone(calendar,id);
      gboolean known=custom || i_cal_timezone_get_builtin_timezone(id) || i_cal_timezone_get_builtin_timezone_from_tzid(id);
      g_clear_object(&custom);
      if(!known) { g_set_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The file does not define time zone %s"),id); g_object_unref(property); return FALSE; }
    }
    g_object_unref(property); property=i_cal_component_get_next_property(component,I_CAL_ANY_PROPERTY);
  }
  ICalComponent *child=i_cal_component_get_first_component(component,I_CAL_ANY_COMPONENT);
  while(child) { gboolean ok=known_zones(calendar,child,error); g_object_unref(child); if(!ok) return FALSE; child=i_cal_component_get_next_component(component,I_CAL_ANY_COMPONENT); }
  return TRUE;
}
static gboolean valid_zones(ICalComponent *calendar,GError **error) {
  ICalComponent *comp=NULL;
  g_autoptr(GHashTable) zones=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
  comp=i_cal_component_get_first_component(calendar,I_CAL_VTIMEZONE_COMPONENT);
  while(comp) {
    g_autoptr(ICalProperty) property=i_cal_component_get_first_property(comp,I_CAL_TZID_PROPERTY); const gchar *id=property ? i_cal_property_get_tzid(property) : NULL;
    if(!valid_zone(comp)) { g_object_unref(comp); return invalid(error,_("The file contains an invalid time zone definition")); }
    if(!id || !*id || i_cal_component_count_properties(comp,I_CAL_TZID_PROPERTY)!=1 || g_hash_table_contains(zones,id)) { g_object_unref(comp); return invalid(error,_("Each time zone requires one distinct TZID")); }
    g_hash_table_add(zones,g_strdup(id)); g_object_unref(comp); comp=i_cal_component_get_next_component(calendar,I_CAL_VTIMEZONE_COMPONENT);
  }
  return TRUE;
}
gboolean cwc_ical_resource_validate(ICalComponent *calendar, const gchar *uid, GError **error) {
  if(!calendar || i_cal_component_isa(calendar)!=I_CAL_VCALENDAR_COMPONENT || i_cal_component_count_errors(calendar)) return invalid(error,_("Correct the iCalendar syntax errors"));
  g_autoptr(ICalProperty) prodid=i_cal_component_get_first_property(calendar,I_CAL_PRODID_PROPERTY);
  if(!prodid || !i_cal_property_get_prodid(prodid) || !*i_cal_property_get_prodid(prodid) || i_cal_component_count_properties(calendar,I_CAL_PRODID_PROPERTY)!=1) return invalid(error,_("Correct the iCalendar syntax errors"));
  if(!uid || !*uid) return invalid(error,_("A valid event UID is required"));
  if(i_cal_component_count_properties(calendar,I_CAL_METHOD_PROPERTY)) return invalid(error,_("Meeting messages require the scheduling workflow"));
  g_autoptr(GHashTable) identities=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL); guint count=0;
  ICalComponent *comp=i_cal_component_get_first_component(calendar,I_CAL_ANY_COMPONENT);
  while(comp) {
    ICalComponentKind kind=i_cal_component_isa(comp);
    if(kind!=I_CAL_VEVENT_COMPONENT && kind!=I_CAL_VTIMEZONE_COMPONENT) { g_object_unref(comp); return invalid(error,_("This import view accepts event calendars (VEVENT)")); }
    if(kind==I_CAL_VEVENT_COMPONENT) {
      g_autoptr(ICalTime) stamp=i_cal_component_get_dtstamp(comp);
      if(!stamp || i_cal_time_is_null_time(stamp) || !i_cal_time_is_valid_time(stamp) || !i_cal_time_is_utc(stamp) || i_cal_component_count_properties(comp,I_CAL_DTSTAMP_PROPERTY)!=1) { g_object_unref(comp); return invalid(error,_("Correct the iCalendar syntax errors")); }
      if(!cwc_component_validate(comp,error)) { g_object_unref(comp); return FALSE; }
      if(i_cal_component_count_properties(comp,I_CAL_UID_PROPERTY)!=1 || i_cal_component_count_properties(comp,I_CAL_RECURRENCEID_PROPERTY)>1 || (uid && g_strcmp0(uid,i_cal_component_get_uid(comp)))) { g_object_unref(comp); return invalid(error,_("A calendar resource must contain one event UID")); }
      g_autofree gchar *rid=cwc_component_rid(comp); const gchar *identity=rid ?: "";
      if(g_hash_table_contains(identities,identity)) { g_object_unref(comp); return invalid(error,_("The file contains duplicate events or recurrence identifiers")); }
      g_hash_table_add(identities,g_strdup(identity)); count++;
    }
    g_object_unref(comp); comp=i_cal_component_get_next_component(calendar,I_CAL_ANY_COMPONENT);
  }
  if(!count) return invalid(error,_("The file contains no events"));
  g_autoptr(ICalProperty) version=i_cal_component_get_first_property(calendar,I_CAL_VERSION_PROPERTY);
  if(!version || i_cal_component_count_properties(calendar,I_CAL_VERSION_PROPERTY)!=1 || g_strcmp0(i_cal_property_get_version(version),"2.0")) return invalid(error,_("Choose an iCalendar version 2.0 file"));
  if(!valid_zones(calendar,error)) return FALSE;
  return known_zones(calendar,calendar,error);
}
static void referenced_zones(ICalComponent *component,GHashTable *ids) {
  if(i_cal_component_isa(component)==I_CAL_VTIMEZONE_COMPONENT) return;
  ICalProperty *property=i_cal_component_get_first_property(component,I_CAL_ANY_PROPERTY);
  while(property) { g_autoptr(ICalParameter) tzid=i_cal_property_get_first_parameter(property,I_CAL_TZID_PARAMETER); if(tzid) g_hash_table_add(ids,g_strdup(i_cal_parameter_get_tzid(tzid))); g_object_unref(property); property=i_cal_component_get_next_property(component,I_CAL_ANY_PROPERTY); }
  ICalComponent *child=i_cal_component_get_first_component(component,I_CAL_ANY_COMPONENT);
  while(child) { referenced_zones(child,ids); g_object_unref(child); child=i_cal_component_get_next_component(component,I_CAL_ANY_COMPONENT); }
}
static void needed_zones(ICalComponent *resource,ICalComponent *calendar) {
  g_autoptr(GHashTable) ids=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL); referenced_zones(resource,ids);
  ICalComponent *zone=i_cal_component_get_first_component(calendar,I_CAL_VTIMEZONE_COMPONENT);
  while(zone) {
    g_autoptr(ICalProperty) property=i_cal_component_get_first_property(zone,I_CAL_TZID_PROPERTY);
    if(g_hash_table_contains(ids,i_cal_property_get_tzid(property))) { g_autoptr(ICalComponent) copy=cwc_component_clone(zone); i_cal_component_add_component(resource,copy); }
    g_object_unref(zone); zone=i_cal_component_get_next_component(calendar,I_CAL_VTIMEZONE_COMPONENT);
  }
}
GPtrArray *cwc_ical_import_parse(const gchar *text, gsize length, GError **error) {
  g_autofree gchar *input=framed(text,length,error); if(!input) return NULL;
  g_autoptr(ICalComponent) calendar=i_cal_component_new_from_string(input);
  if(!calendar || i_cal_component_isa(calendar)!=I_CAL_VCALENDAR_COMPONENT || i_cal_component_count_errors(calendar)) { invalid(error,_("Correct the iCalendar syntax errors")); return NULL; }
  cwc_people_restore_resource(calendar,input); cwc_people_restore_local(calendar);
  if(!valid_zones(calendar,error)) return NULL;
  if(!i_cal_component_count_properties(calendar,I_CAL_PRODID_PROPERTY)) { g_autoptr(ICalProperty) prodid=i_cal_property_new_prodid("-//Clock with CalDAV//EN"); i_cal_component_add_property(calendar,prodid); }
  g_autoptr(ICalProperty) method=i_cal_component_get_first_property(calendar,I_CAL_METHOD_PROPERTY);
  if(i_cal_component_count_properties(calendar,I_CAL_METHOD_PROPERTY)>1 || (method && i_cal_property_get_method(method)!=I_CAL_METHOD_PUBLISH)) { invalid(error,_("Meeting messages require the scheduling workflow")); return NULL; }
  cwc_component_remove_properties(calendar,I_CAL_METHOD_PROPERTY);
  g_autoptr(ICalTime) now=i_cal_time_new_from_timet_with_zone(g_get_real_time()/G_USEC_PER_SEC,FALSE,i_cal_timezone_get_utc_timezone());
  ICalComponent *event=i_cal_component_get_first_component(calendar,I_CAL_VEVENT_COMPONENT);
  while(event) {
    if(!i_cal_component_count_properties(event,I_CAL_DTSTAMP_PROPERTY)) i_cal_component_set_dtstamp(event,now);
    const gchar *internal[]={"X-CWC-PENDING-ID","X-CWC-PENDING-STATE","X-EVOLUTION-CALDAV-ETAG"};
    for(guint k=0;k<G_N_ELEMENTS(internal);k++) e_cal_util_component_remove_x_property(event,internal[k]);
    g_object_unref(event); event=i_cal_component_get_next_component(calendar,I_CAL_VEVENT_COMPONENT);
  }
  /* Build a fresh container: removing cloned VTIMEZONE children can leave
   * libical's lazily populated timezone index pointing at removed definitions. */
  g_autoptr(ICalComponent) header=i_cal_component_new_vcalendar(); ICalComponent *comp;
  ICalProperty *property=i_cal_component_get_first_property(calendar,I_CAL_ANY_PROPERTY);
  while(property) { g_autoptr(ICalProperty) copy=cwc_property_clone(property); i_cal_component_add_property(header,copy); g_object_unref(property); property=i_cal_component_get_next_property(calendar,I_CAL_ANY_PROPERTY); }
  comp=i_cal_component_get_first_component(calendar,I_CAL_ANY_COMPONENT);
  while(comp) {
    ICalComponentKind kind=i_cal_component_isa(comp);
    if(kind!=I_CAL_VEVENT_COMPONENT && kind!=I_CAL_VTIMEZONE_COMPONENT) { g_autoptr(ICalComponent) copy=cwc_component_clone(comp); i_cal_component_add_component(header,copy); }
    g_object_unref(comp); comp=i_cal_component_get_next_component(calendar,I_CAL_ANY_COMPONENT);
  }
  g_autoptr(GPtrArray) resources=g_ptr_array_new_with_free_func(g_object_unref);
  g_autoptr(GHashTable) by_uid=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
  comp=i_cal_component_get_first_component(calendar,I_CAL_VEVENT_COMPONENT);
  while(comp) {
    const gchar *uid=i_cal_component_get_uid(comp);
    if(!uid || !*uid) { g_object_unref(comp); invalid(error,_("A valid event UID is required")); return NULL; }
    ICalComponent *resource=g_hash_table_lookup(by_uid,uid);
    if(!resource) { resource=cwc_component_clone(header); g_hash_table_insert(by_uid,g_strdup(uid),resource); g_ptr_array_add(resources,resource); }
    g_autoptr(ICalComponent) copy=cwc_component_clone(comp); i_cal_component_add_component(resource,copy); g_object_unref(comp); comp=i_cal_component_get_next_component(calendar,I_CAL_VEVENT_COMPONENT);
  }
  if(!resources->len) { invalid(error,_("The file contains no events")); return NULL; }
  for(guint i=0;i<resources->len;i++) {
    needed_zones(resources->pdata[i],calendar);
    g_autoptr(ICalComponent) identity=cwc_ical_resource_identity(resources->pdata[i]);
    if(!cwc_ical_resource_validate(resources->pdata[i],i_cal_component_get_uid(identity),error)) return NULL;
  }
  return g_steal_pointer(&resources);
}
void cwc_ical_resource_set_uid(ICalComponent *calendar, const gchar *uid) {
  ICalComponent *comp=i_cal_component_get_first_component(calendar,I_CAL_VEVENT_COMPONENT);
  while(comp) { i_cal_component_set_uid(comp,uid); g_object_unref(comp); comp=i_cal_component_get_next_component(calendar,I_CAL_VEVENT_COMPONENT); }
}
ICalComponent *cwc_ical_resource_preview(ECalClient *client, ICalComponent *resource, const gchar *operation) {
  ICalComponent *preview=cwc_component_clone(resource); g_autoptr(GHashTable) ids=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,g_free);
  ICalComponent *comp=i_cal_component_get_first_component(preview,I_CAL_VTIMEZONE_COMPONENT);
  while(comp) {
    g_autoptr(ICalProperty) property=i_cal_component_get_first_property(comp,I_CAL_TZID_PROPERTY); const gchar *id=i_cal_property_get_tzid(property);
    g_autofree gchar *mapped=g_strdup_printf("cwc-pending-%s/%s",operation,id); g_hash_table_insert(ids,g_strdup(id),g_strdup(mapped)); i_cal_property_set_tzid(property,mapped);
    ICalTimezone *zone=i_cal_timezone_new(); g_autoptr(ICalComponent) copy=cwc_component_clone(comp); i_cal_timezone_set_component(zone,copy);
    e_timezone_cache_add_timezone(E_TIMEZONE_CACHE(client),zone); g_object_unref(zone); g_object_unref(comp); comp=i_cal_component_get_next_component(preview,I_CAL_VTIMEZONE_COMPONENT);
  }
  cwc_component_remap_tzids(preview,ids); return preview;
}
