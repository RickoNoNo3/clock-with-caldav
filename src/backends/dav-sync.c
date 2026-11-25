/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/dav-sync.h"
#include <glib/gi18n-lib.h>
#include <libxml/uri.h>
#include <string.h>
#define MAX_RESPONSE (16u*1024u*1024u)
#define MAX_CHANGES 100000u
#define MAX_PAGES 128u
static CwcDavDelta *invalid(GError **error) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("Invalid collection synchronization response"));return NULL;}
void cwc_dav_delta_free(CwcDavDelta *d) {if(d) {g_free(d->token);g_hash_table_unref(d->changes);g_clear_pointer(&d->identities,g_hash_table_unref);g_free(d);}}
static CwcDavDelta *delta_new(void) {CwcDavDelta *d=g_new0(CwcDavDelta,1);d->changes=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,g_free);return d;}
static xmlNode *one(xmlNode *parent,const gchar *name,gboolean *valid) {
  xmlNode *result=NULL;for(xmlNode *n=parent ? parent->children:NULL;n;n=n->next) if(e_xml_is_element_name(n,E_WEBDAV_NS_DAV,name)) {if(result) *valid=FALSE;result=n;}return result;
}
static gchar *plain(xmlNode *node,gboolean *valid) {
  if(!node) return NULL;
  GString *s=g_string_new(NULL);
  for(xmlNode *n=node->children;n;n=n->next) {if(n->type==XML_TEXT_NODE || n->type==XML_CDATA_SECTION_NODE) g_string_append(s,(const gchar *)n->content);else if(n->type!=XML_COMMENT_NODE) *valid=FALSE;}
  return g_string_free(s,FALSE);
}
static gboolean valid_token(const gchar *token) {
  if(!token || !*token || strlen(token)>8192 || !g_utf8_validate(token,-1,NULL) || strpbrk(token," \t\r\n")) return FALSE;
  /* Sync tokens are server-owned opaque values. Some implementations return
   * base64 strings; round-trip them verbatim as XML text. */
  for(const gchar *p=token;*p;p++) if((guchar)*p<0x20 || (guchar)*p==0x7f) return FALSE;
  return TRUE;
}
static gint port(xmlURIPtr u) {return u->port>0 ? u->port:!g_ascii_strcasecmp(u->scheme,"https") ? 443:80;}
static gchar *href(const gchar *collection,const gchar *value,gboolean *self) {
  *self=FALSE;if(!value || !*value || strlen(value)>16384) return NULL;
  xmlChar *full=xmlBuildURI(BAD_CAST value,BAD_CAST collection);if(!full) return NULL;
  xmlURIPtr a=xmlParseURI(collection),b=xmlParseURI((const gchar *)full);gchar *result=NULL;
  if(!a || !b || !a->scheme || !b->scheme || !a->server || !b->server || !a->path || !b->path || a->user || b->user || b->fragment ||
     (g_ascii_strcasecmp(a->scheme,"http") && g_ascii_strcasecmp(a->scheme,"https")) || g_ascii_strcasecmp(a->scheme,b->scheme) || g_ascii_strcasecmp(a->server,b->server) || port(a)!=port(b)) goto done;
  gsize length=strlen(a->path);if(!length || a->path[length-1]!='/' || !g_str_has_prefix(b->path,a->path)) goto done;
  const gchar *tail=b->path+length;*self=!*tail;
  if(!*self && (strchr(tail,'/') || !strcmp(tail,".") || !strcmp(tail,".."))) goto done;
  if(g_strcmp0(a->query,b->query)) goto done;
  xmlFree(b->scheme);b->scheme=(char *)xmlCharStrdup(a->scheme);xmlFree(b->server);b->server=(char *)xmlCharStrdup(a->server);if(b->port==80 && !g_ascii_strcasecmp(b->scheme,"http")) b->port=0;if(b->port==443 && !g_ascii_strcasecmp(b->scheme,"https")) b->port=0;
  xmlChar *saved=xmlSaveUri(b);if(saved) {result=g_strdup((const gchar *)saved);xmlFree(saved);}
 done:if(a) xmlFreeURI(a);if(b) xmlFreeURI(b);xmlFree(full);return result;
}
gchar *cwc_dav_sync_resource_uri(const gchar *collection,const gchar *value,GError **error) {
  gboolean self=FALSE;gchar *url=href(collection,value,&self);
  if(!url || self) {g_free(url);invalid(error);return NULL;}return url;
}
static guint status(xmlNode *node,gboolean *valid) {
  g_autofree gchar *s=plain(node,valid);if(!s) return 0;
  const gchar *space=strchr(s,' ');if(!g_str_has_prefix(s,"HTTP/") || !space) {*valid=FALSE;return 0;}
  while(*space==' ') space++;
  if(strlen(space)<3 || !g_ascii_isdigit(space[0]) || !g_ascii_isdigit(space[1]) || !g_ascii_isdigit(space[2]) || (space[3] && space[3]!=' ')) {*valid=FALSE;return 0;}
  guint code=(space[0]-'0')*100+(space[1]-'0')*10+space[2]-'0';if(code<100 || code>599) *valid=FALSE;return code;
}
static gboolean etag_valid(const gchar *etag) {
  if(!etag || strlen(etag)>4096) return FALSE;
  const gchar *s=g_str_has_prefix(etag,"W/") ? etag+2:etag;gsize n=strlen(s);
  if(n<2 || s[0]!='"' || s[n-1]!='"') return FALSE;
  for(gsize i=1;i+1<n;i++) if((guchar)s[i]<0x21 || s[i]=='"' || (guchar)s[i]==0x7f) return FALSE;
  return TRUE;
}
CwcDavDelta *cwc_dav_delta_parse(const gchar *collection,const gchar *text,gsize length,GError **error) {
  if(!text || !length || length>MAX_RESPONSE || memchr(text,0,length)) return invalid(error);
  xmlDoc *doc=xmlReadMemory(text,length,"sync.xml",NULL,XML_PARSE_NONET|XML_PARSE_NOERROR|XML_PARSE_NOWARNING);
  if(!doc) return invalid(error);
  CwcDavDelta *d=delta_new();gboolean valid=!doc->intSubset && !doc->extSubset;xmlNode *root=xmlDocGetRootElement(doc);
  if(!e_xml_is_element_name(root,E_WEBDAV_NS_DAV,"multistatus")) valid=FALSE;
  d->token=plain(one(root,"sync-token",&valid),&valid);if(!valid_token(d->token)) valid=FALSE;
  for(xmlNode *n=root ? root->children:NULL;valid && n;n=n->next) {
    if(!e_xml_is_element_name(n,E_WEBDAV_NS_DAV,"response")) continue;
    g_autofree gchar *raw=plain(one(n,"href",&valid),&valid);gboolean self=FALSE;g_autofree gchar *url=href(collection,raw,&self);if(!url) {valid=FALSE;break;}
    guint code=status(one(n,"status",&valid),&valid);gchar *etag=NULL;gboolean propstat=FALSE;
    for(xmlNode *p=n->children;valid && p;p=p->next) {
      if(!e_xml_is_element_name(p,E_WEBDAV_NS_DAV,"propstat")) continue;
      propstat=TRUE;if(code) {valid=FALSE;break;}
      guint property_status=status(one(p,"status",&valid),&valid);xmlNode *properties=one(p,"prop",&valid),*value=one(properties,"getetag",&valid);
      if(!property_status || !properties) {valid=FALSE;break;}
      if(value) {if(etag || property_status!=200) valid=FALSE;else etag=plain(value,&valid);}
    }
    if(self) {
      if(code!=507 || propstat || d->truncated) valid=FALSE;else d->truncated=TRUE;
      g_free(etag);continue;
    }
    if((code==404 && propstat) || (code!=404 && (code || !etag_valid(etag))) || g_hash_table_contains(d->changes,url) || g_hash_table_size(d->changes)>=MAX_CHANGES) valid=FALSE;
    if(valid) g_hash_table_insert(d->changes,g_steal_pointer(&url),code==404 ? NULL:etag);else g_free(etag);
  }
  xmlFreeDoc(doc);if(!valid) {cwc_dav_delta_free(d);return invalid(error);}d->pages=1;return d;
}
gboolean cwc_dav_delta_is_inventory(const gchar *collection,const CwcDavDelta *d,GError **error) {
  if(!collection || !d || !d->changes || !valid_token(d->token) || d->truncated || g_hash_table_size(d->changes)>MAX_CHANGES) {invalid(error);return FALSE;}
  xmlURIPtr base=xmlParseURI(collection);
  gboolean valid=base && base->scheme && base->server && base->path && !base->user && !base->fragment &&
    (!g_ascii_strcasecmp(base->scheme,"http") || !g_ascii_strcasecmp(base->scheme,"https")) && g_str_has_suffix(base->path,"/");
  if(base) xmlFreeURI(base);
  if(!valid) {invalid(error);return FALSE;}
  GHashTableIter iter;gpointer key,value;g_hash_table_iter_init(&iter,d->changes);
  while(g_hash_table_iter_next(&iter,&key,&value)) {
    gboolean self=FALSE;g_autofree gchar *url=href(collection,key,&self);
    if(!url || self || g_strcmp0(url,key) || !etag_valid(value)) {invalid(error);return FALSE;}
  }
  if(d->identities) {
    guint64 instances=0;
    g_hash_table_iter_init(&iter,d->identities);
    while(g_hash_table_iter_next(&iter,&key,&value)) {
      CwcDavIdentity *identity=value;
      if(!g_hash_table_contains(d->changes,key) || !cwc_dav_identity_valid(identity) || (instances+=g_hash_table_size(identity->instances))>1000000) {invalid(error);return FALSE;}
    }
  }
  return TRUE;
}
CwcDavDelta *cwc_dav_delta_apply(const CwcDavDelta *previous,const CwcDavDelta *delta,GError **error) {
  if(!delta || !delta->changes || !valid_token(delta->token) || delta->truncated || (!delta->reset && (!previous || !previous->token || !previous->changes))) return invalid(error);
  g_autoptr(CwcDavDelta) result=delta_new();result->token=g_strdup(delta->token);result->reset=TRUE;result->pages=delta->pages;
  GHashTableIter iter;gpointer key,value;
  if(!delta->reset) {g_hash_table_iter_init(&iter,previous->changes);while(g_hash_table_iter_next(&iter,&key,&value)) {if(!value || g_hash_table_size(result->changes)>=MAX_CHANGES) return invalid(error);g_hash_table_insert(result->changes,g_strdup(key),g_strdup(value));}}
  g_hash_table_iter_init(&iter,delta->changes);
  while(g_hash_table_iter_next(&iter,&key,&value)) {
    if(!value) {g_hash_table_remove(result->changes,key);continue;}
    if(g_hash_table_size(result->changes)>=MAX_CHANGES && !g_hash_table_contains(result->changes,key)) return invalid(error);
    g_hash_table_replace(result->changes,g_strdup(key),g_strdup(value));
  }
  result->identities=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,(GDestroyNotify)cwc_dav_identity_free);
  g_hash_table_iter_init(&iter,result->changes);
  while(g_hash_table_iter_next(&iter,&key,&value)) {
    const CwcDavIdentity *identity=delta->identities ? g_hash_table_lookup(delta->identities,key):NULL;
    if(!identity && previous && previous->identities && !g_strcmp0(g_hash_table_lookup(previous->changes,key),value)) identity=g_hash_table_lookup(previous->identities,key);
    if(identity) g_hash_table_insert(result->identities,g_strdup(key),cwc_dav_identity_copy(identity));
  }
  return g_steal_pointer(&result);
}
/* Sync tokens are scoped to the discovered collection. Rediscovery owns endpoint changes. */
typedef struct {gchar *uri;GCancellable *cancel;} RedirectGuard;
static gchar *message_uri(SoupMessage *message) {
#if EDS_CHECK_VERSION(3,46,0)
  return g_uri_to_string(soup_message_get_uri(message));
#else
  return soup_uri_to_string(soup_message_get_uri(message),FALSE);
#endif
}
static void guard_free(gpointer data,GClosure *closure G_GNUC_UNUSED) {RedirectGuard *guard=data;g_free(guard->uri);g_object_unref(guard->cancel);g_free(guard);}
static void restarted(SoupMessage *message,RedirectGuard *guard) {
  g_autofree gchar *uri=message_uri(message);
  if(g_strcmp0(uri,guard->uri)) {g_object_set_data(G_OBJECT(guard->cancel),"cwc-sync-redirected",GINT_TO_POINTER(1));g_cancellable_cancel(guard->cancel);}
}
static void request_queued(SoupSession *session G_GNUC_UNUSED,SoupMessage *message,GCancellable *cancel) {
  soup_message_set_flags(message,soup_message_get_flags(message)|SOUP_MESSAGE_NO_REDIRECT);
  RedirectGuard *guard=g_new0(RedirectGuard,1);guard->uri=message_uri(message);guard->cancel=g_object_ref(cancel);
  g_signal_connect_data(message,"restarted",G_CALLBACK(restarted),guard,guard_free,0);
}
static void cancelled(GCancellable *parent G_GNUC_UNUSED,gpointer child) {g_cancellable_cancel(child);}
GByteArray *cwc_dav_sync_report(EWebDAVSession *session,const gchar *collection,EXmlDocument *request,GCancellable *cancel,GError **error) {
  g_autoptr(GByteArray) body=NULL;g_autofree gchar *content_type=NULL;
  g_autoptr(GCancellable) child=g_cancellable_new();
  gulong linked=cancel ? g_cancellable_connect(cancel,G_CALLBACK(cancelled),child,NULL):0;
  gulong queued=g_signal_connect(session,"request-queued",G_CALLBACK(request_queued),child);
  gboolean success=e_webdav_session_report_sync(session,collection,"0",request,NULL,NULL,&content_type,&body,child,error);
  g_signal_handler_disconnect(session,queued);
  if(linked) g_cancellable_disconnect(cancel,linked);
  if(g_object_get_data(G_OBJECT(child),"cwc-sync-redirected")) {g_clear_error(error);g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The collection endpoint changed; refresh its discovery before continuing"));return NULL;}
  if(!success) {if(!error || !*error) invalid(error);return NULL;}
  if(!body || !body->len || body->len>MAX_RESPONSE) {invalid(error);return NULL;}
  return g_steal_pointer(&body);
}
CwcDavDelta *cwc_dav_delta_fetch(EWebDAVSession *session,const gchar *collection,const gchar *token,GCancellable *cancel,GError **error) {
  if(token && *token && !valid_token(token)) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Invalid collection synchronization token"));return NULL;}
  g_autoptr(CwcDavDelta) result=delta_new();g_autofree gchar *cursor=g_strdup(token ?: "");result->reset=!*cursor;gboolean reset_attempted=result->reset;
  for(guint page=0;page<MAX_PAGES;page++) {
    if(cancel && g_cancellable_set_error_if_cancelled(cancel,error)) return NULL;
    g_autoptr(EXmlDocument) request=e_xml_document_new(E_WEBDAV_NS_DAV,"sync-collection");
    e_xml_document_start_element(request,NULL,"sync-token");e_xml_document_write_string(request,cursor);e_xml_document_end_element(request);
    e_xml_document_start_element(request,NULL,"sync-level");e_xml_document_write_string(request,"1");e_xml_document_end_element(request);
    e_xml_document_start_element(request,NULL,"prop");e_xml_document_add_empty_element(request,NULL,"getetag");e_xml_document_end_element(request);
    g_autoptr(GError) local=NULL;
    g_autoptr(GByteArray) body=cwc_dav_sync_report(session,collection,request,cancel,&local);
    if(!body) {
      const gchar *condition=e_webdav_session_get_last_dav_error_code(session);
      if(!reset_attempted && g_error_matches(local,E_SOUP_SESSION_ERROR,403) && condition && strstr(condition,"[valid-sync-token]")) {
        reset_attempted=TRUE;result->reset=TRUE;g_hash_table_remove_all(result->changes);g_free(cursor);cursor=g_strdup("");continue;
      }
      if(local) g_propagate_error(error,g_steal_pointer(&local));else invalid(error);return NULL;
    }
    g_autoptr(CwcDavDelta) part=body ? cwc_dav_delta_parse(collection,(const gchar *)body->data,body->len,error):invalid(error);if(!part) return NULL;
    result->pages++;GHashTableIter iter;gpointer key,value;g_hash_table_iter_init(&iter,part->changes);
    while(g_hash_table_iter_next(&iter,&key,&value)) {if(g_hash_table_size(result->changes)>=MAX_CHANGES && !g_hash_table_contains(result->changes,key)) return invalid(error);g_hash_table_replace(result->changes,g_strdup(key),g_strdup(value));}
    if(!part->truncated) {
      /* Some servers include historical tombstones in an empty-token report.
       * A reset describes the complete current inventory, so omit these entries. */
      if(result->reset) {g_hash_table_iter_init(&iter,result->changes);while(g_hash_table_iter_next(&iter,&key,&value)) if(!value) g_hash_table_iter_remove(&iter);}
      result->token=g_strdup(part->token);return g_steal_pointer(&result);
    }
    if(!g_strcmp0(cursor,part->token)) return invalid(error);
    g_free(cursor);cursor=g_strdup(part->token);
  }
  g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_FAILED,_("Collection synchronization exceeded its page limit"));return NULL;
}
