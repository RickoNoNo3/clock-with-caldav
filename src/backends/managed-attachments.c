/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/managed-attachments.h"
#include "backends/attachment.h"
#include "backends/dav-collections.h"
#include "backends/source-settings.h"
#include "calendar/attachment.h"
#include "backends/managed-attempt.h"
#include <glib/gi18n-lib.h>
#include <errno.h>
void cwc_managed_attachments_free(CwcManagedAttachments *c) { if(c) { g_free(c->home); g_free(c->download_origin); g_free(c); } }
void cwc_managed_attachment_result_free(CwcManagedAttachmentResult *r) { if(r) { g_free(r->managed_id); g_free(r->etag); g_clear_object(&r->calendar); g_clear_error(&r->problem); g_free(r); } }
static gchar *origin(const gchar *text,GError **error) {
  g_autoptr(ESource) validated=cwc_dav_source("",text,NULL,error); if(!validated) return NULL;
#if EDS_CHECK_VERSION(3,46,0)
  g_autoptr(GUri) uri=g_uri_parse(text,G_URI_FLAGS_ENCODED,error); if(!uri) return NULL;
  return g_uri_join(G_URI_FLAGS_ENCODED,g_uri_get_scheme(uri),NULL,g_uri_get_host(uri),g_uri_get_port(uri),"",NULL,NULL);
#else
  SoupURI *uri=soup_uri_new(text); if(!uri) return NULL; soup_uri_set_path(uri,""); soup_uri_set_query(uri,NULL); soup_uri_set_fragment(uri,NULL); gchar *result=soup_uri_to_string(uri,FALSE); soup_uri_free(uri); gsize length=strlen(result); if(length && result[length-1]=='/') result[length-1]=0; return result;
#endif
}
gchar *cwc_managed_attachment_download_uri(const CwcManagedAttachments *caps,const gchar *uri,GError **error) {
  if(!caps->download_rebase) { g_autofree gchar *base=origin(uri,error); return base ? g_strdup(uri):NULL; }
  g_autofree gchar *base=origin(caps->download_origin ?: caps->home,error); if(!base) return NULL;
#if EDS_CHECK_VERSION(3,46,0)
  g_autoptr(GUri) parsed=g_uri_parse(uri,G_URI_FLAGS_ENCODED,error),root=g_uri_parse(base,G_URI_FLAGS_ENCODED,error); if(!parsed || !root) return NULL;
  return g_uri_join(G_URI_FLAGS_ENCODED,g_uri_get_scheme(root),NULL,g_uri_get_host(root),g_uri_get_port(root),g_uri_get_path(parsed),g_uri_get_query(parsed),NULL);
#else
  SoupURI *parsed=soup_uri_new(uri),*root=soup_uri_new(base); if(!parsed || !root) { if(parsed) soup_uri_free(parsed); if(root) soup_uri_free(root); g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Use an HTTP(S) managed attachment URL")); return NULL; }
  soup_uri_set_scheme(parsed,root->scheme); soup_uri_set_host(parsed,root->host); soup_uri_set_port(parsed,root->port); soup_uri_set_user(parsed,NULL); soup_uri_set_password(parsed,NULL); soup_uri_set_fragment(parsed,NULL); gchar *result=soup_uri_to_string(parsed,FALSE); soup_uri_free(parsed); soup_uri_free(root); return result;
#endif
}
typedef struct { CwcManagedAttachments *caps; GError *error; GHashTable *seen; gboolean limits_only,home_only; } Discovery;
static gboolean discover_property(EWebDAVSession *session G_GNUC_UNUSED,xmlNode *prop,
#if EDS_CHECK_VERSION(3,46,0)
                                 const GUri *request G_GNUC_UNUSED,
#else
                                 const SoupURI *request G_GNUC_UNUSED,
#endif
                                 const gchar *href G_GNUC_UNUSED,guint status,gpointer data) {
  Discovery *d=data; if(!prop || status!=200) return TRUE;
  for(xmlNode *p=prop->children;p && !d->error;p=p->next) {
    if(p->type!=XML_ELEMENT_NODE || !p->ns || !xmlStrEqual(p->ns->href,BAD_CAST E_WEBDAV_NS_CALDAV)) continue;
    gboolean size=xmlStrEqual(p->name,BAD_CAST "max-attachment-size"),count=xmlStrEqual(p->name,BAD_CAST "max-attachments-per-resource"),base=xmlStrEqual(p->name,BAD_CAST "managed-attachments-server-URL"); if(!size && !count && !base) continue;
    if((base && d->limits_only) || ((size || count) && d->home_only)) continue;
    if(!g_hash_table_add(d->seen,g_strdup((const gchar *)p->name))) goto invalid;
    if(base) {
      d->caps->download_rebase=TRUE; guint n=0;
      for(xmlNode *h=p->children;h;h=h->next) if(h->type==XML_ELEMENT_NODE) {
        if(!e_xml_is_element_name(h,E_WEBDAV_NS_DAV,"href") || n++) goto invalid;
        const gchar *value=(const gchar *)e_xml_get_node_text(h); if(!value || !*value) goto invalid;
        g_autofree gchar *plain=origin(value,&d->error); if(!plain) return FALSE;
        /* The property contains only scheme and authority, with optional '/'. */
        const gchar *authority=strstr(value,"://"),*tail=authority ? strpbrk(authority+3,"/?#"):NULL; if(!authority || (tail && strcmp(tail,"/"))) goto invalid;
        d->caps->download_origin=g_strdup(plain);
      }
    } else {
      const gchar *value=(const gchar *)e_xml_get_node_text(p); if(!value || !*value) goto invalid;
      for(const gchar *q=value;*q;q++) if(!g_ascii_isdigit(*q)) goto invalid;
      gchar *end=NULL; errno=0; guint64 number=g_ascii_strtoull(value,&end,10); if(errno || !end || *end) goto invalid;
      if(size) { d->caps->max_size_known=TRUE; d->caps->max_size=number; } else { d->caps->max_count_known=TRUE; d->caps->max_count=number; }
    }
  }
  return !d->error;
invalid: g_set_error_literal(&d->error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The server returned invalid managed attachment capabilities")); return FALSE;
}
static void discovery_queued(SoupSession *session G_GNUC_UNUSED,SoupMessage *message,gpointer data G_GNUC_UNUSED) { cwc_attachment_http_single_request(message); }
static void guard_discovery(EWebDAVSession *session) {
  if(g_object_get_data(G_OBJECT(session),"cwc-managed-discovery-guard")) return;
  g_object_set_data(G_OBJECT(session),"cwc-managed-discovery-guard",GINT_TO_POINTER(1));
  g_signal_connect(session,"request-queued",G_CALLBACK(discovery_queued),NULL);
}
CwcManagedAttachments *cwc_managed_attachments_discover(EWebDAVSession *session,const gchar *home,GCancellable *cancel,GError **error) {
  guard_discovery(session);
  g_autofree gchar *base=origin(home,error); if(!base) return NULL;
  g_autoptr(CwcManagedAttachments) caps=g_new0(CwcManagedAttachments,1); caps->home=g_strdup(home);
  g_autoptr(GHashTable) capabilities=NULL,methods=NULL; if(!e_webdav_session_options_sync(session,home,&capabilities,&methods,cancel,error)) return NULL;
  caps->supported=capabilities && g_hash_table_contains(capabilities,"calendar-managed-attachments"); caps->per_instance=caps->supported && !g_hash_table_contains(capabilities,"calendar-managed-attachments-no-recurrence");
  if(!caps->supported) return g_steal_pointer(&caps);
  g_autoptr(EXmlDocument) xml=e_xml_document_new(E_WEBDAV_NS_DAV,"propfind"); e_xml_document_add_namespaces(xml,"C",E_WEBDAV_NS_CALDAV,NULL); e_xml_document_start_element(xml,NULL,"prop");
  const gchar *names[]={"managed-attachments-server-URL"}; for(guint i=0;i<1;i++) e_xml_document_add_empty_element(xml,E_WEBDAV_NS_CALDAV,names[i]); e_xml_document_end_element(xml);
  g_autoptr(GHashTable) seen=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL); Discovery d={caps,NULL,seen,FALSE,TRUE};
  gboolean ok=e_webdav_session_propfind_sync(session,home,E_WEBDAV_DEPTH_THIS,xml,discover_property,&d,cancel,error);
  if(d.error) { if(error && !*error) g_propagate_error(error,d.error); else g_error_free(d.error); return NULL; } if(!ok) return NULL;
  return g_steal_pointer(&caps);
}
gboolean cwc_managed_attachments_limits(EWebDAVSession *session,CwcManagedAttachments *caps,const gchar *collection,GCancellable *cancel,GError **error) {
  guard_discovery(session); g_autofree gchar *base=origin(collection,error); if(!base) return FALSE;
  caps->max_size_known=caps->max_count_known=FALSE; caps->max_size=caps->max_count=0;
  g_autoptr(EXmlDocument) xml=e_xml_document_new(E_WEBDAV_NS_DAV,"propfind"); e_xml_document_add_namespaces(xml,"C",E_WEBDAV_NS_CALDAV,NULL); e_xml_document_start_element(xml,NULL,"prop");
  e_xml_document_add_empty_element(xml,E_WEBDAV_NS_CALDAV,"max-attachment-size"); e_xml_document_add_empty_element(xml,E_WEBDAV_NS_CALDAV,"max-attachments-per-resource"); e_xml_document_end_element(xml);
  g_autoptr(GHashTable) seen=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL); Discovery d={caps,NULL,seen,TRUE,FALSE};
  gboolean ok=e_webdav_session_propfind_sync(session,collection,E_WEBDAV_DEPTH_THIS,xml,discover_property,&d,cancel,error);
  if(d.error) { if(error && !*error) g_propagate_error(error,d.error); else g_error_free(d.error); return FALSE; }
  return ok;
}
typedef struct { GPtrArray *homes; gchar *principal; } AttachmentHomes;
static gboolean attachment_home_property(EWebDAVSession *session,xmlNode *node,
#if EDS_CHECK_VERSION(3,46,0)
                                        const GUri *request,
#else
                                        const SoupURI *request,
#endif
                                        const gchar *href G_GNUC_UNUSED,guint status,gpointer data) {
  AttachmentHomes *homes=data; if(!node || status!=200) return TRUE;
  xmlNode *set=e_xml_find_child(node,E_WEBDAV_NS_CALDAV,"calendar-home-set");
  for(xmlNode *child=set ? set->children:NULL;child;child=child->next) {
    if(!e_xml_is_element_name(child,E_WEBDAV_NS_DAV,"href")) continue;
    const gchar *text=(const gchar *)e_xml_get_node_text(child); if(!text || !*text) continue;
    gchar *full=e_webdav_session_ensure_full_uri(session,request,text); if(!full) continue;
    gboolean duplicate=FALSE; for(guint i=0;i<homes->homes->len;i++) duplicate|=!g_strcmp0(full,homes->homes->pdata[i]);
    if(duplicate) g_free(full); else g_ptr_array_add(homes->homes,full);
  }
  xmlNode *principal_node=e_xml_find_child(node,E_WEBDAV_NS_DAV,"current-user-principal");
  const gchar *principal=principal_node ? (const gchar *)e_xml_find_child_and_get_text(principal_node,E_WEBDAV_NS_DAV,"href"):NULL;
  if(principal && *principal && !homes->principal) homes->principal=e_webdav_session_ensure_full_uri(session,request,principal);
  return TRUE;
}
static EWebDAVSession *attachment_session(ESourceRegistry *registry,ESource *source,const gchar *url,const gchar *account,GCancellable *cancel,GError **error) {
  g_autoptr(ESource) valid=cwc_dav_source("",url,NULL,error); if(!valid) return NULL;
  if(cwc_attachment_same_origin(account,url)) return cwc_dav_session_open(registry,source,cancel,error);
  g_autoptr(EWebDAVSession) session=e_webdav_session_new(valid);
  if(!cwc_proxy_configure_session(SOUP_SESSION(session),registry,source,error)) return NULL;
  return g_steal_pointer(&session);
}
static gboolean attachment_homes_read(EWebDAVSession *session,const gchar *url,AttachmentHomes *homes,GCancellable *cancel,GError **error) {
  g_autoptr(EXmlDocument) xml=e_xml_document_new(E_WEBDAV_NS_DAV,"propfind"); e_xml_document_add_namespaces(xml,"C",E_WEBDAV_NS_CALDAV,NULL);
  e_xml_document_start_element(xml,NULL,"prop"); e_xml_document_add_empty_element(xml,E_WEBDAV_NS_CALDAV,"calendar-home-set"); e_xml_document_add_empty_element(xml,NULL,"current-user-principal"); e_xml_document_end_element(xml);
  guard_discovery(session);
  return e_webdav_session_propfind_sync(session,url,E_WEBDAV_DEPTH_THIS,xml,attachment_home_property,homes,cancel,error);
}
CwcManagedAttachments *cwc_managed_attachments_for_source(ESourceRegistry *registry,ESource *source,GCancellable *cancel,GError **error) {
  if(!e_source_registry_check_enabled(registry,source)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED,_("Enable the account before downloading this attachment")); return NULL; }
  g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,source);
  if(!settings->remote || !settings->url) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("Select a CalDAV account or calendar")); return NULL; }
  g_autoptr(EWebDAVSession) session=attachment_session(registry,source,settings->url,settings->url,cancel,error); if(!session) return NULL;
  g_autoptr(GPtrArray) candidates=g_ptr_array_new_with_free_func(g_free); AttachmentHomes homes={candidates,NULL};
  gboolean ok=attachment_homes_read(session,settings->url,&homes,cancel,error);
  g_autofree gchar *principal=g_steal_pointer(&homes.principal); if(!ok) return NULL;
  if(!candidates->len && principal && g_strcmp0(principal,settings->url)) {
    g_clear_object(&session); session=attachment_session(registry,source,principal,settings->url,cancel,error); if(!session) return NULL;
    ok=attachment_homes_read(session,principal,&homes,cancel,error); g_free(homes.principal); if(!ok) return NULL;
  }
  const gchar *home=NULL; gsize best=0;
  for(guint i=0;i<candidates->len;i++) {
    const gchar *candidate=candidates->pdata[i]; gsize n=strlen(candidate);
    if(n>best && g_str_has_prefix(settings->url,candidate) && (candidate[n-1]=='/' || !settings->url[n] || settings->url[n]=='/')) { home=candidate; best=n; }
  }
  if(!home && candidates->len==1) home=candidates->pdata[0];
  if(!home) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The server did not identify a calendar home for this calendar")); return NULL; }
  g_clear_object(&session); session=attachment_session(registry,source,home,settings->url,cancel,error); if(!session) return NULL;
  return cwc_managed_attachments_discover(session,home,cancel,error);
}
static gboolean etag_valid(const gchar *etag) {
  if(!etag || strlen(etag)<2 || etag[0]!='"' || etag[strlen(etag)-1]!='"') return FALSE;
  for(gsize i=1;i<strlen(etag)-1;i++) if((guchar)etag[i]<33 || etag[i]=='"' || etag[i]==127) return FALSE;
  return TRUE;
}
static gboolean rid_valid(const gchar *rid) {
  if(!rid) return TRUE;
  g_auto(GStrv) values=g_strsplit(rid,",",-1); g_autoptr(GHashTable) seen=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
  for(guint i=0;values[i];i++) {
    g_autofree gchar *upper=g_ascii_strup(values[i],-1); if(!*upper || !g_hash_table_add(seen,g_strdup(upper))) return FALSE; if(!g_strcmp0(upper,"M")) continue;
    g_autoptr(ICalTime) time=i_cal_time_new_from_string(values[i]); if(!time || i_cal_time_is_null_time(time) || !i_cal_time_is_valid_time(time)) return FALSE;
  }
  return TRUE;
}
static CwcManagedAttachmentResult *invalid_operation(GError **error) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Use a saved resource version and valid managed attachment operation parameters")); return NULL; }
CwcManagedAttachmentResult *cwc_managed_attachment_change(EWebDAVSession *session,const CwcManagedAttachments *caps,const gchar *resource,const gchar *etag,CwcAttachmentAction action,const gchar *managed_id,const gchar *rid,GBytes *bytes,const gchar *filename,const gchar *type,guint64 existing_count,GCancellable *cancel,GError **error) {
  if(cancel && g_cancellable_set_error_if_cancelled(cancel,error)) return NULL;
  if(!caps->supported) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("This server does not advertise managed attachments")); return NULL; }
  if(action<CWC_ATTACHMENT_ADD || action>CWC_ATTACHMENT_REMOVE || !etag_valid(etag) || !rid_valid(rid) || (rid && (!caps->per_instance || action==CWC_ATTACHMENT_UPDATE)) || (action==CWC_ATTACHMENT_ADD ? managed_id!=NULL : !managed_id || !*managed_id) || (action!=CWC_ATTACHMENT_REMOVE && (!bytes || !type || !*type)) || (action==CWC_ATTACHMENT_REMOVE && bytes)) return invalid_operation(error);
  g_autofree gchar *base=origin(resource,error); if(!base) return NULL;
  if(strchr(resource,'#')) return invalid_operation(error);
  const gchar *query=strchr(resource,'?'); if(query) { g_auto(GStrv) fields=g_strsplit(query+1,"&",-1); for(guint i=0;fields[i];i++) { gchar *equal=strchr(fields[i],'='); if(equal) *equal=0; g_autofree gchar *key=g_uri_unescape_string(fields[i],NULL); if(!key || !g_strcmp0(key,"action") || !g_strcmp0(key,"managed-id") || !g_strcmp0(key,"rid")) return invalid_operation(error); } }
  if((action==CWC_ATTACHMENT_ADD && caps->max_count_known && existing_count>=caps->max_count) || (bytes && caps->max_size_known && g_bytes_get_size(bytes)>caps->max_size)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NO_SPACE,_("The managed attachment exceeds the server's size or count limit")); return NULL; }
  g_autofree gchar *safe_name=NULL;
  if(action!=CWC_ATTACHMENT_REMOVE) {
    for(const gchar *p=type;*p;p++) if(((guchar)*p<32 && *p!='\t') || *p==127) return invalid_operation(error);
    g_autofree gchar *mime=g_strndup(type,strcspn(type,";")); g_strstrip(mime);
    g_autoptr(ICalProperty) valid=cwc_attachment_link(NULL,"https://attachment.invalid/",filename,mime,error); if(!valid) return NULL;
    if(filename && *filename) safe_name=cwc_attachment_name(valid);
  }
  const gchar *actions[]={"attachment-add","attachment-update","attachment-remove"}; g_autofree gchar *id=managed_id ? g_uri_escape_string(managed_id,NULL,FALSE):NULL,*recurrence=rid ? g_uri_escape_string(rid,NULL,FALSE):NULL;
  g_autofree gchar *uri=g_strdup_printf("%s%caction=%s%s%s%s%s",resource,query ? '&':'?',actions[action],id ? "&managed-id=":"",id ?: "",recurrence ? "&rid=":"",recurrence ?: "");
  g_autoptr(CwcHttpMessage) message=e_webdav_session_new_message(session,"POST",uri,error); if(!message) return NULL;
  gsize size=0; const gchar *body=bytes ? g_bytes_get_data(bytes,&size):NULL;
