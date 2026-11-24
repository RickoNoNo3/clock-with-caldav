/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/oauth-setup.h"
#include "backends/oauth-source.h"
#include "backends/oauth-service.h"
#include "backends/oauth-authorization.h"
#include "backends/dav-collections.h"
#include <string.h>
#include <glib/gstdio.h>
#include <locale.h>
#include <libintl.h>
typedef struct {GObject parent;} TokenService;
typedef struct {GObjectClass parent;} TokenServiceClass;
static const gchar *method="CwcPrivateTokenFixture";
static guint insecure_endpoint;
static ESourceRegistry *registry;
static EOAuth2Service *service;
static gint proxy_refs;
static gboolean can_process(EOAuth2Service *self G_GNUC_UNUSED,ESource *source) {return e_source_has_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION) && !g_strcmp0(e_source_authentication_get_method(e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION)),method);}
static const gchar *name(EOAuth2Service *self G_GNUC_UNUSED) {return method;}
static const gchar *display(EOAuth2Service *self G_GNUC_UNUSED) {return "Private token fixture";}
static const gchar *client(EOAuth2Service *self G_GNUC_UNUSED,ESource *source G_GNUC_UNUSED) {return "cwc-fixture-client";}
static const gchar *secret(EOAuth2Service *self G_GNUC_UNUSED,ESource *source G_GNUC_UNUSED) {return "cwc-fixture-secret";}
static const gchar *authentication(EOAuth2Service *self G_GNUC_UNUSED,ESource *source G_GNUC_UNUSED) {return g_getenv("CWC_OAUTH_AUTH_URL");}
static const gchar *redirect(EOAuth2Service *self G_GNUC_UNUSED,ESource *source G_GNUC_UNUSED) {return "http://127.0.0.1:9/callback";}
static const gchar *endpoint(EOAuth2Service *self G_GNUC_UNUSED,ESource *source) {
  const gchar *invalid[]={NULL,"http://127.0.0.1:9/token","https:/token","https://example.invalid/token#fragment","https://user:secret@example.invalid/token"};
  if(insecure_endpoint) return invalid[insecure_endpoint];
  const gchar *user=e_source_authentication_get_user(e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION));
  return g_getenv(user && g_str_has_prefix(user,"proxy-") ? "CWC_OAUTH_PROXY_URL":"CWC_OAUTH_TOKEN_URL");
}
static void iface_init(EOAuth2ServiceInterface *iface) {iface->can_process=can_process;iface->get_name=name;iface->get_display_name=display;iface->get_client_id=client;iface->get_client_secret=secret;iface->get_authentication_uri=authentication;iface->get_refresh_uri=endpoint;iface->get_redirect_uri=redirect;}
G_DEFINE_TYPE_WITH_CODE(TokenService,token_service,G_TYPE_OBJECT,G_IMPLEMENT_INTERFACE(E_TYPE_OAUTH2_SERVICE,iface_init))
static void token_service_class_init(TokenServiceClass *klass G_GNUC_UNUSED) {}
static void token_service_init(TokenService *self G_GNUC_UNUSED) {}
typedef struct {GObject parent;} ConflictingService;
typedef struct {GObjectClass parent;} ConflictingServiceClass;
static const gchar *conflicting_name(EOAuth2Service *self G_GNUC_UNUSED) {return "CwcOtherCallbackFixture";}
static void conflicting_iface(EOAuth2ServiceInterface *iface) {iface->get_name=conflicting_name;iface->get_client_id=client;iface->get_redirect_uri=redirect;}
G_DEFINE_TYPE_WITH_CODE(ConflictingService,conflicting_service,G_TYPE_OBJECT,G_IMPLEMENT_INTERFACE(E_TYPE_OAUTH2_SERVICE,conflicting_iface))
static void conflicting_service_class_init(ConflictingServiceClass *klass G_GNUC_UNUSED) {}
static void conflicting_service_init(ConflictingService *self G_GNUC_UNUSED) {}
static ESource *ref_source(gpointer data G_GNUC_UNUSED,const gchar *uid) {
  ESource *source=e_source_registry_ref_source(registry,uid);g_assert_nonnull(source);g_assert_true(e_source_has_extension(source,E_SOURCE_EXTENSION_PROXY));g_atomic_int_inc(&proxy_refs);return source;
}
static void trust(ESource *source,const gchar *host) {
  g_autoptr(GError) error=NULL;g_autoptr(GTlsCertificate) cert=g_tls_certificate_new_from_file(g_getenv("CWC_OAUTH_CERTIFICATE"),&error);g_assert_no_error(error);
  e_source_webdav_update_ssl_trust(e_source_get_extension(source,E_SOURCE_EXTENSION_WEBDAV_BACKEND),host,cert,E_TRUST_PROMPT_RESPONSE_ACCEPT);
  g_assert_true(e_source_write_sync(source,NULL,&error));g_assert_no_error(error);
}
static ESource *prepare(const gchar *user,gboolean proxy,gboolean trusted) {
  CwcProxySettings settings={.mode=proxy ? CWC_PROXY_MANUAL:CWC_PROXY_DIRECT,.https_host=proxy ? "127.0.0.1":NULL,.https_port=proxy ? atoi(g_getenv("CWC_OAUTH_PROXY_PORT")):0};
  g_autofree gchar *dav=g_strconcat(g_getenv("CWC_OAUTH_BASE_URL"),"dav/",NULL);
  const gchar *base=!strcmp(user,"discovery-user") ? dav:g_getenv(proxy ? "CWC_OAUTH_PROXY_BASE_URL":"CWC_OAUTH_BASE_URL");
  g_autoptr(GError) error=NULL;ESource *source=cwc_oauth_setup_prepare(registry,"Token fixture",base,user,method,&settings,NULL,&error);g_assert_no_error(error);g_assert_nonnull(source);
  ESourceAuthentication *auth=e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION);g_assert_cmpstr(e_source_authentication_get_proxy_uid(auth),==,e_source_get_uid(source));
  g_assert_false(e_source_get_enabled(source));g_assert_true(cwc_source_authorization_pending_get(source));if(trusted) trust(source,proxy ? "cwc-proxy.invalid":"127.0.0.1");return source;
}
static gboolean receive(ESource *source,const gchar *code,GCancellable *cancel,GError **error) {return e_oauth2_service_receive_and_store_token_sync(service,source,code,ref_source,NULL,cancel,error);}
static void expect_token(ESource *source,const gchar *expected) {
  g_autoptr(GError) error=NULL;g_autofree gchar *token=NULL;gint expires=-1;
  g_assert_true(cwc_oauth_access_token_sync(registry,source,&token,&expires,NULL,&error));g_assert_no_error(error);g_assert_cmpstr(token,==,expected);g_assert_cmpint(expires,>,60);
}
static void expect_missing(ESource *source) {
  g_autoptr(GError) error=NULL;g_autofree gchar *token=NULL;gint expires=-1;
  g_assert_false(cwc_oauth_access_token_sync(registry,source,&token,&expires,NULL,&error));g_assert_nonnull(error);g_assert_null(token);
}
static void inspect(ESource *source,const gchar *expected) {
  g_autofree gchar *exe=g_file_read_link("/proc/self/exe",NULL);g_autoptr(GError) error=NULL;const gchar *args[]={exe,"--inspect",e_source_get_uid(source),expected,NULL};
  g_autoptr(GSubprocess) child=g_subprocess_newv(args,G_SUBPROCESS_FLAGS_STDOUT_SILENCE|G_SUBPROCESS_FLAGS_STDERR_PIPE,&error);g_assert_no_error(error);g_autofree gchar *errors=NULL;
  g_assert_true(g_subprocess_communicate_utf8(child,NULL,NULL,NULL,&errors,&error));g_assert_no_error(error);if(!g_subprocess_get_successful(child)) g_test_message("Child: %s",errors);g_assert_true(g_subprocess_get_successful(child));
}
static void cleanup(ESource *source) {g_autoptr(GError) error=NULL;g_assert_true(e_oauth2_service_delete_token_sync(service,source,NULL,&error));g_assert_no_error(error);g_assert_true(e_source_remove_sync(source,NULL,&error));g_assert_no_error(error);}
static void lifecycle(void) {
  g_autoptr(ESource) source=prepare("lifecycle-user",FALSE,FALSE);g_autoptr(GError) error=NULL;expect_missing(source);
  g_assert_false(receive(source,"initial-lifecycle",NULL,&error));g_assert_nonnull(error);g_clear_error(&error);expect_missing(source);trust(source,"127.0.0.1");
  g_assert_true(receive(source,"initial-lifecycle",NULL,&error));g_assert_no_error(error);expect_token(source,"refreshed-access");inspect(source,"refreshed-access");
  g_assert_true(e_oauth2_service_refresh_and_store_token_sync(service,source,"rotate-2:initial-lifecycle",ref_source,NULL,NULL,&error));g_assert_no_error(error);expect_token(source,"rotated-access");inspect(source,"rotated-access");
  g_autoptr(ESource) other=prepare("other-user",FALSE,TRUE);g_assert_true(receive(other,"other",NULL,&error));g_assert_no_error(error);expect_token(other,"other-access");
  g_autoptr(ESource) shared=cwc_account_prepare(registry,"Shared identity",g_getenv("CWC_OAUTH_BASE_URL"),"lifecycle-user",NULL,&error);g_assert_no_error(error);e_source_authentication_set_method(e_source_get_extension(shared,E_SOURCE_EXTENSION_AUTHENTICATION),method);expect_token(shared,"rotated-access");
  g_assert_true(e_oauth2_service_delete_token_sync(service,source,NULL,&error));g_assert_no_error(error);expect_missing(source);expect_missing(shared);expect_token(other,"other-access");inspect(source,"missing");cleanup(other);cleanup(source);
}
static void complex_response_fields(void) {
  g_autoptr(ESource) source=prepare("complex-response-user",FALSE,TRUE);g_autoptr(GError) error=NULL;
  g_assert_true(receive(source,"initial-complex-response",NULL,&error));g_assert_no_error(error);
  expect_token(source,"refreshed-access");cleanup(source);
}
static void failure_and_reauthorization(void) {
  g_autoptr(ESource) source=prepare("failure-user",FALSE,TRUE);g_autoptr(GError) error=NULL;
  g_assert_true(receive(source,"revoked",NULL,&error));g_assert_no_error(error);expect_missing(source);
  g_assert_true(receive(source,"repaired",NULL,&error));g_assert_no_error(error);expect_token(source,"repaired-access");
  g_assert_false(receive(source,"invalid",NULL,&error));g_assert_nonnull(error);g_clear_error(&error);expect_token(source,"repaired-access");
  g_autoptr(GCancellable) cancel=g_cancellable_new();g_cancellable_cancel(cancel);g_assert_false(receive(source,"cancelled",cancel,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_CANCELLED);g_clear_error(&error);expect_token(source,"repaired-access");
  g_autofree gchar *token=NULL;gint expires=0;g_assert_false(cwc_oauth_access_token_sync(registry,source,&token,&expires,cancel,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_CANCELLED);g_assert_null(token);g_clear_error(&error);
  inspect(source,"repaired-access");cleanup(source);
}
static GPtrArray *siblings(ESource *source,const gchar *user) {
  GPtrArray *sources=g_ptr_array_new_with_free_func(g_object_unref);g_ptr_array_add(sources,g_object_ref(source));
  for(guint i=1;i<6;i++) {
    g_autofree gchar *url=g_strdup_printf("%ssibling-%u/",g_getenv("CWC_OAUTH_BASE_URL"),i);CwcProxySettings proxy={.mode=CWC_PROXY_DIRECT};g_autoptr(GError) error=NULL;
    ESource *sibling=cwc_oauth_setup_prepare(registry,"Shared token identity",url,user,method,&proxy,NULL,&error);g_assert_no_error(error);g_assert_nonnull(sibling);g_assert_false(e_source_equal(source,sibling));trust(sibling,"127.0.0.1");g_ptr_array_add(sources,sibling);
  }
  return sources;
}
static GMutex ready_mutex;
static GCond ready_cond;
static guint ready;
static gboolean released;
static gpointer concurrent_read(gpointer data) {
  g_mutex_lock(&ready_mutex);ready++;g_cond_broadcast(&ready_cond);while(!released) g_cond_wait(&ready_cond,&ready_mutex);g_mutex_unlock(&ready_mutex);
  g_autoptr(GError) error=NULL;g_autoptr(EWebDAVSession) session=cwc_dav_session_open(registry,data,NULL,&error);g_assert_no_error(error);g_assert_nonnull(session);
  g_autofree gchar *url=g_strconcat(g_getenv("CWC_OAUTH_BASE_URL"),"resource",NULL);GSList *resources=NULL;
  gboolean ok=e_webdav_session_list_sync(session,url,E_WEBDAV_DEPTH_THIS,E_WEBDAV_LIST_NONE,&resources,NULL,&error);g_assert_no_error(error);g_assert_true(ok);g_slist_free_full(resources,e_webdav_resource_free);return NULL;
}
static void concurrent_refresh(void) {
  g_autoptr(ESource) source=prepare("concurrent-user",FALSE,TRUE);g_autoptr(GError) error=NULL;g_assert_true(receive(source,"initial-concurrent",NULL,&error));g_assert_no_error(error);
  g_autoptr(GPtrArray) sources=siblings(source,"concurrent-user");
  GThread *threads[6];for(guint i=0;i<G_N_ELEMENTS(threads);i++) threads[i]=g_thread_new("token-reader",concurrent_read,sources->pdata[i]);
  g_mutex_lock(&ready_mutex);while(ready<G_N_ELEMENTS(threads)) g_cond_wait(&ready_cond,&ready_mutex);released=TRUE;g_cond_broadcast(&ready_cond);g_mutex_unlock(&ready_mutex);
  for(guint i=0;i<G_N_ELEMENTS(threads);i++) g_thread_join(threads[i]);
  inspect(source,"refreshed-access");for(guint i=0;i<sources->len;i++) cleanup(sources->pdata[i]);
}
typedef struct {ESource *source;gboolean ok;gchar *token;gint expires;GError *error;} BackgroundToken;
static gpointer background_token_read(gpointer data) {
  BackgroundToken *work=data;work->ok=cwc_oauth_access_token_sync(registry,work->source,&work->token,&work->expires,NULL,&work->error);return NULL;
}
static void background_identity_change(void) {
  g_autoptr(ESource) source=prepare("background-frozen-user",FALSE,TRUE);g_autoptr(GError) error=NULL;
  g_assert_true(receive(source,"initial-background-frozen",NULL,&error));g_assert_no_error(error);
  BackgroundToken work={.source=source,.expires=-1};GThread *thread=g_thread_new("background-token",background_token_read,&work);
  gint64 deadline=g_get_monotonic_time()+10*G_USEC_PER_SEC;
  while(!g_file_test(g_getenv("CWC_OAUTH_BACKGROUND_STARTED"),G_FILE_TEST_EXISTS) && g_get_monotonic_time()<deadline) g_usleep(1000);
  g_assert_true(g_file_test(g_getenv("CWC_OAUTH_BACKGROUND_STARTED"),G_FILE_TEST_EXISTS));
  ESourceAuthentication *auth=e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION);
  e_source_authentication_set_user(auth,"background-changed-user");g_assert_true(e_source_write_sync(source,NULL,&error));g_assert_no_error(error);
  g_assert_true(g_file_set_contents(g_getenv("CWC_OAUTH_BACKGROUND_RELEASE"),"",0,&error));g_assert_no_error(error);g_thread_join(thread);
  g_assert_false(work.ok);g_assert_null(work.token);g_assert_cmpint(work.expires,==,-1);g_assert_error(work.error,G_IO_ERROR,G_IO_ERROR_BUSY);g_clear_error(&work.error);
  e_source_authentication_set_user(auth,"background-frozen-user");g_assert_true(e_source_write_sync(source,NULL,&error));g_assert_no_error(error);
  expect_token(source,"refreshed-access");cleanup(source);
}
static void process_refresh(void) {
  g_autoptr(ESource) source=prepare("process-user",FALSE,TRUE);g_autoptr(GError) error=NULL;g_assert_true(receive(source,"initial-process",NULL,&error));g_assert_no_error(error);
  g_autoptr(GPtrArray) sources=siblings(source,"process-user");g_autofree gchar *exe=g_file_read_link("/proc/self/exe",NULL);GSubprocess *children[6];
  for(guint i=0;i<G_N_ELEMENTS(children);i++) {const gchar *args[]={exe,"--inspect",e_source_get_uid(sources->pdata[i]),"refreshed-access",NULL};children[i]=g_subprocess_newv(args,G_SUBPROCESS_FLAGS_NONE,&error);g_assert_no_error(error);}
  for(guint i=0;i<G_N_ELEMENTS(children);i++) {g_assert_true(g_subprocess_wait_check(children[i],NULL,&error));g_assert_no_error(error);g_object_unref(children[i]);}
  expect_token(source,"refreshed-access");for(guint i=0;i<sources->len;i++) cleanup(sources->pdata[i]);
}
static void proxy_route(void) {
  g_autoptr(ESource) source=prepare("proxy-user",TRUE,TRUE);g_autoptr(GError) error=NULL;gint before=g_atomic_int_get(&proxy_refs);
  gboolean ok=receive(source,"proxy",NULL,&error);g_assert_no_error(error);g_assert_true(ok);expect_token(source,"proxy-refreshed-access");g_assert_cmpint(g_atomic_int_get(&proxy_refs),>=,before+1);inspect(source,"proxy-refreshed-access");cleanup(source);
}
typedef struct {ESource *source;GCancellable *cancel;gint started;} Waiter;
static gpointer holding_reader(gpointer data) {expect_token(data,"refreshed-access");return NULL;}
static gpointer cancelled_reader(gpointer data) {
  Waiter *waiter=data;g_autoptr(GError) error=NULL;g_autofree gchar *token=NULL;gint expires=0;g_atomic_int_set(&waiter->started,1);
  g_assert_false(cwc_oauth_access_token_sync(registry,waiter->source,&token,&expires,waiter->cancel,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_CANCELLED);g_assert_null(token);return NULL;
}
static void cancelled_wait(void) {
  g_autoptr(ESource) source=prepare("cancel-user",FALSE,TRUE);g_autoptr(GError) error=NULL;g_assert_true(receive(source,"initial-cancel",NULL,&error));g_assert_no_error(error);
  GThread *holder=g_thread_new("token-holder",holding_reader,source);gint64 deadline=g_get_monotonic_time()+10*G_USEC_PER_SEC;
  while(!g_file_test(g_getenv("CWC_OAUTH_REFRESH_STARTED"),G_FILE_TEST_EXISTS) && g_get_monotonic_time()<deadline) g_usleep(1000);
  g_assert_true(g_file_test(g_getenv("CWC_OAUTH_REFRESH_STARTED"),G_FILE_TEST_EXISTS));g_autoptr(GCancellable) cancel=g_cancellable_new();Waiter waiter={.source=source,.cancel=cancel};
  GThread *waiting=g_thread_new("token-waiter",cancelled_reader,&waiter);while(!g_atomic_int_get(&waiter.started)) g_usleep(1000);g_usleep(20000);g_cancellable_cancel(cancel);g_thread_join(waiting);
  g_assert_true(g_file_set_contents(g_getenv("CWC_OAUTH_REFRESH_RELEASE"),"",0,&error));g_assert_no_error(error);g_thread_join(holder);expect_token(source,"refreshed-access");cleanup(source);
}
static void discovery(void) {
  g_autoptr(ESource) source=prepare("discovery-user",FALSE,TRUE);g_autoptr(GError) error=NULL;
  g_assert_true(receive(source,"discovery",NULL,&error));g_assert_no_error(error);
  g_autoptr(GPtrArray) found=cwc_account_discover_source(registry,source,NULL,NULL,NULL,NULL,&error);g_assert_no_error(error);g_assert_nonnull(found);g_assert_cmpuint(found->len,==,1);
  EWebDAVDiscoveredSource *calendar=found->pdata[0];g_assert_cmpstr(calendar->display_name,==,"OAuth calendar");g_assert_true((calendar->supports&E_WEBDAV_DISCOVER_SUPPORTS_EVENTS)!=0);g_assert_true(g_str_has_suffix(calendar->href,"/dav/"));
  g_assert_false(e_source_get_enabled(source));inspect(source,"discovery-access");cleanup(source);
}
static void dav_redirect_boundaries(void) {
  g_autoptr(ESource) source=prepare("dav-redirect-user",FALSE,TRUE);g_autoptr(GError) error=NULL;
  g_assert_true(receive(source,"dav-redirect",NULL,&error));g_assert_no_error(error);expect_token(source,"dav-redirect-access");
  g_autoptr(EWebDAVSession) session=cwc_dav_session_open(registry,source,NULL,&error);g_assert_no_error(error);g_assert_nonnull(session);
  const gchar *paths[]={"redirect-dav-cross/","redirect-dav-downgrade/"};
  for(guint i=0;i<G_N_ELEMENTS(paths);i++) {g_autofree gchar *url=g_strconcat(g_getenv("CWC_OAUTH_BASE_URL"),paths[i],NULL);GSList *resources=NULL;g_assert_true(e_webdav_session_list_sync(session,url,E_WEBDAV_DEPTH_THIS,E_WEBDAV_LIST_NONE,&resources,NULL,&error));g_assert_no_error(error);g_slist_free_full(resources,e_webdav_resource_free);}
  cleanup(source);
}
static void lock_permissions(void) {
  g_autoptr(ESource) source=prepare("lock-user",FALSE,TRUE);g_autoptr(GError) error=NULL;g_autofree gchar *token=NULL;gint expires=0;
  g_autofree gchar *directory=g_build_filename(g_get_user_runtime_dir(),"clock-with-caldav-oauth",NULL);g_assert_cmpint(g_chmod(directory,0755),==,0);
  gboolean ok=cwc_oauth_access_token_sync(registry,source,&token,&expires,NULL,&error);g_assert_cmpint(g_chmod(directory,0700),==,0);
  g_assert_false(ok);g_assert_error(error,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED);g_assert_null(token);g_assert_nonnull(strstr(error->message,g_dgettext(GETTEXT_PACKAGE,"Lock OAuth credentials")));g_clear_error(&error);expect_missing(source);cleanup(source);
}
static gchar *bound_response(CwcOAuthAuthorization *authorization,const gchar *code) {
  g_autoptr(GUri) parsed=g_uri_parse(cwc_oauth_authorization_get_uri(authorization),G_URI_FLAGS_NONE,NULL);g_assert_nonnull(parsed);
  g_autoptr(GHashTable) fields=g_uri_parse_params(g_uri_get_query(parsed),-1,"&",G_URI_PARAMS_WWW_FORM,NULL);g_assert_nonnull(fields);
  return g_strdup_printf("http://127.0.0.1:9/callback?state=%s&code=%s",(gchar *)g_hash_table_lookup(fields,"state"),code);
}
typedef struct {CwcOAuthAuthorization *authorization;gboolean ok;GError *error;} Exchanging;
static gpointer exchange_bound(gpointer data) {Exchanging *work=data;work->ok=cwc_oauth_authorization_exchange_sync(work->authorization,NULL,&work->error);return NULL;}
static void frozen_identity(void) {
  g_autoptr(ESource) source=prepare("request-frozen-user",FALSE,TRUE);g_autoptr(GError) error=NULL;g_autoptr(CwcOAuthAuthorization) authorization=cwc_oauth_authorization_new(registry,source,&error);g_assert_no_error(error);
  g_assert_true(g_file_set_contents(g_getenv("CWC_OAUTH_PKCE_QUERY"),cwc_oauth_authorization_get_uri(authorization),-1,&error));g_assert_no_error(error);g_autofree gchar *uri=bound_response(authorization,"request-frozen");g_assert_true(cwc_oauth_authorization_accept(authorization,uri,&error));g_assert_no_error(error);
  Exchanging work={.authorization=authorization};GThread *thread=g_thread_new("bound-exchange",exchange_bound,&work);gint64 deadline=g_get_monotonic_time()+10*G_USEC_PER_SEC;
  while(!g_file_test(g_getenv("CWC_OAUTH_CODE_STARTED"),G_FILE_TEST_EXISTS) && g_get_monotonic_time()<deadline) g_usleep(1000);
  g_assert_true(g_file_test(g_getenv("CWC_OAUTH_CODE_STARTED"),G_FILE_TEST_EXISTS));ESourceAuthentication *auth=e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION);e_source_authentication_set_user(auth,"changed-while-exchanging");
  g_assert_true(g_file_set_contents(g_getenv("CWC_OAUTH_CODE_RELEASE"),"",0,&error));g_assert_no_error(error);g_thread_join(thread);g_assert_false(work.ok);g_assert_error(work.error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA);g_clear_error(&work.error);
  expect_missing(source);e_source_authentication_set_user(auth,"request-frozen-user");expect_token(source,"request-frozen-access");inspect(source,"request-frozen-access");cleanup(source);
}
static ESource *child_source(ESource *parent,const gchar *user) {
  g_autoptr(GError) error=NULL;CwcProxySettings direct={.mode=CWC_PROXY_DIRECT};
  g_autoptr(ESource) raw=e_source_new(NULL,NULL,&error);g_assert_no_error(error);e_source_set_parent(raw,e_source_get_uid(parent));e_source_set_enabled(raw,FALSE);e_source_backend_set_backend_name(e_source_get_extension(raw,E_SOURCE_EXTENSION_CALENDAR),"caldav");g_autofree gchar *child_url=g_strconcat(g_getenv("CWC_OAUTH_BASE_URL"),"child/",NULL);
#if EDS_CHECK_VERSION(3,46,0)
  g_autoptr(GUri) uri=g_uri_parse(child_url,G_URI_FLAGS_NONE,NULL);e_source_webdav_set_uri(e_source_get_extension(raw,E_SOURCE_EXTENSION_WEBDAV_BACKEND),uri);
#else
  SoupURI *uri=soup_uri_new(child_url);e_source_webdav_set_uri(e_source_get_extension(raw,E_SOURCE_EXTENSION_WEBDAV_BACKEND),uri);soup_uri_free(uri);
#endif
  ESourceAuthentication *child_auth=e_source_get_extension(raw,E_SOURCE_EXTENSION_AUTHENTICATION);e_source_authentication_set_user(child_auth,user);e_source_authentication_set_method(child_auth,method);cwc_proxy_settings_apply(registry,raw,&direct);
  GList *sources=g_list_prepend(NULL,raw);gboolean created=e_source_registry_create_sources_sync(registry,sources,NULL,&error);g_list_free(sources);g_assert_no_error(error);g_assert_true(created);ESource *child=e_source_registry_ref_source(registry,e_source_get_uid(raw));g_assert_nonnull(child);return child;
}
static void authorization_guards(void) {
  g_autoptr(ESource) source=prepare("request-guards-user",FALSE,TRUE);g_autoptr(GError) error=NULL;
  g_autoptr(CwcOAuthAuthorization) bad=cwc_oauth_authorization_new(registry,source,&error);g_assert_no_error(error);g_assert_nonnull(bad);
  g_assert_false(cwc_oauth_authorization_accept(bad,"http://127.0.0.1:9/callback?state=foreign&code=request-bad",&error));g_assert_nonnull(error);g_clear_error(&error);g_assert_false(cwc_oauth_authorization_exchange_sync(bad,NULL,&error));g_assert_nonnull(error);g_clear_error(&error);
  g_autoptr(CwcOAuthAuthorization) moved=cwc_oauth_authorization_new(registry,source,&error);g_assert_no_error(error);g_autofree gchar *callback=bound_response(moved,"request-moved");insecure_endpoint=1;g_assert_false(cwc_oauth_authorization_accept(moved,callback,&error));insecure_endpoint=0;g_assert_nonnull(error);g_clear_error(&error);
  g_autoptr(EOAuth2Service) conflict=g_object_new(conflicting_service_get_type(),NULL);e_oauth2_services_add(e_source_registry_get_oauth2_services(registry),conflict);g_autoptr(CwcOAuthAuthorization) ambiguous=cwc_oauth_authorization_new(registry,source,&error);g_assert_null(ambiguous);g_assert_error(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED);g_clear_error(&error);e_oauth2_services_remove(e_source_registry_get_oauth2_services(registry),conflict);
  CwcProxySettings direct={.mode=CWC_PROXY_DIRECT};g_autofree gchar *parent_url=g_strconcat(g_getenv("CWC_OAUTH_BASE_URL"),"other-owner/",NULL);g_autoptr(ESource) other=cwc_oauth_setup_prepare(registry,"Other credential owner",parent_url,"request-guards-user",method,&direct,NULL,&error);g_assert_no_error(error);g_assert_nonnull(other);
  g_autoptr(ESource) child=child_source(source,"request-guards-user");
  g_autoptr(ESourceCredentialsProvider) credentials=e_source_credentials_provider_new(registry);g_autoptr(ESource) original_owner=e_source_credentials_provider_ref_credentials_source(credentials,child);g_assert_nonnull(original_owner);g_assert_cmpstr(e_source_get_uid(original_owner),==,e_source_get_uid(source));
  g_autoptr(CwcOAuthAuthorization) owned=cwc_oauth_authorization_new(registry,child,&error);g_assert_no_error(error);g_assert_nonnull(owned);g_autofree gchar *owned_callback=bound_response(owned,"request-owner");e_source_set_parent(child,e_source_get_uid(other));g_autoptr(ESource) changed_owner=e_source_credentials_provider_ref_credentials_source(credentials,child);g_assert_nonnull(changed_owner);g_assert_cmpstr(e_source_get_uid(changed_owner),==,e_source_get_uid(other));g_assert_false(cwc_oauth_authorization_accept(owned,owned_callback,&error));g_assert_nonnull(error);g_clear_error(&error);
  expect_missing(source);cleanup(other);cleanup(source);
}
static void bound_proxy_route(void) {
  g_autoptr(ESource) source=prepare("proxy-request-user",TRUE,TRUE);g_autoptr(GError) error=NULL;g_autoptr(CwcOAuthAuthorization) authorization=cwc_oauth_authorization_new(registry,source,&error);g_assert_no_error(error);g_assert_nonnull(authorization);
  g_assert_true(g_file_set_contents(g_getenv("CWC_OAUTH_PKCE_QUERY"),cwc_oauth_authorization_get_uri(authorization),-1,&error));g_assert_no_error(error);g_autofree gchar *uri=bound_response(authorization,"request-proxy");g_assert_true(cwc_oauth_authorization_accept(authorization,uri,&error));g_assert_no_error(error);g_assert_true(cwc_oauth_authorization_exchange_sync(authorization,NULL,&error));g_assert_no_error(error);expect_token(source,"request-proxy-access");inspect(source,"request-proxy-access");cleanup(source);
}
static void bound_tls_rejection(void) {
  g_autoptr(ESource) source=prepare("request-untrusted-user",FALSE,FALSE);g_autoptr(GError) error=NULL;g_autoptr(CwcOAuthAuthorization) authorization=cwc_oauth_authorization_new(registry,source,&error);g_assert_no_error(error);g_assert_nonnull(authorization);g_autofree gchar *callback=bound_response(authorization,"request-untrusted");g_assert_true(cwc_oauth_authorization_accept(authorization,callback,&error));g_assert_no_error(error);g_assert_false(cwc_oauth_authorization_exchange_sync(authorization,NULL,&error));g_assert_nonnull(error);g_assert_null(strstr(error->message,"request-untrusted"));g_clear_error(&error);expect_missing(source);cleanup(source);
}
static void request_grant(void) {
  g_autoptr(ESource) source=prepare("request-grant-user",FALSE,TRUE);g_autoptr(GError) error=NULL;
  g_autoptr(CwcOAuthAuthorization) authorization=cwc_oauth_authorization_new(registry,source,&error);g_assert_no_error(error);g_assert_nonnull(authorization);
  const gchar *uri=cwc_oauth_authorization_get_uri(authorization);g_assert_true(g_file_set_contents(g_getenv("CWC_OAUTH_PKCE_QUERY"),uri,-1,&error));g_assert_no_error(error);
  g_autofree gchar *callback=bound_response(authorization,"request-grant");g_assert_true(cwc_oauth_authorization_is_callback(authorization,callback));g_assert_true(cwc_oauth_authorization_accept(authorization,callback,&error));g_assert_no_error(error);
  g_assert_true(cwc_oauth_authorization_exchange_sync(authorization,NULL,&error));g_assert_no_error(error);expect_token(source,"request-grant-access");inspect(source,"request-grant-access");
  g_assert_false(cwc_oauth_authorization_exchange_sync(authorization,NULL,&error));g_assert_nonnull(error);g_clear_error(&error);expect_token(source,"request-grant-access");
  g_autoptr(ESource) inherited=child_source(source,NULL);expect_token(inherited,"request-grant-access");inspect(inherited,"request-grant-access");
  const guint statuses[]={400,429,503};
  for(guint i=0;i<G_N_ELEMENTS(statuses);i++) {
    g_autoptr(CwcOAuthAuthorization) rejected=cwc_oauth_authorization_new(registry,source,&error);g_assert_no_error(error);g_assert_true(g_file_set_contents(g_getenv("CWC_OAUTH_PKCE_QUERY"),cwc_oauth_authorization_get_uri(rejected),-1,&error));g_assert_no_error(error);
    g_autofree gchar *code=i ? g_strdup_printf("request-error-%u",statuses[i]):g_strdup("request-error"),*rejected_callback=bound_response(rejected,code);g_assert_true(cwc_oauth_authorization_accept(rejected,rejected_callback,&error));g_assert_no_error(error);g_assert_false(cwc_oauth_authorization_exchange_sync(rejected,NULL,&error));g_assert_nonnull(error);
#if EDS_CHECK_VERSION(3,46,0)
    g_assert_error(error,E_SOUP_SESSION_ERROR,(gint)statuses[i]);
#else
    g_assert_error(error,SOUP_HTTP_ERROR,(gint)statuses[i]);
#endif
    const gchar *message=i==0 ? "OAuth authorization was rejected by the provider":i==1 ? "The OAuth provider is limiting requests; try again later":"The OAuth provider is temporarily unavailable";g_assert_cmpstr(error->message,==,g_dgettext(GETTEXT_PACKAGE,message));g_assert_null(strstr(error->message,"request-error"));g_assert_null(strstr(error->message,"cwc-fixture-secret"));g_assert_null(strstr(error->message,"code_verifier"));g_clear_error(&error);expect_token(source,"request-grant-access");
  }
  g_autoptr(CwcOAuthAuthorization) malformed=cwc_oauth_authorization_new(registry,source,&error);g_assert_no_error(error);g_assert_true(g_file_set_contents(g_getenv("CWC_OAUTH_PKCE_QUERY"),cwc_oauth_authorization_get_uri(malformed),-1,&error));g_assert_no_error(error);
  g_autofree gchar *malformed_callback=bound_response(malformed,"request-error-malformed");g_assert_true(cwc_oauth_authorization_accept(malformed,malformed_callback,&error));g_assert_no_error(error);g_assert_false(cwc_oauth_authorization_exchange_sync(malformed,NULL,&error));g_assert_nonnull(error);g_assert_null(strstr(error->message,"cwc-fixture-secret"));g_assert_null(strstr(error->message,"code_verifier"));g_clear_error(&error);expect_token(source,"request-grant-access");
  g_autoptr(CwcOAuthAuthorization) changed=cwc_oauth_authorization_new(registry,source,&error);g_assert_no_error(error);g_assert_nonnull(changed);g_autofree gchar *other=bound_response(changed,"request-changed");g_assert_true(cwc_oauth_authorization_accept(changed,other,&error));g_assert_no_error(error);
  ESourceAuthentication *auth=e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION);e_source_authentication_set_user(auth,"changed-owner");
  g_assert_false(cwc_oauth_authorization_exchange_sync(changed,NULL,&error));g_assert_nonnull(error);g_clear_error(&error);e_source_authentication_set_user(auth,"request-grant-user");expect_token(source,"request-grant-access");
  g_autoptr(CwcOAuthAuthorization) cancelled=cwc_oauth_authorization_new(registry,source,&error);g_assert_no_error(error);g_autofree gchar *third=bound_response(cancelled,"request-cancelled");g_assert_true(cwc_oauth_authorization_accept(cancelled,third,&error));g_assert_no_error(error);g_autoptr(GCancellable) cancel=g_cancellable_new();g_cancellable_cancel(cancel);g_assert_false(cwc_oauth_authorization_exchange_sync(cancelled,cancel,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_CANCELLED);g_clear_error(&error);expect_token(source,"request-grant-access");cleanup(source);
}
static void redirects(void) {
  g_autoptr(ESource) source=prepare("redirect-user",FALSE,TRUE);g_autoptr(GError) error=NULL;
  g_assert_cmpstr(e_oauth2_service_get_name(service),==,method);
  const guint statuses[]={301,302,303,307,308};
  for(guint i=0;i<G_N_ELEMENTS(statuses);i++) for(guint tls=0;tls<2;tls++) {
    g_autofree gchar *code=g_strdup_printf("redirect-%u-%s",statuses[i],tls ? "https":"http");
    g_assert_false(receive(source,code,NULL,&error));g_assert_nonnull(error);g_clear_error(&error);
    g_assert_false(e_oauth2_service_refresh_and_store_token_sync(service,source,code,ref_source,NULL,NULL,&error));g_assert_nonnull(error);g_clear_error(&error);
    expect_missing(source);
  }
  g_assert_true(receive(source,"redirect-repaired",NULL,&error));g_assert_no_error(error);expect_token(source,"redirect-repaired-access");cleanup(source);
}
static void transport_policy(void) {
  g_autoptr(ESource) source=prepare("transport-user",FALSE,TRUE);g_autoptr(GError) error=NULL;
  g_assert_true(receive(source,"transport",NULL,&error));g_assert_no_error(error);expect_token(source,"transport-access");
  g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,source);g_autofree gchar *original_url=g_strdup(settings->url);
  g_free(settings->url);settings->url=g_strdup("http://127.0.0.1:9/dav/");
  g_assert_false(cwc_source_settings_save(registry,source,settings,NULL,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT);g_assert_cmpstr(error->message,==,g_dgettext(GETTEXT_PACKAGE,"Use an HTTPS CalDAV address for OAuth authorization"));g_clear_error(&error);
  g_autoptr(CwcSourceSettings) unchanged=cwc_source_settings_read(registry,source);g_assert_cmpstr(unchanged->url,==,original_url);expect_token(source,"transport-access");
  ESourceWebdav *webdav=e_source_get_extension(source,E_SOURCE_EXTENSION_WEBDAV_BACKEND);
#if EDS_CHECK_VERSION(3,46,0)
  g_autoptr(GUri) original=e_source_webdav_dup_uri(webdav),unsafe=g_uri_parse(settings->url,G_URI_FLAGS_NONE,NULL);e_source_webdav_set_uri(webdav,unsafe);
#else
  SoupURI *original=e_source_webdav_dup_uri(webdav),*unsafe=soup_uri_new(settings->url);e_source_webdav_set_uri(webdav,unsafe);soup_uri_free(unsafe);
#endif
  g_autoptr(ESource) wrapped=cwc_oauth_source_ref(registry,source,&error);g_assert_null(wrapped);g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT);g_clear_error(&error);
  g_autoptr(EWebDAVSession) session=cwc_dav_session_open(registry,source,NULL,&error);g_assert_null(session);g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT);g_clear_error(&error);
  g_autoptr(ECalClient) calendar=cwc_calendar_connect(source,NULL,&error);g_assert_null(calendar);g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT);g_clear_error(&error);
  g_autofree gchar *token=NULL;gint expires=0;g_assert_false(cwc_oauth_access_token_sync(registry,source,&token,&expires,NULL,&error));g_assert_null(token);g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT);g_clear_error(&error);
  e_source_authentication_set_method(e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION),"OAuth2");
  g_autoptr(ESource) external=cwc_oauth_source_ref(registry,source,&error);g_assert_null(external);g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT);g_clear_error(&error);
  e_source_authentication_set_method(e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION),method);
  e_source_webdav_set_uri(webdav,original);
