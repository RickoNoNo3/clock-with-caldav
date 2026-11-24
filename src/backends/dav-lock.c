/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/dav-lock.h"
#include "backends/attachment.h"
#include "backends/source-settings.h"
#include "backends/outbox.h"
#include <glib/gi18n-lib.h>
#include <glib/gstdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <libxml/uri.h>

typedef xmlDoc XmlDoc;
G_DEFINE_AUTOPTR_CLEANUP_FUNC(XmlDoc,xmlFreeDoc)
typedef struct { gchar *id,*url,*source,*token,*binding; } SavedLock;
struct _CwcDavLock { SavedLock *intent; EWebDAVSession *session; CwcOutboxLease *lease; gboolean released; };

static void saved_lock_free(SavedLock *lock) {
  if(lock) { g_free(lock->id); g_free(lock->url); g_free(lock->source); g_free(lock->token); g_free(lock->binding); g_free(lock); }
}
G_DEFINE_AUTOPTR_CLEANUP_FUNC(SavedLock,saved_lock_free)
static gboolean invalid_lock(GError **error) {
  g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The server returned invalid lock information")); return FALSE;
}
static gboolean named(xmlNode *node,const gchar *name) {
  return node && node->type==XML_ELEMENT_NODE && node->ns &&
    !xmlStrcmp(node->ns->href,BAD_CAST E_WEBDAV_NS_DAV) && !xmlStrcmp(node->name,BAD_CAST name);
}
static xmlNode *child(xmlNode *node,const gchar *name) {
  for(xmlNode *item=node ? node->children:NULL;item;item=item->next) if(named(item,name)) return item;
  return NULL;
}
static XmlDoc *parse_xml(const gchar *text,GError **error) {
  XmlDoc *doc=text && strlen(text)<=4*1024*1024 ? xmlReadMemory(text,strlen(text),NULL,"UTF-8",XML_PARSE_NONET|XML_PARSE_NOBLANKS|XML_PARSE_NOERROR|XML_PARSE_NOWARNING):NULL;
  if(!doc || doc->intSubset || doc->extSubset) { if(doc) xmlFreeDoc(doc); invalid_lock(error); return NULL; }
  return doc;
}
static gchar *resolve_href(const gchar *base,const gchar *href) {
#if EDS_CHECK_VERSION(3,46,0)
  return g_uri_resolve_relative(base,href,G_URI_FLAGS_ENCODED,NULL);
#else
  SoupURI *uri=soup_uri_new(base),*full=uri ? soup_uri_new_with_base(uri,href):NULL;
  gchar *value=full ? soup_uri_to_string(full,FALSE):NULL; if(full) soup_uri_free(full); if(uri) soup_uri_free(uri); return value;
#endif
}
static EWebDAVSession *open_session(ESourceRegistry *registry,ESource *source,const gchar *url,GCancellable *cancel,GError **error) {
  if(!e_source_registry_check_enabled(registry,source)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED,_("Enable the account before changing calendar availability")); return NULL; }
  g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,source);
  g_autoptr(ESource) valid=cwc_dav_source("",url,NULL,error); if(!valid) return NULL;
  if(!settings->remote || !settings->url || !cwc_attachment_same_origin(settings->url,url) || strchr(url,'#')) {
    g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED,_("Select a calendar on this account's server")); return NULL;
  }
  return cwc_dav_session_open(registry,source,cancel,error);
}
static GByteArray *send_lock_request(EWebDAVSession *session,const gchar *url,const gchar *method,const gchar *body,const gchar *token,guint *status,gchar **lock_token,GCancellable *cancel,GError **error) {
  g_autoptr(CwcHttpMessage) message=e_webdav_session_new_message(session,method,url,error); if(!message) return NULL;
#if EDS_CHECK_VERSION(3,46,0)
  SoupMessageHeaders *headers=soup_message_get_request_headers(message);
  if(body) e_soup_session_util_set_message_request_body_from_data(message,TRUE,"application/xml; charset=utf-8",body,strlen(body),NULL);
#else
  SoupMessageHeaders *headers=message->request_headers;
  if(body) soup_message_set_request(message,"application/xml; charset=utf-8",SOUP_MEMORY_COPY,body,strlen(body));
#endif
  if(!strcmp(method,"PROPFIND") || !strcmp(method,"LOCK")) soup_message_headers_replace(headers,"Depth","0");
  if(!strcmp(method,"LOCK")) soup_message_headers_replace(headers,"Timeout","Second-60");
  if(token) { g_autofree gchar *value=!strcmp(method,"UNLOCK") ? g_strdup(token):g_strdup_printf("(%s)",token); soup_message_headers_replace(headers,!strcmp(method,"UNLOCK") ? "Lock-Token":"If",value); }
  cwc_attachment_http_single_request(message);
  GByteArray *bytes=e_soup_session_send_message_simple_sync(E_SOUP_SESSION(session),message,cancel,error);
#if EDS_CHECK_VERSION(3,46,0)
  *status=soup_message_get_status(message); SoupMessageHeaders *reply=soup_message_get_response_headers(message);
#else
  *status=message->status_code; SoupMessageHeaders *reply=message->response_headers;
#endif
  if(lock_token) *lock_token=g_strdup(soup_message_headers_get_one(reply,"Lock-Token"));
  if(*status<200 || *status>=300) {
    if(bytes) g_byte_array_unref(bytes);
    if(*status==405 || *status==501) { if(error) { g_clear_error(error); g_set_error(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("The server does not support the %s lock operation"),method); } }
    else if(!error || !*error) g_set_error(error,G_IO_ERROR,G_IO_ERROR_FAILED,_("Calendar lock request failed (HTTP %u)"),*status);
    return NULL;
  }
  return bytes;
}
static gchar *lock_directory(void) { return g_build_filename(g_get_user_data_dir(),"clock-with-caldav","acl-locks",NULL); }
static gchar *lock_key(const gchar *url) {
  g_autofree gchar *digest=g_compute_checksum_for_string(G_CHECKSUM_SHA256,url,-1);
  return g_strdup_printf("%.8s-%.4s-%.4s-%.4s-%.12s",digest,digest+8,digest+12,digest+16,digest+20);
}
static gchar *lock_path(const gchar *url) { g_autofree gchar *directory=lock_directory(),*key=lock_key(url); return g_strdup_printf("%s/%s.ini",directory,key); }
gboolean cwc_dav_lock_saved(const gchar *url) {
  if(!url || !*url) return FALSE;
  g_autofree gchar *path=lock_path(url);
  return g_file_test(path,G_FILE_TEST_EXISTS|G_FILE_TEST_IS_SYMLINK);
}
static gboolean io_error(GError **error) { gint code=errno; g_set_error_literal(error,G_IO_ERROR,g_io_error_from_errno(code),g_strerror(code)); return FALSE; }
static gboolean sync_directory(GError **error) {
  g_autofree gchar *directory=lock_directory(); gint fd=g_open(directory,O_RDONLY|O_DIRECTORY|O_CLOEXEC,0);
  if(fd<0) return io_error(error);
  gboolean ok=fsync(fd)==0;
  if(!ok) io_error(error);
  close(fd);
  return ok;
}
static gboolean store_lock(SavedLock *lock,GError **error) {
  g_autoptr(GKeyFile) file=g_key_file_new(); g_key_file_set_integer(file,"Lock","format",1);
  g_key_file_set_string(file,"Lock","id",lock->id); g_key_file_set_string(file,"Lock","url",lock->url); g_key_file_set_string(file,"Lock","source",lock->source);
  if(lock->token) g_key_file_set_string(file,"Lock","token",lock->token);
  if(lock->binding) g_key_file_set_string(file,"Lock","binding",lock->binding);
  gsize length=0; g_autofree gchar *body=g_key_file_to_data(file,&length,NULL),*directory=lock_directory(),*path=lock_path(lock->url),*temporary=g_strconcat(path,".XXXXXX",NULL);
  if(g_mkdir_with_parents(directory,0700) || g_chmod(directory,0700)) return io_error(error);
  gint fd=g_mkstemp_full(temporary,O_WRONLY|O_CLOEXEC,0600);
  if(fd<0) return io_error(error);
  gboolean ok=TRUE;
  for(gsize written=0;written<length;) { ssize_t count=write(fd,body+written,length-written); if(count<0 && errno==EINTR) continue; if(count<=0) { ok=io_error(error); break; } written+=count; }
  if(ok && fsync(fd)) ok=io_error(error);
  if(close(fd) && ok) ok=io_error(error);
  if(ok && g_rename(temporary,path)) ok=io_error(error);
  if(!ok) { g_unlink(temporary); return FALSE; } return sync_directory(error);
}
static gboolean usable_token(const gchar *token) { return token && strlen(token)>2 && token[0]=='<' && token[strlen(token)-1]=='>' && !strpbrk(token,"\r\n()"); }
static gboolean token_valid(const gchar *token) {
  if(!usable_token(token)) return FALSE;
  g_autofree gchar *text=g_strndup(token+1,strlen(token)-2);
  xmlURIPtr uri=xmlParseURI(text); gboolean valid=uri && uri->scheme && *uri->scheme && !strpbrk(text,"<> \t\r\n"); if(uri) xmlFreeURI(uri); return valid;
}
static SavedLock *load_lock(const gchar *url,GError **error) {
  g_autofree gchar *path=lock_path(url); g_autoptr(GKeyFile) file=g_key_file_new(); if(!g_key_file_load_from_file(file,path,G_KEY_FILE_NONE,error)) return NULL;
  g_autoptr(SavedLock) lock=g_new0(SavedLock,1); lock->id=g_key_file_get_string(file,"Lock","id",NULL); lock->url=g_key_file_get_string(file,"Lock","url",NULL); lock->source=g_key_file_get_string(file,"Lock","source",NULL); lock->token=g_key_file_get_string(file,"Lock","token",NULL); lock->binding=g_key_file_get_string(file,"Lock","binding",NULL);
  if(g_key_file_get_integer(file,"Lock","format",NULL)!=1 || !lock->id || !g_uuid_string_is_valid(lock->id) || g_strcmp0(lock->url,url) || !lock->source || !*lock->source || (lock->token && !usable_token(lock->token))) {
    g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("Inspect the saved calendar lock before continuing")); return NULL;
  }
  return g_steal_pointer(&lock);
}
static gboolean clear_lock(const SavedLock *lock,GError **error) {
  g_autoptr(SavedLock) current=load_lock(lock->url,error); if(!current) return FALSE;
  if(g_strcmp0(current->id,lock->id)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_BUSY,_("The saved calendar lock changed. Reload it.")); return FALSE; }
  g_autofree gchar *path=lock_path(lock->url); if(g_unlink(path)) return io_error(error); return sync_directory(error);
}
static gboolean discover_lock(EWebDAVSession *session,SavedLock *lock,gboolean *absent,GCancellable *cancel,GError **error) {
  const gchar *query="<D:propfind xmlns:D='DAV:'><D:prop><D:lockdiscovery/></D:prop></D:propfind>"; guint status=0; *absent=FALSE;
  g_autoptr(GByteArray) response=send_lock_request(session,lock->url,"PROPFIND",query,NULL,&status,NULL,cancel,error); if(!response) return FALSE;
  if(!response->len || memchr(response->data,0,response->len)) return invalid_lock(error);
  g_autofree gchar *raw=g_strndup((gchar *)response->data,response->len),*owner=g_strconcat("urn:uuid:",lock->id,NULL); g_autoptr(XmlDoc) doc=parse_xml(raw,error); if(!doc) return FALSE;
  xmlNode *root=xmlDocGetRootElement(doc),*discovery=NULL; guint responses=0;
  if(!named(root,"multistatus")) return invalid_lock(error);
  for(xmlNode *r=root->children;r;r=r->next) if(named(r,"response")) {
    if(++responses>1) return invalid_lock(error);
    xmlChar *href=xmlNodeGetContent(child(r,"href")); if(href) g_strstrip((gchar *)href); g_autofree gchar *url=href ? resolve_href(lock->url,(gchar *)href):NULL; xmlFree(href);
    if(g_strcmp0(url,lock->url)) return invalid_lock(error);
    for(xmlNode *block=r->children;block;block=block->next) if(named(block,"propstat")) {
      xmlChar *text=xmlNodeGetContent(child(block,"status")); guint code=0; if(text) sscanf((gchar *)text,"%*s %u",&code); xmlFree(text);
      xmlNode *value=child(child(block,"prop"),"lockdiscovery"); if(code==200 && value) { if(discovery) return invalid_lock(error); discovery=value; }
    }
  }
  if(responses!=1 || !discovery) return invalid_lock(error);
  guint count=0; gchar *found=NULL;
  for(xmlNode *active=discovery->children;active;active=active->next) if(named(active,"activelock")) {
    count++; xmlChar *who=xmlNodeGetContent(child(active,"owner")),*href=xmlNodeGetContent(child(child(active,"locktoken"),"href")); g_autofree gchar *token=href ? g_strdup_printf("<%s>",href):NULL;
    if((who && !g_strcmp0((gchar *)who,owner)) || (token && lock->token && !g_strcmp0(token,lock->token))) { if(found || !usable_token(token)) { g_free(found); xmlFree(who); xmlFree(href); return invalid_lock(error); } found=g_strdup(token); }
    xmlFree(who); xmlFree(href);
  }
  if(found) { g_free(lock->token); lock->token=found; return TRUE; }
  *absent=count==0; if(!*absent) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_BUSY,_("Review the server lock information before clearing this saved lock")); return FALSE; }
  return TRUE;
}
static gboolean release_session(EWebDAVSession *session,SavedLock *lock,GCancellable *cancel,GError **error) {
  gboolean absent=FALSE; if(!lock->token && !discover_lock(session,lock,&absent,cancel,error)) return FALSE;
  if(!absent) {
    guint status=0; g_autoptr(GError) local=NULL; g_autoptr(GByteArray) response=send_lock_request(session,lock->url,"UNLOCK",NULL,lock->token,&status,NULL,cancel,&local);
    if(!response) { if(status!=404 && status!=409) { g_propagate_error(error,g_steal_pointer(&local)); return FALSE; } if(!discover_lock(session,lock,&absent,cancel,error)) return FALSE; if(!absent) { g_propagate_error(error,g_steal_pointer(&local)); return FALSE; } }
  }
  return clear_lock(lock,error);
}
static gboolean binding_valid(const gchar *value) {
  if(!value || strlen(value)!=64) return FALSE;
  for(const gchar *p=value;*p;p++) if(!g_ascii_isxdigit(*p)) return FALSE;
  return TRUE;
}
CwcDavLock *cwc_dav_lock_acquire(ESourceRegistry *registry,ESource *source,const gchar *url,const gchar *binding,GCancellable *cancel,GError **error) {
  if(!binding_valid(binding)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Use a saved connection identity when acquiring this server lock")); return NULL; }
  if(cancel && g_cancellable_set_error_if_cancelled(cancel,error)) return NULL;
  g_autoptr(CwcDavLock) lock=g_new0(CwcDavLock,1); lock->session=open_session(registry,source,url,cancel,error); if(!lock->session) return NULL;
  g_autofree gchar *directory=lock_directory(),*key=lock_key(url); lock->lease=cwc_outbox_claim(directory,key,error); if(!lock->lease) return NULL;
  if(cwc_dav_lock_saved(url)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_PENDING,_("Release the saved server lock before changing availability")); return NULL; }
  lock->intent=g_new0(SavedLock,1); lock->intent->id=g_uuid_string_random(); lock->intent->url=g_strdup(url); lock->intent->source=e_source_dup_uid(source); lock->intent->binding=g_strdup(binding);
  if(!store_lock(lock->intent,error)) return NULL;
  g_autofree gchar *body=g_strdup_printf("<D:lockinfo xmlns:D='DAV:'><D:lockscope><D:exclusive/></D:lockscope><D:locktype><D:write/></D:locktype><D:owner><D:href>urn:uuid:%s</D:href></D:owner></D:lockinfo>",lock->intent->id),*token=NULL;
  guint status=0; g_autoptr(GByteArray) reply=send_lock_request(lock->session,url,"LOCK",body,NULL,&status,&token,cancel,error);
  if(!reply) { if((status==403 || status==405 || status==501) && (!error || !g_error_matches(*error,G_IO_ERROR,G_IO_ERROR_CANCELLED))) { g_clear_error(error); g_set_error(error,E_SOUP_SESSION_ERROR,status,_("Server lock request failed (HTTP %u)"),status); } return NULL; }
  if(!token_valid(token)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The server returned an invalid availability lock token")); return NULL; }
  lock->intent->token=g_steal_pointer(&token); if(!store_lock(lock->intent,error)) return NULL; return g_steal_pointer(&lock);
}
const gchar *cwc_dav_lock_token(const CwcDavLock *lock) { return lock && !lock->released ? lock->intent->token:NULL; }
void cwc_dav_lock_free(CwcDavLock *lock) {
  if(!lock) return;
  saved_lock_free(lock->intent);
  g_clear_object(&lock->session);
  g_clear_pointer(&lock->lease,cwc_outbox_lease_unref);
  g_free(lock);
}
gboolean cwc_dav_lock_release(CwcDavLock *lock,GCancellable *cancel,GError **error) {
  if(!lock || !lock->intent || !token_valid(lock->intent->token)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Reload the saved server lock before releasing it")); return FALSE; }
  if(lock->released) return TRUE;
  if(!release_session(lock->session,lock->intent,cancel,error)) return FALSE;
  lock->released=TRUE;
  return TRUE;
}
gboolean cwc_dav_lock_recover(ESourceRegistry *registry,ESource *source,const gchar *url,const gchar *binding,GCancellable *cancel,GError **error) {
  if(!url || !*url || !binding_valid(binding)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Use a saved connection identity when recovering this server lock")); return FALSE; }
  if(cancel && g_cancellable_set_error_if_cancelled(cancel,error)) return FALSE;
  g_autofree gchar *directory=lock_directory(),*key=lock_key(url); g_autoptr(CwcOutboxLease) lease=cwc_outbox_claim(directory,key,error); if(!lease) return FALSE;
  g_autoptr(SavedLock) intent=load_lock(url,error); if(!intent) { if(error && g_error_matches(*error,G_FILE_ERROR,G_FILE_ERROR_NOENT)) { g_clear_error(error); return TRUE; } return FALSE; }
  if(g_strcmp0(intent->source,e_source_get_uid(source)) || g_strcmp0(intent->binding,binding)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_WRONG_ETAG,_("The saved server lock belongs to a different availability connection")); return FALSE; }
  g_autoptr(EWebDAVSession) session=open_session(registry,source,url,cancel,error); if(!session) return FALSE;
  if(intent->token && !token_valid(intent->token)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The server returned an invalid availability lock token")); return FALSE; }
  return release_session(session,intent,cancel,error);
}