#if EDS_CHECK_VERSION(3,46,0)
  SoupMessageHeaders *headers=soup_message_get_request_headers(message); if(bytes) e_soup_session_util_set_message_request_body_from_data(message,TRUE,type,body ?: "",size,NULL);
#else
  SoupMessageHeaders *headers=message->request_headers; if(bytes) soup_message_set_request(message,type,SOUP_MEMORY_COPY,body ?: "",size);
#endif
  soup_message_headers_replace(headers,"If-Match",etag); soup_message_headers_replace(headers,"Prefer","return=representation");
  if(safe_name && bytes) { g_autofree gchar *escaped=g_uri_escape_string(safe_name,NULL,FALSE),*value=g_strdup_printf("attachment; filename=\"attachment\"; filename*=UTF-8''%s",escaped); soup_message_headers_replace(headers,"Content-Disposition",value); }
  /* Redirects of a mutation require the caller to resolve the resource first. */
  cwc_attachment_http_single_request(message);
  g_autoptr(GError) local=NULL; g_autoptr(GByteArray) response=e_soup_session_send_message_simple_sync(E_SOUP_SESSION(session),message,cancel,&local);
#if EDS_CHECK_VERSION(3,46,0)
  guint status=soup_message_get_status(message); SoupMessageHeaders *reply=soup_message_get_response_headers(message);