#if !EDS_CHECK_VERSION(3,46,0)
  soup_uri_free(original);
#endif
  ESourceCollection *collection=e_source_get_extension(source,E_SOURCE_EXTENSION_COLLECTION);g_autofree gchar *collection_url=e_source_collection_dup_calendar_url(collection);
  e_source_collection_set_calendar_url(collection,"http://127.0.0.1:9/dav/");
  g_assert_false(cwc_oauth_access_token_sync(registry,source,&token,&expires,NULL,&error));g_assert_null(token);g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT);g_clear_error(&error);
  e_source_collection_set_calendar_url(collection,collection_url);expect_token(source,"transport-access");
  for(insecure_endpoint=1;insecure_endpoint<=4;insecure_endpoint++) {
    g_assert_false(cwc_oauth_access_token_sync(registry,source,&token,&expires,NULL,&error));g_assert_null(token);g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT);g_assert_cmpstr(error->message,==,g_dgettext(GETTEXT_PACKAGE,"The OAuth provider must supply a valid HTTPS token endpoint"));g_clear_error(&error);
  }
  insecure_endpoint=1;
  CwcProxySettings direct={.mode=CWC_PROXY_DIRECT};g_autoptr(ESource) invalid=cwc_oauth_setup_prepare(registry,"Invalid endpoint",g_getenv("CWC_OAUTH_BASE_URL"),"invalid-endpoint-user",method,&direct,NULL,&error);g_assert_null(invalid);g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT);g_clear_error(&error);
  insecure_endpoint=FALSE;expect_token(source,"transport-access");cleanup(source);
}
int main(int argc,char **argv) {
  gboolean child=argc==4 && !strcmp(argv[1],"--inspect");if(!child) g_test_init(&argc,&argv,NULL);
  if(g_getenv("CWC_TEST_LOCALEDIR")) {
    g_assert_nonnull(setlocale(LC_ALL,""));bindtextdomain(GETTEXT_PACKAGE,g_getenv("CWC_TEST_LOCALEDIR"));bind_textdomain_codeset(GETTEXT_PACKAGE,"UTF-8");
    g_assert_cmpstr(g_dgettext(GETTEXT_PACKAGE,"Lock OAuth credentials"),==,"锁定 OAuth 凭据");
    g_assert_cmpstr(g_dgettext(GETTEXT_PACKAGE,"OAuth providers must use distinct callback addresses"),==,"不同 OAuth 提供方必须使用不同的回调地址");
  }
  g_autoptr(GError) error=NULL;registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(EOAuth2Service) original=g_object_new(token_service_get_type(),NULL);service=cwc_oauth_service_ref(original);e_oauth2_services_add(e_source_registry_get_oauth2_services(registry),service);gint status=0;
  if(child) {g_autoptr(ESource) source=e_source_registry_ref_source(registry,argv[2]);g_assert_nonnull(source);if(!strcmp(argv[3],"missing")) expect_missing(source);else expect_token(source,argv[3]);}
  else {g_test_add_func("/oauth-tokens/request-grant",request_grant);g_test_add_func("/oauth-tokens/frozen-grant-identity",frozen_identity);g_test_add_func("/oauth-tokens/background-identity-change",background_identity_change);g_test_add_func("/oauth-tokens/authorization-guards",authorization_guards);g_test_add_func("/oauth-tokens/bound-proxy-route",bound_proxy_route);g_test_add_func("/oauth-tokens/bound-tls-rejection",bound_tls_rejection);g_test_add_func("/oauth-tokens/redirects",redirects);g_test_add_func("/oauth-tokens/transport-policy",transport_policy);g_test_add_func("/oauth-tokens/lifecycle",lifecycle);g_test_add_func("/oauth-tokens/complex-response-fields",complex_response_fields);g_test_add_func("/oauth-tokens/failure-and-reauthorization",failure_and_reauthorization);g_test_add_func("/oauth-tokens/concurrent-refresh",concurrent_refresh);g_test_add_func("/oauth-tokens/proxy-route",proxy_route);g_test_add_func("/oauth-tokens/process-refresh",process_refresh);g_test_add_func("/oauth-tokens/discovery",discovery);g_test_add_func("/oauth-tokens/dav-redirect-boundaries",dav_redirect_boundaries);g_test_add_func("/oauth-tokens/cancelled-wait",cancelled_wait);g_test_add_func("/oauth-tokens/lock-permissions",lock_permissions);status=g_test_run();}
  e_oauth2_services_remove(e_source_registry_get_oauth2_services(registry),service);g_object_unref(service);g_object_unref(registry);return status;
}
