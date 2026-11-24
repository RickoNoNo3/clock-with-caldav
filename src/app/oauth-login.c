/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/oauth-login.h"
#include "app/oauth-response.h"
#include "backends/oauth-authorization.h"
#include <glib/gi18n-lib.h>
#include <string.h>
#define RESPONSE_NAME "org.gnome.evolution.dataserver.OAuth2Response0"
#define RESPONSE_PATH "/org/gnome/evolution/dataserver/OAuth2Response"
typedef struct {
  CwcOAuthAuthorization *authorization;
  GtkWidget *dialog,*entry,*status,*open,*manual;
  gchar *state;
  gulong cancelled;
  guint expiry,open_idle;
  gboolean working,done;
} OAuthLogin;
static struct {GList *tasks;guint owner,registration;GDBusConnection *connection;GDBusNodeInfo *interface;} bridge;
static void finish(GTask *,GError *);
static void exchange(GTask *,const gchar *);
static GHashTable *uri_fields(const gchar *uri) {
  g_autoptr(GUri) parsed=uri ? g_uri_parse(uri,G_URI_FLAGS_ENCODED,NULL):NULL;
  const gchar *query=parsed ? g_uri_get_query(parsed):NULL;
  return query ? g_uri_parse_params(query,-1,"&",G_URI_PARAMS_WWW_FORM,NULL):NULL;
}
static void response_uri(GDBusConnection *connection G_GNUC_UNUSED,const gchar *sender G_GNUC_UNUSED,const gchar *path G_GNUC_UNUSED,const gchar *interface G_GNUC_UNUSED,const gchar *method G_GNUC_UNUSED,GVariant *parameters,GDBusMethodInvocation *invocation,gpointer data G_GNUC_UNUSED) {
  const gchar *uri=NULL;g_variant_get(parameters,"(&s)",&uri);g_autoptr(GHashTable) fields=uri_fields(uri);const gchar *state=fields ? g_hash_table_lookup(fields,"state"):NULL;
  for(GList *it=bridge.tasks;it;it=it->next) {
    GTask *task=it->data;OAuthLogin *login=g_task_get_task_data(task);
    if(login->done || login->working || !state || g_strcmp0(state,login->state) || !cwc_oauth_authorization_is_callback(login->authorization,uri)) continue;
    g_autoptr(GTask) held=g_object_ref(task);
    g_dbus_method_invocation_return_value(invocation,NULL);exchange(task,uri);return;
  }
  /* An unrelated application's response leaves every pending request intact. */
  g_dbus_method_invocation_return_error_literal(invocation,G_DBUS_ERROR,G_DBUS_ERROR_INVALID_ARGS,"No matching OAuth authorization request");
}
static const GDBusInterfaceVTable response_vtable={.method_call=response_uri};
static void bus_acquired(GDBusConnection *connection,const gchar *name G_GNUC_UNUSED,gpointer data G_GNUC_UNUSED) {
  if(!bridge.tasks) return;
  if(bridge.connection!=connection && bridge.registration) {g_dbus_connection_unregister_object(bridge.connection,bridge.registration);bridge.registration=0;}
  g_set_object(&bridge.connection,connection);
  if(!bridge.interface) bridge.interface=g_dbus_node_info_new_for_xml("<node><interface name='org.gnome.evolution.dataserver.OAuth2Response'><method name='ResponseURI'><arg name='uri' type='s' direction='in'/></method></interface></node>",NULL);
  if(!bridge.registration) bridge.registration=g_dbus_connection_register_object(connection,RESPONSE_PATH,bridge.interface->interfaces[0],&response_vtable,NULL,NULL,NULL);
}
static void bridge_add(GTask *task) {
  bridge.tasks=g_list_prepend(bridge.tasks,g_object_ref(task));
  if(!bridge.owner) bridge.owner=g_bus_own_name(G_BUS_TYPE_SESSION,RESPONSE_NAME,G_BUS_NAME_OWNER_FLAGS_DO_NOT_QUEUE,bus_acquired,NULL,NULL,NULL,NULL);
}
static void bridge_remove(GTask *task) {
  GList *link=g_list_find(bridge.tasks,task);if(!link) return;
  bridge.tasks=g_list_delete_link(bridge.tasks,link);g_object_unref(task);
  if(bridge.tasks) return;
  if(bridge.owner) {g_bus_unown_name(bridge.owner);bridge.owner=0;}
  if(bridge.registration) {g_dbus_connection_unregister_object(bridge.connection,bridge.registration);bridge.registration=0;}
  g_clear_object(&bridge.connection);g_clear_pointer(&bridge.interface,g_dbus_node_info_unref);
}
static void login_free(gpointer data) {
  OAuthLogin *login=data;
  if(login->dialog) {gtk_widget_destroy(login->dialog);g_object_unref(login->dialog);}
  if(login->authorization) cwc_oauth_authorization_free(login->authorization);
  g_free(login->state);g_free(login);
}
static void finish(GTask *task,GError *error) {
  g_autoptr(GTask) held=g_object_ref(task);OAuthLogin *login=g_task_get_task_data(task);
  if(login->done) {g_clear_error(&error);return;}
  login->done=TRUE;
  if(login->expiry) {g_source_remove(login->expiry);login->expiry=0;}
  if(login->open_idle) {g_source_remove(login->open_idle);login->open_idle=0;}
  if(login->cancelled) {g_cancellable_disconnect(g_task_get_cancellable(task),login->cancelled);login->cancelled=0;}
  bridge_remove(task);gtk_widget_destroy(login->dialog);
  if(error) g_task_return_error(task,error);else g_task_return_boolean(task,TRUE);
}
static void exchanged(GObject *object,GAsyncResult *result,gpointer data G_GNUC_UNUSED) {
  GTask *task=G_TASK(object);OAuthLogin *login=g_task_get_task_data(task);login->working=FALSE;g_autoptr(GError) error=NULL;
  if(g_task_propagate_boolean(G_TASK(result),&error)) finish(task,NULL);else finish(task,g_steal_pointer(&error));
}
static void exchange_worker(GTask *task,gpointer object,gpointer data G_GNUC_UNUSED,GCancellable *cancel) {
  OAuthLogin *login=g_task_get_task_data(G_TASK(object));g_autoptr(GError) error=NULL;
  if(cwc_oauth_authorization_exchange_sync(login->authorization,cancel,&error)) g_task_return_boolean(task,TRUE);else g_task_return_error(task,g_steal_pointer(&error));
}
static void exchange(GTask *task,const gchar *uri) {
  OAuthLogin *login=g_task_get_task_data(task);if(login->done || login->working) return;
  if(g_cancellable_is_cancelled(g_task_get_cancellable(task))) {finish(task,g_error_new_literal(G_IO_ERROR,G_IO_ERROR_CANCELLED,_("OAuth authorization was cancelled")));return;}
  g_autoptr(GError) error=NULL;
  if(!cwc_oauth_authorization_accept(login->authorization,uri,&error)) {finish(task,g_steal_pointer(&error));return;}
  login->working=TRUE;gtk_widget_set_sensitive(login->entry,FALSE);gtk_widget_set_sensitive(login->open,FALSE);gtk_dialog_set_response_sensitive(GTK_DIALOG(login->dialog),GTK_RESPONSE_OK,FALSE);gtk_label_set_text(GTK_LABEL(login->status),_("Completing OAuth authorization…"));
  GTask *worker=g_task_new(task,g_task_get_cancellable(task),exchanged,NULL);g_task_run_in_thread(worker,exchange_worker);g_object_unref(worker);
}
static gboolean cancelled_idle(gpointer data) {
  GTask *task=data;OAuthLogin *login=g_task_get_task_data(task);if(login->done) return G_SOURCE_REMOVE;
  cwc_oauth_authorization_cancel(login->authorization);gtk_widget_hide(login->dialog);
  if(!login->working) finish(task,g_error_new_literal(G_IO_ERROR,G_IO_ERROR_CANCELLED,_("OAuth authorization was cancelled")));
  return G_SOURCE_REMOVE;
}
static void cancelled(GCancellable *cancel G_GNUC_UNUSED,gpointer data) {g_idle_add_full(G_PRIORITY_DEFAULT,cancelled_idle,g_object_ref(data),g_object_unref);}
static void parent_destroyed(GtkWidget *parent G_GNUC_UNUSED,GTask *task) {g_cancellable_cancel(g_task_get_cancellable(task));}
static void dialog_destroyed(GtkWidget *dialog G_GNUC_UNUSED,GTask *task) {OAuthLogin *login=g_task_get_task_data(task);if(!login->done) g_cancellable_cancel(g_task_get_cancellable(task));}
static void responded(GtkDialog *dialog G_GNUC_UNUSED,gint response,GTask *task) {
  OAuthLogin *login=g_task_get_task_data(task);if(login->done) return;
  if(response!=GTK_RESPONSE_OK) {g_cancellable_cancel(g_task_get_cancellable(task));return;}
  g_autofree gchar *uri=g_strdup(gtk_entry_get_text(GTK_ENTRY(login->entry)));g_strstrip(uri);exchange(task,uri);
}
static void entry_changed(GtkEntry *entry,GTask *task) {
  OAuthLogin *login=g_task_get_task_data(task);
  gtk_dialog_set_response_sensitive(GTK_DIALOG(login->dialog),GTK_RESPONSE_OK,!login->done && !login->working && *gtk_entry_get_text(entry));
}
static void open_browser(GtkButton *button G_GNUC_UNUSED,GTask *task) {
  OAuthLogin *login=g_task_get_task_data(task);if(login->done || login->working) return;
  if(g_cancellable_is_cancelled(g_task_get_cancellable(task))) return;
  g_autoptr(GError) error=NULL;
  g_autofree gchar *executable=g_file_read_link("/proc/self/exe",NULL);
  if(!executable || !g_file_test(executable,G_FILE_TEST_IS_EXECUTABLE)) {g_free(executable);executable=g_build_filename(CWC_BINDIR,"clock-with-caldav",NULL);}
  cwc_oauth_response_ensure_scheme("eds-oauth2",executable,NULL);
  g_autoptr(GHashTable) fields=uri_fields(cwc_oauth_authorization_get_uri(login->authorization));
  const gchar *redirect=fields ? g_hash_table_lookup(fields,"redirect_uri"):NULL;g_autofree gchar *scheme=redirect ? g_uri_parse_scheme(redirect):NULL;
  if(scheme && strcmp(scheme,"http") && strcmp(scheme,"https")) cwc_oauth_response_ensure_scheme(scheme,executable,NULL);
  if(!gtk_show_uri_on_window(GTK_WINDOW(login->dialog),cwc_oauth_authorization_get_uri(login->authorization),GDK_CURRENT_TIME,&error)) {gtk_expander_set_expanded(GTK_EXPANDER(login->manual),TRUE);gtk_label_set_text(GTK_LABEL(login->status),_("Could not open the browser. Copy the sign-in link and open it in your browser."));}
  else gtk_label_set_text(GTK_LABEL(login->status),_("Finish signing in through your browser."));
}
static void copy_link(GtkButton *button G_GNUC_UNUSED,GTask *task) {
  OAuthLogin *login=g_task_get_task_data(task);if(login->done || login->working) return;
  gtk_clipboard_set_text(gtk_widget_get_clipboard(login->dialog,GDK_SELECTION_CLIPBOARD),cwc_oauth_authorization_get_uri(login->authorization),-1);
}
static gboolean open_idle(gpointer data) {OAuthLogin *login=g_task_get_task_data(data);login->open_idle=0;open_browser(NULL,data);return G_SOURCE_REMOVE;}
static gboolean expired(gpointer data) {
  GTask *task=data;OAuthLogin *login=g_task_get_task_data(task);login->expiry=0;
  if(!login->working) finish(task,g_error_new_literal(G_IO_ERROR,G_IO_ERROR_TIMED_OUT,_("The OAuth authorization request expired; sign in again")));
  else g_cancellable_cancel(g_task_get_cancellable(task));
  return G_SOURCE_REMOVE;
}
void cwc_oauth_login_async(GtkWindow *parent,ESourceRegistry *registry,ESource *source,GCancellable *cancel,GAsyncReadyCallback callback,gpointer data) {
  g_return_if_fail(GTK_IS_WINDOW(parent));g_autoptr(GCancellable) owned=cancel ? g_object_ref(cancel):g_cancellable_new();GTask *task=g_task_new(parent,owned,callback,data);g_task_set_source_tag(task,cwc_oauth_login_async);
  OAuthLogin *login=g_new0(OAuthLogin,1);g_task_set_task_data(task,login,login_free);
  if(g_task_return_error_if_cancelled(task)) {g_object_unref(task);return;}
  g_autoptr(GError) error=NULL;login->authorization=cwc_oauth_authorization_new(registry,source,&error);
  if(!login->authorization) {g_task_return_error(task,g_steal_pointer(&error));g_object_unref(task);return;}
  if(g_task_return_error_if_cancelled(task)) {g_object_unref(task);return;}
  g_autoptr(GHashTable) fields=uri_fields(cwc_oauth_authorization_get_uri(login->authorization));login->state=g_strdup(g_hash_table_lookup(fields,"state"));
  login->dialog=gtk_dialog_new_with_buttons(_("Authorize calendar account"),parent,GTK_DIALOG_DESTROY_WITH_PARENT,_("Cancel"),GTK_RESPONSE_CANCEL,_("Continue"),GTK_RESPONSE_OK,NULL);g_object_ref_sink(login->dialog);gtk_widget_set_name(login->dialog,"oauth-authorization-dialog");gtk_window_set_default_size(GTK_WINDOW(login->dialog),560,-1);gtk_dialog_set_default_response(GTK_DIALOG(login->dialog),GTK_RESPONSE_OK);
  GtkWidget *box=gtk_dialog_get_content_area(GTK_DIALOG(login->dialog));gtk_container_set_border_width(GTK_CONTAINER(box),16);gtk_box_set_spacing(GTK_BOX(box),12);
  g_autoptr(ESource) owner=cwc_oauth_credentials_ref(registry,source);g_autofree gchar *account=g_strdup_printf("%s\n%s",e_source_get_display_name(source),e_source_authentication_get_user(e_source_get_extension(owner,E_SOURCE_EXTENSION_AUTHENTICATION)) ?: "");
  GtkWidget *account_label=gtk_label_new(account);gtk_label_set_xalign(GTK_LABEL(account_label),0);gtk_label_set_selectable(GTK_LABEL(account_label),TRUE);gtk_label_set_line_wrap(GTK_LABEL(account_label),TRUE);gtk_label_set_max_width_chars(GTK_LABEL(account_label),65);gtk_box_pack_start(GTK_BOX(box),account_label,FALSE,FALSE,0);
  GtkWidget *label=gtk_label_new(_("Sign in using your browser. If authorization does not return automatically, paste the complete callback address shown in the browser."));gtk_label_set_line_wrap(GTK_LABEL(label),TRUE);gtk_label_set_max_width_chars(GTK_LABEL(label),65);gtk_label_set_xalign(GTK_LABEL(label),0);gtk_box_pack_start(GTK_BOX(box),label,FALSE,FALSE,0);
  login->open=gtk_button_new_with_mnemonic(_("_Open browser"));gtk_widget_set_name(login->open,"oauth-open-browser");gtk_style_context_add_class(gtk_widget_get_style_context(login->open),GTK_STYLE_CLASS_SUGGESTED_ACTION);gtk_box_pack_start(GTK_BOX(box),login->open,FALSE,FALSE,0);
  login->manual=gtk_expander_new(_("Complete authorization manually"));gtk_widget_set_name(login->manual,"oauth-manual-completion");gtk_box_pack_start(GTK_BOX(box),login->manual,FALSE,FALSE,0);GtkWidget *manual=gtk_box_new(GTK_ORIENTATION_VERTICAL,8);gtk_container_add(GTK_CONTAINER(login->manual),manual);
  GtkWidget *copy=gtk_button_new_with_mnemonic(_("_Copy sign-in link"));gtk_box_pack_start(GTK_BOX(manual),copy,FALSE,FALSE,0);
  label=gtk_label_new_with_mnemonic(_("_Callback address:"));gtk_label_set_xalign(GTK_LABEL(label),0);gtk_box_pack_start(GTK_BOX(manual),label,FALSE,FALSE,0);login->entry=gtk_entry_new();gtk_widget_set_name(login->entry,"oauth-callback-address");gtk_entry_set_max_length(GTK_ENTRY(login->entry),65535);gtk_entry_set_activates_default(GTK_ENTRY(login->entry),TRUE);gtk_label_set_mnemonic_widget(GTK_LABEL(label),login->entry);gtk_box_pack_start(GTK_BOX(manual),login->entry,FALSE,FALSE,0);
  login->status=gtk_label_new("");gtk_widget_set_name(login->status,"oauth-authorization-status");gtk_label_set_xalign(GTK_LABEL(login->status),0);gtk_label_set_line_wrap(GTK_LABEL(login->status),TRUE);gtk_label_set_max_width_chars(GTK_LABEL(login->status),65);gtk_box_pack_start(GTK_BOX(box),login->status,FALSE,FALSE,0);gtk_dialog_set_response_sensitive(GTK_DIALOG(login->dialog),GTK_RESPONSE_OK,FALSE);
  g_signal_connect_object(login->dialog,"response",G_CALLBACK(responded),task,0);g_signal_connect_object(login->dialog,"destroy",G_CALLBACK(dialog_destroyed),task,0);g_signal_connect_object(parent,"destroy",G_CALLBACK(parent_destroyed),task,0);g_signal_connect_object(login->entry,"changed",G_CALLBACK(entry_changed),task,0);g_signal_connect_object(login->open,"clicked",G_CALLBACK(open_browser),task,0);g_signal_connect_object(copy,"clicked",G_CALLBACK(copy_link),task,0);
  bridge_add(task);login->cancelled=g_cancellable_connect(owned,G_CALLBACK(cancelled),g_object_ref(task),g_object_unref);login->expiry=g_timeout_add_seconds_full(G_PRIORITY_DEFAULT,600,expired,g_object_ref(task),g_object_unref);gtk_widget_show_all(login->dialog);login->open_idle=g_idle_add_full(G_PRIORITY_DEFAULT_IDLE,open_idle,g_object_ref(task),g_object_unref);g_object_unref(task);
}
gboolean cwc_oauth_login_finish(GAsyncResult *result,GError **error) {g_return_val_if_fail(g_async_result_is_tagged(result,cwc_oauth_login_async),FALSE);return g_task_propagate_boolean(G_TASK(result),error);}