#else
  guint status=message->status_code; SoupMessageHeaders *reply=message->response_headers;
#endif
  if(!response && status>=300 && status<=599) { if(local) g_propagate_error(error,g_steal_pointer(&local)); else g_set_error(error,G_IO_ERROR,G_IO_ERROR_FAILED,_("Managed attachment request failed (HTTP %u)"),status); return NULL; }
  CwcManagedAttachmentResult *result=g_new0(CwcManagedAttachmentResult,1); result->reload=TRUE;
  if(!response) { result->indeterminate=TRUE; result->problem=g_steal_pointer(&local); return result; }
  result->committed=TRUE; result->managed_id=g_strdup(soup_message_headers_get_one(reply,"Cal-Managed-ID")); result->etag=g_strdup(soup_message_headers_get_one(reply,"ETag"));
  if(response->len) {
    g_autofree gchar *text=g_strndup((const gchar *)response->data,response->len); result->calendar=i_cal_component_new_from_string(text);
    if(!result->calendar || i_cal_component_isa(result->calendar)!=I_CAL_VCALENDAR_COMPONENT || i_cal_component_count_errors(result->calendar)) g_clear_object(&result->calendar);
  }
  if((action!=CWC_ATTACHMENT_REMOVE && (!result->managed_id || !*result->managed_id)) || (result->etag && !etag_valid(result->etag))) g_set_error_literal(&result->problem,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The attachment request succeeded. Reload the resource to check the server result."));
  result->reload=!result->calendar || !result->etag || result->problem;
  return result;
}

