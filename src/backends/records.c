/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/records.h"
#include "backends/records-cache.h"
#include "backends/records-trace.h"
#include "backends/replay.h"
#include "backends/dav-collections.h"
#include "backends/edit.h"
#include "calendar/revision.h"
#include <glib/gi18n-lib.h>
#include <stdio.h>
#if !HAVE_AUTOPTR_ICALTIMEZONE
G_DEFINE_AUTOPTR_CLEANUP_FUNC(ICalTimezone,g_object_unref)
#endif
const gchar *cwc_record_extension(ICalComponentKind kind) {
  return kind==I_CAL_VTODO_COMPONENT ? E_SOURCE_EXTENSION_TASK_LIST : kind==I_CAL_VJOURNAL_COMPONENT ? E_SOURCE_EXTENSION_MEMO_LIST : NULL;
}
static ECalClientSourceType source_type(ICalComponentKind kind) { return kind==I_CAL_VTODO_COMPONENT ? E_CAL_CLIENT_SOURCE_TYPE_TASKS : E_CAL_CLIENT_SOURCE_TYPE_MEMOS; }
void cwc_record_free(CwcRecord *r) { if(r) { g_clear_object(&r->calendar); g_free(r->uid); g_free(r->href); g_free(r->version);g_free(r->pending_id);g_free(r->pending_binding);g_free(r->pending_connection); g_free(r); } }
ECalClient *cwc_records_connect(ESource *source,ICalComponentKind kind,GCancellable *cancel,GError **error) {
  g_auto(CwcRecordsTrace) trace=cwc_records_trace_begin("connect");
  const gchar *ext=cwc_record_extension(kind);
  if(!ext || !e_source_has_extension(source,ext)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Select a matching task or journal list")); return NULL; }
  gint64 deadline=g_get_monotonic_time()+5*G_USEC_PER_SEC;
  for(;;) {
    g_autoptr(GError) local=NULL; ECalClient *client=E_CAL_CLIENT(e_cal_client_connect_sync(source,source_type(kind),1,cancel,&local));
    if(client) return client;
    if(g_get_monotonic_time()>=deadline || (!g_error_matches(local,G_IO_ERROR,G_IO_ERROR_FAILED) && !g_error_matches(local,G_IO_ERROR,G_IO_ERROR_NOT_FOUND))) { g_propagate_error(error,g_steal_pointer(&local)); return NULL; }
    if(cancel && g_cancellable_set_error_if_cancelled(cancel,error)) return NULL;
    g_usleep(100000);
  }
}
ESource *cwc_records_create_local(ESourceRegistry *registry,const gchar *name,ICalComponentKind kind,GCancellable *cancel,GError **error) {
  const gchar *ext=cwc_record_extension(kind); if(!ext) return NULL;
  g_autoptr(ESource) source=e_source_new(NULL,NULL,error); if(!source) return NULL;
  e_source_set_parent(source,"local-stub"); e_source_set_display_name(source,name);
  ESourceBackend *backend=e_source_get_extension(source,ext); e_source_backend_set_backend_name(backend,"local");
  if(!e_source_registry_commit_source_sync(registry,source,cancel,error)) return NULL;
  return g_steal_pointer(&source);
}
ESource *cwc_records_create_dav(ESourceRegistry *registry,const gchar *name,const gchar *url,const gchar *user,const gchar *password,ICalComponentKind kind,GCancellable *cancel,GError **error) {
  const gchar *ext=cwc_record_extension(kind); if(!ext) return NULL;
  g_autoptr(ESource) source=cwc_dav_source_for_extension(name,url,user,ext,error); if(!source) return NULL;
  if(password && *password && !e_source_store_password_sync(source,password,TRUE,cancel,error)) return NULL;
  if(!e_source_registry_commit_source_sync(registry,source,cancel,error)) { e_source_delete_password_sync(source,NULL,NULL); return NULL; }
  return g_steal_pointer(&source);
}
ICalComponent *cwc_record_primary(ICalComponent *calendar,ICalComponentKind kind) {
  ICalComponent *first=NULL,*part=i_cal_component_get_first_component(calendar,kind);
  while(part) { g_autofree gchar *rid=cwc_component_rid(part); if(!rid || !*rid) { g_clear_object(&first); return part; } if(!first) first=g_object_ref(part); g_object_unref(part); part=i_cal_component_get_next_component(calendar,kind); }
  return first;
}
ICalComponent *cwc_record_component(const CwcRecord *record,ICalComponentKind kind) { return record ? cwc_record_primary(record->calendar,kind):NULL; }
ICalComponent *cwc_record_new(ICalComponentKind kind) {
  g_autoptr(ICalComponent) comp=i_cal_component_new(kind); g_autofree gchar *uid=g_uuid_string_random(); i_cal_component_set_uid(comp,uid);
  g_autoptr(ICalTime) now=i_cal_time_new_current_with_zone(i_cal_timezone_get_utc_timezone()); i_cal_component_set_dtstamp(comp,now);
  if(kind==I_CAL_VTODO_COMPONENT) i_cal_component_set_status(comp,I_CAL_STATUS_NEEDSACTION);
  else i_cal_component_set_status(comp,I_CAL_STATUS_DRAFT);
  ICalComponent *calendar=i_cal_component_new_vcalendar(); g_autoptr(ICalProperty) version=i_cal_property_new_version("2.0"),product=i_cal_property_new_prodid("-//Clock with CalDAV//EN"); i_cal_component_add_property(calendar,version); i_cal_component_add_property(calendar,product); i_cal_component_add_component(calendar,comp); return calendar;
}
static gboolean time_epoch(ICalComponent *calendar,ICalProperty *property,ICalTime *time,time_t *result) {
  if(i_cal_time_is_utc(time) || i_cal_time_is_date(time)) { *result=i_cal_time_as_timet(time); return TRUE; }
  g_autoptr(ICalParameter) parameter=i_cal_property_get_first_parameter(property,I_CAL_TZID_PARAMETER);
  if(parameter) {
    const gchar *id=i_cal_parameter_get_tzid(parameter); g_autoptr(ICalTimezone) defined=i_cal_component_get_timezone(calendar,id);
    ICalTimezone *zone=defined ?: i_cal_timezone_get_builtin_timezone(id); if(!zone) zone=i_cal_timezone_get_builtin_timezone_from_tzid(id);
    if(!zone) return FALSE;
    *result=cwc_time_as_unix(time,zone); return TRUE;
  }
  g_autoptr(GTimeZone) local=g_time_zone_new_local();
  g_autoptr(GDateTime) date=g_date_time_new(local,i_cal_time_get_year(time),i_cal_time_get_month(time),i_cal_time_get_day(time),i_cal_time_get_hour(time),i_cal_time_get_minute(time),i_cal_time_get_second(time));
  if(!date) return FALSE;
  *result=g_date_time_to_unix(date); return TRUE;
}
gboolean cwc_record_validate(ICalComponent *calendar,ICalComponentKind kind,GError **error) {
  gboolean valid=cwc_record_extension(kind) && calendar && i_cal_component_isa(calendar)==I_CAL_VCALENDAR_COMPONENT && !i_cal_component_count_errors(calendar);
  g_autofree gchar *uid=NULL; guint count=0; g_autoptr(GHashTable) ids=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
  ICalComponent *comp=valid ? i_cal_component_get_first_component(calendar,I_CAL_ANY_COMPONENT) : NULL;
  while(comp && valid) {
    ICalComponentKind actual=i_cal_component_isa(comp);
    if(actual!=I_CAL_VTIMEZONE_COMPONENT) {
      const gchar *id=i_cal_component_get_uid(comp); g_autofree gchar *rid=cwc_component_rid(comp);
      valid=actual==kind && id && *id && (!uid || !g_strcmp0(uid,id)) && !g_hash_table_contains(ids,rid ?: "");
      if(valid) { if(!uid) uid=g_strdup(id); g_hash_table_add(ids,g_strdup(rid ?: "")); count++; }
      g_autoptr(ICalTime) stamp=i_cal_component_get_dtstamp(comp); valid=valid && stamp && !i_cal_time_is_null_time(stamp) && i_cal_time_is_valid_time(stamp) && !i_cal_time_is_date(stamp) && i_cal_time_is_utc(stamp) && i_cal_component_count_properties(comp,I_CAL_UID_PROPERTY)==1 && i_cal_component_count_properties(comp,I_CAL_DTSTAMP_PROPERTY)==1 && i_cal_component_count_properties(comp,I_CAL_RECURRENCEID_PROPERTY)<=1;
      if(kind==I_CAL_VTODO_COMPONENT) {
        g_autoptr(ICalProperty) progress=i_cal_component_get_first_property(comp,I_CAL_PERCENTCOMPLETE_PROPERTY); gint percent=progress ? i_cal_property_get_percentcomplete(progress):0; valid=valid && percent>=0 && percent<=100;
        g_autoptr(ICalProperty) due=i_cal_component_get_first_property(comp,I_CAL_DUE_PROPERTY),duration=i_cal_component_get_first_property(comp,I_CAL_DURATION_PROPERTY);
        valid=valid && !(due && duration);
        g_autoptr(ICalProperty) start=i_cal_component_get_first_property(comp,I_CAL_DTSTART_PROPERTY);
        valid=valid && (!duration || start);
        if(start && due) {
          g_autoptr(ICalTime) a=i_cal_property_get_dtstart(start),b=i_cal_property_get_due(due); valid=valid && a && b && i_cal_time_is_date(a)==i_cal_time_is_date(b);
          time_t start_at=0,due_at=0;
          if(valid) valid=time_epoch(calendar,start,a,&start_at) && time_epoch(calendar,due,b,&due_at) && due_at>start_at;
          if(!valid && (!error || !*error)) g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The task due value must follow its start and match its date or date-time type"));
        }
      }
    }
    g_object_unref(comp); comp=valid ? i_cal_component_get_next_component(calendar,I_CAL_ANY_COMPONENT) : NULL;
  }
  g_clear_object(&comp);
  if(!valid || !count) { if(!error || !*error) g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("Use one valid task or journal UID resource, including DTSTAMP and distinct recurrence identifiers")); return FALSE; }
  return TRUE;
}
static gboolean remote(ECalClient *client,ICalComponentKind kind) { ESource *s=e_client_get_source(E_CLIENT(client)); return !g_strcmp0(e_source_backend_get_backend_name(e_source_get_extension(s,cwc_record_extension(kind))),"caldav"); }
static gchar *url_for(ESource *source) {
  ESourceWebdav *dav=e_source_get_extension(source,E_SOURCE_EXTENSION_WEBDAV_BACKEND);
#if EDS_CHECK_VERSION(3,46,0)
  g_autoptr(GUri) uri=e_source_webdav_dup_uri(dav); return uri ? g_uri_to_string_partial(uri,G_URI_HIDE_USERINFO) : NULL;
#else
  SoupURI *uri=e_source_webdav_dup_uri(dav); if(!uri) return NULL; soup_uri_set_user(uri,NULL); gchar *text=soup_uri_to_string(uri,FALSE); soup_uri_free(uri); return text;
#endif
}
static gchar *resolve(const gchar *base,const gchar *href) {
#if EDS_CHECK_VERSION(3,46,0)
  return g_uri_resolve_relative(base,href,G_URI_FLAGS_NONE,NULL);
#else
  SoupURI *uri=soup_uri_new(base),*full=uri ? soup_uri_new_with_base(uri,href) : NULL; gchar *text=full ? soup_uri_to_string(full,FALSE):NULL; if(full) soup_uri_free(full); if(uri) soup_uri_free(uri); return text;
#endif
}
static gboolean owned_href(const gchar *base,const gchar *href) {
#if EDS_CHECK_VERSION(3,46,0)
  g_autoptr(GUri) a=g_uri_parse(base,G_URI_FLAGS_NONE,NULL),b=g_uri_parse(href,G_URI_FLAGS_NONE,NULL);
  if(!a || !b || g_strcmp0(g_uri_get_scheme(a),g_uri_get_scheme(b)) || g_ascii_strcasecmp(g_uri_get_host(a) ?: "",g_uri_get_host(b) ?: "") || g_uri_get_port(a)!=g_uri_get_port(b) || g_uri_get_userinfo(b) || g_uri_get_query(b) || g_uri_get_fragment(b)) return FALSE;
  const gchar *root=g_uri_get_path(a),*path=g_uri_get_path(b);
  return root && path && g_str_has_prefix(path,root) && (g_str_has_suffix(root,"/") || path[strlen(root)]=='/');
#else
  SoupURI *a=soup_uri_new(base),*b=soup_uri_new(href); gboolean valid=a && b && !g_strcmp0(a->scheme,b->scheme) && !g_ascii_strcasecmp(a->host ?: "",b->host ?: "") && a->port==b->port && !b->user && !b->password && !b->query && !b->fragment && a->path && b->path && g_str_has_prefix(b->path,a->path) && (g_str_has_suffix(a->path,"/") || b->path[strlen(a->path)]=='/'); if(a) soup_uri_free(a); if(b) soup_uri_free(b); return valid;
#endif
}
static gboolean strong_etag(const gchar *tag) {
  if(!tag || strlen(tag)<2 || tag[0]!='"' || tag[strlen(tag)-1]!='"') return FALSE;
  for(gsize i=1;i<strlen(tag)-1;i++) if((guchar)tag[i]<0x21 || tag[i]=='"' || tag[i]==0x7f) return FALSE;
  return TRUE;
}
static GPtrArray *load_remote(ECalClient *client,ICalComponentKind kind,GCancellable *cancel,GError **error) {
  g_auto(CwcRecordsTrace) trace=cwc_records_trace_begin("query");
  g_autoptr(ESourceRegistry) registry=cwc_registry_open(cancel,error); if(!registry) return NULL;
  ESource *source=e_client_get_source(E_CLIENT(client)); g_autoptr(EWebDAVSession) session=cwc_dav_session_open(registry,source,cancel,error); if(!session) return NULL;
  g_autofree gchar *url=url_for(source); g_autoptr(EXmlDocument) xml=e_xml_document_new(E_WEBDAV_NS_CALDAV,"calendar-query"); e_xml_document_add_namespaces(xml,"D",E_WEBDAV_NS_DAV,NULL);
  e_xml_document_start_element(xml,E_WEBDAV_NS_DAV,"prop"); e_xml_document_add_empty_element(xml,E_WEBDAV_NS_DAV,"getetag"); e_xml_document_add_empty_element(xml,E_WEBDAV_NS_CALDAV,"calendar-data"); e_xml_document_end_element(xml);
  e_xml_document_start_element(xml,NULL,"filter"); e_xml_document_start_element(xml,NULL,"comp-filter"); e_xml_document_add_attribute(xml,NULL,"name","VCALENDAR"); e_xml_document_start_element(xml,NULL,"comp-filter"); e_xml_document_add_attribute(xml,NULL,"name",kind==I_CAL_VTODO_COMPONENT ? "VTODO":"VJOURNAL"); for(guint i=0;i<3;i++) e_xml_document_end_element(xml);
  g_autoptr(GByteArray) bytes=NULL; if(!e_webdav_session_report_sync(session,url,E_WEBDAV_DEPTH_THIS_AND_CHILDREN,xml,NULL,NULL,NULL,&bytes,cancel,error)) return NULL;
  xmlDoc *doc=bytes ? e_xml_parse_data(bytes->data,bytes->len) : NULL;
  g_autoptr(GPtrArray) result=g_ptr_array_new_with_free_func((GDestroyNotify)cwc_record_free);
  xmlNode *root=doc ? xmlDocGetRootElement(doc):NULL; gboolean valid=root && e_xml_is_element_name(root,E_WEBDAV_NS_DAV,"multistatus");
  for(xmlNode *response=valid ? root->children:NULL;response && valid;response=response->next) {
    if(response->type!=XML_ELEMENT_NODE) continue;
    if(!e_xml_is_element_name(response,E_WEBDAV_NS_DAV,"response")) { valid=FALSE; break; }
    const gchar *href=(const gchar *)e_xml_find_child_and_get_text(response,E_WEBDAV_NS_DAV,"href"); const gchar *text=NULL,*etag=NULL;
    for(xmlNode *block=response->children;block && valid;block=block->next) if(e_xml_is_element_name(block,E_WEBDAV_NS_DAV,"propstat")) {
      const gchar *status=(const gchar *)e_xml_find_child_and_get_text(block,E_WEBDAV_NS_DAV,"status"); guint code=0; if(status) sscanf(status,"%*s %u",&code);
      if(code!=200) { valid=FALSE; break; }
      xmlNode *prop=e_xml_find_child(block,E_WEBDAV_NS_DAV,"prop"); const gchar *data=(const gchar *)e_xml_find_child_and_get_text(prop,E_WEBDAV_NS_CALDAV,"calendar-data"),*tag=(const gchar *)e_xml_find_child_and_get_text(prop,E_WEBDAV_NS_DAV,"getetag");
      if((data && text) || (tag && etag)) { valid=FALSE; break; } if(data) text=data; if(tag) etag=tag;
    }
    CwcRecord *r=g_new0(CwcRecord,1); r->calendar=text ? i_cal_component_new_from_string(text):NULL;
    valid=valid && href && *href && strong_etag(etag) && r->calendar;
    if(valid) valid=cwc_record_validate(r->calendar,kind,error);
    if(valid) {
      g_autoptr(ICalComponent) comp=cwc_record_component(r,kind); r->uid=g_strdup(i_cal_component_get_uid(comp)); r->version=g_strdup(etag); r->href=resolve(url,href); valid=r->href && owned_href(url,r->href);
      for(guint i=0;i<result->len;i++) if(!g_strcmp0(((CwcRecord *)result->pdata[i])->uid,r->uid)) valid=FALSE;
    }
    if(valid) g_ptr_array_add(result,r); else cwc_record_free(r);
  }
  if(doc) xmlFreeDoc(doc);
  if(!valid) { if(!error || !*error) g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The server returned an incomplete task or journal report")); return NULL; }
  return g_steal_pointer(&result);
}
GPtrArray *cwc_records_load(ECalClient *client,ICalComponentKind kind,GCancellable *cancel,GError **error) {
  if(!cwc_record_extension(kind) || e_cal_client_get_source_type(client)!=source_type(kind)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Select a matching task or journal list")); return NULL; }
  if(remote(client,kind)) return load_remote(client,kind,cancel,error);
  GSList *objects=NULL; if(!e_cal_client_get_object_list_sync(client,"#t",&objects,cancel,error)) return NULL;
  g_autoptr(GPtrArray) result=g_ptr_array_new_with_free_func((GDestroyNotify)cwc_record_free);
  g_autoptr(GHashTable) groups=g_hash_table_new(g_str_hash,g_str_equal);
  for(GSList *it=objects;it;it=it->next) {
    ICalComponent *comp=it->data; const gchar *uid=i_cal_component_get_uid(comp); CwcRecord *r=uid ? g_hash_table_lookup(groups,uid):NULL;
    if(!r) { r=g_new0(CwcRecord,1); r->calendar=i_cal_component_new_vcalendar(); g_autoptr(ICalProperty) version=i_cal_property_new_version("2.0"); i_cal_component_add_property(r->calendar,version); r->uid=g_strdup(uid); g_ptr_array_add(result,r); if(uid) g_hash_table_insert(groups,r->uid,r); }
    i_cal_component_add_component(r->calendar,comp);
  }
  g_slist_free_full(objects,g_object_unref);
  for(guint i=0;i<result->len;i++) { CwcRecord *r=result->pdata[i];
    g_autoptr(GPtrArray) parts=g_ptr_array_new_with_free_func(g_object_unref); ICalComponent *part=i_cal_component_get_first_component(r->calendar,kind); while(part) { g_ptr_array_add(parts,part); part=i_cal_component_get_next_component(r->calendar,kind); }
    ICalComponent *complete=cwc_calendar_family_calendar(client,NULL,parts); g_object_unref(r->calendar); r->calendar=complete;
    if(!cwc_record_validate(r->calendar,kind,error)) return NULL;
    g_autofree gchar *text=cwc_component_serialize(r->calendar); r->version=g_compute_checksum_for_string(G_CHECKSUM_SHA256,text,-1); }
  return g_steal_pointer(&result);
}
typedef struct { gboolean known,write; } RecordAccess;
static gboolean record_access_properties(EWebDAVSession *session G_GNUC_UNUSED,xmlNode *node,
#if EDS_CHECK_VERSION(3,46,0)
                                        const GUri *request G_GNUC_UNUSED,
#else
                                        const SoupURI *request G_GNUC_UNUSED,
#endif
                                        const gchar *href G_GNUC_UNUSED,guint status,gpointer data) {
  RecordAccess *access=data;if(status!=200) return TRUE;
  xmlNode *set=e_xml_find_child(node,E_WEBDAV_NS_DAV,"current-user-privilege-set");if(!set) return TRUE;
  access->known=TRUE;
  for(xmlNode *p=set->children;p;p=p->next) if(e_xml_is_element_name(p,E_WEBDAV_NS_DAV,"privilege"))
    access->write|=e_xml_find_child(p,E_WEBDAV_NS_DAV,"all") || e_xml_find_child(p,E_WEBDAV_NS_DAV,"write") ||
      e_xml_find_child(p,E_WEBDAV_NS_DAV,"write-content") || e_xml_find_child(p,E_WEBDAV_NS_DAV,"bind") || e_xml_find_child(p,E_WEBDAV_NS_DAV,"unbind");
  return TRUE;
}
static RecordAccess server_access(ESource *source,GCancellable *cancel) {
  g_auto(CwcRecordsTrace) trace=cwc_records_trace_begin("privileges");
  RecordAccess access={0};
  g_autoptr(ESourceRegistry) registry=cwc_registry_open(cancel,NULL);if(!registry) return access;
  g_autoptr(EWebDAVSession) session=cwc_dav_session_open(registry,source,cancel,NULL);if(!session) return access;
  g_autoptr(EXmlDocument) xml=e_xml_document_new(E_WEBDAV_NS_DAV,"propfind");
  e_xml_document_start_element(xml,NULL,"prop");e_xml_document_add_empty_element(xml,NULL,"current-user-privilege-set");e_xml_document_end_element(xml);
  g_autofree gchar *url=url_for(source);
  if(!e_webdav_session_propfind_sync(session,url,E_WEBDAV_DEPTH_THIS,xml,record_access_properties,&access,cancel,NULL)) access.known=FALSE;return access;
}
void cwc_records_load_info_clear(CwcRecordsLoadInfo *info) { if(info) {g_free(info->message);memset(info,0,sizeof *info);} }
static gboolean connection_error(const GError *error) {
  if(!error || g_error_matches(error,G_IO_ERROR,G_IO_ERROR_CANCELLED)) return FALSE;
#if !EDS_CHECK_VERSION(3,46,0)
  if(error->domain==E_SOUP_SESSION_ERROR && (error->code==SOUP_STATUS_CANT_RESOLVE || error->code==SOUP_STATUS_CANT_CONNECT || error->code==SOUP_STATUS_IO_ERROR)) return TRUE;
#endif
  return cwc_pending_retryable(error);
}
GPtrArray *cwc_records_load_for_display(ECalClient *client,ICalComponentKind kind,gboolean allow_saved,CwcRecordsLoadInfo *info,GCancellable *cancel,GError **error) {
  g_auto(CwcRecordsTrace) trace=cwc_records_trace_begin("display");
  g_return_val_if_fail(info,NULL);memset(info,0,sizeof *info);
  gboolean readonly=e_client_is_readonly(E_CLIENT(client));info->readonly=readonly;
  gint64 started=g_get_monotonic_time();g_autoptr(GError) failure=NULL;
  g_autoptr(GPtrArray) records=cwc_records_load(client,kind,cancel,&failure);
  if(!cwc_record_extension(kind) || e_cal_client_get_source_type(client)!=source_type(kind) || !remote(client,kind)) {if(!records) g_propagate_error(error,g_steal_pointer(&failure));return g_steal_pointer(&records);}
  ESource *source=e_client_get_source(E_CLIENT(client));g_autofree gchar *url=url_for(source);
  ESourceAuthentication *auth=e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION);
  const gchar *uid=e_source_get_uid(source),*user=e_source_authentication_get_user(auth);
  if(records) {
    /* Explicit server privileges resolve stale backend permission snapshots. */
    RecordAccess access=server_access(source,cancel);
    g_autoptr(GError) cache_error=NULL;info->readonly=access.known ? !access.write:readonly || e_client_is_readonly(E_CLIENT(client));
    if(!cwc_records_cache_store(uid,url,user,kind,records,info->readonly,started,cancel,&cache_error)) {
      if(g_error_matches(cache_error,G_IO_ERROR,G_IO_ERROR_CANCELLED)) {g_propagate_error(error,g_steal_pointer(&cache_error));return NULL;}
      info->message=g_strdup_printf(_("Could not save an offline copy: %s"),cache_error->message);
    }
    return g_steal_pointer(&records);
  }
  if(allow_saved && connection_error(failure)) {
    g_autoptr(GError) cache_error=NULL;
    g_autoptr(CwcRecordsCopy) copy=cwc_records_cache_read(uid,url,user,kind,cancel,&cache_error);
    if(copy) {
      info->saved_copy=TRUE;info->saved_at=copy->saved_at;info->readonly=copy->readonly;
      g_autoptr(GDateTime) date=g_date_time_new_from_unix_local(copy->saved_at);g_autofree gchar *stamp=g_date_time_format(date,"%x %X");
      info->message=g_strdup_printf(_("Showing a saved copy from %s. %s"),stamp,failure->message);
      return g_steal_pointer(&copy->records);
    }
    if(g_error_matches(cache_error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA) || g_error_matches(cache_error,G_IO_ERROR,G_IO_ERROR_CANCELLED)) {
      g_propagate_error(error,g_steal_pointer(&cache_error));return NULL;
    }
  }
  g_propagate_error(error,g_steal_pointer(&failure));return NULL;
}
static gboolean remove_missing_components(ECalClient *client,ICalComponentKind kind,const gchar *uid,const CwcRecord *found,GPtrArray *desired,GCancellable *cancel,GError **error) {
  if(!found) return TRUE;
  ICalComponent *item=i_cal_component_get_first_component(found->calendar,kind);
  while(item) {
    g_autofree gchar *rid=cwc_component_rid(item); gboolean retained=FALSE;
    for(guint i=0;i<desired->len;i++) { g_autofree gchar *other=cwc_component_rid(desired->pdata[i]); if(!g_strcmp0(rid ?: "",other ?: "")) retained=TRUE; }
    g_object_unref(item);
    if(!retained && !e_cal_client_remove_object_sync(client,uid,rid && *rid ? rid:NULL,E_CAL_OBJ_MOD_ONLY_THIS,E_CAL_OPERATION_FLAG_CONFLICT_FAIL,cancel,error)) return FALSE;
    item=i_cal_component_get_next_component(found->calendar,kind);
  }
  return TRUE;
}
gboolean cwc_records_write_with_retry(ECalClient *client,ICalComponentKind kind,ICalComponent *calendar,const CwcRecord *expected,gint64 *retry_after,GCancellable *cancel,GError **error) {
  if(retry_after) *retry_after=0;
  if(calendar && !cwc_record_validate(calendar,kind,error)) return FALSE;
  if(!calendar && !expected) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Select a saved task or journal entry")); return FALSE; }
  RecordAccess access={0};gboolean dav=remote(client,kind);if(dav) access=server_access(e_client_get_source(E_CLIENT(client)),cancel);
  if(dav ? access.known && !access.write:e_client_is_readonly(E_CLIENT(client))) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED,_("This list is read-only")); return FALSE; }
  g_autoptr(ICalComponent) comp=calendar ? i_cal_component_get_first_component(calendar,kind):NULL;
  const gchar *uid=comp ? i_cal_component_get_uid(comp):expected->uid;
  if(expected && g_strcmp0(uid,expected->uid)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Keep the saved resource UID when editing")); return FALSE; }
  g_autoptr(GPtrArray) current=cwc_records_load(client,kind,cancel,error); if(!current) return FALSE;
  CwcRecord *found=NULL; for(guint i=0;i<current->len;i++) { CwcRecord *r=current->pdata[i]; if(!g_strcmp0(r->uid,uid)) found=r; }
  if(expected ? (!found || g_strcmp0(found->version,expected->version)) : found!=NULL) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_WRONG_ETAG,_("This resource changed. Refresh the list and compare your draft before saving.")); return FALSE; }
  if(remote(client,kind)) {
    g_autoptr(ESourceRegistry) registry=cwc_registry_open(cancel,error); if(!registry) return FALSE;
    ESource *source=e_client_get_source(E_CLIENT(client)); g_autoptr(EWebDAVSession) session=cwc_dav_session_open(registry,source,cancel,error); if(!session) return FALSE;
    g_autofree gchar *base=url_for(source),*name=g_compute_checksum_for_string(G_CHECKSUM_SHA256,uid,-1);
    g_autofree gchar *href=found ? g_strdup(found->href):g_strdup_printf("%s%s%s.ics",base,g_str_has_suffix(base,"/") ? "":"/",name);
    g_autoptr(CwcHttpMessage) message=e_webdav_session_new_message(session,calendar ? "PUT":"DELETE",href,error); if(!message) return FALSE;
    g_autofree gchar *text=calendar ? cwc_component_serialize(calendar):NULL;
#if EDS_CHECK_VERSION(3,46,0)
    SoupMessageHeaders *headers=soup_message_get_request_headers(message); if(text) e_soup_session_util_set_message_request_body_from_data(message,TRUE,"text/calendar; charset=utf-8",text,strlen(text),NULL);
#else
    SoupMessageHeaders *headers=message->request_headers; if(text) soup_message_set_request(message,"text/calendar; charset=utf-8",SOUP_MEMORY_COPY,text,strlen(text));
#endif
    soup_message_headers_replace(headers,found ? "If-Match":"If-None-Match",found ? found->version:"*");
    g_autoptr(GByteArray) response=e_soup_session_send_message_simple_sync(E_SOUP_SESSION(session),message,cancel,error);
    if(!response) {
#if EDS_CHECK_VERSION(3,46,0)
      guint status=soup_message_get_status(message);SoupMessageHeaders *received=soup_message_get_response_headers(message);
#else
      guint status=message->status_code;SoupMessageHeaders *received=message->response_headers;
#endif
      if(retry_after && (status==429 || status==503)) *retry_after=cwc_retry_after(soup_message_headers_get_one(received,"Retry-After"),(g_get_real_time()+G_USEC_PER_SEC-1)/G_USEC_PER_SEC);
      return FALSE;
    }
    if(e_client_check_refresh_supported(E_CLIENT(client))) e_client_refresh_sync(E_CLIENT(client),cancel,NULL);
    return TRUE;
  }
  if(!calendar) return e_cal_client_remove_object_sync(client,uid,NULL,E_CAL_OBJ_MOD_ALL,E_CAL_OPERATION_FLAG_CONFLICT_FAIL,cancel,error);
  g_autoptr(GPtrArray) desired=g_ptr_array_new_with_free_func(g_object_unref);
  ICalComponent *item=i_cal_component_get_first_component(calendar,kind);
  while(item) { g_autofree gchar *rid=cwc_component_rid(item); if(rid && *rid) g_ptr_array_add(desired,item); else g_ptr_array_insert(desired,0,item); item=i_cal_component_get_next_component(calendar,kind); }
  ICalComponent *zone_comp=i_cal_component_get_first_component(calendar,I_CAL_VTIMEZONE_COMPONENT);
  while(zone_comp) {
    ICalTimezone *zone=i_cal_timezone_new(); gboolean ok=i_cal_timezone_set_component(zone,zone_comp) && e_cal_client_add_timezone_sync(client,zone,cancel,error); g_object_unref(zone); g_object_unref(zone_comp);
    if(!ok) { if(!error || !*error) g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("Use valid time zone definitions")); return FALSE; }
    zone_comp=i_cal_component_get_next_component(calendar,I_CAL_VTIMEZONE_COMPONENT);
  }
  g_autofree gchar *first_rid=cwc_component_rid(desired->pdata[0]);gboolean has_master=!first_rid || !*first_rid;
  /* Deleting an instance can add EXDATE to the master. Restore the desired
   * master after deleting obsolete instances so its recurrence stays exact. */
  if(has_master && !remove_missing_components(client,kind,uid,found,desired,cancel,error)) return FALSE;
  for(guint i=0;i<desired->len;i++) {
    ICalComponent *part=desired->pdata[i]; g_autofree gchar *rid=cwc_component_rid(part);
    if(!found && i==0) { g_autofree gchar *created=NULL; if(!e_cal_client_create_object_sync(client,part,E_CAL_OPERATION_FLAG_CONFLICT_FAIL,&created,cancel,error)) return FALSE; }
    else if(!e_cal_client_modify_object_sync(client,part,rid && *rid ? E_CAL_OBJ_MOD_THIS:E_CAL_OBJ_MOD_ALL,E_CAL_OPERATION_FLAG_CONFLICT_FAIL,cancel,error)) return FALSE;
  }
  if(!has_master && !remove_missing_components(client,kind,uid,found,desired,cancel,error)) return FALSE;
  return TRUE;
}

gboolean cwc_records_write(ECalClient *client,ICalComponentKind kind,ICalComponent *calendar,const CwcRecord *expected,GCancellable *cancel,GError **error) {
  return cwc_records_write_with_retry(client,kind,calendar,expected,NULL,cancel,error);
}
