/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "calendar/overlay.h"
#include "backends/edit.h"
#include "calendar/revision.h"
#include "calendar/recurrence.h"
#include "calendar/people.h"
#include "calendar/meeting.h"
#include "backends/dav-collections.h"
#include "backends/source-settings.h"
#include "backends/resource-cache.h"
#include <glib/gi18n-lib.h>
void cwc_edit_version_free(CwcEditVersion *version) {
  if (!version) return;
  g_clear_object(&version->component); g_free(version->revision); g_free(version->schedule_tag); g_free(version);
}
gboolean cwc_calendar_refresh_for_edit(ECalClient *client, GCancellable *cancel, GError **error) {
  return !e_client_is_online(E_CLIENT(client)) || !e_client_check_refresh_supported(E_CLIENT(client)) || e_client_refresh_sync(E_CLIENT(client), cancel, error);
}
static GPtrArray *family(ECalClient *client, const gchar *uid, GCancellable *cancel, GError **error) {
  GSList *objects = NULL;
  if (!e_cal_client_get_objects_for_uid_sync(client, uid, &objects, cancel, error)) return NULL;
  GPtrArray *result = g_ptr_array_new_with_free_func(g_object_unref);
  for (GSList *it = objects; it; it = it->next) {
    ICalComponent *copy=cwc_component_clone(e_cal_component_get_icalcomponent(it->data)); if(cwc_calendar_is_local(client)) cwc_people_restore_local(copy); g_ptr_array_add(result,copy);
  }
  g_slist_free_full(objects, g_object_unref); return result;
}
typedef struct { const gchar *uid, *marker; ECalClient *client; GPtrArray *objects; ICalComponent *calendar; GHashTable *responses; gchar *href, *etag, *text, *schedule_tag; GError *error; } Remote;
static void remote_free(Remote *remote) {
  g_clear_pointer(&remote->responses,g_hash_table_unref); g_ptr_array_unref(remote->objects); g_clear_object(&remote->calendar); g_free(remote->href); g_free(remote->etag); g_free(remote->text); g_free(remote->schedule_tag); g_clear_error(&remote->error); g_free(remote);
}
G_DEFINE_AUTOPTR_CLEANUP_FUNC(Remote, remote_free)
static gboolean is_dav(ECalClient *client) {
  ESource *source = e_client_get_source(E_CLIENT(client));
  return !g_strcmp0(e_source_backend_get_backend_name(e_source_get_extension(source, E_SOURCE_EXTENSION_CALENDAR)), "caldav");
}
static gboolean register_zones(ECalClient *client, ICalComponent *calendar, GError **error) {
  ICalComponent *timezone = i_cal_component_get_first_component(calendar, I_CAL_VTIMEZONE_COMPONENT);
  while (timezone) {
    ICalTimezone *zone = i_cal_timezone_new(); g_autoptr(ICalComponent) copy = cwc_component_clone(timezone);
    gboolean valid = i_cal_timezone_set_component(zone, copy);
    if (valid) e_timezone_cache_add_timezone(E_TIMEZONE_CACHE(client), zone);
    g_object_unref(zone); g_object_unref(timezone);
    if (!valid) { g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("The server returned an invalid time zone")); return FALSE; }
    timezone = i_cal_component_get_next_component(calendar, I_CAL_VTIMEZONE_COMPONENT);
  }
  return TRUE;
}
/* The property is an HTTP opaque-tag, including its quotes. Read all
 * successful propstat blocks of this response: optional properties can be
 * returned separately from calendar-data, in either order. */
