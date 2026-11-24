/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/dav-sync.h"
#include <glib/gi18n-lib.h>
#include <string.h>
#define BATCH_SIZE 64u
#define MAX_RESOURCE (8u*1024u*1024u)
static gboolean invalid(GError **error) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("Invalid synchronized calendar resource"));return FALSE;}
void cwc_dav_identity_free(CwcDavIdentity *i) {if(i) {g_free(i->uid);g_clear_pointer(&i->instances,g_hash_table_unref);g_free(i);}}
static gboolean supported_kind(ICalComponentKind kind) {return kind==I_CAL_VEVENT_COMPONENT || kind==I_CAL_VTODO_COMPONENT || kind==I_CAL_VJOURNAL_COMPONENT || kind==I_CAL_VFREEBUSY_COMPONENT || kind==I_CAL_VAVAILABILITY_COMPONENT;}
gboolean cwc_dav_identity_valid(const CwcDavIdentity *i) {
  if(!i || !i->uid || !*i->uid || strlen(i->uid)>4096 || !g_utf8_validate(i->uid,-1,NULL) || !supported_kind(i->kind) || !i->instances || !g_hash_table_size(i->instances) || g_hash_table_size(i->instances)>10000) return FALSE;
  GHashTableIter iter;gpointer key;g_hash_table_iter_init(&iter,i->instances);
  while(g_hash_table_iter_next(&iter,&key,NULL)) {
    const gchar *rid=key;if(!*rid) continue;
    g_autoptr(ICalTime) time=i_cal_time_new_from_string(rid);g_autofree gchar *canonical=time && i_cal_time_is_valid_time(time) && !i_cal_time_is_null_time(time) ? i_cal_time_as_ical_string(time):NULL;
    if(g_strcmp0(rid,canonical)) return FALSE;
  }
  return TRUE;
}
CwcDavIdentity *cwc_dav_identity_copy(const CwcDavIdentity *i) {
  CwcDavIdentity *copy=g_new0(CwcDavIdentity,1);copy->uid=g_strdup(i->uid);copy->kind=i->kind;copy->instances=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
  GHashTableIter iter;gpointer key;g_hash_table_iter_init(&iter,i->instances);while(g_hash_table_iter_next(&iter,&key,NULL)) g_hash_table_add(copy->instances,g_strdup(key));return copy;
}
CwcDavIdentity *cwc_dav_identity_parse(const gchar *text,gsize size,GError **error) {
  if(!text || !size || size>MAX_RESOURCE || memchr(text,0,size) || !g_utf8_validate(text,size,NULL)) {invalid(error);return NULL;}
  g_autofree gchar *terminated=g_strndup(text,size);g_autoptr(ICalComponent) root=i_cal_component_new_from_string(terminated);
  if(!root || i_cal_component_isa(root)!=I_CAL_VCALENDAR_COMPONENT || i_cal_component_count_errors(root)) {invalid(error);return NULL;}
  g_autoptr(CwcDavIdentity) identity=g_new0(CwcDavIdentity,1);identity->instances=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
  gboolean valid=TRUE;
  for(ICalComponent *c=i_cal_component_get_first_component(root,I_CAL_ANY_COMPONENT);c;) {
    ICalComponentKind kind=i_cal_component_isa(c);
    if(kind!=I_CAL_VTIMEZONE_COMPONENT) {
      const gchar *uid=i_cal_component_get_uid(c);g_autofree gchar *rid=cwc_component_rid(c);
      if(!supported_kind(kind) || !uid || !*uid || (identity->uid && (identity->kind!=kind || strcmp(identity->uid,uid))) || g_hash_table_contains(identity->instances,rid ?: "")) valid=FALSE;
      else {if(!identity->uid) {identity->uid=g_strdup(uid);identity->kind=kind;}g_hash_table_add(identity->instances,g_strdup(rid ?: ""));}
    }
    g_object_unref(c);c=i_cal_component_get_next_component(root,I_CAL_ANY_COMPONENT);
  }
  if(!valid || !cwc_dav_identity_valid(identity)) {invalid(error);return NULL;}return g_steal_pointer(&identity);
}
static xmlNode *unique(xmlNode *parent,const gchar *ns,const gchar *name,gboolean *valid) {
  xmlNode *result=NULL;for(xmlNode *n=parent ? parent->children:NULL;n;n=n->next) if(e_xml_is_element_name(n,ns,name)) {if(result) *valid=FALSE;result=n;}return result;
}
static gchar *plain(xmlNode *node,gboolean *valid) {
  if(!node) {*valid=FALSE;return NULL;}GString *s=g_string_new(NULL);
  for(xmlNode *n=node->children;n;n=n->next) {if(n->type==XML_TEXT_NODE || n->type==XML_CDATA_SECTION_NODE) g_string_append(s,(const gchar *)n->content);else if(n->type!=XML_COMMENT_NODE) *valid=FALSE;}return g_string_free(s,FALSE);
}
static gchar *property(xmlNode *response,const gchar *ns,const gchar *name,gboolean *valid) {
  gchar *result=NULL;
  for(xmlNode *block=response->children;block && *valid;block=block->next) {
    if(!e_xml_is_element_name(block,E_WEBDAV_NS_DAV,"propstat")) continue;
    xmlNode *prop=unique(block,E_WEBDAV_NS_DAV,"prop",valid),*value=unique(prop,ns,name,valid);if(!value) continue;
    g_autofree gchar *status=plain(unique(block,E_WEBDAV_NS_DAV,"status",valid),valid);guint code=0;
    if(result || !status || !soup_headers_parse_status_line(status,NULL,&code,NULL) || code!=200) {*valid=FALSE;break;}
    result=plain(value,valid);
  }
  if(!result) *valid=FALSE;
  return result;
}
static gboolean identify_batch(const gchar *collection,CwcDavDelta *d,GHashTable *requested,const GByteArray *body,GError **error) {
  if(memchr(body->data,0,body->len)) return invalid(error);
  xmlDoc *doc=xmlReadMemory((const gchar *)body->data,body->len,"multiget.xml",NULL,XML_PARSE_NONET|XML_PARSE_NOERROR|XML_PARSE_NOWARNING);if(!doc) return invalid(error);
  xmlNode *root=xmlDocGetRootElement(doc);gboolean valid=!doc->intSubset && !doc->extSubset && e_xml_is_element_name(root,E_WEBDAV_NS_DAV,"multistatus");
  g_autoptr(GHashTable) found=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,(GDestroyNotify)cwc_dav_identity_free);
  for(xmlNode *r=root ? root->children:NULL;valid && r;r=r->next) {
    if(!e_xml_is_element_name(r,E_WEBDAV_NS_DAV,"response")) continue;
    g_autofree gchar *raw=plain(unique(r,E_WEBDAV_NS_DAV,"href",&valid),&valid),*url=valid ? cwc_dav_sync_resource_uri(collection,raw,NULL):NULL;
    if(!url || !g_hash_table_contains(requested,url) || g_hash_table_contains(found,url) || unique(r,E_WEBDAV_NS_DAV,"status",&valid)) {valid=FALSE;break;}
    g_autofree gchar *etag=property(r,E_WEBDAV_NS_DAV,"getetag",&valid),*text=property(r,E_WEBDAV_NS_CALDAV,"calendar-data",&valid);
    if(!valid) break;
    if(g_strcmp0(etag,g_hash_table_lookup(d->changes,url))) {xmlFreeDoc(doc);g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_WRONG_ETAG,_("The calendar changed while synchronization was being checked"));return FALSE;}
    CwcDavIdentity *identity=cwc_dav_identity_parse(text,strlen(text),NULL);if(!identity) {valid=FALSE;break;}g_hash_table_insert(found,g_steal_pointer(&url),identity);
  }
  xmlFreeDoc(doc);if(!valid || g_hash_table_size(found)!=g_hash_table_size(requested)) return invalid(error);
  GHashTableIter iter;gpointer key,value;g_hash_table_iter_init(&iter,found);while(g_hash_table_iter_next(&iter,&key,&value)) g_hash_table_replace(d->identities,g_strdup(key),cwc_dav_identity_copy(value));return TRUE;
}
gboolean cwc_dav_sync_identify(EWebDAVSession *session,const gchar *collection,CwcDavDelta *d,GCancellable *cancel,GError **error) {
  if(!cwc_dav_delta_is_inventory(collection,d,error)) return FALSE;
  if(!d->identities) d->identities=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,(GDestroyNotify)cwc_dav_identity_free);
  g_autoptr(GPtrArray) missing=g_ptr_array_new();GHashTableIter iter;gpointer key;
  g_hash_table_iter_init(&iter,d->changes);while(g_hash_table_iter_next(&iter,&key,NULL)) if(!g_hash_table_contains(d->identities,key)) g_ptr_array_add(missing,key);
  for(guint first=0;first<missing->len;first+=BATCH_SIZE) {
    if(cancel && g_cancellable_set_error_if_cancelled(cancel,error)) return FALSE;
    g_autoptr(EXmlDocument) request=e_xml_document_new(E_WEBDAV_NS_CALDAV,"calendar-multiget");e_xml_document_add_namespaces(request,"D",E_WEBDAV_NS_DAV,NULL);
    e_xml_document_start_element(request,E_WEBDAV_NS_DAV,"prop");e_xml_document_add_empty_element(request,E_WEBDAV_NS_DAV,"getetag");e_xml_document_add_empty_element(request,E_WEBDAV_NS_CALDAV,"calendar-data");e_xml_document_end_element(request);
    g_autoptr(GHashTable) requested=g_hash_table_new(g_str_hash,g_str_equal);
    for(guint i=first;i<MIN(first+BATCH_SIZE,missing->len);i++) {const gchar *url=missing->pdata[i];e_xml_document_start_element(request,E_WEBDAV_NS_DAV,"href");e_xml_document_write_string(request,url);e_xml_document_end_element(request);g_hash_table_add(requested,(gpointer)url);}
    g_autoptr(GByteArray) body=cwc_dav_sync_report(session,collection,request,cancel,error);if(!body || !identify_batch(collection,d,requested,body,error) || !cwc_dav_delta_is_inventory(collection,d,error)) return FALSE;
  }
  return TRUE;
}
static gchar *object_key(const gchar *uid,const gchar *rid) {return g_strdup_printf("%zu:%s%s",strlen(uid),uid,rid ?: "");}
gboolean cwc_dav_sync_objects_match(const CwcDavDelta *d,ICalComponentKind kind,const GSList *objects,gboolean *matches,GError **error) {
  *matches=FALSE;if(!d || !d->changes || !supported_kind(kind) || !d->identities || g_hash_table_size(d->identities)!=g_hash_table_size(d->changes)) return invalid(error);
  g_autoptr(GHashTable) expected=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,g_free),uids=g_hash_table_new(g_str_hash,g_str_equal),seen=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
  GHashTableIter resources;gpointer url,value;g_hash_table_iter_init(&resources,d->identities);
  while(g_hash_table_iter_next(&resources,&url,&value)) {
    CwcDavIdentity *i=value;const gchar *etag=g_hash_table_lookup(d->changes,url);if(!etag || !cwc_dav_identity_valid(i) || g_hash_table_contains(uids,i->uid)) return invalid(error);g_hash_table_add(uids,i->uid);
    if(i->kind!=kind) continue;
    GHashTableIter ids;gpointer rid;g_hash_table_iter_init(&ids,i->instances);while(g_hash_table_iter_next(&ids,&rid,NULL)) g_hash_table_insert(expected,object_key(i->uid,rid),e_webdav_session_util_maybe_dequote(g_strdup(etag)));
  }
  for(const GSList *it=objects;it;it=it->next) {
    ICalComponent *c=it->data;const gchar *uid=i_cal_component_get_uid(c);if(i_cal_component_isa(c)!=kind || !uid || !*uid) return TRUE;
    g_autofree gchar *rid=cwc_component_rid(c),*key=object_key(uid,rid),*etag=e_cal_util_component_dup_x_property(c,"X-EVOLUTION-CALDAV-ETAG");
    if(!etag || g_strcmp0(etag,g_hash_table_lookup(expected,key)) || g_hash_table_contains(seen,key)) return TRUE;
    g_hash_table_add(seen,g_steal_pointer(&key));
  }
  *matches=g_hash_table_size(seen)==g_hash_table_size(expected);return TRUE;
}
gboolean cwc_dav_sync_cache_matches(const CwcDavDelta *d,ECalClient *client,GCancellable *cancel,gboolean *matches,GError **error) {
  ICalComponentKind kind=I_CAL_NO_COMPONENT;
  switch(e_cal_client_get_source_type(client)) {case E_CAL_CLIENT_SOURCE_TYPE_EVENTS:kind=I_CAL_VEVENT_COMPONENT;break;case E_CAL_CLIENT_SOURCE_TYPE_TASKS:kind=I_CAL_VTODO_COMPONENT;break;case E_CAL_CLIENT_SOURCE_TYPE_MEMOS:kind=I_CAL_VJOURNAL_COMPONENT;break;default:break;}
  GSList *objects=NULL;*matches=FALSE;if(!e_cal_client_get_object_list_sync(client,"#t",&objects,cancel,error)) return FALSE;
  gboolean ok=cwc_dav_sync_objects_match(d,kind,objects,matches,error);g_slist_free_full(objects,g_object_unref);return ok;
}
