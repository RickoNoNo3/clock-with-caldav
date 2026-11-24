/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/oauth-source.h"
#include "backends/oauth-service.h"
#include "backends/oauth-setup.h"
#include "backends/proxy.h"
#include <glib/gi18n-lib.h>
#include <glib/gstdio.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>
typedef struct {ESource parent;ESourceRegistry *registry;} CwcOAuthSource;
typedef struct {ESourceClass parent;} CwcOAuthSourceClass;
G_DEFINE_TYPE(CwcOAuthSource,cwc_oauth_source,E_TYPE_SOURCE)
static void lock_error(GError **error,gint reason) {g_set_error(error,G_IO_ERROR,g_io_error_from_errno(reason),"%s: %s",_("Lock OAuth credentials"),g_strerror(reason));}
static gint lock_credentials(EOAuth2Service *service,ESource *source,GCancellable *cancel,GError **error) {
  ESourceAuthentication *auth=e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION);
  const gchar *provider=e_oauth2_service_get_name(service);
  g_autofree gchar *user=e_source_authentication_dup_user(auth);
  g_autoptr(GChecksum) sum=g_checksum_new(G_CHECKSUM_SHA256);
  g_checksum_update(sum,(const guchar *)provider,strlen(provider)+1);
  g_checksum_update(sum,(const guchar *)(user ?: ""),user ? strlen(user):0);
  g_autofree gchar *hash=g_strdup(g_checksum_get_string(sum));
  g_autofree gchar *directory=g_build_filename(g_get_user_runtime_dir(),"clock-with-caldav-oauth",NULL);
  if(g_mkdir_with_parents(directory,0700)) {lock_error(error,errno);return -1;}
  struct stat info;
  if(g_lstat(directory,&info)) {lock_error(error,errno);return -1;}
  if(!S_ISDIR(info.st_mode) || info.st_uid!=geteuid() || (info.st_mode&077)) {lock_error(error,EACCES);return -1;}
  g_autofree gchar *path=g_build_filename(directory,hash,NULL);
  gint fd=g_open(path,O_RDWR|O_CREAT|O_CLOEXEC|O_NOFOLLOW,0600);
  if(fd<0) {lock_error(error,errno);return -1;}
  if(fstat(fd,&info)) {gint reason=errno;close(fd);lock_error(error,reason);return -1;}
  if(!S_ISREG(info.st_mode) || info.st_uid!=geteuid() || (info.st_mode&077)) {close(fd);lock_error(error,EACCES);return -1;}
  /* Lock files retain their inode so processes waiting on the same credentials
   * remain coordinated after a holder exits. Cancellation also interrupts waits. */
  while(flock(fd,LOCK_EX|LOCK_NB)) {
    if(errno!=EWOULDBLOCK && errno!=EAGAIN && errno!=EINTR) {gint reason=errno;close(fd);lock_error(error,reason);return -1;}
    if(g_cancellable_set_error_if_cancelled(cancel,error)) {close(fd);return -1;}
    g_usleep(20000);
  }
  if(g_cancellable_set_error_if_cancelled(cancel,error)) {close(fd);return -1;}
  return fd;
}
static gboolean secure_uri(const gchar *text) {
  g_autoptr(GUri) uri=text ? g_uri_parse(text,G_URI_FLAGS_NONE,NULL):NULL;
  const gchar *host=uri ? g_uri_get_host(uri):NULL,*scheme=uri ? g_uri_get_scheme(uri):NULL;
  return scheme && !g_ascii_strcasecmp(scheme,"https") && host && *host && !g_uri_get_userinfo(uri) && !g_uri_get_fragment(uri);
}
static gboolean token_endpoint_secure(EOAuth2Service *service,ESource *source,GError **error) {
  const gchar *endpoint=E_OAUTH2_SERVICE_GET_INTERFACE(service)->get_refresh_uri ? e_oauth2_service_get_refresh_uri(service,source):NULL;
  if(secure_uri(endpoint)) return TRUE;
  g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("The OAuth provider must supply a valid HTTPS token endpoint"));return FALSE;
}
gboolean cwc_oauth_source_check_uri(ESourceRegistry *registry,ESource *source,const gchar *url,GError **error) {
  if(!e_source_has_extension(source,E_SOURCE_EXTENSION_WEBDAV_BACKEND)) return TRUE;
  ESourceAuthentication *auth=e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION);
  const gchar *method=e_source_authentication_get_method(auth);
  if(!method || !*method || !g_strcmp0(method,"none") || !g_strcmp0(method,"plain/password")) return TRUE;
  g_autoptr(ESourceRegistry) owned=registry ? NULL:cwc_registry_open(NULL,error);
  if(!registry) registry=owned;
  if(!registry) return FALSE;
  g_autoptr(EOAuth2Service) service=e_oauth2_services_find(e_source_registry_get_oauth2_services(registry),source);
  if(!service && g_strcmp0(method,"OAuth2")) return TRUE;
  g_autofree gchar *source_url=NULL;
  if(!url) {
    ESourceWebdav *webdav=e_source_get_extension(source,E_SOURCE_EXTENSION_WEBDAV_BACKEND);
#if EDS_CHECK_VERSION(3,46,0)
    g_autoptr(GUri) uri=e_source_webdav_dup_uri(webdav);source_url=uri ? g_uri_to_string_partial(uri,G_URI_HIDE_USERINFO):NULL;
#else
    SoupURI *uri=e_source_webdav_dup_uri(webdav);if(uri) {soup_uri_set_user(uri,NULL);soup_uri_set_password(uri,NULL);source_url=soup_uri_to_string(uri,FALSE);soup_uri_free(uri);}
#endif
    if(e_source_has_extension(source,E_SOURCE_EXTENSION_COLLECTION)) {
      ESourceCollection *collection=e_source_get_extension(source,E_SOURCE_EXTENSION_COLLECTION);
      if(!g_strcmp0(e_source_backend_get_backend_name(E_SOURCE_BACKEND(collection)),"webdav") && !secure_uri(e_source_collection_get_calendar_url(collection))) {
        g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Use an HTTPS CalDAV address for OAuth authorization"));return FALSE;
      }
    }
    url=source_url;
  }
  if(!secure_uri(url)) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Use an HTTPS CalDAV address for OAuth authorization"));return FALSE;}
  if(!service) return TRUE;
  g_autoptr(ESource) credentials=cwc_oauth_credentials_ref(registry,source);
  return token_endpoint_secure(service,credentials,error);
}
ESource *cwc_oauth_credentials_ref(ESourceRegistry *registry,ESource *selected) {
  g_autoptr(ESourceCredentialsProvider) provider=e_source_credentials_provider_new(registry);
  ESource *source=e_source_credentials_provider_ref_credentials_source(provider,selected);return source ?: g_object_ref(selected);
}
static void copy_settings(GObject *source,GObject *copy) {
  guint count=0;GParamSpec **properties=g_object_class_list_properties(G_OBJECT_GET_CLASS(source),&count);
  g_object_freeze_notify(copy);
  for(guint i=0;i<count;i++) {
    GParamSpec *p=properties[i];if(!(p->flags&E_SOURCE_PARAM_SETTING) || !(p->flags&G_PARAM_READABLE) || !(p->flags&G_PARAM_WRITABLE) || (p->flags&G_PARAM_CONSTRUCT_ONLY)) continue;
    GValue value=G_VALUE_INIT;g_value_init(&value,p->value_type);g_object_get_property(source,p->name,&value);g_object_set_property(copy,p->name,&value);g_value_unset(&value);
  }
  g_object_thaw_notify(copy);g_free(properties);
}
static gboolean known_extension(GType parent,const gchar *name) {
  guint count=0;g_autofree GType *children=g_type_children(parent,&count);
  for(guint i=0;i<count;i++) {
    ESourceExtensionClass *klass=g_type_class_ref(children[i]);gboolean matches=!g_strcmp0(klass->name,name);g_type_class_unref(klass);
    if(matches || known_extension(children[i],name)) return TRUE;
  }
  return FALSE;
}
static ESource *snapshot_source(ESource *source,GError **error) {
  g_autoptr(ESource) copy=e_source_new_with_uid(e_source_get_uid(source),NULL,error);if(!copy) return NULL;
  copy_settings(G_OBJECT(source),G_OBJECT(copy));
  g_autofree gchar *data=e_source_to_string(source,NULL);g_autoptr(GKeyFile) keyfile=g_key_file_new();
  if(!g_key_file_load_from_data(keyfile,data,-1,G_KEY_FILE_NONE,error)) return NULL;
  g_auto(GStrv) groups=g_key_file_get_groups(keyfile,NULL);
  for(guint i=0;groups[i];i++) if(known_extension(E_TYPE_SOURCE_EXTENSION,groups[i])) copy_settings(e_source_get_extension(source,groups[i]),e_source_get_extension(copy,groups[i]));
  return g_steal_pointer(&copy);
}
ESource *cwc_oauth_credentials_snapshot(ESourceRegistry *registry,ESource *selected,GError **error) {
  g_autoptr(ESource) credentials=cwc_oauth_credentials_ref(registry,selected);
  ESourceAuthentication *owner=e_source_get_extension(credentials,E_SOURCE_EXTENSION_AUTHENTICATION);
  const gchar *user=e_source_authentication_get_user(owner);
  if(!user || !*user) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Enter an account username before authorization"));return NULL;}
  g_autoptr(ESource) frozen=snapshot_source(credentials,error);if(!frozen) return NULL;
  g_autoptr(GProxyResolver) resolver=cwc_proxy_ref_resolver(registry,selected,error);if(!resolver) return NULL;
  ESourceProxy *proxy=e_source_get_extension(frozen,E_SOURCE_EXTENSION_PROXY);
  if(E_IS_SOURCE(resolver) && e_source_has_extension(E_SOURCE(resolver),E_SOURCE_EXTENSION_PROXY)) copy_settings(e_source_get_extension(E_SOURCE(resolver),E_SOURCE_EXTENSION_PROXY),G_OBJECT(proxy));
  else e_source_proxy_set_method(proxy,E_PROXY_METHOD_NONE);
  e_source_authentication_set_proxy_uid(e_source_get_extension(frozen,E_SOURCE_EXTENSION_AUTHENTICATION),e_source_get_uid(frozen));
  if(e_source_has_extension(selected,E_SOURCE_EXTENSION_WEBDAV_BACKEND)) {
    const gchar *trust=e_source_webdav_get_ssl_trust(e_source_get_extension(selected,E_SOURCE_EXTENSION_WEBDAV_BACKEND));
    if(trust && *trust) e_source_webdav_set_ssl_trust(e_source_get_extension(frozen,E_SOURCE_EXTENSION_WEBDAV_BACKEND),trust);
  }
  return g_steal_pointer(&frozen);
}
/* EDS parses token responses and stored secrets with the same decoder. Some
 * supported releases log the complete input on parse failure. Limit its debug
 * output to callers outside credential operations; warnings remain visible. */
