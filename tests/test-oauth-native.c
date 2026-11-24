/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/authenticate.h"
#include "app/oauth-response.h"
#include "backends/oauth-setup.h"
#include "backends/oauth-source.h"
#include "screenshot.h"

#include <locale.h>
#include <libintl.h>
#include <string.h>
#include <libsoup/soup.h>
typedef struct {GObject parent;} NativeService;
typedef struct {GObjectClass parent;} NativeServiceClass;
static const gchar *method="CwcPrivateNativeAuthorization";
static ESourceRegistry *registry;
static EOAuth2Service *service;
static guint browser_serial;
static gboolean can_process(EOAuth2Service *self G_GNUC_UNUSED,ESource *source) {return e_source_has_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION) && !g_strcmp0(e_source_authentication_get_method(e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION)),method);}
static const gchar *name(EOAuth2Service *self G_GNUC_UNUSED) {return method;}
static const gchar *display(EOAuth2Service *self G_GNUC_UNUSED) {return "Private calendar authorization";}
static const gchar *client(EOAuth2Service *self G_GNUC_UNUSED,ESource *source G_GNUC_UNUSED) {return "cwc-fixture-client";}
static const gchar *secret(EOAuth2Service *self G_GNUC_UNUSED,ESource *source G_GNUC_UNUSED) {return "cwc-fixture-secret";}
static const gchar *redirect(EOAuth2Service *self G_GNUC_UNUSED,ESource *source) {const gchar *user=e_source_authentication_get_user(e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION));return g_getenv(!g_strcmp0(user,"https-user") ? "CWC_OAUTH_HTTPS_REDIRECT":"CWC_OAUTH_NATIVE_REDIRECT");}
static const gchar *authentication(EOAuth2Service *self G_GNUC_UNUSED,ESource *source G_GNUC_UNUSED) {return g_getenv("CWC_OAUTH_NATIVE_AUTH");}
static const gchar *token_endpoint(EOAuth2Service *self G_GNUC_UNUSED,ESource *source G_GNUC_UNUSED) {return g_getenv("CWC_OAUTH_TOKEN_URL");}
static gboolean extract_code(EOAuth2Service *self G_GNUC_UNUSED,ESource *source G_GNUC_UNUSED,const gchar *title G_GNUC_UNUSED,const gchar *uri,const gchar *content G_GNUC_UNUSED,gchar **code) {
  *code=NULL;
  const gchar *query=uri ? strchr(uri,'?'):NULL;
  if(!query || !g_str_has_prefix(uri,g_getenv("CWC_OAUTH_NATIVE_REDIRECT"))) return FALSE;
  g_autofree gchar *form=g_strndup(query+1,strcspn(query+1,"#"));g_autoptr(GHashTable) fields=soup_form_decode(form);
  if(!fields) return FALSE;
  const gchar *value=g_hash_table_lookup(fields,"code"),*error=g_hash_table_lookup(fields,"error");
  if(value && *value) *code=g_strdup(value);
  return *code!=NULL || error!=NULL;
}
static void iface_init(EOAuth2ServiceInterface *iface) {iface->can_process=can_process;iface->get_name=name;iface->get_display_name=display;iface->get_client_id=client;iface->get_client_secret=secret;iface->get_authentication_uri=authentication;iface->get_refresh_uri=token_endpoint;iface->get_redirect_uri=redirect;iface->extract_authorization_code=extract_code;}
G_DEFINE_TYPE_WITH_CODE(NativeService,native_service,G_TYPE_OBJECT,G_IMPLEMENT_INTERFACE(E_TYPE_OAUTH2_SERVICE,iface_init))
static void native_service_class_init(NativeServiceClass *klass G_GNUC_UNUSED) {}
static void native_service_init(NativeService *self G_GNUC_UNUSED) {}
static void pump(void) {while(g_main_context_iteration(NULL,FALSE));}
static void settle(void) {gint64 end=g_get_monotonic_time()+250000;while(g_get_monotonic_time()<end) {pump();g_usleep(1000);}}
static ESource *prepare(const gchar *user) {
  CwcProxySettings proxy={.mode=CWC_PROXY_DIRECT};g_autoptr(GError) error=NULL;g_autofree gchar *url=g_strconcat(g_getenv("CWC_OAUTH_BASE_URL"),"dav/",NULL);
  ESource *source=cwc_oauth_setup_prepare(registry,"Native authorization fixture",url,user,method,&proxy,NULL,&error);g_assert_no_error(error);g_assert_nonnull(source);
  g_autoptr(GTlsCertificate) certificate=g_tls_certificate_new_from_file(g_getenv("CWC_OAUTH_CERTIFICATE"),&error);g_assert_no_error(error);
  e_source_webdav_update_ssl_trust(e_source_get_extension(source,E_SOURCE_EXTENSION_WEBDAV_BACKEND),"127.0.0.1",certificate,E_TRUST_PROMPT_RESPONSE_ACCEPT);
  g_assert_true(e_source_write_sync(source,NULL,&error));g_assert_no_error(error);return source;
}
static void expect_token(ESource *source,const gchar *expected) {
  g_autoptr(GError) error=NULL;g_autofree gchar *token=NULL;gint expires=0;gboolean ok=cwc_oauth_access_token_sync(registry,source,&token,&expires,NULL,&error);
  if(expected) {g_assert_no_error(error);g_assert_true(ok);g_assert_cmpstr(token,==,expected);g_assert_cmpint(expires,>,60);} else {g_assert_false(ok);g_assert_nonnull(error);g_assert_null(token);}
}
static void cleanup(ESource *source) {g_autoptr(GError) error=NULL;g_assert_true(e_oauth2_service_delete_token_sync(service,source,NULL,&error));g_assert_no_error(error);g_assert_true(e_source_remove_sync(source,NULL,&error));g_assert_no_error(error);}
static GtkWidget *named(GtkWidget *root,const gchar *name) {
  if(!g_strcmp0(gtk_widget_get_name(root),name)) return root;
  if(GTK_IS_CONTAINER(root)) {GList *children=gtk_container_get_children(GTK_CONTAINER(root));GtkWidget *found=NULL;for(GList *it=children;it && !found;it=it->next) found=named(it->data,name);g_list_free(children);return found;}
  return NULL;
}
gboolean __wrap_gtk_show_uri_on_window(GtkWindow *window,const gchar *uri,guint32 timestamp G_GNUC_UNUSED,GError **error) {
  g_autofree gchar *name=g_strdup_printf("request-%u.uri",++browser_serial),*path=g_build_filename(g_getenv("CWC_OAUTH_BROWSER_REQUESTS"),name,NULL);
  if(!g_file_set_contents(path,uri,-1,error)) return FALSE;
  g_object_set_data_full(G_OBJECT(window),"fixture-browser-response",g_strconcat(path,".response",NULL),g_free);return TRUE;
}
typedef enum {SUCCEED,CANCEL,DESTROY_PARENT,WRONG_STATE,WRONG_CALLBACK,BARE_CODE,FOREIGN_FIRST} Interaction;
typedef struct {GtkWidget *parent,*dialog;GCancellable *cancel;const gchar *user;Interaction interaction;gboolean done,ok,saw_dialog,saw_browser,acted,captured,timed_out,foreign_sent,foreign_done;gint64 deadline,ready_at;GError *error;} Attempt;
static void finished(GObject *object G_GNUC_UNUSED,GAsyncResult *result,gpointer data) {
  Attempt *attempt=data;attempt->ok=cwc_authorize_finish(result,&attempt->error);
  if(attempt->ok) {
    GtkWidget *follow_up=gtk_dialog_new_with_buttons("Authorization follow-up",GTK_WINDOW(attempt->parent),GTK_DIALOG_DESTROY_WITH_PARENT,"Close",GTK_RESPONSE_CLOSE,NULL);
    gtk_widget_show(follow_up);g_assert_true(gtk_window_get_destroy_with_parent(GTK_WINDOW(follow_up)));gtk_widget_destroy(follow_up);
  }
  attempt->done=TRUE;
}
static void foreign_replied(GObject *object,GAsyncResult *result,gpointer data) {
  Attempt *attempt=data;g_autoptr(GError) error=NULL;g_autoptr(GVariant) reply=g_dbus_connection_call_finish(G_DBUS_CONNECTION(object),result,&error);g_assert_null(reply);g_assert_error(error,G_DBUS_ERROR,G_DBUS_ERROR_INVALID_ARGS);g_assert_false(attempt->done);attempt->foreign_done=TRUE;
}
static gboolean observe(gpointer data) {
  Attempt *attempt=data;
  if(!attempt->done && g_get_monotonic_time()>=attempt->deadline) {attempt->timed_out=TRUE;g_cancellable_cancel(attempt->cancel);}
  GList *windows=gtk_window_list_toplevels();
  for(GList *it=windows;it;it=it->next) {
    GtkWidget *dialog=it->data;if(!GTK_IS_DIALOG(dialog) || !gtk_widget_get_visible(dialog) || gtk_window_get_transient_for(GTK_WINDOW(dialog))!=GTK_WINDOW(attempt->parent)) continue;
    attempt->saw_dialog=TRUE;if(!attempt->dialog) attempt->dialog=g_object_ref(dialog);GtkWidget *entry=named(dialog,"oauth-callback-address");if(!entry) continue;
    const gchar *response_path=g_object_get_data(G_OBJECT(dialog),"fixture-browser-response");if(!response_path) continue;attempt->saw_browser=TRUE;
    g_autofree gchar *marker=g_build_filename(g_getenv("CWC_OAUTH_NATIVE_MARKERS"),attempt->user,NULL);
    if(!g_file_test(marker,G_FILE_TEST_EXISTS)) continue;
    if((attempt->interaction==CANCEL || attempt->interaction==DESTROY_PARENT) && !attempt->acted) {
      attempt->acted=TRUE;if(attempt->interaction==CANCEL) g_cancellable_cancel(attempt->cancel);else gtk_widget_destroy(attempt->parent);break;
    }
    if(!attempt->ready_at) attempt->ready_at=g_get_monotonic_time();
    if(g_get_monotonic_time()-attempt->ready_at<200000 || attempt->acted) continue;
    const gchar *artifacts=g_getenv("CWC_TEST_ARTIFACTS");
    if(artifacts && !attempt->captured && !strcmp(attempt->user,"native-user")) {
      gint width,height;gtk_window_get_size(GTK_WINDOW(dialog),&width,&height);g_autoptr(GdkPixbuf) picture=gdk_pixbuf_get_from_window(gtk_widget_get_window(dialog),0,0,width,height);g_assert_nonnull(picture);g_autofree gchar *path=g_build_filename(artifacts,g_getenv("CWC_TEST_LOCALEDIR") ? "oauth-native-zh.png":"oauth-native.png",NULL);g_autoptr(GError) error=NULL;g_assert_true(gdk_pixbuf_save(picture,path,"png",&error,NULL));g_assert_no_error(error);attempt->captured=TRUE;
    }
    g_autofree gchar *uri=NULL;if(!g_file_get_contents(response_path,&uri,NULL,NULL)) continue;
    g_autoptr(GUri) parsed=g_uri_parse(uri,G_URI_FLAGS_ENCODED,NULL);g_assert_nonnull(parsed);g_autoptr(GHashTable) fields=g_uri_parse_params(g_uri_get_query(parsed),-1,"&",G_URI_PARAMS_WWW_FORM,NULL);g_assert_nonnull(fields);
    if(attempt->interaction==FOREIGN_FIRST && !attempt->foreign_done) {
      if(!attempt->foreign_sent) {
        attempt->foreign_sent=TRUE;g_autofree gchar *foreign=g_strdup_printf("%s?state=unrelated-request&code=synthetic",g_getenv("CWC_OAUTH_NATIVE_REDIRECT"));g_autoptr(GError) error=NULL;g_autoptr(GDBusConnection) bus=g_bus_get_sync(G_BUS_TYPE_SESSION,NULL,&error);g_assert_no_error(error);g_dbus_connection_call(bus,"org.gnome.evolution.dataserver.OAuth2Response0","/org/gnome/evolution/dataserver/OAuth2Response","org.gnome.evolution.dataserver.OAuth2Response","ResponseURI",g_variant_new("(s)",foreign),G_VARIANT_TYPE_UNIT,G_DBUS_CALL_FLAGS_NO_AUTO_START,5000,NULL,foreign_replied,attempt);
      }
      continue;
    }
    if(attempt->interaction==WRONG_STATE || attempt->interaction==WRONG_CALLBACK || attempt->interaction==BARE_CODE) {
      const gchar *code=g_hash_table_lookup(fields,"code"),*state=g_hash_table_lookup(fields,"state");g_assert_nonnull(code);g_assert_nonnull(state);gchar *altered=attempt->interaction==BARE_CODE ? g_strdup(code):g_strdup_printf("%s%s?code=%s&state=%s",g_getenv("CWC_OAUTH_NATIVE_REDIRECT"),attempt->interaction==WRONG_CALLBACK ? "/extra":"",code,attempt->interaction==WRONG_STATE ? "wrong-state":state);g_free(uri);uri=altered;
    }
    if(!strcmp(attempt->user,"native-user") && g_getenv("CWC_OAUTH_RESPONSE_PROGRAM")) {
      g_autoptr(GError) error=NULL;g_assert_true(g_app_info_launch_default_for_uri(uri,NULL,&error));g_assert_no_error(error);
    } else {
      GtkWidget *manual=named(dialog,"oauth-manual-completion");g_assert_true(GTK_IS_EXPANDER(manual));gtk_expander_set_expanded(GTK_EXPANDER(manual),TRUE);gtk_entry_set_text(GTK_ENTRY(entry),uri);gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_OK);
    }
    attempt->acted=TRUE;
  }
  g_list_free(windows);return G_SOURCE_CONTINUE;
}
static void authorize(ESource *source,const gchar *user,Interaction interaction,gboolean success) {
  GtkWidget *parent=gtk_window_new(GTK_WINDOW_TOPLEVEL);g_object_ref_sink(parent);gtk_widget_show(parent);g_autoptr(GCancellable) cancel=g_cancellable_new();
  Attempt attempt={.parent=parent,.cancel=cancel,.user=user,.interaction=interaction,.deadline=g_get_monotonic_time()+30*G_USEC_PER_SEC};guint observer=g_timeout_add(10,observe,&attempt);
  cwc_authorize_async(GTK_WINDOW(parent),e_source_get_uid(source),cancel,finished,&attempt);gint64 deadline=g_get_monotonic_time()+30*G_USEC_PER_SEC;
  while(!attempt.done && g_get_monotonic_time()<deadline) {pump();g_usleep(1000);}
  g_source_remove(observer);g_assert_true(attempt.done);g_assert_false(attempt.timed_out);g_assert_true(attempt.saw_dialog);g_assert_true(attempt.saw_browser);
  if(success) {g_assert_no_error(attempt.error);g_assert_true(attempt.ok);} else {g_assert_false(attempt.ok);gint expected=interaction==WRONG_STATE || interaction==WRONG_CALLBACK || interaction==BARE_CODE ? G_IO_ERROR_INVALID_DATA:G_IO_ERROR_CANCELLED;g_assert_error(attempt.error,G_IO_ERROR,expected);}
  g_clear_error(&attempt.error);gtk_widget_destroy(parent);settle();g_assert_nonnull(attempt.dialog);g_assert_false(gtk_widget_get_visible(attempt.dialog));g_object_unref(attempt.dialog);
  GList *windows=gtk_window_list_toplevels();for(GList *it=windows;it;it=it->next) g_assert_false(GTK_IS_DIALOG(it->data) && gtk_widget_get_visible(it->data) && gtk_window_get_transient_for(it->data)==GTK_WINDOW(parent));g_list_free(windows);g_object_unref(parent);
  g_assert_true(cwc_source_authorization_pending_get(source));g_assert_false(e_source_get_enabled(source));
}
static void native_authorization(void) {
  g_autoptr(ESource) source=prepare("native-user");expect_token(source,NULL);authorize(source,"native-user",SUCCEED,TRUE);expect_token(source,"native-grant-access");
  g_autoptr(GError) error=NULL;g_autoptr(GPtrArray) found=cwc_account_discover_source(registry,source,NULL,NULL,NULL,NULL,&error);g_assert_no_error(error);g_assert_nonnull(found);g_assert_cmpuint(found->len,==,1);cleanup(source);
}
static void denied_and_retry(void) {g_autoptr(ESource) source=prepare("denied-user");authorize(source,"denied-user",SUCCEED,FALSE);expect_token(source,NULL);authorize(source,"denied-user",SUCCEED,TRUE);expect_token(source,"native-retry-access");cleanup(source);}
static void cancelled(void) {g_autoptr(ESource) source=prepare("cancel-user");authorize(source,"cancel-user",CANCEL,FALSE);expect_token(source,NULL);cleanup(source);}
static void parent_destroyed(void) {g_autoptr(ESource) source=prepare("destroy-user");authorize(source,"destroy-user",DESTROY_PARENT,FALSE);expect_token(source,NULL);cleanup(source);}
static void wrong_state(void) {g_autoptr(ESource) source=prepare("wrong-state-user");authorize(source,"wrong-state-user",WRONG_STATE,FALSE);expect_token(source,NULL);cleanup(source);}
static void wrong_callback(void) {g_autoptr(ESource) source=prepare("wrong-callback-user");authorize(source,"wrong-callback-user",WRONG_CALLBACK,FALSE);expect_token(source,NULL);cleanup(source);}
static void bare_code(void) {g_autoptr(ESource) source=prepare("bare-code-user");authorize(source,"bare-code-user",BARE_CODE,FALSE);expect_token(source,NULL);cleanup(source);}
static void foreign_callback(void) {g_autoptr(ESource) source=prepare("foreign-first-user");authorize(source,"foreign-first-user",FOREIGN_FIRST,TRUE);expect_token(source,"native-foreign-first-access");cleanup(source);}
static void https_callback(void) {g_autoptr(ESource) source=prepare("https-user");authorize(source,"https-user",SUCCEED,TRUE);expect_token(source,"native-https-access");cleanup(source);}
int main(int argc,char **argv) {
  gtk_test_init(&argc,&argv,NULL);g_test_message("GTK test program identity: %s",g_get_prgname());g_set_prgname("cwc-oauth-native-test");if(g_getenv("CWC_TEST_LOCALEDIR")) {g_assert_nonnull(setlocale(LC_ALL,""));bindtextdomain(GETTEXT_PACKAGE,g_getenv("CWC_TEST_LOCALEDIR"));bind_textdomain_codeset(GETTEXT_PACKAGE,"UTF-8");}
  if(g_strcmp0(g_getenv("CWC_TEST_ISOLATED"),"1")) return 77;
  g_autoptr(GError) handler_error=NULL;g_autofree gchar *program=g_shell_quote(g_getenv("CWC_OAUTH_RESPONSE_PROGRAM")),*command=g_strconcat(program," --oauth-response",NULL);g_autoptr(GAppInfo) handler=g_app_info_create_from_commandline(command,"Private response fixture",G_APP_INFO_CREATE_SUPPORTS_URIS,&handler_error);g_assert_no_error(handler_error);g_assert_nonnull(handler);g_assert_true(g_app_info_set_as_default_for_type(handler,"x-scheme-handler/com.example.cwc.oauthfixture",&handler_error));g_assert_no_error(handler_error);
  g_autoptr(GError) error=NULL;registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);service=g_object_new(native_service_get_type(),NULL);e_oauth2_services_add(e_source_registry_get_oauth2_services(registry),service);
  g_test_add_func("/oauth-native/authorization",native_authorization);g_test_add_func("/oauth-native/denied-and-retry",denied_and_retry);g_test_add_func("/oauth-native/cancelled",cancelled);g_test_add_func("/oauth-native/parent-destroyed",parent_destroyed);g_test_add_func("/oauth-native/wrong-state",wrong_state);g_test_add_func("/oauth-native/wrong-callback",wrong_callback);g_test_add_func("/oauth-native/bare-code",bare_code);g_test_add_func("/oauth-native/unrelated-ipc-response",foreign_callback);g_test_add_func("/oauth-native/https-manual-response",https_callback);gint status=g_test_run();
  e_oauth2_services_remove(e_source_registry_get_oauth2_services(registry),service);g_object_unref(service);g_object_unref(registry);return status;
}
