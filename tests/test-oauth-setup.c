/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/oauth-setup.h"
#include <string.h>
typedef struct {GObject parent;} FixtureService;
typedef struct {GObjectClass parent;} FixtureServiceClass;
static gboolean client_available=TRUE,fail_discovery,empty_discovery,change_during_discovery;
static guint discoveries;
static EOAuth2Service *service;
static const gchar *method="FixtureOAuthSetup";
static gboolean can_process(EOAuth2Service *self G_GNUC_UNUSED,ESource *source) {return e_source_has_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION) && !g_strcmp0(e_source_authentication_get_method(e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION)),method);}
static const gchar *name(EOAuth2Service *self G_GNUC_UNUSED) {return method;}
static const gchar *display(EOAuth2Service *self G_GNUC_UNUSED) {return "Fixture authorization";}
static const gchar *client(EOAuth2Service *self G_GNUC_UNUSED,ESource *source G_GNUC_UNUSED) {return client_available ? "fixture-client":"";}
static const gchar *refresh_endpoint(EOAuth2Service *self G_GNUC_UNUSED,ESource *source G_GNUC_UNUSED) {return "https://example.invalid/token";}
static void iface_init(EOAuth2ServiceInterface *iface) {iface->can_process=can_process;iface->get_name=name;iface->get_display_name=display;iface->get_client_id=client;iface->get_refresh_uri=refresh_endpoint;}
G_DEFINE_TYPE_WITH_CODE(FixtureService,fixture_service,G_TYPE_OBJECT,G_IMPLEMENT_INTERFACE(E_TYPE_OAUTH2_SERVICE,iface_init))
static void fixture_service_class_init(FixtureServiceClass *klass G_GNUC_UNUSED) {}
static void fixture_service_init(FixtureService *self G_GNUC_UNUSED) {}
GPtrArray *__wrap_cwc_account_discover_source(ESourceRegistry *registry G_GNUC_UNUSED,ESource *source,const gchar *password,gchar **cert G_GNUC_UNUSED,GTlsCertificateFlags *flags G_GNUC_UNUSED,GCancellable *cancel G_GNUC_UNUSED,GError **error) {
  discoveries++;g_assert_null(password);g_assert_true(can_process(service,source));
  if(fail_discovery) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_CONNECTION_REFUSED,"Fixture discovery failed");return NULL;}
  if(change_during_discovery) {e_source_authentication_set_user(e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION),"changed-user");g_assert_true(e_source_write_sync(source,NULL,error));}
  GPtrArray *found=g_ptr_array_new_with_free_func((GDestroyNotify)e_webdav_discovered_source_free);
  if(!empty_discovery) {EWebDAVDiscoveredSource *calendar=g_slice_new0(EWebDAVDiscoveredSource);calendar->href=g_strdup("https://127.0.0.1:9/dav/calendar/");calendar->display_name=g_strdup("Fixture calendar");calendar->supports=E_WEBDAV_DISCOVER_SUPPORTS_EVENTS;g_ptr_array_add(found,calendar);}
  return found;
}
static ESourceRegistry *registry(void) {g_autoptr(GError) error=NULL;ESourceRegistry *r=cwc_registry_open(NULL,&error);g_assert_no_error(error);return r;}
static void inspect(ESource *source,gboolean pending,gboolean enabled) {
  g_autofree gchar *exe=g_file_read_link("/proc/self/exe",NULL);g_autoptr(GError) error=NULL;
  const gchar *args[]={exe,"--inspect",e_source_get_uid(source),pending ? "1":"0",enabled ? "1":"0",NULL};
  g_autoptr(GSubprocess) child=g_subprocess_newv(args,G_SUBPROCESS_FLAGS_STDOUT_SILENCE|G_SUBPROCESS_FLAGS_STDERR_PIPE,&error);g_assert_no_error(error);
  g_autofree gchar *errors=NULL;g_assert_true(g_subprocess_communicate_utf8(child,NULL,NULL,NULL,&errors,&error));g_assert_no_error(error);if(!g_subprocess_get_successful(child)) g_test_message("Child: %s",errors);g_assert_true(g_subprocess_get_successful(child));
}
static ESource *prepare(ESourceRegistry *r,const gchar *user) {g_autoptr(GError) error=NULL;ESource *source=cwc_oauth_setup_prepare(r,"OAuth setup","https://127.0.0.1:9/dav/",user,method,NULL,NULL,&error);g_assert_no_error(error);g_assert_nonnull(source);return source;}
static void remove_source(ESource *source) {g_autoptr(GError) error=NULL;g_assert_true(e_source_remove_sync(source,NULL,&error));g_assert_no_error(error);}
static void lifecycle(void) {
  g_autoptr(ESourceRegistry) r=registry();g_autoptr(ESource) source=prepare(r,"lifecycle-user");g_assert_false(e_source_get_enabled(source));g_assert_true(cwc_source_authorization_pending_get(source));inspect(source,TRUE,FALSE);
  g_autoptr(GError) error=NULL;g_autoptr(ESource) reused=cwc_oauth_setup_prepare(r,"Renamed setup","https://127.0.0.1:9/dav/","lifecycle-user",method,NULL,NULL,&error);g_assert_no_error(error);g_assert_true(e_source_equal(source,reused));g_assert_cmpstr(e_source_get_display_name(reused),==,"Renamed setup");
  g_autofree gchar *identity=cwc_oauth_setup_identity(r,source);guint before=discoveries;
  fail_discovery=TRUE;g_assert_false(cwc_oauth_setup_finish(r,source,identity,NULL,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_CONNECTION_REFUSED);g_clear_error(&error);fail_discovery=FALSE;inspect(source,TRUE,FALSE);
  empty_discovery=TRUE;g_assert_false(cwc_oauth_setup_finish(r,source,identity,NULL,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND);g_clear_error(&error);empty_discovery=FALSE;
  g_assert_true(cwc_oauth_setup_finish(r,source,identity,NULL,&error));g_assert_no_error(error);g_assert_cmpuint(discoveries,==,before+3);inspect(source,FALSE,TRUE);
  g_assert_true(cwc_oauth_setup_finish(r,source,identity,NULL,&error));g_assert_no_error(error);g_assert_cmpuint(discoveries,==,before+3);
  e_source_set_enabled(source,FALSE);g_assert_true(e_source_write_sync(source,NULL,&error));g_assert_no_error(error);g_assert_true(cwc_oauth_setup_finish(r,source,identity,NULL,&error));g_assert_no_error(error);inspect(source,FALSE,FALSE);
  g_autoptr(ESource) duplicate=cwc_oauth_setup_prepare(r,"Duplicate","https://127.0.0.1:9/dav/","lifecycle-user",method,NULL,NULL,&error);g_assert_null(duplicate);g_assert_error(error,G_IO_ERROR,G_IO_ERROR_EXISTS);g_clear_error(&error);remove_source(source);
}
static void cancellation_and_identity(void) {
  g_autoptr(ESourceRegistry) r=registry();g_autoptr(ESource) source=prepare(r,"identity-user");g_autofree gchar *identity=cwc_oauth_setup_identity(r,source);g_autoptr(GError) error=NULL;guint before=discoveries;
  g_autoptr(GCancellable) cancel=g_cancellable_new();g_cancellable_cancel(cancel);g_assert_false(cwc_oauth_setup_finish(r,source,identity,cancel,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_CANCELLED);g_clear_error(&error);g_assert_cmpuint(discoveries,==,before);inspect(source,TRUE,FALSE);
  g_assert_false(cwc_oauth_setup_finish(r,source,"wrong identity",NULL,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_BUSY);g_clear_error(&error);g_assert_cmpuint(discoveries,==,before);
  change_during_discovery=TRUE;g_assert_false(cwc_oauth_setup_finish(r,source,identity,NULL,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_BUSY);g_clear_error(&error);change_during_discovery=FALSE;inspect(source,TRUE,FALSE);
  g_clear_pointer(&identity,g_free);identity=cwc_oauth_setup_identity(r,source);g_assert_true(cwc_oauth_setup_finish(r,source,identity,NULL,&error));g_assert_no_error(error);inspect(source,FALSE,TRUE);remove_source(source);
}
static void validation(void) {
  g_autoptr(ESourceRegistry) r=registry();g_autoptr(GError) error=NULL;
  const gchar *users[]={"", "fixture", "fixture"};const gchar *urls[]={"https://127.0.0.1:9/","http://127.0.0.1:9/","https://127.0.0.1:9/"};const gchar *methods[]={"FixtureOAuthSetup","FixtureOAuthSetup","missing-provider"};
  for(guint i=0;i<3;i++) {g_autoptr(ESource) source=cwc_oauth_setup_prepare(r,"Invalid",urls[i],users[i],methods[i],NULL,NULL,&error);g_assert_null(source);g_assert_nonnull(error);g_clear_error(&error);}
  client_available=FALSE;g_autoptr(ESource) source=cwc_oauth_setup_prepare(r,"No client","https://127.0.0.1:9/","fixture",method,NULL,NULL,&error);g_assert_null(source);g_assert_error(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED);g_clear_error(&error);client_available=TRUE;
  g_autoptr(GCancellable) cancel=g_cancellable_new();g_cancellable_cancel(cancel);source=cwc_oauth_setup_prepare(r,"Cancelled","https://127.0.0.1:9/","fixture",method,NULL,cancel,&error);g_assert_null(source);g_assert_error(error,G_IO_ERROR,G_IO_ERROR_CANCELLED);g_clear_error(&error);
}
#ifdef CWC_OAUTH_UI
#include "app/accounts.h"
#include "app/authenticate.h"
#include "app/oauth-login.h"
#include "screenshot.h"
#include <locale.h>
#include <libintl.h>
#include <libedataserverui/libedataserverui.h>
static guint prompts,password_deletes,backend_activations,backend_refreshes;
static gboolean cancel_authorization;
void __wrap_e_credentials_prompter_prompt(ECredentialsPrompter *prompter G_GNUC_UNUSED,ESource *source G_GNUC_UNUSED,const gchar *message G_GNUC_UNUSED,ECredentialsPrompterPromptFlags flags G_GNUC_UNUSED,GAsyncReadyCallback callback G_GNUC_UNUSED,gpointer data G_GNUC_UNUSED) {g_error("OAuth authorization reached the password prompt");}
gboolean __wrap_e_credentials_prompter_prompt_finish(ECredentialsPrompter *prompter G_GNUC_UNUSED,GAsyncResult *result G_GNUC_UNUSED,ESource **source G_GNUC_UNUSED,ENamedParameters **credentials G_GNUC_UNUSED,GError **error G_GNUC_UNUSED) {g_assert_not_reached();return FALSE;}
void __wrap_cwc_oauth_login_async(GtkWindow *parent,ESourceRegistry *registry G_GNUC_UNUSED,ESource *source,GCancellable *cancel,GAsyncReadyCallback callback,gpointer data) {
  prompts++;g_assert_true(can_process(service,source));g_assert_true(cwc_source_authorization_pending_get(source));g_assert_false(e_source_get_enabled(source));
  GTask *task=g_task_new(parent,cancel,callback,data);
  if(cancel_authorization) g_task_return_new_error(task,G_IO_ERROR,G_IO_ERROR_CANCELLED,"Fixture authorization cancelled");else g_task_return_boolean(task,TRUE);
  g_object_unref(task);
}
gboolean __wrap_cwc_oauth_login_finish(GAsyncResult *result,GError **error) {return g_task_propagate_boolean(G_TASK(result),error);}
extern gboolean __real_e_source_delete_password_sync(ESource *,GCancellable *,GError **);
gboolean __wrap_e_source_delete_password_sync(ESource *source,GCancellable *cancel,GError **error) {
  if(can_process(service,source)) {password_deletes++;g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_FAILED,"OAuth password deletion reached");return FALSE;}
  return __real_e_source_delete_password_sync(source,cancel,error);
}
gboolean __wrap_e_source_invoke_authenticate_sync(ESource *source,const ENamedParameters *credentials,GCancellable *cancel G_GNUC_UNUSED,GError **error G_GNUC_UNUSED) {
  g_assert_true(can_process(service,source));g_assert_false(cwc_source_authorization_pending_get(source));g_assert_true(e_source_get_enabled(source));
  g_assert_cmpstr(e_named_parameters_get(credentials,E_SOURCE_CREDENTIAL_USERNAME),==,"ui-user");g_assert_null(e_named_parameters_get(credentials,E_SOURCE_CREDENTIAL_PASSWORD));backend_activations++;return TRUE;
}
gboolean __wrap_cwc_dav_sources_refresh(ESourceRegistry *r G_GNUC_UNUSED,ESource *source,GCancellable *cancel G_GNUC_UNUSED,GError **error G_GNUC_UNUSED) {
  g_assert_true(can_process(service,source));backend_refreshes++;return TRUE;
}
static void pump(void) {while(g_main_context_iteration(NULL,FALSE));}
static void wait_ready(GtkWidget *dialog) {
  gint64 end=g_get_monotonic_time()+15*G_USEC_PER_SEC;
  while(!gtk_widget_get_sensitive(dialog) && g_get_monotonic_time()<end) {pump();g_usleep(1000);}
  g_assert_true(gtk_widget_get_sensitive(dialog));
}
static GtkWidget *named(GtkWidget *root,const gchar *name) {
  if(!g_strcmp0(gtk_widget_get_name(root),name)) return root;
  if(GTK_IS_CONTAINER(root)) {GList *children=gtk_container_get_children(GTK_CONTAINER(root));GtkWidget *found=NULL;
    for(GList *it=children;it && !found;it=it->next) found=named(it->data,name);
    g_list_free(children);return found;}
  return NULL;
}
static GtkWidget *widget(GtkWidget *root,const gchar *name) {GtkWidget *w=named(root,name);g_assert_nonnull(w);return w;}
static ESource *select_setup(GtkWidget *dialog,const gchar *uid) {
  GtkListBox *list=GTK_LIST_BOX(widget(dialog,"accounts-list"));GList *rows=gtk_container_get_children(GTK_CONTAINER(list));ESource *selected=NULL;
  for(GList *it=rows;it;it=it->next) {ESource *source=g_object_get_data(G_OBJECT(it->data),"source");
    if(can_process(service,source) && (!uid || !g_strcmp0(e_source_get_uid(source),uid))) {g_assert_null(selected);selected=g_object_ref(source);gtk_list_box_select_row(list,it->data);}}
  g_list_free(rows);g_assert_nonnull(selected);return selected;
}
static void click(GtkWidget *dialog,const gchar *name) {gtk_button_clicked(GTK_BUTTON(widget(dialog,name)));wait_ready(dialog);}
static gboolean confirm(gpointer data G_GNUC_UNUSED) {
  GList *windows=gtk_window_list_toplevels();gboolean found=FALSE;
  for(GList *it=windows;it;it=it->next) if(GTK_IS_MESSAGE_DIALOG(it->data)) {gtk_dialog_response(it->data,GTK_RESPONSE_OK);found=TRUE;}
  g_list_free(windows);return found ? G_SOURCE_REMOVE:G_SOURCE_CONTINUE;
}
static void ui_workflow(void) {
  GtkWidget *dialog=cwc_accounts_open(NULL,NULL,NULL);g_object_ref(dialog);wait_ready(dialog);
  GtkComboBox *combo=GTK_COMBO_BOX(widget(dialog,"accounts-authentication"));g_assert_true(gtk_combo_box_set_active_id(combo,method));
  g_assert_false(gtk_widget_get_sensitive(widget(dialog,"accounts-password")));g_assert_false(gtk_widget_get_sensitive(widget(dialog,"accounts-discover")));
  gtk_entry_set_text(GTK_ENTRY(widget(dialog,"accounts-name")),"UI OAuth account");gtk_entry_set_text(GTK_ENTRY(widget(dialog,"accounts-user")),"ui-user");gtk_entry_set_text(GTK_ENTRY(widget(dialog,"accounts-url")),"https://127.0.0.1:9/dav/");
  cancel_authorization=TRUE;guint before=prompts;click(dialog,"accounts-add");g_assert_cmpuint(prompts,==,before+1);
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(widget(dialog,"accounts-status"))),==,"Fixture authorization cancelled");
  g_autoptr(ESource) source=select_setup(dialog,NULL);g_autofree gchar *uid=g_strdup(e_source_get_uid(source));inspect(source,TRUE,FALSE);
  const gchar *artifacts=g_getenv("CWC_TEST_ARTIFACTS");
  if(artifacts) {
    gint64 frame=g_get_monotonic_time()+250000;while(g_get_monotonic_time()<frame) {pump();g_usleep(1000);}
    gint width,height;gtk_window_get_size(GTK_WINDOW(dialog),&width,&height);
    g_autoptr(GdkPixbuf) image=cwc_test_pixbuf_from_window(gtk_widget_get_window(dialog),0,0,width,height);
    g_autofree gchar *path=g_build_filename(artifacts,g_str_has_prefix(setlocale(LC_MESSAGES,NULL),"zh") ? "oauth-accounts-zh.png":"oauth-accounts.png",NULL);
    g_autoptr(GError) error=NULL;g_assert_true(gdk_pixbuf_save(image,path,"png",&error,NULL));g_assert_no_error(error);
  }
  click(dialog,"accounts-toggle");inspect(source,TRUE,FALSE);
  g_autoptr(ESourceRegistry) bound=registry();g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(bound,source);settings->enabled=TRUE;
  g_autoptr(GError) settings_error=NULL;g_assert_false(cwc_source_settings_save(bound,source,settings,NULL,&settings_error));g_assert_error(settings_error,G_IO_ERROR,G_IO_ERROR_PENDING);inspect(source,TRUE,FALSE);
  cancel_authorization=FALSE;fail_discovery=TRUE;click(dialog,"accounts-sign-in");g_assert_cmpuint(prompts,==,before+2);inspect(source,TRUE,FALSE);
  g_autoptr(ESource) retry=select_setup(dialog,uid);fail_discovery=FALSE;click(dialog,"accounts-sign-in");g_assert_cmpuint(prompts,==,before+3);inspect(source,FALSE,TRUE);g_assert_cmpuint(backend_activations,==,1);g_assert_cmpuint(backend_refreshes,==,1);
  g_autoptr(ESource) completed=select_setup(dialog,uid);
  g_timeout_add(10,confirm,NULL);click(dialog,"accounts-remove");g_assert_cmpuint(password_deletes,==,0);
  g_autoptr(ESourceRegistry) fresh=registry();g_autoptr(ESource) removed=e_source_registry_ref_source(fresh,uid);g_assert_null(removed);
  g_assert_true(gtk_combo_box_set_active_id(combo,"password"));g_assert_true(gtk_widget_get_sensitive(widget(dialog,"accounts-password")));g_assert_true(gtk_widget_get_sensitive(widget(dialog,"accounts-discover")));
  gtk_widget_destroy(dialog);g_object_unref(dialog);pump();
}
static gboolean authorization_done;
static GError *authorization_error;
static void authorization_finished(GObject *object G_GNUC_UNUSED,GAsyncResult *result,gpointer data G_GNUC_UNUSED) {
  g_assert_false(cwc_authorize_finish(result,&authorization_error));authorization_done=TRUE;
}
static void reconnect_rejected(GObject *object G_GNUC_UNUSED,GAsyncResult *result,gpointer data G_GNUC_UNUSED) {
  g_assert_false(cwc_authenticate_finish(result,&authorization_error));g_assert_error(authorization_error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT);authorization_done=TRUE;
}
static void await_authorization(void) {
  gint64 end=g_get_monotonic_time()+10*G_USEC_PER_SEC;
  while(!authorization_done && g_get_monotonic_time()<end) {pump();g_usleep(1000);}
  g_assert_true(authorization_done);g_assert_nonnull(authorization_error);g_clear_error(&authorization_error);authorization_done=FALSE;
}
static void authorization_guards(void) {
  g_autoptr(ESourceRegistry) r=registry();g_autoptr(ESource) source=prepare(r,"guard-user");GtkWidget *parent=gtk_window_new(GTK_WINDOW_TOPLEVEL);g_object_ref_sink(parent);
  guint before=prompts;ESourceAuthentication *auth=e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION);
  e_source_authentication_set_method(auth,"MissingOAuthProvider");g_assert_true(e_source_write_sync(source,NULL,NULL));
  cwc_authorize_async(GTK_WINDOW(parent),e_source_get_uid(source),NULL,authorization_finished,NULL);await_authorization();g_assert_cmpuint(prompts,==,before);
  e_source_authentication_set_method(auth,method);ESourceCollection *col=e_source_get_extension(source,E_SOURCE_EXTENSION_COLLECTION);e_source_collection_set_calendar_url(col,"http://127.0.0.1:9/dav/");g_assert_true(e_source_write_sync(source,NULL,NULL));
  cwc_authorize_async(GTK_WINDOW(parent),e_source_get_uid(source),NULL,authorization_finished,NULL);await_authorization();g_assert_cmpuint(prompts,==,before);
  cwc_authenticate_async(GTK_WINDOW(parent),e_source_get_uid(source),NULL,reconnect_rejected,NULL);await_authorization();g_assert_cmpuint(prompts,==,before);
  e_source_collection_set_calendar_url(col,"https://127.0.0.1:9/dav/");g_assert_true(e_source_write_sync(source,NULL,NULL));
  client_available=FALSE;cwc_authorize_async(GTK_WINDOW(parent),e_source_get_uid(source),NULL,authorization_finished,NULL);await_authorization();g_assert_cmpuint(prompts,==,before);client_available=TRUE;
  g_autoptr(GCancellable) cancel=g_cancellable_new();g_cancellable_cancel(cancel);cwc_authorize_async(GTK_WINDOW(parent),e_source_get_uid(source),cancel,authorization_finished,NULL);await_authorization();g_assert_cmpuint(prompts,==,before);
  cwc_authorize_async(GTK_WINDOW(parent),e_source_get_uid(source),NULL,authorization_finished,NULL);gtk_widget_destroy(parent);await_authorization();g_assert_cmpuint(prompts,==,before);inspect(source,TRUE,FALSE);g_object_unref(parent);remove_source(source);
}

#endif
int main(int argc,char **argv) {
  if(argc==5 && !strcmp(argv[1],"--inspect")) {g_autoptr(ESourceRegistry) r=registry();g_autoptr(ESource) source=e_source_registry_ref_source(r,argv[2]);g_assert_nonnull(source);g_assert_cmpint(cwc_source_authorization_pending_get(source),==,atoi(argv[3]));g_assert_cmpint(e_source_get_enabled(source),==,atoi(argv[4]));return 0;}
#ifdef CWC_OAUTH_UI
  setlocale(LC_ALL,"");bindtextdomain(GETTEXT_PACKAGE,g_getenv("CWC_TEST_LOCALEDIR") ?: LOCALEDIR);bind_textdomain_codeset(GETTEXT_PACKAGE,"UTF-8");textdomain(GETTEXT_PACKAGE);
  gtk_test_init(&argc,&argv,NULL);
  if(g_getenv("CWC_TEST_LOCALEDIR")) {
    g_assert_nonnull(setlocale(LC_ALL,""));
    g_assert_cmpstr(g_dgettext(GETTEXT_PACKAGE,"Authorization pending"),==,"等待授权");
    g_assert_cmpstr(g_dgettext(GETTEXT_PACKAGE,"Authorize and add account"),==,"授权并添加账号");
    g_assert_cmpstr(g_dgettext(GETTEXT_PACKAGE,"Sign in to finish setting up this account"),==,"请登录以完成账号设置");
  }
#else
  g_test_init(&argc,&argv,NULL);
#endif
  g_autoptr(ESourceRegistry) r=registry();service=g_object_new(fixture_service_get_type(),NULL);e_oauth2_services_add(e_source_registry_get_oauth2_services(r),service);
  g_test_add_func("/oauth-setup/lifecycle",lifecycle);g_test_add_func("/oauth-setup/cancellation-and-identity",cancellation_and_identity);g_test_add_func("/oauth-setup/validation",validation);
#ifdef CWC_OAUTH_UI
  g_test_add_func("/oauth-setup/ui-workflow",ui_workflow);g_test_add_func("/oauth-setup/authorization-guards",authorization_guards);
#endif
  gint status=g_test_run();e_oauth2_services_remove(e_source_registry_get_oauth2_services(r),service);g_object_unref(service);return status;
}