static GMutex diagnostics_mutex;
static guint diagnostics_users,diagnostics_handler;
static void wipe_token(gchar *token) {if(token) {volatile gchar *at=token;gsize length=strlen(token);while(length--) *at++=0;g_free(token);}}
static GPrivate credential_operation=G_PRIVATE_INIT(NULL);
static void credential_debug(const gchar *domain,GLogLevelFlags level,const gchar *message,gpointer data G_GNUC_UNUSED) {
  if(!g_private_get(&credential_operation)) g_log_default_handler(domain,level,message,NULL);
}
static void diagnostics_begin(void) {
  g_mutex_lock(&diagnostics_mutex);
  if(!diagnostics_users++) diagnostics_handler=g_log_set_handler("e-data-server",G_LOG_LEVEL_DEBUG|G_LOG_FLAG_FATAL|G_LOG_FLAG_RECURSION,credential_debug,NULL);
  g_mutex_unlock(&diagnostics_mutex);
  g_private_set(&credential_operation,GUINT_TO_POINTER(GPOINTER_TO_UINT(g_private_get(&credential_operation))+1));
}
static void diagnostics_end(void) {
  g_private_set(&credential_operation,GUINT_TO_POINTER(GPOINTER_TO_UINT(g_private_get(&credential_operation))-1));
  g_mutex_lock(&diagnostics_mutex);
  if(!--diagnostics_users) g_log_remove_handler("e-data-server",diagnostics_handler);
  g_mutex_unlock(&diagnostics_mutex);
}
static void publish_token_error(GError *private_error,GError **error) {
  GQuark domain=private_error ? private_error->domain:G_IO_ERROR;gint code=private_error ? private_error->code:G_IO_ERROR_INVALID_DATA;
  const gchar *message=_("OAuth authorization could not be completed; unlock the keyring or sign in again");
  if(!private_error) message=_("The OAuth provider returned an invalid token response");
  else if(domain==G_TLS_ERROR) message=_("The OAuth provider's certificate could not be verified");
  else if(domain==G_IO_ERROR && code==G_IO_ERROR_CANCELLED) message=_("OAuth authorization was cancelled");
  else if(domain==G_IO_ERROR && code==G_IO_ERROR_TIMED_OUT) message=_("The OAuth provider did not respond in time");
  else if(domain==G_IO_ERROR && code==G_IO_ERROR_BUSY) message=_("The account connection changed during authorization; sign in again");
#if EDS_CHECK_VERSION(3,46,0)
  else if(domain==E_SOUP_SESSION_ERROR) {
#else
  else if(domain==SOUP_HTTP_ERROR && code==SOUP_STATUS_SSL_FAILED) message=_("The OAuth provider's certificate could not be verified");
  else if(domain==SOUP_HTTP_ERROR) {
#endif
    if(code==429) message=_("The OAuth provider is limiting requests; try again later");
    else if(code>=500) message=_("The OAuth provider is temporarily unavailable");
    else message=_("OAuth authorization was rejected by the provider");
  }
  /* HTTP bodies may echo authorization material. Preserve machine-readable
   * error categories while publishing application-owned explanatory text. */
  if(private_error) {if(private_error->message) {volatile gchar *p=private_error->message;gsize n=strlen(private_error->message);while(n--) *p++=0;}g_error_free(private_error);}
  g_set_error_literal(error,domain,code,message);
}
typedef struct {ESourceRegistry *registry;ESource *source;} TokenSources;
static gchar *connection_identity(ESource *source) {
  ESourceAuthentication *auth=e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION);
  const gchar *user=e_source_authentication_get_user(auth) ?: "";
  return g_strdup(user);
}
static ESource *token_source(gpointer data,const gchar *uid) {
  TokenSources *context=data;
  return !g_strcmp0(uid,e_source_get_uid(context->source)) ? g_object_ref(context->source):e_source_registry_ref_source(context->registry,uid);
}