static gboolean schedule_tag(xmlNode *prop, gchar **result, GError **error) {
  for (xmlNode *block = prop->parent->parent->children; block; block = block->next) {
    if (!e_xml_is_element_name(block, E_WEBDAV_NS_DAV, "propstat")) continue;
    const gchar *status = (const gchar *)e_xml_find_child_and_get_text(block, E_WEBDAV_NS_DAV, "status");
    guint code = 0;
    if (!status || !soup_headers_parse_status_line(status, NULL, &code, NULL) || code != 200) continue;
    xmlNode *properties = e_xml_find_child(block, E_WEBDAV_NS_DAV, "prop");
    for (xmlNode *item = properties ? properties->children : NULL; item; item = item->next) {
      if (!e_xml_is_element_name(item, E_WEBDAV_NS_CALDAV, "schedule-tag")) continue;
      const gchar *value = (const gchar *)e_xml_get_node_text(item);
      gboolean valid = !*result && cwc_meeting_tag_valid(value);
      for (xmlNode *child = item->children; valid && child; child = child->next)
        if (child->type == XML_ELEMENT_NODE) valid = FALSE;
      if (!valid) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("The server returned an invalid scheduling tag")); return FALSE;
      }
      *result = g_strdup(value);
    }
  }
  return TRUE;
}
static gchar *resource_text(xmlNode *node,GError **error) {
  GString *text=g_string_new(NULL);
  for(xmlNode *part=node->children;part;part=part->next) {
    if(part->type==XML_TEXT_NODE || part->type==XML_CDATA_SECTION_NODE) g_string_append(text,(const gchar *)(part->content ?: BAD_CAST ""));
    else if(part->type!=XML_COMMENT_NODE) { g_string_free(text,TRUE); g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The server returned invalid calendar data")); return NULL; }
  }
  return g_string_free(text,FALSE);
}
static gboolean resource_status(xmlNode *node,const gchar *href,GError **error) {
  g_autofree gchar *text=node ? resource_text(node,error):NULL; if(error && *error) return FALSE;
  guint code=0;
  if(!text || !soup_headers_parse_status_line(g_strstrip(text),NULL,&code,NULL)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The server returned invalid calendar data")); return FALSE; }
  if(code==200) return TRUE;
  g_set_error(error,E_SOUP_SESSION_ERROR,code,_("Reading calendar resource %s failed (HTTP %u)"),href,code); return FALSE;
}
/* Required properties may be split across successful propstat blocks. Failed
 * calendar-data or ETag properties keep the query indeterminate. Optional
 * schedule-tag failures use ETag. */
static gchar *resource_property(xmlNode *response,const gchar *space,const gchar *name,const gchar *href,GError **error) {
  g_autofree gchar *result=NULL;
  for(xmlNode *block=response->children;block;block=block->next) {
    if(!e_xml_is_element_name(block,E_WEBDAV_NS_DAV,"propstat")) continue;
    xmlNode *prop=e_xml_find_child(block,E_WEBDAV_NS_DAV,"prop");
    for(xmlNode *item=prop ? prop->children:NULL;item;item=item->next) {
      if(!e_xml_is_element_name(item,space,name)) continue;
      if(result) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The server returned invalid calendar data")); return NULL; }
      if(!resource_status(e_xml_find_child(block,E_WEBDAV_NS_DAV,"status"),href,error)) return NULL;
      result=resource_text(item,error); if(!result) return NULL;
    }
  }
  if(!result) g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The server returned invalid calendar data"));
  return g_steal_pointer(&result);
}
static gboolean resource(EWebDAVSession *session, xmlNode *node,
#if EDS_CHECK_VERSION(3, 46, 0)
                         const GUri *request,
#else
                         const SoupURI *request,
#endif
                         const gchar *href, guint status G_GNUC_UNUSED, gpointer data) {
  Remote *remote = data; if (remote->error) return FALSE;
  xmlNode *response=e_xml_is_element_name(node,E_WEBDAV_NS_DAV,"prop") ? node->parent->parent:node->parent;
  if(g_hash_table_contains(remote->responses,response)) return TRUE;
  g_hash_table_add(remote->responses,response);
  if(!e_xml_is_element_name(response,E_WEBDAV_NS_DAV,"response")) { g_set_error_literal(&remote->error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The server returned invalid calendar data")); return FALSE; }
  xmlNode *overall=e_xml_find_child(response,E_WEBDAV_NS_DAV,"status"); if(overall && !resource_status(overall,href,&remote->error)) return FALSE;
  g_autofree gchar *text=resource_property(response,E_WEBDAV_NS_CALDAV,"calendar-data",href,&remote->error); if(!text) return FALSE;
  g_autofree gchar *etag=resource_property(response,E_WEBDAV_NS_DAV,"getetag",href,&remote->error); if(!etag) return FALSE;
  g_autoptr(ICalComponent) calendar = i_cal_component_new_from_string(text);
  if (!calendar || i_cal_component_count_errors(calendar)) {
    g_set_error_literal(&remote->error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("The server returned invalid calendar data")); return FALSE;
  }
  cwc_people_restore_resource(calendar,text);
  if (!register_zones(remote->client, calendar, &remote->error)) return FALSE;
  if (!etag || !*etag || g_str_has_prefix(etag, "W/")) {
    g_set_error_literal(&remote->error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, _("Editing requires a strong server ETag")); return FALSE;
  }
  e_webdav_session_util_maybe_dequote(etag);
  ICalComponent *comp = i_cal_component_isa(calendar) == I_CAL_VEVENT_COMPONENT ? g_object_ref(calendar) : i_cal_component_get_first_component(calendar, I_CAL_VEVENT_COMPONENT);
  gboolean matched = FALSE;
  while (comp) {
    g_autofree gchar *marker = remote->marker ? e_cal_util_component_dup_x_property(comp, "X-CWC-OPERATION-ID") : NULL;
    if (remote->marker ? !g_strcmp0(marker, remote->marker) : !g_strcmp0(i_cal_component_get_uid(comp), remote->uid)) {
      g_autoptr(ICalComponent) copy = cwc_component_clone(comp);
      e_cal_util_component_set_x_property(copy, "X-EVOLUTION-CALDAV-ETAG", etag); g_ptr_array_add(remote->objects, g_steal_pointer(&copy)); matched = TRUE;
    }
    g_object_unref(comp); comp = i_cal_component_isa(calendar) == I_CAL_VEVENT_COMPONENT ? NULL : i_cal_component_get_next_component(calendar, I_CAL_VEVENT_COMPONENT);
  }
  if (matched) {
    g_autofree gchar *full_href = e_webdav_session_ensure_full_uri(session, request, href);
    if (remote->href && g_strcmp0(remote->href, full_href)) {
      g_set_error_literal(&remote->error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("Several server resources use the same event UID")); return FALSE;
    }
    g_clear_pointer(&remote->schedule_tag, g_free);
    xmlNode *first_block=e_xml_find_child(response,E_WEBDAV_NS_DAV,"propstat"),*first_prop=e_xml_find_child(first_block,E_WEBDAV_NS_DAV,"prop");
    if (first_prop && !schedule_tag(first_prop, &remote->schedule_tag, &remote->error)) return FALSE;
    g_clear_object(&remote->calendar); remote->calendar = cwc_component_clone(calendar);
    g_free(remote->href); remote->href = g_steal_pointer(&full_href);
    g_free(remote->etag); remote->etag = g_strdup(etag);
    g_free(remote->text); remote->text = g_strdup(text);
  }
  return TRUE;
}
static Remote *remote_query(ECalClient *client, const gchar *uid, const gchar *marker, GCancellable *cancel, GError **error) {
  g_autoptr(ESourceRegistry) registry = cwc_registry_open(cancel, error); if (!registry) return NULL;
  ESource *source = e_client_get_source(E_CLIENT(client));
  g_autoptr(EWebDAVSession) session = cwc_dav_session_open(registry, source, cancel, error); if (!session) return NULL;
  g_autoptr(CwcSourceSettings) settings = cwc_source_settings_read(registry, source);
  g_autoptr(EXmlDocument) xml = e_xml_document_new(E_WEBDAV_NS_CALDAV, "calendar-query");
  e_xml_document_add_namespaces(xml, "D", E_WEBDAV_NS_DAV, NULL);
  e_xml_document_start_element(xml, E_WEBDAV_NS_DAV, "prop");
  e_xml_document_add_empty_element(xml, E_WEBDAV_NS_DAV, "getetag"); e_xml_document_add_empty_element(xml, E_WEBDAV_NS_CALDAV, "calendar-data");
  e_xml_document_add_empty_element(xml, E_WEBDAV_NS_CALDAV, "schedule-tag"); e_xml_document_end_element(xml);
  e_xml_document_start_element(xml, NULL, "filter"); e_xml_document_start_element(xml, NULL, "comp-filter"); e_xml_document_add_attribute(xml, NULL, "name", "VCALENDAR");
  e_xml_document_start_element(xml, NULL, "comp-filter"); e_xml_document_add_attribute(xml, NULL, "name", "VEVENT");
  e_xml_document_start_element(xml, NULL, "prop-filter"); e_xml_document_add_attribute(xml, NULL, "name", marker ? "X-CWC-OPERATION-ID" : "UID");
  e_xml_document_start_element(xml, NULL, "text-match"); e_xml_document_add_attribute(xml, NULL, "collation", "i;octet"); e_xml_document_write_string(xml, marker ?: uid);
  for (guint i = 0; i < 5; i++) e_xml_document_end_element(xml);
  Remote *remote = g_new0(Remote, 1); remote->uid = uid; remote->marker = marker; remote->client = client; remote->objects = g_ptr_array_new_with_free_func(g_object_unref); remote->responses=g_hash_table_new(g_direct_hash,g_direct_equal);
  if (!e_webdav_session_report_sync(session, settings->url, E_WEBDAV_DEPTH_THIS_AND_CHILDREN, xml, resource, remote, NULL, NULL, cancel, error)) { remote_free(remote); return NULL; }
  if (remote->error) { g_propagate_error(error, g_steal_pointer(&remote->error)); remote_free(remote); return NULL; }
  return remote;
}
static Remote *remote_family(ECalClient *client, const gchar *uid, GCancellable *cancel, GError **error) { return remote_query(client, uid, NULL, cancel, error); }
CwcEditVersion *cwc_calendar_receipt(ECalClient *client, const gchar *id, GCancellable *cancel, GError **error) {
  g_autoptr(GPtrArray) objects = NULL;
  if (is_dav(client)) {
    g_autoptr(Remote) remote = remote_query(client, NULL, id, cancel, error); if (!remote) return NULL;
    objects = g_ptr_array_ref(remote->objects);
  } else {
    GSList *list = NULL;
    if (!e_cal_client_get_object_list_sync(client, "#t", &list, cancel, error)) return NULL;
    objects = g_ptr_array_new_with_free_func(g_object_unref);
    for (GSList *it = list; it; it = it->next) {
      g_autofree gchar *marker = e_cal_util_component_dup_x_property(it->data, "X-CWC-OPERATION-ID");
      if (!g_strcmp0(marker, id)) { ICalComponent *copy=cwc_component_clone(it->data); if(cwc_calendar_is_local(client)) cwc_people_restore_local(copy); g_ptr_array_add(objects,copy); }
    }
    g_slist_free_full(list, g_object_unref);
  }
  CwcEditVersion *result = g_new0(CwcEditVersion, 1);
  if (objects->len) { result->component = cwc_component_clone(objects->pdata[0]); result->revision = cwc_family_revision_for_source(e_client_get_source(E_CLIENT(client)), objects); }
  return result;
}
static GPtrArray *latest_family(ECalClient *client, const gchar *uid, GCancellable *cancel, GError **error) {
  if (!is_dav(client)) return family(client, uid, cancel, error);
  g_autoptr(Remote) remote = remote_family(client, uid, cancel, error); if (!remote) return NULL;
  return g_ptr_array_ref(remote->objects);
}
static ICalComponent *master(const GPtrArray *objects) {
  for (guint i = 0; i < objects->len; i++) if (!e_cal_util_component_is_instance(objects->pdata[i])) return objects->pdata[i];
  return NULL;
}
CwcEditVersion *cwc_calendar_edit_version(ECalClient *client, ICalComponent *identity, ECalObjModType scope, GCancellable *cancel, GError **error) {
  g_autoptr(GError) local_error = NULL;
  CwcEditVersion *result = g_new0(CwcEditVersion, 1);
  g_autoptr(GPtrArray) objects = NULL;
  if (is_dav(client)) {
    g_autoptr(Remote) remote = remote_family(client, i_cal_component_get_uid(identity), cancel, &local_error);
    if (remote) { objects = g_ptr_array_ref(remote->objects); result->schedule_tag = g_strdup(remote->schedule_tag); }
  } else objects = family(client, i_cal_component_get_uid(identity), cancel, &local_error);
  if (!objects) {
    if (g_error_matches(local_error, E_CAL_CLIENT_ERROR, E_CAL_CLIENT_ERROR_OBJECT_NOT_FOUND)) return result;
    g_propagate_error(error, g_steal_pointer(&local_error)); cwc_edit_version_free(result); return NULL;
  }
  if (!objects->len) return result;
  result->revision = cwc_family_revision_for_source(e_client_get_source(E_CLIENT(client)), objects);
  ICalComponent *base = master(objects);
  if (scope == E_CAL_OBJ_MOD_ALL || !e_cal_util_component_is_instance(identity)) result->component = base ? cwc_component_clone(base) : NULL;
  else {
    result->component = cwc_recurrence_find(client, objects, identity, cancel, error);
    if (error && *error) { cwc_edit_version_free(result); return NULL; }
    if (result->component && scope == E_CAL_OBJ_MOD_THIS) {
      ICalComponent *copy = cwc_component_single_instance(result->component); g_object_unref(result->component); result->component = copy;
    } else if (result->component && base) {
      const ICalPropertyKind kinds[] = {I_CAL_RRULE_PROPERTY, I_CAL_RDATE_PROPERTY, I_CAL_EXRULE_PROPERTY, I_CAL_EXDATE_PROPERTY};
      for (guint i = 0; i < G_N_ELEMENTS(kinds); i++) {
        cwc_component_remove_properties(result->component, kinds[i]);
        ICalProperty *prop = i_cal_component_get_first_property(base, kinds[i]);
        while (prop) {
          g_autoptr(ICalProperty) copy = cwc_property_clone(prop); i_cal_component_add_property(result->component, copy); g_object_unref(prop);
          prop = i_cal_component_get_next_property(base, kinds[i]);
        }
      }
    }
  }
  return result;
}
static gboolean refresh_due(ECalClient *client, gint64 *next, GCancellable *cancel, GError **error) {
  gint64 now = g_get_monotonic_time(); if (now < *next) return TRUE;
  /* EDS coalesces refresh requests while an earlier refresh is running. */
  if (!cwc_calendar_refresh_for_edit(client, cancel, error)) return FALSE;
  *next = g_get_monotonic_time() + G_TIME_SPAN_SECOND; return TRUE;
}
static GPtrArray *check(ECalClient *client, ICalComponent *comp, const gchar *expected, GCancellable *cancel, GError **error) {
  if (!expected) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, _("Reload the event before saving changes")); return NULL;
  }
  g_autoptr(GError) local_error = NULL;
  GPtrArray *objects = latest_family(client, i_cal_component_get_uid(comp), cancel, &local_error);
  if (!objects && !g_error_matches(local_error, E_CAL_CLIENT_ERROR, E_CAL_CLIENT_ERROR_OBJECT_NOT_FOUND)) {
    g_propagate_error(error, g_steal_pointer(&local_error)); return NULL;
  }
  g_autofree gchar *revision = objects && objects->len ? cwc_family_revision_for_source(e_client_get_source(E_CLIENT(client)), objects) : NULL;
  if (g_strcmp0(revision, expected)) {
    if (objects) g_ptr_array_unref(objects);
    g_set_error_literal(error, E_CLIENT_ERROR, E_CLIENT_ERROR_OUT_OF_SYNC, _("The event changed while it was being edited")); return NULL;
  }
  if (is_dav(client)) {
    g_ptr_array_unref(objects);
    gint64 until = g_get_monotonic_time() + 5*G_USEC_PER_SEC;
    gint64 next_refresh = 0;
    do {
      g_clear_error(&local_error);
      objects = family(client, i_cal_component_get_uid(comp), cancel, &local_error);
      if (objects) {
        g_autofree gchar *cached = cwc_family_revision_for_source(e_client_get_source(E_CLIENT(client)), objects);
        if (!g_strcmp0(cached, expected)) return objects;
        g_ptr_array_unref(objects); objects = NULL;
      }
      if (cancel && g_cancellable_set_error_if_cancelled(cancel, error)) return NULL;
      if (!refresh_due(client, &next_refresh, cancel, error)) return NULL;
      g_usleep(50000);
    } while (g_get_monotonic_time() < until);
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT, _("Waiting for the calendar cache to refresh; retry saving")); return NULL;
  }
  return objects;
}
static Remote *saved_remote(ECalClient *client, const gchar *uid, CwcSavedResource *saved, GError **error) {
  g_autoptr(Remote) remote = g_new0(Remote, 1); remote->objects = g_ptr_array_new_with_free_func(g_object_unref);
  remote->calendar = i_cal_component_new_from_string(saved->text); remote->uid = uid; remote->client = client;
  cwc_people_restore_resource(remote->calendar,saved->text);
  if (!register_zones(client, remote->calendar, error)) return NULL;
  remote->etag = g_strdup(saved->etag); remote->text = g_strdup(saved->text);
  gboolean single = i_cal_component_isa(remote->calendar) == I_CAL_VEVENT_COMPONENT;
  ICalComponent *event = single ? g_object_ref(remote->calendar) : i_cal_component_get_first_component(remote->calendar, I_CAL_VEVENT_COMPONENT);
  while (event) {
    g_autoptr(ICalComponent) copy = cwc_component_clone(event);
    e_cal_util_component_set_x_property(copy, "X-EVOLUTION-CALDAV-ETAG", saved->etag); g_ptr_array_add(remote->objects, g_steal_pointer(&copy));
    g_object_unref(event); event = single ? NULL : i_cal_component_get_next_component(remote->calendar, I_CAL_VEVENT_COMPONENT);
  }
  return g_steal_pointer(&remote);
}
static void query_message(CwcQueryInfo *info, const GError *error) { if (info && error && !info->message) { info->message = g_strdup(error->message); info->error_domain=error->domain; info->error_code=error->code; } }
gboolean cwc_calendar_recover_cached(ECalClient *client, GPtrArray *objects, CwcQueryInfo *info, GCancellable *cancel, GError **error) {
  if (!is_dav(client)) {
    if(cwc_calendar_is_local(client)) for(guint k=0;k<objects->len;k++) cwc_people_restore_local(objects->pdata[k]);
    return TRUE;
  }
  g_autoptr(ESourceRegistry) registry = cwc_registry_open(cancel, error); if (!registry) return FALSE;
  ESource *source = e_client_get_source(E_CLIENT(client));
  g_autoptr(CwcSourceSettings) settings = cwc_source_settings_read(registry, source);
  g_autoptr(GHashTable) damaged = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  for (guint i = 0; i < objects->len; i++) {
    ICalComponent *component = objects->pdata[i]; const gchar *uid = i_cal_component_get_uid(component);
    if (uid && (i_cal_component_count_errors(component) || cwc_people_has_participants(component) || i_cal_component_count_properties(component, I_CAL_CATEGORIES_PROPERTY) || i_cal_component_count_properties(component,I_CAL_ATTACH_PROPERTY) || cwc_resource_cache_deleted_hint(e_source_get_uid(source), settings->url ?: "", settings->user, uid))) g_hash_table_add(damaged, g_strdup(uid));
  }
  if (!g_hash_table_size(damaged)) return TRUE;
  GHashTableIter iter; gpointer uid; g_hash_table_iter_init(&iter, damaged);
  while (g_hash_table_iter_next(&iter, &uid, NULL)) {
    if (cancel && g_cancellable_set_error_if_cancelled(cancel, error)) return FALSE;
    g_autofree gchar *etag = NULL; gboolean consistent = TRUE;
    for (guint i = 0; i < objects->len; i++) if (!g_strcmp0(i_cal_component_get_uid(objects->pdata[i]), uid)) {
      g_autofree gchar *value = e_cal_util_component_dup_x_property(objects->pdata[i], "X-EVOLUTION-CALDAV-ETAG");
      if (!value || !*value || (etag && strcmp(etag, value))) consistent = FALSE;
      if (!etag) etag = g_strdup(value);
    }
    g_autoptr(GError) cache_error = NULL;
    g_autoptr(CwcResourceCache) cache = cwc_resource_cache_open(e_source_get_uid(source), settings->url ?: "", settings->user, uid, cancel, &cache_error);
    if (g_error_matches(cache_error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) { g_propagate_error(error, g_steal_pointer(&cache_error)); return FALSE; }
    /* Removed source leases must never fetch or recreate saved data. */
    if (!cache && g_error_matches(cache_error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND)) { g_propagate_error(error, g_steal_pointer(&cache_error)); return FALSE; }
    g_autoptr(CwcSavedResource) latest = cache ? cwc_resource_cache_read(cache, NULL, NULL) : NULL;
    g_autoptr(CwcSavedResource) saved = latest && latest->deleted ? g_steal_pointer(&latest) : (cache && consistent && etag ? cwc_resource_cache_read(cache, etag, NULL) : NULL);
    g_autoptr(Remote) remote = NULL;
    if (saved && !saved->deleted) { remote = saved_remote(client, uid, saved, error); if (info) info->saved_copy = TRUE; }
    else {
      g_clear_pointer(&saved, cwc_saved_resource_free);
      g_autoptr(GError) network_error = NULL;
      remote = remote_family(client, uid, cancel, &network_error);
      if (!remote) {
        if (g_error_matches(network_error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) { g_propagate_error(error, g_steal_pointer(&network_error)); return FALSE; }
        saved = cache ? cwc_resource_cache_read(cache, NULL, NULL) : NULL;
        if (!saved) { g_propagate_error(error, g_steal_pointer(&network_error)); return FALSE; }
        remote = saved_remote(client, uid, saved, error); if (info) info->saved_copy = TRUE; query_message(info, network_error);
      } else if (cache) {
        gboolean stored = remote->objects->len ? cwc_resource_cache_store(cache, remote->etag, remote->text, &cache_error) : cwc_resource_cache_store_deleted(cache, etag, &cache_error);
        if (!stored) query_message(info, cache_error);
      }
    }
    if (!remote) return FALSE;
    query_message(info, cache_error);
    for (guint i = objects->len; i > 0; i--) if (!g_strcmp0(i_cal_component_get_uid(objects->pdata[i-1]), uid)) g_ptr_array_remove_index(objects, i-1);
    for (guint i = 0; i < remote->objects->len; i++) g_ptr_array_add(objects, cwc_component_clone(remote->objects->pdata[i]));
  }
  return TRUE;
}
static gboolean requires_direct_write(ICalComponent *component, const GPtrArray *cached) {
  if (cwc_people_has_participants(component) || i_cal_component_count_properties(component, I_CAL_CATEGORIES_PROPERTY) || i_cal_component_count_properties(component,I_CAL_ATTACH_PROPERTY)) return TRUE;
  for (guint i = 0; i < cached->len; i++) if (i_cal_component_count_errors(cached->pdata[i]) || cwc_people_has_participants(cached->pdata[i]) || i_cal_component_count_properties(cached->pdata[i], I_CAL_CATEGORIES_PROPERTY) || i_cal_component_count_properties(cached->pdata[i],I_CAL_ATTACH_PROPERTY)) return TRUE;
  /* Detect data which this libical version drops during the EDS write copy. */
  g_autoptr(ICalComponent) native = i_cal_component_clone(component);
  return !cwc_component_content_equal(component, native);
}
static gboolean change_complete_family(ECalClient *client, ICalComponent *comp, ECalObjModType scope, const gchar *expected, gboolean remove, const gchar *actor, CwcMeetingAction action, GCancellable *cancel, GError **error) {
  const gchar *uid = i_cal_component_get_uid(comp);
  g_autoptr(CwcFamily) current = cwc_calendar_family_read(client, uid, cancel, error); if (!current) return FALSE;
  if (g_strcmp0(current->revision, expected)) { g_set_error_literal(error, E_CLIENT_ERROR, E_CLIENT_ERROR_OUT_OF_SYNC, _("The event changed while it was being edited")); return FALSE; }
  g_autoptr(ICalComponent) base = e_cal_util_component_is_instance(comp) ? cwc_recurrence_find(client, current->family, comp, cancel, error) : (master(current->family) ? cwc_component_clone(master(current->family)) : NULL);
  if (error && *error) return FALSE;
  if(action && scope==E_CAL_OBJ_MOD_THIS && base) {
    ICalComponent *single=cwc_component_single_instance(base);g_set_object(&base,single);g_object_unref(single);
    g_autoptr(ICalProperty) rid=i_cal_component_get_first_property(base,I_CAL_RECURRENCEID_PROPERTY);if(rid) i_cal_property_remove_parameter_by_kind(rid,I_CAL_RANGE_PARAMETER);
  }
  CwcPending pending = {.calendar_uid=(gchar *)e_source_get_uid(e_client_get_source(E_CLIENT(client))), .scope=scope, .base=base, .draft=comp, .remove=remove};
  g_autoptr(GPtrArray) operations = g_ptr_array_new(), objects = g_ptr_array_new_with_free_func(g_object_unref);
  g_ptr_array_add(operations, &pending);
  for (guint i = 0; i < current->family->len; i++) g_ptr_array_add(objects, cwc_component_clone(current->family->pdata[i]));
  if (!cwc_overlay_apply(client, objects, operations, cancel, error)) return FALSE;

  if(action) for(guint i=0;i<objects->len;i++) {
    ICalComponent *original=NULL;g_autofree gchar *rid=cwc_component_rid(objects->pdata[i]);
    if(scope==E_CAL_OBJ_MOD_THIS) {g_autofree gchar *selected=cwc_component_rid(comp);if(g_strcmp0(rid,selected)) continue;}
    for(guint j=0;j<current->family->len;j++) {g_autofree gchar *id=cwc_component_rid(current->family->pdata[j]);if(!g_strcmp0(rid,id)) {original=current->family->pdata[j];break;}}
    if(!original) original=base;
    CwcEvent preview={.component=objects->pdata[i]};cwc_overlay_event(&preview);g_free(preview.pending_id);
    g_autoptr(ICalComponent) single_original=NULL;
    if(original && scope==E_CAL_OBJ_MOD_THIS) {single_original=cwc_component_single_instance(original);g_autoptr(ICalProperty) id=i_cal_component_get_first_property(single_original,I_CAL_RECURRENCEID_PROPERTY);if(id) i_cal_property_remove_parameter_by_kind(id,I_CAL_RANGE_PARAMETER);original=single_original;}
    if(original && action!=CWC_MEETING_CANCEL && i_cal_component_get_status(original)==I_CAL_STATUS_CANCELLED && i_cal_component_get_status(objects->pdata[i])==I_CAL_STATUS_CANCELLED) continue;
    if(!original) {g_set_error_literal(error,E_CLIENT_ERROR,E_CLIENT_ERROR_OUT_OF_SYNC,_("The event changed while it was being edited"));return FALSE;}
    ICalComponent *next=cwc_meeting_apply_people_delta(objects->pdata[i],original,base,comp,actor,action,error);if(!next) return FALSE;
    g_object_unref(objects->pdata[i]);objects->pdata[i]=next;
  }

  g_autofree gchar *operation = e_cal_util_component_dup_x_property(comp, "X-CWC-OPERATION-ID");
  g_autoptr(ICalTime) now = i_cal_time_new_current_with_zone(i_cal_timezone_get_utc_timezone());
  for (guint i = 0; i < objects->len; i++) {
    CwcEvent preview = {.component=objects->pdata[i]}; cwc_overlay_event(&preview); g_free(preview.pending_id);
    if (operation) e_cal_util_component_set_x_property(objects->pdata[i], "X-CWC-OPERATION-ID", operation);
    i_cal_component_set_dtstamp(objects->pdata[i], now);
    g_autoptr(ICalProperty) modified = i_cal_component_get_first_property(objects->pdata[i], I_CAL_LASTMODIFIED_PROPERTY);
    if (modified) i_cal_property_set_lastmodified(modified, now);
    else { g_autoptr(ICalProperty) added = i_cal_property_new_lastmodified(now); i_cal_component_add_property(objects->pdata[i], added); }
  }
  g_autoptr(ICalComponent) calendar = cwc_calendar_family_calendar(client, current->calendar, objects);
  if (!(action ? cwc_calendar_family_write_meeting(client,uid,calendar,expected,cancel,error):cwc_calendar_family_write(client, uid, calendar, expected, cancel, error))) return FALSE;
  return cwc_calendar_family_wait(client, uid, calendar, cancel, error);
}

gboolean cwc_calendar_save_meeting_revision(ECalClient *client,ICalComponent *comp,gboolean create,ECalObjModType scope,const gchar *expected,const gchar *actor,CwcMeetingAction action,GCancellable *cancel,GError **error) {
  if(!cwc_component_validate(comp,error)) return FALSE;
  if(!is_dav(client) || !action || (scope!=E_CAL_OBJ_MOD_ALL && scope!=E_CAL_OBJ_MOD_THIS)) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("Choose this occurrence or the entire series for this meeting action"));return FALSE;}
  if(!create) return change_complete_family(client,comp,scope,expected,FALSE,actor,action,cancel,error);
  const gchar *uid=i_cal_component_get_uid(comp);g_autoptr(CwcFamily) current=cwc_calendar_family_read(client,uid,cancel,error);if(!current) return FALSE;
  if(current->family->len) {g_set_error_literal(error,E_CAL_CLIENT_ERROR,E_CAL_CLIENT_ERROR_OBJECT_ID_ALREADY_EXISTS,_("An event with this UID already exists"));return FALSE;}
  g_autoptr(GPtrArray) objects=g_ptr_array_new();g_ptr_array_add(objects,comp);
  g_autoptr(ICalComponent) calendar=cwc_calendar_family_calendar(client,NULL,objects);
  return cwc_calendar_family_write_meeting(client,uid,calendar,NULL,cancel,error) && cwc_calendar_family_wait(client,uid,calendar,cancel,error);
}

gboolean cwc_calendar_save_revision(ECalClient *client, ICalComponent *comp, gboolean create, ECalObjModType scope,
                                    const gchar *expected, GCancellable *cancel, GError **error) {
  if (!cwc_component_validate(comp, error)) return FALSE;
  if (create && is_dav(client)) {
    g_autoptr(Remote) existing = remote_family(client, i_cal_component_get_uid(comp), cancel, error); if (!existing) return FALSE;
    if (existing->objects->len) { g_set_error_literal(error, E_CAL_CLIENT_ERROR, E_CAL_CLIENT_ERROR_OBJECT_ID_ALREADY_EXISTS, _("An event with this UID already exists")); return FALSE; }
    g_autoptr(ESourceRegistry) registry = cwc_registry_open(cancel, error); if (!registry) return FALSE;
    ESource *source = e_client_get_source(E_CLIENT(client));
    g_autoptr(EWebDAVSession) session = cwc_dav_session_open(registry, source, cancel, error); if (!session) return FALSE;
    g_autoptr(CwcSourceSettings) settings = cwc_source_settings_read(registry, source);
    g_autofree gchar *name = g_uri_escape_string(i_cal_component_get_uid(comp), NULL, FALSE);
    g_autofree gchar *href = g_strdup_printf("%s%s%s.ics", settings->url, g_str_has_suffix(settings->url, "/") ? "" : "/", name);
    g_autoptr(ICalComponent) copy = cwc_component_clone(comp);
    e_cal_util_component_remove_x_property(copy, "X-EVOLUTION-CALDAV-ETAG");
    g_autoptr(GPtrArray) created_objects = g_ptr_array_new(); g_ptr_array_add(created_objects, copy);
    g_autoptr(ICalComponent) body = cwc_calendar_family_calendar(client, NULL, created_objects);
    g_autofree gchar *text = cwc_component_serialize(body);
    if (!text) { g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("The event could not be serialized with its time zones")); return FALSE; }
    g_autoptr(CwcHttpMessage) message = e_webdav_session_new_message(session, "PUT", href, error); if (!message) return FALSE;
#if EDS_CHECK_VERSION(3, 46, 0)
    SoupMessageHeaders *headers = soup_message_get_request_headers(message);
    e_soup_session_util_set_message_request_body_from_data(message, TRUE, "text/calendar; charset=utf-8", text, strlen(text), NULL);
#else
    SoupMessageHeaders *headers = message->request_headers;
    soup_message_set_request(message, "text/calendar; charset=utf-8", SOUP_MEMORY_COPY, text, strlen(text));
#endif
    soup_message_headers_replace(headers, "If-None-Match", "*");
    GByteArray *response = e_soup_session_send_message_simple_sync(E_SOUP_SESSION(session), message, cancel, error); if (!response) return FALSE;
    g_byte_array_unref(response);
    g_autoptr(Remote) created = remote_family(client, i_cal_component_get_uid(comp), cancel, error); if (!created) return FALSE;
    g_autofree gchar *revision = cwc_family_revision_for_source(source, created->objects);
    g_autoptr(GPtrArray) cached = check(client, comp, revision, cancel, error);
    return cached != NULL;
  }
  if (create) return cwc_calendar_save(client, comp, TRUE, scope, cancel, error);
  g_autoptr(GPtrArray) objects = check(client, comp, expected, cancel, error); if (!objects) return FALSE;
  if (is_dav(client) && (scope == E_CAL_OBJ_MOD_ALL || scope == E_CAL_OBJ_MOD_THIS) && requires_direct_write(comp, objects))
    return change_complete_family(client, comp, scope, expected, FALSE, NULL, CWC_MEETING_NONE, cancel, error);
  g_autoptr(ICalComponent) copy = cwc_component_clone(comp);
  for (guint i = 0; i < objects->len; i++) {
    g_autofree gchar *etag = e_cal_util_component_dup_x_property(objects->pdata[i], "X-EVOLUTION-CALDAV-ETAG");
    if (etag) { e_cal_util_component_set_x_property(copy, "X-EVOLUTION-CALDAV-ETAG", etag); break; }
  }
  return cwc_calendar_save(client, copy, FALSE, scope, cancel, error);
}
gboolean cwc_calendar_remove_revision(ECalClient *client, ICalComponent *comp, ECalObjModType scope,
                                      const gchar *expected, GCancellable *cancel, GError **error) {
  if (is_dav(client) && scope == E_CAL_OBJ_MOD_ALL) {
    if (!expected) { g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, _("Reload the event before saving changes")); return FALSE; }
    g_autoptr(Remote) remote = remote_family(client, i_cal_component_get_uid(comp), cancel, error); if (!remote) return FALSE;
    g_autofree gchar *revision = remote->objects->len ? cwc_family_revision_for_source(e_client_get_source(E_CLIENT(client)), remote->objects) : NULL;
    if (g_strcmp0(revision, expected)) { g_set_error_literal(error, E_CLIENT_ERROR, E_CLIENT_ERROR_OUT_OF_SYNC, _("The event changed while it was being edited")); return FALSE; }
    if (strpbrk(remote->etag, "\r\n\"")) { g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("The server returned an invalid ETag")); return FALSE; }
    g_autoptr(ESourceRegistry) registry = cwc_registry_open(cancel, error); if (!registry) return FALSE;
    ESource *source = e_client_get_source(E_CLIENT(client));
    g_autoptr(EWebDAVSession) session = cwc_dav_session_open(registry, source, cancel, error); if (!session) return FALSE;
    g_autoptr(CwcHttpMessage) message = e_webdav_session_new_message(session, "DELETE", remote->href, error); if (!message) return FALSE;
