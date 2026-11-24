/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "calendar/bundle.h"
#include "calendar/import.h"
#include <libical/ical.h>
#include <glib/gi18n-lib.h>
static gboolean invalid(GError **error,const gchar *text) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,text); return FALSE; }
static gchar *signature(ICalComponent *component) {
  g_autoptr(ICalComponent) copy=cwc_component_clone(component); cwc_component_remove_properties(copy,I_CAL_TZID_PROPERTY);
  icalcomponent_normalize(i_cal_object_get_native(I_CAL_OBJECT(copy))); return cwc_component_serialize(copy);
}
static void references(ICalComponent *component,GHashTable *ids) {
  if(i_cal_component_isa(component)==I_CAL_VTIMEZONE_COMPONENT) return;
  ICalProperty *property=i_cal_component_get_first_property(component,I_CAL_ANY_PROPERTY);
  while(property) { g_autoptr(ICalParameter) tzid=i_cal_property_get_first_parameter(property,I_CAL_TZID_PARAMETER); if(tzid) g_hash_table_add(ids,g_strdup(i_cal_parameter_get_tzid(tzid))); g_object_unref(property); property=i_cal_component_get_next_property(component,I_CAL_ANY_PROPERTY); }
  ICalComponent *child=i_cal_component_get_first_component(component,I_CAL_ANY_COMPONENT);
  while(child) { references(child,ids); g_object_unref(child); child=i_cal_component_get_next_component(component,I_CAL_ANY_COMPONENT); }
}
static gboolean complete_zones(ICalComponent *resource,GError **error) {
  g_autoptr(GHashTable) ids=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL),defined=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
  references(resource,ids); ICalComponent *zone=i_cal_component_get_first_component(resource,I_CAL_VTIMEZONE_COMPONENT);
  while(zone) {
    g_autoptr(ICalProperty) property=i_cal_component_get_first_property(zone,I_CAL_TZID_PROPERTY); const gchar *id=property ? i_cal_property_get_tzid(property) : NULL;
    if(!id || !*id || g_hash_table_contains(defined,id)) { g_object_unref(zone); return invalid(error,_("Each time zone requires one distinct TZID")); }
    g_hash_table_add(defined,g_strdup(id)); g_object_unref(zone); zone=i_cal_component_get_next_component(resource,I_CAL_VTIMEZONE_COMPONENT);
  }
  GHashTableIter iter; gpointer id; g_hash_table_iter_init(&iter,ids);
  while(g_hash_table_iter_next(&iter,&id,NULL)) if(!g_hash_table_contains(defined,id)) {
    ICalTimezone *builtin=i_cal_timezone_get_builtin_timezone(id); if(!builtin) builtin=i_cal_timezone_get_builtin_timezone_from_tzid(id);
    if(!builtin) { g_set_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The file does not define time zone %s"),(gchar *)id); return FALSE; }
    g_autoptr(ICalComponent) definition=i_cal_timezone_get_component(builtin); g_autoptr(ICalComponent) copy=cwc_component_clone(definition);
    g_autoptr(ICalProperty) property=i_cal_component_get_first_property(copy,I_CAL_TZID_PROPERTY); i_cal_property_set_tzid(property,id); i_cal_component_add_component(resource,copy);
  }
  return TRUE;
}
static gint order(gconstpointer a,gconstpointer b) {
  g_autoptr(ICalComponent) left=cwc_ical_resource_identity(*(ICalComponent *const *)a),right=cwc_ical_resource_identity(*(ICalComponent *const *)b);
  return g_strcmp0(i_cal_component_get_uid(left),i_cal_component_get_uid(right));
}
static gchar *property_key(ICalProperty *property) { g_autoptr(ICalComponent) wrapper=i_cal_component_new_vcalendar(); g_autoptr(ICalProperty) copy=cwc_property_clone(property); i_cal_component_add_property(wrapper,copy); return cwc_component_serialize(wrapper); }
ICalComponent *cwc_ical_bundle(const GPtrArray *input,GError **error) {
  g_autoptr(GPtrArray) resources=g_ptr_array_new_with_free_func(g_object_unref);
  g_autoptr(GHashTable) reserved=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL),uids=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
  for(guint i=0;input && i<input->len;i++) {
    ICalComponent *source=input->pdata[i];
    if(!source || i_cal_component_isa(source)!=I_CAL_VCALENDAR_COMPONENT || i_cal_component_count_errors(source)) { invalid(error,_("The calendar contains invalid resources")); return NULL; }
    g_autoptr(ICalComponent) resource=cwc_component_clone(source),identity=cwc_ical_resource_identity(resource);
    const gchar *uid=identity ? i_cal_component_get_uid(identity) : NULL;
    if(!uid || !*uid || g_hash_table_contains(uids,uid)) { invalid(error,_("Several resources use the same event UID")); return NULL; }
    g_hash_table_add(uids,g_strdup(uid));
    if(!complete_zones(resource,error) || !cwc_ical_resource_validate(resource,uid,error)) return NULL;
    ICalComponent *zone=i_cal_component_get_first_component(resource,I_CAL_VTIMEZONE_COMPONENT);
    while(zone) { g_autoptr(ICalProperty) property=i_cal_component_get_first_property(zone,I_CAL_TZID_PROPERTY); g_hash_table_add(reserved,g_strdup(i_cal_property_get_tzid(property))); g_object_unref(zone); zone=i_cal_component_get_next_component(resource,I_CAL_VTIMEZONE_COMPONENT); }
    g_ptr_array_add(resources,g_steal_pointer(&resource));
  }
  g_ptr_array_sort(resources,order);
  g_autoptr(ICalComponent) output=i_cal_component_new_vcalendar(); g_autoptr(ICalProperty) version=i_cal_property_new_version("2.0"),prodid=i_cal_property_new_prodid("-//Clock with CalDAV//EN"); i_cal_component_add_property(output,version); i_cal_component_add_property(output,prodid);
  g_autoptr(GHashTable) definitions=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,g_free),properties=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
  g_autofree gchar *scale=NULL;
  for(guint i=0;i<resources->len;i++) {
    ICalComponent *resource=resources->pdata[i]; g_autoptr(ICalComponent) identity=cwc_ical_resource_identity(resource); const gchar *uid=i_cal_component_get_uid(identity);
    g_autoptr(GHashTable) ids=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,g_free);
    ICalComponent *zone=i_cal_component_get_first_component(resource,I_CAL_VTIMEZONE_COMPONENT);
    while(zone) {
      g_autoptr(ICalProperty) id_property=i_cal_component_get_first_property(zone,I_CAL_TZID_PROPERTY); const gchar *old=i_cal_property_get_tzid(id_property);
      g_autofree gchar *definition=signature(zone),*chosen=g_strdup(old); const gchar *known=g_hash_table_lookup(definitions,chosen);
      if(known && g_strcmp0(known,definition)) {
        g_autofree gchar *digest=g_compute_checksum_for_string(G_CHECKSUM_SHA256,definition,-1); guint suffix=0;
        do { g_free(chosen); chosen=suffix ? g_strdup_printf("urn:cwc:tz:%s-%u",digest,suffix) : g_strdup_printf("urn:cwc:tz:%s",digest); suffix++; known=g_hash_table_lookup(definitions,chosen); } while(g_hash_table_contains(reserved,chosen) || (known && g_strcmp0(known,definition)));
      }
      if(g_strcmp0(old,chosen)) g_hash_table_insert(ids,g_strdup(old),g_strdup(chosen));
      if(!g_hash_table_contains(definitions,chosen)) { g_autoptr(ICalComponent) copy=cwc_component_clone(zone); g_autoptr(ICalProperty) property=i_cal_component_get_first_property(copy,I_CAL_TZID_PROPERTY); i_cal_property_set_tzid(property,chosen); i_cal_component_add_component(output,copy); g_hash_table_insert(definitions,g_strdup(chosen),g_strdup(definition)); }
      g_object_unref(zone); zone=i_cal_component_get_next_component(resource,I_CAL_VTIMEZONE_COMPONENT);
    }
    cwc_component_remap_tzids(resource,ids);
    ICalProperty *property=i_cal_component_get_first_property(resource,I_CAL_ANY_PROPERTY);
    while(property) {
      ICalPropertyKind kind=i_cal_property_isa(property);
      if(kind==I_CAL_METHOD_PROPERTY) { g_object_unref(property); invalid(error,_("Stored calendar resources must use ordinary calendar data")); return NULL; }
      if(kind==I_CAL_CALSCALE_PROPERTY) { const gchar *value=i_cal_property_get_calscale(property); if(!value || !*value || (scale && g_ascii_strcasecmp(scale,value))) { g_object_unref(property); invalid(error,_("The resources use different calendar scales")); return NULL; } if(scale) { g_object_unref(property); property=i_cal_component_get_next_property(resource,I_CAL_ANY_PROPERTY); continue; } scale=g_strdup(value); }
      if(kind!=I_CAL_VERSION_PROPERTY && kind!=I_CAL_PRODID_PROPERTY) { g_autofree gchar *key=property_key(property); if(!g_hash_table_contains(properties,key)) { g_autoptr(ICalProperty) copy=cwc_property_clone(property); i_cal_component_add_property(output,copy); g_hash_table_add(properties,g_strdup(key)); } }
      g_object_unref(property); property=i_cal_component_get_next_property(resource,I_CAL_ANY_PROPERTY);
    }
    g_autoptr(GHashTable) rids=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
    ICalComponent *event=i_cal_component_get_first_component(resource,I_CAL_ANY_COMPONENT);
    while(event) {
      ICalComponentKind kind=i_cal_component_isa(event);
      if(kind!=I_CAL_VTIMEZONE_COMPONENT && kind!=I_CAL_VEVENT_COMPONENT) { g_object_unref(event); invalid(error,_("This export view handles event calendars (VEVENT)")); return NULL; }
      if(kind==I_CAL_VEVENT_COMPONENT) {
        g_autofree gchar *rid=cwc_component_rid(event); const gchar *key=rid ?: "";
        if(g_strcmp0(i_cal_component_get_uid(event),uid) || g_hash_table_contains(rids,key)) { g_object_unref(event); invalid(error,_("The calendar contains ambiguous event resources")); return NULL; }
        g_hash_table_add(rids,g_strdup(key)); g_autoptr(ICalComponent) copy=cwc_component_clone(event); e_cal_util_component_remove_x_property(copy,"X-EVOLUTION-CALDAV-ETAG"); i_cal_component_add_component(output,copy);
      }
      g_object_unref(event); event=i_cal_component_get_next_component(resource,I_CAL_ANY_COMPONENT);
    }
  }
  return g_steal_pointer(&output);
}
