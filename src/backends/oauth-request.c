/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/oauth-request.h"
#include <glib/gi18n-lib.h>
#include <glib/gstdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>
struct _CwcOAuthRequest {
  GMutex mutex;
  gchar *provider, *client_id, *token_uri, *redirect_uri, *source_identity, *authorization_uri;
  gchar *callback_base, *state, *verifier, *code;
  GHashTable *fixed_query;
  gint64 deadline;
  enum {WAITING,ACCEPTED,CONSUMED,CANCELLED} status;
};
static void secret_free(gchar *value) {
  if(value) {volatile guchar *at=(volatile guchar *)value;gsize size=strlen(value);while(size--) *at++=0;g_free(value);}
}
static gboolean failure(GError **error,const gchar *message) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,message);return FALSE;}
static gboolean text_safe(const gchar *text) {
  if(!text || !*text || !g_utf8_validate(text,-1,NULL)) return FALSE;
  for(const guchar *at=(const guchar *)text;*at;at++) if(*at<0x20 || *at==0x7f) return FALSE;
  return TRUE;
}
static GHashTable *parse_query(const gchar *query) {
  GHashTable *fields=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,g_free);
  if(!query || !*query) return fields;
  g_auto(GStrv) parts=g_strsplit(query,"&",-1);
  for(guint i=0;parts[i];i++) {
    gchar *equal=strchr(parts[i],'=');if(!equal) goto invalid;
    *equal++=0;
    for(gchar *at=parts[i];*at;at++) if(*at=='+') *at=' ';
    for(gchar *at=equal;*at;at++) if(*at=='+') *at=' ';
    g_autofree gchar *key=g_uri_unescape_string(parts[i],NULL),*value=g_uri_unescape_string(equal,NULL);
    if(!text_safe(key) || !value || (*value && !text_safe(value)) || g_hash_table_contains(fields,key)) goto invalid;
    g_hash_table_insert(fields,g_steal_pointer(&key),g_steal_pointer(&value));
  }
  return fields;