#if EDS_CHECK_VERSION(3, 46, 0)
    SoupMessageHeaders *headers = soup_message_get_request_headers(message);
#else
    SoupMessageHeaders *headers = message->request_headers;
#endif
    g_autofree gchar *match = g_strdup_printf("\"%s\"", remote->etag); soup_message_headers_replace(headers, "If-Match", match);
    if (remote->schedule_tag) soup_message_headers_replace(headers, "If-Schedule-Tag-Match", remote->schedule_tag);
    if (!e_source_webdav_get_calendar_auto_schedule(e_source_get_extension(source, E_SOURCE_EXTENSION_WEBDAV_BACKEND))) soup_message_headers_replace(headers, "Schedule-Reply", "F");
    GByteArray *response = e_soup_session_send_message_simple_sync(E_SOUP_SESSION(session), message, cancel, error);
    if (!response) return FALSE;
    g_byte_array_unref(response);
    return cwc_calendar_family_wait(client, i_cal_component_get_uid(comp), NULL, cancel, error);
  }
  g_autoptr(GPtrArray) objects = check(client, comp, expected, cancel, error); if (!objects) return FALSE;
  if (is_dav(client) && (scope == E_CAL_OBJ_MOD_THIS || scope == E_CAL_OBJ_MOD_THIS_AND_FUTURE) && requires_direct_write(comp, objects))
    return change_complete_family(client, comp, scope, expected, TRUE, NULL, CWC_MEETING_NONE, cancel, error);
  return cwc_calendar_remove(client, comp, scope, cancel, error);
}
gboolean cwc_calendar_is_conflict(const GError *error) {
  return g_error_matches(error, E_CLIENT_ERROR, E_CLIENT_ERROR_OUT_OF_SYNC) ||
    g_error_matches(error, E_CAL_CLIENT_ERROR, E_CAL_CLIENT_ERROR_OBJECT_ID_ALREADY_EXISTS) ||
    g_error_matches(error, E_SOUP_SESSION_ERROR, SOUP_STATUS_PRECONDITION_FAILED);
}
void cwc_family_free(CwcFamily *value) {
  if (!value) return;
  g_clear_object(&value->calendar); g_ptr_array_unref(value->family); g_free(value->revision); g_free(value->schedule_tag); g_free(value->href); g_free(value->etag); g_free(value);
}
static void add_zones(ICalComponent *calendar, ICalComponent *source) {
  ICalComponent *zone = i_cal_component_get_first_component(source, I_CAL_VTIMEZONE_COMPONENT);
  while (zone) {
    g_autoptr(ICalProperty) id_property = i_cal_component_get_first_property(zone, I_CAL_TZID_PROPERTY);
    const gchar *id = id_property ? i_cal_property_get_tzid(id_property) : NULL; gboolean found = FALSE;
    ICalComponent *existing = i_cal_component_get_first_component(calendar, I_CAL_VTIMEZONE_COMPONENT);
    while (existing) {
      g_autoptr(ICalProperty) property = i_cal_component_get_first_property(existing, I_CAL_TZID_PROPERTY);
      found |= property && !g_strcmp0(i_cal_property_get_tzid(property), id); g_object_unref(existing);
      existing = i_cal_component_get_next_component(calendar, I_CAL_VTIMEZONE_COMPONENT);
    }
    if (!found) { g_autoptr(ICalComponent) copy = cwc_component_clone(zone); i_cal_component_add_component(calendar, copy); }
    g_object_unref(zone); zone = i_cal_component_get_next_component(source, I_CAL_VTIMEZONE_COMPONENT);
  }
}
ICalComponent *cwc_calendar_family_calendar(ECalClient *client, ICalComponent *template, const GPtrArray *objects) {
  ICalComponent *calendar = template && i_cal_component_isa(template) == I_CAL_VCALENDAR_COMPONENT ? cwc_component_clone(template) : i_cal_component_new_vcalendar();
  if (!i_cal_component_count_properties(calendar, I_CAL_VERSION_PROPERTY)) { g_autoptr(ICalProperty) property = i_cal_property_new_version("2.0"); i_cal_component_add_property(calendar, property); }
  if (!i_cal_component_count_properties(calendar, I_CAL_PRODID_PROPERTY)) { g_autoptr(ICalProperty) property = i_cal_property_new_prodid("-//Clock with CalDAV//EN"); i_cal_component_add_property(calendar, property); }
  ICalComponent *old;
  while ((old = i_cal_component_get_first_component(calendar, I_CAL_VEVENT_COMPONENT))) { i_cal_component_remove_component(calendar, old); g_object_unref(old); }
  for (guint i = 0; i < objects->len; i++) {
    g_autoptr(ICalComponent) copy = cwc_component_clone(objects->pdata[i]);
    e_cal_util_component_remove_x_property(copy, "X-EVOLUTION-CALDAV-ETAG");
    g_autofree gchar *text = e_cal_client_get_component_as_string(client, copy);
    g_autoptr(ICalComponent) full = text ? i_cal_component_new_from_string(text) : NULL;
    if (full) add_zones(calendar, full);
    i_cal_component_add_component(calendar, copy);
  }
  return calendar;
}
CwcFamily *cwc_calendar_family_read(ECalClient *client, const gchar *uid, GCancellable *cancel, GError **error) {
  CwcFamily *result = g_new0(CwcFamily, 1);
  if (is_dav(client)) {
    g_autoptr(Remote) remote = remote_family(client, uid, cancel, error);
    if (!remote) { g_free(result); return NULL; }
    result->schedule_tag = g_strdup(remote->schedule_tag); result->href=g_strdup(remote->href); result->etag=g_strdup(remote->etag);
    result->family = g_ptr_array_ref(remote->objects); result->calendar = remote->calendar ? cwc_component_clone(remote->calendar) : NULL;
  } else {
    g_autoptr(GError) local = NULL; result->family = family(client, uid, cancel, &local);
    if (!result->family && g_error_matches(local, E_CAL_CLIENT_ERROR, E_CAL_CLIENT_ERROR_OBJECT_NOT_FOUND)) result->family = g_ptr_array_new_with_free_func(g_object_unref);
    else if (!result->family) { g_propagate_error(error, g_steal_pointer(&local)); g_free(result); return NULL; }
    if (result->family->len) result->calendar = cwc_calendar_family_calendar(client, NULL, result->family);
  }
  if (result->family->len) result->revision = cwc_family_revision_for_source(e_client_get_source(E_CLIENT(client)), result->family);
  return result;
}
static GPtrArray *calendar_objects(ICalComponent *calendar, const gchar *uid, GError **error) {
  GPtrArray *objects = g_ptr_array_new_with_free_func(g_object_unref); if (!calendar) return objects;
  if (i_cal_component_isa(calendar) != I_CAL_VCALENDAR_COMPONENT || i_cal_component_count_errors(calendar)) goto invalid;
  ICalComponent *comp = i_cal_component_get_first_component(calendar, I_CAL_VEVENT_COMPONENT);
  while (comp) {
    gboolean valid = cwc_component_validate(comp, error) && !g_strcmp0(i_cal_component_get_uid(comp), uid);
    if (valid) g_ptr_array_add(objects, cwc_component_clone(comp));
    g_object_unref(comp); if (!valid) goto invalid;
    comp = i_cal_component_get_next_component(calendar, I_CAL_VEVENT_COMPONENT);
  }
  return objects;
invalid:
  if (!error || !*error) g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("A calendar resource must contain one event UID"));
  g_ptr_array_unref(objects); return NULL;
}
static gboolean contains_rid(const GPtrArray *objects, ICalComponent *identity) {
  g_autofree gchar *rid = cwc_component_rid(identity);
  for (guint i = 0; i < objects->len; i++) { g_autofree gchar *other = cwc_component_rid(objects->pdata[i]); if (!g_strcmp0(rid, other)) return TRUE; }
  return FALSE;
}
static gboolean remove_missing_instances(ECalClient *client,const GPtrArray *current,const GPtrArray *desired,GCancellable *cancel,GError **error) {
  for(guint i=0;i<current->len;i++) {
    ICalComponent *old=current->pdata[i];if(!e_cal_util_component_is_instance(old) || contains_rid(desired,old)) continue;
    if(!cwc_calendar_remove(client,old,E_CAL_OBJ_MOD_ONLY_THIS,cancel,error)) return FALSE;
  }
  return TRUE;
}
static gboolean family_write(ECalClient *client, const gchar *uid, ICalComponent *calendar, const gchar *expected, const gchar *tag, gboolean scheduling, GCancellable *cancel, GError **error) {
  g_autoptr(GPtrArray) desired = calendar_objects(calendar, uid, error); if (!desired) return FALSE;
  if (!is_dav(client)) {
    if (tag) { g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, _("Choose a CalDAV calendar with automatic scheduling for this meeting action")); return FALSE; }
    g_autoptr(CwcFamily) current = cwc_calendar_family_read(client, uid, cancel, error); if (!current) return FALSE;
    if (g_strcmp0(current->revision, expected)) {
      g_set_error_literal(error, E_CLIENT_ERROR, E_CLIENT_ERROR_OUT_OF_SYNC, _("The event changed while it was being edited")); return FALSE;
    }
    if (!desired->len) return !current->family->len || cwc_calendar_remove(client, current->family->pdata[0], E_CAL_OBJ_MOD_ALL, cancel, error);
    ICalComponent *root = master(desired);gboolean has_master=root!=NULL;
    /* CalDAV resources and local ICS can contain only detached instances. */
    if (!root) root = desired->pdata[0];
    g_autoptr(ICalComponent) copy = cwc_component_clone(root);
    /* Restore the desired master after removals that can add EXDATE. */
    if(has_master && !remove_missing_instances(client,current->family,desired,cancel,error)) return FALSE;
    if (!cwc_calendar_save(client, copy, !current->family->len, E_CAL_OBJ_MOD_ALL, cancel, error)) return FALSE;
    if(!has_master && !remove_missing_instances(client,current->family,desired,cancel,error)) return FALSE;
    for (guint i = 0; i < desired->len; i++) if (e_cal_util_component_is_instance(desired->pdata[i]) && !cwc_calendar_save(client, desired->pdata[i], FALSE, E_CAL_OBJ_MOD_THIS, cancel, error)) return FALSE;
    return TRUE;
  }
  g_autoptr(Remote) current = remote_family(client, uid, cancel, error); if (!current) return FALSE;
  ESource *source = e_client_get_source(E_CLIENT(client));
  g_autofree gchar *revision = current->objects->len ? cwc_family_revision_for_source(source, current->objects) : NULL;
  if (tag ? g_strcmp0(current->schedule_tag, tag) != 0 : g_strcmp0(revision, expected) != 0) {
    g_set_error_literal(error, E_CLIENT_ERROR, E_CLIENT_ERROR_OUT_OF_SYNC, _("The event changed while it was being edited")); return FALSE;
  }
  if (!desired->len && !current->objects->len) return TRUE;
  if (current->etag && strpbrk(current->etag, "\r\n\"")) { g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("The server returned an invalid ETag")); return FALSE; }
  g_autoptr(ESourceRegistry) registry = cwc_registry_open(cancel, error); if (!registry) return FALSE;
  g_autoptr(EWebDAVSession) session = cwc_dav_session_open(registry, source, cancel, error); if (!session) return FALSE;
  g_autoptr(CwcSourceSettings) settings = cwc_source_settings_read(registry, source);
  g_autofree gchar *operation = NULL, *name = NULL;
  if (desired->len) {
    ICalComponent *identity = master(desired) ?: desired->pdata[0];
    operation = e_cal_util_component_dup_x_property(identity, "X-CWC-OPERATION-ID");
  }
  /* Imported UIDs are data, including URI-shaped values. Operation-derived
   * names keep creation inside one path segment and remain stable on retry. */
  if (operation && g_uuid_string_is_valid(operation) && g_strcmp0(operation, uid)) {
    g_autofree gchar *digest = g_compute_checksum_for_string(G_CHECKSUM_SHA256, uid, -1);
    name = g_strdup_printf("%s-%s", operation, digest);
  } else name = g_uri_escape_string(uid, NULL, FALSE);
  g_autofree gchar *uri = current->href ? g_strdup(current->href) : g_strdup_printf("%s%s%s.ics", settings->url, g_str_has_suffix(settings->url, "/") ? "" : "/", name);
  g_autoptr(CwcHttpMessage) message = e_webdav_session_new_message(session, desired->len ? "PUT" : "DELETE", uri, error); if (!message) return FALSE;