void cwc_managed_change_free(CwcManagedChange *change) {
  if(!change) return;
  cwc_managed_attachment_result_free(change->request); cwc_family_free(change->current); g_clear_error(&change->problem); g_free(change);
}
static gboolean attachment_id_present(ICalComponent *component,const gchar *id) {
  for(ICalProperty *p=i_cal_component_get_first_property(component,I_CAL_ATTACH_PROPERTY);p;) {
    g_autofree gchar *value=cwc_attachment_parameter(p,I_CAL_MANAGEDID_PARAMETER); gboolean found=!g_strcmp0(value,id); g_object_unref(p); if(found) return TRUE;
    p=i_cal_component_get_next_property(component,I_CAL_ATTACH_PROPERTY);
  }
  return FALSE;
}
static gboolean attachment_targets(const CwcFamily *family,const gchar *rid,const gchar *id,gboolean require_all,guint64 *count,GError **error) {
  g_auto(GStrv) targets=rid ? g_strsplit(rid,",",-1):NULL; guint matched=0,found=0; *count=0; g_autoptr(GHashTable) ids=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
  for(guint i=0;i<family->family->len;i++) {
    ICalComponent *component=family->family->pdata[i]; g_autofree gchar *key=cwc_component_rid(component); gboolean selected=!targets;
    for(guint j=0;targets && targets[j];j++) if(!g_ascii_strcasecmp(targets[j],key && *key ? key:"M")) { selected=TRUE; matched++; }
    for(ICalProperty *p=i_cal_component_get_first_property(component,I_CAL_ATTACH_PROPERTY);p;) { gchar *value=cwc_attachment_parameter(p,I_CAL_MANAGEDID_PARAMETER); if(value && *value) g_hash_table_add(ids,value); else g_free(value); g_object_unref(p); p=i_cal_component_get_next_property(component,I_CAL_ATTACH_PROPERTY); }
    if(!selected) continue;
    gboolean present=id && attachment_id_present(component,id); found+=present;
    if(id && !present && (require_all || targets)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("The selected managed attachment is no longer present")); return FALSE; }
  }
  *count=g_hash_table_size(ids);
  if(id && !found) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("The selected managed attachment is no longer present")); return FALSE; }
  if(targets && matched!=g_strv_length(targets)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,cwc_managed_calendar_kind(family->calendar)==I_CAL_VEVENT_COMPONENT ? _("Reload the event to select stored recurrence instances"):_("Reload the entry to select stored recurrence instances")); return FALSE; }
  return TRUE;
}
CwcManagedChange *cwc_managed_attachment_apply(ECalClient *client,const gchar *uid,const gchar *revision,CwcAttachmentAction action,const gchar *managed_id,const gchar *rid,GBytes *bytes,const gchar *filename,const gchar *type,GCancellable *cancel,GError **error) {
  ESource *source=e_client_get_source(E_CLIENT(client));
  if(e_client_is_readonly(E_CLIENT(client))) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED,_("This calendar is read-only")); return NULL; }
  if(!uid || !*uid || !revision || !*revision || !rid_valid(rid) || action<CWC_ATTACHMENT_ADD || action>CWC_ATTACHMENT_REMOVE || (action==CWC_ATTACHMENT_ADD ? managed_id!=NULL:!managed_id || !*managed_id) || (rid && action==CWC_ATTACHMENT_UPDATE) || (action==CWC_ATTACHMENT_REMOVE ? bytes!=NULL:!bytes || !type || !*type)) { invalid_operation(error); return NULL; }
  if(type) {
    for(const gchar *p=type;*p;p++) if(((guchar)*p<32 && *p!='\t') || *p==127) { invalid_operation(error); return NULL; }
    g_autofree gchar *mime=g_strndup(type,strcspn(type,";")); g_strstrip(mime); g_autoptr(ICalProperty) valid=cwc_attachment_link(NULL,"https://attachment.invalid/",filename,mime,error); if(!valid) return NULL;
  }
  g_autoptr(CwcOutboxLease) lease=cwc_managed_attempt_claim(e_source_get_uid(source),uid,error); if(!lease) return NULL;
  g_autoptr(GError) saved_error=NULL; g_autoptr(CwcManagedAttempt) saved=cwc_managed_attempt_read(e_source_get_uid(source),uid,&saved_error);
  if(saved || !g_error_matches(saved_error,G_FILE_ERROR,G_FILE_ERROR_NOENT)) { if(saved_error) g_propagate_error(error,g_steal_pointer(&saved_error)); else g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_PENDING,_("Review the saved managed attachment operation before continuing")); return NULL; }
  g_autoptr(ESourceRegistry) registry=cwc_registry_open(cancel,error); if(!registry) return NULL;
  g_autoptr(CwcManagedAttachments) caps=cwc_managed_attachments_for_source(registry,source,cancel,error); if(!caps) return NULL;
  if(!caps->supported || (rid && !caps->per_instance)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("This server does not support the selected managed attachment operation")); return NULL; }
  g_autoptr(CwcFamily) before=cwc_managed_family_read(client,uid,cancel,error); if(!before) return NULL;
  if(!before->revision || g_strcmp0(before->revision,revision)) { g_set_error_literal(error,E_CLIENT_ERROR,E_CLIENT_ERROR_OUT_OF_SYNC,cwc_managed_client_kind(client)==I_CAL_VEVENT_COMPONENT ? _("The event changed on the server. Reload it before managing attachments."):_("The calendar resource changed on the server. Reload it before managing attachments.")); return NULL; }
  if(!before->href || !before->etag || !before->calendar || !before->family->len) return invalid_operation(error),NULL;
  guint64 count=0; if(!attachment_targets(before,rid,managed_id,FALSE,&count,error)) return NULL;
  g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,source);
  if(!cwc_attachment_same_origin(settings->url,before->href)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED,_("The calendar resource belongs to a different server")); return NULL; }
  g_autoptr(EWebDAVSession) session=cwc_dav_session_open(registry,source,cancel,error); if(!session) return NULL;
  if(!cwc_managed_attachments_limits(session,caps,settings->url,cancel,error)) return NULL;
  g_autofree gchar *etag=g_strdup_printf("\"%s\"",before->etag);
  if(!etag_valid(etag)) { invalid_operation(error); return NULL; }
  if((action==CWC_ATTACHMENT_ADD && caps->max_count_known && count>=caps->max_count) || (bytes && caps->max_size_known && g_bytes_get_size(bytes)>caps->max_size)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NO_SPACE,_("The managed attachment exceeds the server's size or count limit")); return NULL; }
  if(cancel && g_cancellable_set_error_if_cancelled(cancel,error)) return NULL;
  g_autoptr(CwcManagedAttempt) attempt=cwc_managed_attempt_begin(e_source_get_uid(source),uid,before,action,managed_id,rid,bytes,filename,type,error); if(!attempt) return NULL;
  g_autoptr(CwcManagedAttachmentResult) request=cwc_managed_attachment_change(session,caps,before->href,etag,action,managed_id,rid,bytes,filename,type,count,cancel,error); if(!request) return NULL;
  CwcManagedChange *change=g_new0(CwcManagedChange,1); change->request=g_steal_pointer(&request);
  if(change->request->calendar) {
    ICalComponentKind kind=cwc_managed_client_kind(client);
    guint events=0; gboolean valid=cwc_managed_calendar_kind(change->request->calendar)==kind;
    for(ICalComponent *component=i_cal_component_get_first_component(change->request->calendar,kind);component;) { events++; valid&=!g_strcmp0(i_cal_component_get_uid(component),uid); g_object_unref(component); component=i_cal_component_get_next_component(change->request->calendar,kind); }
    if(!events || !valid) { g_clear_object(&change->request->calendar); change->request->reload=TRUE; if(!change->request->problem) g_set_error_literal(&change->request->problem,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,kind==I_CAL_VEVENT_COMPONENT ? _("The attachment response belongs to a different event. Review the server result."):_("The attachment response belongs to a different resource. Review the server result.")); }
  }
  change->current=cwc_managed_family_read(client,uid,cancel,&change->problem);
  if(!change->current || !change->current->calendar || !change->current->family->len) {
    if(!change->problem) g_set_error_literal(&change->problem,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("Reload the resource to review the managed attachment result"));
    change->request->reload=TRUE; return change;
  }
  guint64 ignored=0;
  if(!change->request->indeterminate && !attachment_targets(change->current,rid,action==CWC_ATTACHMENT_REMOVE ? NULL:change->request->managed_id,action==CWC_ATTACHMENT_ADD,&ignored,&change->problem)) change->request->reload=TRUE;
  if(action==CWC_ATTACHMENT_UPDATE && change->request->managed_id) {
    for(guint i=0;i<before->family->len;i++) {
      ICalComponent *original=before->family->pdata[i]; if(!attachment_id_present(original,managed_id)) continue;
      g_autofree gchar *key=cwc_component_rid(original); gboolean found=FALSE;
      for(guint j=0;j<change->current->family->len;j++) { ICalComponent *current=change->current->family->pdata[j]; g_autofree gchar *other=cwc_component_rid(current); if(!g_strcmp0(key,other) && attachment_id_present(current,change->request->managed_id) && (!g_strcmp0(managed_id,change->request->managed_id) || !attachment_id_present(current,managed_id))) found=TRUE; }
      if(!found) { if(!change->problem) g_set_error_literal(&change->problem,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("Reload the resource to review the managed attachment result")); change->request->reload=TRUE; }
    }
  }
  if(action==CWC_ATTACHMENT_REMOVE) {
    for(guint i=0;i<change->current->family->len;i++) {
      ICalComponent *component=change->current->family->pdata[i]; g_autofree gchar *key=cwc_component_rid(component); gboolean selected=!rid;
      g_auto(GStrv) targets=rid ? g_strsplit(rid,",",-1):NULL; for(guint j=0;targets && targets[j];j++) selected|=!g_ascii_strcasecmp(targets[j],key && *key ? key:"M");
      if(selected && attachment_id_present(component,managed_id)) { if(!change->problem) g_set_error_literal(&change->problem,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("Reload the resource to review the managed attachment result")); change->request->reload=TRUE; }
    }
  }
  if(!change->problem && !change->request->problem && !change->request->indeterminate && !change->request->reload) cwc_managed_attempt_clear(attempt,&change->problem);
  return change;
}