invalid:
  g_hash_table_unref(fields);return NULL;
}
static gboolean https_uri(const gchar *text) {
  g_autoptr(GUri) uri=text ? g_uri_parse(text,G_URI_FLAGS_ENCODED,NULL):NULL;
  return uri && !g_strcmp0(g_uri_get_scheme(uri),"https") && g_uri_get_host(uri) && *g_uri_get_host(uri) && !g_uri_get_userinfo(uri) && !g_uri_get_fragment(uri) && text_safe(text);
}
static gboolean redirect_allowed(const gchar *text) {
  if(https_uri(text)) return TRUE;
  g_autoptr(GUri) uri=text ? g_uri_parse(text,G_URI_FLAGS_ENCODED,NULL):NULL;
  if(!uri || !text_safe(text) || g_uri_get_userinfo(uri) || g_uri_get_fragment(uri)) return FALSE;
  const gchar *scheme=g_uri_get_scheme(uri),*host=g_uri_get_host(uri),*path=g_uri_get_path(uri);
  if(!g_strcmp0(scheme,"http")) return (!g_strcmp0(host,"127.0.0.1") || !g_strcmp0(host,"::1")) && path && *path;
  /* RFC 8252 private-use schemes identify their owner by reversed domain name. */
  return scheme && strchr(scheme,'.') && (!host || !*host) && path && *path=='/';
}
static gchar *base_uri(const gchar *uri) {return uri ? g_strndup(uri,strcspn(uri,"?#")):NULL;}
static gchar *base64url(const guchar *bytes,gsize size) {
  gchar *text=g_base64_encode(bytes,size);
  for(gchar *at=text;*at;at++) {if(*at=='+') *at='-';else if(*at=='/') *at='_';else if(*at=='=') {*at=0;break;}}
  return text;
}
static gchar *random_value(GError **error) {
  guchar bytes[32];gsize have=0;gint fd=g_open("/dev/urandom",O_RDONLY|O_CLOEXEC,0);
  if(fd<0) {g_set_error_literal(error,G_IO_ERROR,g_io_error_from_errno(errno),_("Could not generate an OAuth authorization request"));return NULL;}
  while(have<sizeof bytes) {
    ssize_t count=read(fd,bytes+have,sizeof bytes-have);
    if(count<0 && errno==EINTR) continue;
    if(count<=0) {gint reason=count<0 ? errno:EIO;close(fd);memset(bytes,0,sizeof bytes);g_set_error_literal(error,G_IO_ERROR,g_io_error_from_errno(reason),_("Could not generate an OAuth authorization request"));return NULL;}
    have+=(gsize)count;
  }
  close(fd);gchar *text=base64url(bytes,sizeof bytes);volatile guchar *at=bytes;for(guint i=0;i<sizeof bytes;i++) at[i]=0;return text;
}
static gchar *encode_query(GHashTable *fields) {
  GString *out=g_string_new(NULL);GHashTableIter it;gpointer key,value;g_hash_table_iter_init(&it,fields);
  while(g_hash_table_iter_next(&it,&key,&value)) {
    g_autofree gchar *name=g_uri_escape_string(key,NULL,FALSE),*text=g_uri_escape_string(value,NULL,FALSE);
    if(out->len) g_string_append_c(out,'&');
    g_string_append_printf(out,"%s=%s",name,text);
  }
  return g_string_free(out,FALSE);
}
static void set(GHashTable *fields,const gchar *key,const gchar *value) {g_hash_table_replace(fields,g_strdup(key),g_strdup(value));}
static gboolean reserved(const gchar *key) {
  const gchar *names[]={"state","code","error","error_description","error_uri","code_challenge","code_challenge_method","code_verifier","client_secret","access_token","id_token",NULL};
  for(guint i=0;names[i];i++) if(!strcmp(key,names[i])) return TRUE;
  return FALSE;
}
CwcOAuthRequest *cwc_oauth_request_new(const CwcOAuthRequestConfig *config,GError **error) {
  g_autoptr(GUri) redirect=NULL,auth=NULL;
  g_autoptr(GHashTable) fixed=NULL,fields=NULL;
  g_autoptr(CwcOAuthRequest) request=NULL;
  g_autoptr(GChecksum) checksum=NULL;
  g_autofree gchar *challenge=NULL,*query=NULL,*base=NULL;
  if(!config || !text_safe(config->provider) || !text_safe(config->client_id) || !text_safe(config->source_identity) || !https_uri(config->authorization_uri) || !https_uri(config->token_uri) || !redirect_allowed(config->redirect_uri)) {
    failure(error,_("The OAuth provider must supply HTTPS endpoints, a client identifier and a valid callback address"));return NULL;
  }
  redirect=g_uri_parse(config->redirect_uri,G_URI_FLAGS_ENCODED,NULL);auth=g_uri_parse(config->authorization_uri,G_URI_FLAGS_ENCODED,NULL);
  fixed=parse_query(g_uri_get_query(redirect));fields=parse_query(g_uri_get_query(auth));
  if(!fixed || !fields) goto invalid;
  GHashTableIter it;gpointer key,value;g_hash_table_iter_init(&it,fixed);
  while(g_hash_table_iter_next(&it,&key,NULL)) if(reserved(key)) goto invalid;
  g_hash_table_iter_init(&it,fields);while(g_hash_table_iter_next(&it,&key,NULL)) if(reserved(key)) goto invalid;
  if(config->parameters) {
    g_hash_table_iter_init(&it,config->parameters);
    while(g_hash_table_iter_next(&it,&key,&value)) {
      if(!text_safe(key) || !strcmp(key,"client_secret") || !strcmp(key,"code") || !strcmp(key,"access_token") || !strcmp(key,"id_token") || !strcmp(key,"error") || !strcmp(key,"error_description") || !strcmp(key,"error_uri") || !value || (*(const gchar *)value && !text_safe(value)) || (g_hash_table_contains(fields,key) && g_strcmp0(g_hash_table_lookup(fields,key),value))) goto invalid;
      set(fields,key,value);
    }
  }
  const gchar *client=g_hash_table_lookup(fields,"client_id"),*callback=g_hash_table_lookup(fields,"redirect_uri"),*response=g_hash_table_lookup(fields,"response_type");
  if((client && strcmp(client,config->client_id)) || (callback && strcmp(callback,config->redirect_uri)) || (response && strcmp(response,"code"))) goto invalid;
  /* The transaction owns these values even when a provider supplies defaults. */
  g_hash_table_remove(fields,"code_verifier");g_hash_table_remove(fields,"code");g_hash_table_remove(fields,"access_token");g_hash_table_remove(fields,"id_token");
  request=g_new0(CwcOAuthRequest,1);g_mutex_init(&request->mutex);
  request->state=random_value(error);if(!request->state) return NULL;
  request->verifier=random_value(error);if(!request->verifier) return NULL;
  checksum=g_checksum_new(G_CHECKSUM_SHA256);g_checksum_update(checksum,(const guchar *)request->verifier,strlen(request->verifier));guchar digest[32];gsize size=sizeof digest;g_checksum_get_digest(checksum,digest,&size);challenge=base64url(digest,size);
  set(fields,"client_id",config->client_id);set(fields,"redirect_uri",config->redirect_uri);set(fields,"response_type","code");set(fields,"state",request->state);set(fields,"code_challenge",challenge);set(fields,"code_challenge_method","S256");
  query=encode_query(fields);base=base_uri(config->authorization_uri);request->authorization_uri=g_strconcat(base,"?",query,NULL);
  request->provider=g_strdup(config->provider);request->client_id=g_strdup(config->client_id);request->token_uri=g_strdup(config->token_uri);request->redirect_uri=g_strdup(config->redirect_uri);request->source_identity=g_strdup(config->source_identity);request->callback_base=base_uri(config->redirect_uri);request->fixed_query=g_steal_pointer(&fixed);request->deadline=g_get_monotonic_time()+10*60*G_USEC_PER_SEC;
  return g_steal_pointer(&request);
invalid:
  failure(error,_("The OAuth provider supplied conflicting authorization parameters"));return NULL;
}
const gchar *cwc_oauth_request_get_uri(CwcOAuthRequest *request) {return request->authorization_uri;}
gboolean cwc_oauth_request_is_callback(CwcOAuthRequest *request,const gchar *uri) {
  g_autofree gchar *base=base_uri(uri);return !g_strcmp0(base,request->callback_base);
}
static gboolean current(CwcOAuthRequest *request,const gchar *identity,GError **error) {
  if(g_strcmp0(identity,request->source_identity)) return failure(error,_("The account connection changed during OAuth authorization"));
  if(g_get_monotonic_time()>=request->deadline) return failure(error,_("The OAuth authorization request expired; sign in again"));
  return TRUE;
}
static gboolean equal_state(const gchar *left,const gchar *right) {
  if(!left || !right || strlen(left)!=strlen(right)) return FALSE;
  volatile guchar different=0;for(gsize i=0;left[i];i++) different|=(guchar)left[i]^(guchar)right[i];return different==0;
}
gboolean cwc_oauth_request_accept(CwcOAuthRequest *request,const gchar *uri,const gchar *identity,GError **error) {
  g_autoptr(GUri) parsed=NULL;g_autoptr(GHashTable) fields=NULL;
  g_mutex_lock(&request->mutex);gboolean ok=FALSE;
  if(request->status!=WAITING) {failure(error,_("The OAuth authorization request has already been used or cancelled"));goto out;}
  request->status=CANCELLED;
  if(!current(request,identity,error)) goto out;
  parsed=uri ? g_uri_parse(uri,G_URI_FLAGS_ENCODED,NULL):NULL;
  if(!parsed || !cwc_oauth_request_is_callback(request,uri) || g_uri_get_fragment(parsed) || g_uri_get_userinfo(parsed) || !text_safe(uri)) {failure(error,_("The OAuth response has an unexpected callback address"));goto out;}
  fields=parse_query(g_uri_get_query(parsed));
  if(!fields || !equal_state(g_hash_table_lookup(fields,"state"),request->state)) {failure(error,_("The OAuth response does not match this authorization request"));goto out;}
  GHashTableIter it;gpointer key,value;g_hash_table_iter_init(&it,request->fixed_query);
  while(g_hash_table_iter_next(&it,&key,&value)) if(g_strcmp0(value,g_hash_table_lookup(fields,key))) {failure(error,_("The OAuth response has an unexpected callback address"));goto out;}
  const gchar *code=g_hash_table_lookup(fields,"code"),*reason=g_hash_table_lookup(fields,"error");
  if(reason && !code) {g_set_error_literal(error,G_IO_ERROR,!strcmp(reason,"access_denied") ? G_IO_ERROR_CANCELLED:G_IO_ERROR_FAILED,_("OAuth authorization was rejected by the provider"));goto out;}
  if(!text_safe(code) || reason || g_hash_table_contains(fields,"error_description") || g_hash_table_contains(fields,"error_uri") || g_hash_table_contains(fields,"access_token") || g_hash_table_contains(fields,"id_token")) {failure(error,_("The OAuth provider returned an invalid authorization response"));goto out;}
  request->code=g_strdup(code);request->status=ACCEPTED;ok=TRUE;
out:
  if(!ok) {request->status=CANCELLED;secret_free(g_steal_pointer(&request->code));secret_free(g_steal_pointer(&request->verifier));}
  g_mutex_unlock(&request->mutex);return ok;
}
CwcOAuthGrant *cwc_oauth_request_take_grant(CwcOAuthRequest *request,const gchar *identity,GError **error) {
  g_mutex_lock(&request->mutex);CwcOAuthGrant *grant=NULL;
  if(request->status!=ACCEPTED) {failure(error,_("The OAuth authorization response must be validated before exchanging a code"));goto out;}
  request->status=CONSUMED;
  if(!current(request,identity,error)) goto out;
  grant=g_new0(CwcOAuthGrant,1);grant->provider=g_strdup(request->provider);grant->client_id=g_strdup(request->client_id);grant->token_uri=g_strdup(request->token_uri);grant->redirect_uri=g_strdup(request->redirect_uri);grant->source_identity=g_strdup(request->source_identity);grant->code=g_steal_pointer(&request->code);grant->verifier=g_steal_pointer(&request->verifier);
out:
  if(!grant) {request->status=CANCELLED;secret_free(g_steal_pointer(&request->code));secret_free(g_steal_pointer(&request->verifier));}
  g_mutex_unlock(&request->mutex);return grant;
}
void cwc_oauth_request_cancel(CwcOAuthRequest *request) {
  g_mutex_lock(&request->mutex);request->status=CANCELLED;secret_free(g_steal_pointer(&request->code));secret_free(g_steal_pointer(&request->verifier));g_mutex_unlock(&request->mutex);
}
void cwc_oauth_grant_free(CwcOAuthGrant *grant) {
  if(!grant) return;
  g_free(grant->provider);g_free(grant->client_id);g_free(grant->token_uri);g_free(grant->redirect_uri);g_free(grant->source_identity);secret_free(grant->code);secret_free(grant->verifier);g_free(grant);
}
void cwc_oauth_request_free(CwcOAuthRequest *request) {
  if(!request) return;
  g_mutex_clear(&request->mutex);g_free(request->provider);g_free(request->client_id);g_free(request->token_uri);g_free(request->redirect_uri);g_free(request->source_identity);g_free(request->authorization_uri);g_free(request->callback_base);g_clear_pointer(&request->fixed_query,g_hash_table_unref);secret_free(request->state);secret_free(request->verifier);secret_free(request->code);g_free(request);
}