#if EDS_CHECK_VERSION(3, 46, 0)
  SoupMessageHeaders *headers = soup_message_get_request_headers(message);
#else
  SoupMessageHeaders *headers = message->request_headers;
#endif
  g_autofree gchar *match = current->etag ? g_strdup_printf("\"%s\"", current->etag) : NULL;
  if (!tag) soup_message_headers_replace(headers, match ? "If-Match" : "If-None-Match", match ?: "*");
  /* Ordinary resource writes protect the full snapshot with ETag. Explicit
   * scheduled writes use their caller-validated original scheduling version. */
  if (tag) soup_message_headers_replace(headers, "If-Schedule-Tag-Match", tag);
  if (scheduling) soup_message_headers_replace(headers, "Schedule-Reply", "T");
  else if (!e_source_webdav_get_calendar_auto_schedule(e_source_get_extension(source, E_SOURCE_EXTENSION_WEBDAV_BACKEND))) soup_message_headers_replace(headers, "Schedule-Reply", "F");
  g_autofree gchar *text = NULL;
  if (desired->len) {
    g_autoptr(ICalComponent) body = cwc_calendar_family_calendar(client, calendar, desired); text = cwc_component_serialize(body);
#if EDS_CHECK_VERSION(3, 46, 0)
    e_soup_session_util_set_message_request_body_from_data(message, TRUE, "text/calendar; charset=utf-8", text, strlen(text), NULL);
#else
    soup_message_set_request(message, "text/calendar; charset=utf-8", SOUP_MEMORY_COPY, text, strlen(text));
#endif
  }
  GByteArray *response = e_soup_session_send_message_simple_sync(E_SOUP_SESSION(session), message, cancel, error); if (!response) return FALSE;
  g_byte_array_unref(response); return TRUE;
}
gboolean cwc_calendar_family_write(ECalClient *client, const gchar *uid, ICalComponent *calendar, const gchar *expected, GCancellable *cancel, GError **error) {
  return family_write(client, uid, calendar, expected, NULL, FALSE, cancel, error);
}
gboolean cwc_calendar_family_write_scheduled(ECalClient *client, const gchar *uid, ICalComponent *calendar, const gchar *tag, GCancellable *cancel, GError **error) {
  if (!cwc_meeting_tag_valid(tag)) { g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, _("Reload the event before saving changes")); return FALSE; }
  return family_write(client, uid, calendar, NULL, tag, TRUE, cancel, error);
}
gboolean cwc_calendar_family_write_meeting(ECalClient *client, const gchar *uid, ICalComponent *calendar, const gchar *revision, GCancellable *cancel, GError **error) {
  return family_write(client, uid, calendar, revision, NULL, TRUE, cancel, error);
}
static gboolean save_deleted_snapshot(ECalClient *client, const gchar *uid, GError **error) {
  g_autoptr(ESourceRegistry) registry = cwc_registry_open(NULL, error); if (!registry) return FALSE;
  ESource *source = e_client_get_source(E_CLIENT(client));
  g_autoptr(CwcSourceSettings) settings = cwc_source_settings_read(registry, source);
  g_autoptr(CwcResourceCache) cache = cwc_resource_cache_open(e_source_get_uid(source), settings->url ?: "", settings->user, uid, NULL, error);
  if (!cache || !cwc_resource_cache_store_deleted(cache, NULL, error)) return FALSE;
  /* Maintain the shared EDS cache after the confirmed deletion is durable. */
  cwc_calendar_refresh_for_edit(client, NULL, NULL); return TRUE;
}
static gboolean families_equal(const GPtrArray *left, const GPtrArray *right) {
  if (left->len != right->len) return FALSE;
  g_autofree gboolean *used = g_new0(gboolean, right->len);
  for (guint i = 0; i < left->len; i++) {
    gboolean found = FALSE;
    for (guint j = 0; j < right->len; j++) if (!used[j] && cwc_component_content_equal(left->pdata[i], right->pdata[j])) { used[j] = TRUE; found = TRUE; break; }
    if (!found) return FALSE;
  }
  return TRUE;
}
gboolean cwc_calendar_family_wait(ECalClient *client, const gchar *uid, ICalComponent *calendar, GCancellable *cancel, GError **error) {
  g_autoptr(GPtrArray) desired = calendar_objects(calendar, uid, error); if (!desired) return FALSE;
  g_autofree gchar *verified_revision = NULL;
  gboolean dav = is_dav(client);
  if (dav) {
    /* Confirm semantic content from the server, then wait for its exact ETag.
     * EDS may serialize category members differently in its cached payload. */
    g_autoptr(Remote) remote = remote_family(client, uid, cancel, error); if (!remote) return FALSE;
    if (!families_equal(desired, remote->objects)) {
      g_set_error_literal(error, E_CLIENT_ERROR, E_CLIENT_ERROR_OUT_OF_SYNC, _("The event changed while it was being edited")); return FALSE;
    }
    if (!desired->len) return save_deleted_snapshot(client, uid, error);
    if (remote->objects->len) verified_revision = cwc_family_revision_for_source(e_client_get_source(E_CLIENT(client)), remote->objects);
  }
  if (!cwc_calendar_refresh_for_edit(client, cancel, error)) return FALSE;
  gint64 until = g_get_monotonic_time() + 5*G_USEC_PER_SEC, next_refresh = g_get_monotonic_time() + G_TIME_SPAN_SECOND;
  do {
    g_autoptr(GError) local = NULL; g_autoptr(GPtrArray) cached = family(client, uid, cancel, &local);
    if (!cached && g_error_matches(local, E_CAL_CLIENT_ERROR, E_CAL_CLIENT_ERROR_OBJECT_NOT_FOUND)) { if (!desired->len) return TRUE; }
    else if (!cached) { g_propagate_error(error, g_steal_pointer(&local)); return FALSE; }
    if (cached && cached->len == desired->len) {
      if (dav) {
        g_autofree gchar *revision = cached->len ? cwc_family_revision_for_source(e_client_get_source(E_CLIENT(client)), cached) : NULL;
        if (!g_strcmp0(revision, verified_revision)) return TRUE;
      } else if (families_equal(desired, cached)) return TRUE;
    }
    if (dav && !refresh_due(client, &next_refresh, cancel, error)) return FALSE;
    if (cancel && g_cancellable_set_error_if_cancelled(cancel, error)) return FALSE;
    g_usleep(50000);
  } while (g_get_monotonic_time() < until);
  g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT, _("Waiting for the calendar cache to refresh; retry saving")); return FALSE;
}