gboolean cwc_oauth_access_token_sync(ESourceRegistry *registry,ESource *source,gchar **token,gint *expires,GCancellable *cancel,GError **error) {
  *token=NULL;*expires=-1;
  if(g_cancellable_set_error_if_cancelled(cancel,error)) return FALSE;
  g_autoptr(EOAuth2Service) service=e_oauth2_services_find(e_source_registry_get_oauth2_services(registry),source);
  if(!service) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("Select an available OAuth provider"));return FALSE;}
  if(!cwc_oauth_source_check_uri(registry,source,NULL,error)) return FALSE;
  g_autoptr(ESource) credentials=cwc_oauth_credentials_snapshot(registry,source,error);if(!credentials || !token_endpoint_secure(service,credentials,error)) return FALSE;
  gint fd=lock_credentials(service,credentials,cancel,error);if(fd<0) return FALSE;
  g_autoptr(EOAuth2Service) hardened=cwc_oauth_service_ref(service);TokenSources context={registry,credentials};
  g_autofree gchar *identity=connection_identity(source);
  g_autoptr(GError) private_error=NULL;diagnostics_begin();
  gboolean ok=e_oauth2_service_get_access_token_sync(hardened,credentials,token_source,&context,token,expires,cancel,&private_error);
  if(ok) {
    g_autoptr(ESource) current=e_source_registry_ref_source(registry,e_source_get_uid(source));
    g_autofree gchar *latest=current ? connection_identity(current):NULL;
    if(current && g_strcmp0(identity,latest)) {wipe_token(*token);*token=NULL;*expires=-1;ok=FALSE;private_error=g_error_new_literal(G_IO_ERROR,G_IO_ERROR_BUSY,_("The account connection changed during authorization; sign in again"));}
  }
  diagnostics_end();if(!ok) publish_token_error(g_steal_pointer(&private_error),error);
  flock(fd,LOCK_UN);close(fd);return ok;
}
gboolean cwc_oauth_receive_token_sync(ESourceRegistry *registry,ESource *source,EOAuth2Service *service,const gchar *code,GCancellable *cancel,GError **error) {
  if(g_cancellable_set_error_if_cancelled(cancel,error) || !cwc_oauth_source_check_uri(registry,source,NULL,error) || !token_endpoint_secure(service,source,error)) return FALSE;
  gint fd=lock_credentials(service,source,cancel,error);if(fd<0) return FALSE;
  TokenSources context={registry,source};
  g_autoptr(GError) private_error=NULL;diagnostics_begin();
  gboolean ok=e_oauth2_service_receive_and_store_token_sync(service,source,code,token_source,&context,cancel,&private_error);
  diagnostics_end();if(!ok) publish_token_error(g_steal_pointer(&private_error),error);
  flock(fd,LOCK_UN);close(fd);return ok;
}
static gboolean get_token(ESource *source,GCancellable *cancel,gchar **token,gint *expires,GError **error) {
  return cwc_oauth_access_token_sync(((CwcOAuthSource *)source)->registry,source,token,expires,cancel,error);
}
static void dispose(GObject *object) {g_clear_object(&((CwcOAuthSource *)object)->registry);G_OBJECT_CLASS(cwc_oauth_source_parent_class)->dispose(object);}
static void cwc_oauth_source_class_init(CwcOAuthSourceClass *klass) {G_OBJECT_CLASS(klass)->dispose=dispose;E_SOURCE_CLASS(klass)->get_oauth2_access_token_sync=get_token;}
static void cwc_oauth_source_init(CwcOAuthSource *self G_GNUC_UNUSED) {}
gboolean cwc_oauth_source_is_managed(ESource *source) {return G_TYPE_CHECK_INSTANCE_TYPE(source,cwc_oauth_source_get_type());}
ESource *cwc_oauth_source_ref(ESourceRegistry *registry,ESource *source,GError **error) {
  if(!cwc_oauth_source_check_uri(registry,source,NULL,error)) return NULL;
  if(cwc_oauth_source_is_managed(source)) return g_object_ref(source);
  g_autoptr(EOAuth2Service) service=e_oauth2_services_find(e_source_registry_get_oauth2_services(registry),source);
  if(!service) return g_object_ref(source);
  g_autoptr(GDBusObject) object=e_source_ref_dbus_object(source);
  if(!object) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("This account or calendar has been removed"));return NULL;}
  CwcOAuthSource *managed=g_initable_new(cwc_oauth_source_get_type(),NULL,error,"dbus-object",object,NULL);
  if(!managed) return NULL;
  managed->registry=g_object_ref(registry);
  /* A certificate consent can precede its source write during account setup. */
  ESourceWebdav *original=e_source_get_extension(source,E_SOURCE_EXTENSION_WEBDAV_BACKEND);
  e_source_webdav_set_ssl_trust(e_source_get_extension(E_SOURCE(managed),E_SOURCE_EXTENSION_WEBDAV_BACKEND),e_source_webdav_get_ssl_trust(original));
  return E_SOURCE(managed);
}
