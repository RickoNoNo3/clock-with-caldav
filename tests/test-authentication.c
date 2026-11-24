/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "screenshot.h"
#include "app/accounts.h"
#include "app/authenticate.h"
#include "backends/source-settings.h"
#include "service/authentication.h"
#include "backends/dav-collections.h"
static guint changes;
static const gchar *answer_password;
static gint password_response = GTK_RESPONSE_OK, trust_response = GTK_RESPONSE_ACCEPT;
static gboolean destroy_parent, first_connection_prompt;
static GCancellable *request_cancel;
static gboolean cancel_request;
static GtkWidget *login_parent;
static guint password_prompts, trust_prompts;
static gboolean finished, success;
static GError *failure;
static void changed(gpointer data G_GNUC_UNUSED) { changes++; }
static void pump(void) { while (g_main_context_iteration(NULL, FALSE)); }
static GtkWidget *named(GtkWidget *root, const gchar *name) {
  if (!g_strcmp0(gtk_widget_get_name(root), name)) return root;
  if (GTK_IS_CONTAINER(root)) {
    GList *children = gtk_container_get_children(GTK_CONTAINER(root)); GtkWidget *result = NULL;
    for (GList *it = children; it && !result; it = it->next) result = named(it->data, name);
    g_list_free(children); return result;
  }
  return NULL;
}
static GtkWidget *widget(GtkWidget *root, const gchar *name) { GtkWidget *result = named(root, name); g_assert_nonnull(result); return result; }
static void fill_entries(GtkWidget *root) {
  if (GTK_IS_ENTRY(root)) gtk_entry_set_text(GTK_ENTRY(root), gtk_entry_get_visibility(GTK_ENTRY(root)) ? "test" : answer_password);
  if (GTK_IS_CONTAINER(root)) {
    GList *children = gtk_container_get_children(GTK_CONTAINER(root));
    for (GList *it = children; it; it = it->next) fill_entries(it->data);
    g_list_free(children);
  }
}
static void capture(GtkWidget *dialog, const gchar *name) {
  const gchar *artifacts = g_getenv("CWC_TEST_ARTIFACTS"); if (!artifacts || !gtk_widget_get_mapped(dialog)) return;
  gint width, height; gtk_window_get_size(GTK_WINDOW(dialog), &width, &height);
  g_autoptr(GdkPixbuf) pixbuf = cwc_test_pixbuf_from_window(gtk_widget_get_window(dialog), 0, 0, width, height);
  g_autofree gchar *path = g_build_filename(artifacts, name, NULL); g_autoptr(GError) error = NULL;
  g_assert_nonnull(pixbuf); g_assert_true(gdk_pixbuf_save(pixbuf, path, "png", &error, NULL)); g_assert_no_error(error);
}
static gboolean respond(gpointer data G_GNUC_UNUSED) {
  GList *windows = gtk_window_list_toplevels();
  for (GList *it = windows; it; it = it->next) {
    GtkWidget *dialog = it->data;
    if (!GTK_IS_DIALOG(dialog) || !gtk_widget_get_visible(dialog) || g_object_get_data(G_OBJECT(dialog), "test-replied")) continue;
    GtkWidget *ok = gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog), GTK_RESPONSE_OK);
    GtkWidget *accept = gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);
    GtkWidget *reject = gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog), GTK_RESPONSE_REJECT);
    if ((ok || (accept && reject)) && g_getenv("CWC_TEST_ARTIFACTS")) {
      gint64 *visible_since = g_object_get_data(G_OBJECT(dialog), "test-visible-since");
      if (!visible_since) {
        visible_since = g_new(gint64, 1); *visible_since = g_get_monotonic_time();
        g_object_set_data_full(G_OBJECT(dialog), "test-visible-since", visible_since, g_free);
      }
      if (g_get_monotonic_time() - *visible_since < 200000) continue;
    }
    if (ok) {
      g_object_set_data(G_OBJECT(dialog), "test-replied", GINT_TO_POINTER(TRUE));
      password_prompts++; if (password_prompts == 1) capture(dialog, "authentication-password.png"); fill_entries(dialog);
      if (destroy_parent) { destroy_parent = FALSE; gtk_widget_destroy(login_parent); }
      else if (cancel_request) { cancel_request = FALSE; g_cancellable_cancel(request_cancel); }
      else gtk_dialog_response(GTK_DIALOG(dialog), password_response);
      break;
    }
    if (accept && reject) { g_object_set_data(G_OBJECT(dialog), "test-replied", GINT_TO_POINTER(TRUE)); trust_prompts++; if (trust_prompts == 1) capture(dialog, first_connection_prompt ? (g_getenv("CWC_TEST_PROXY_TLS") ? "account-discovery-proxy-certificate.png":"account-discovery-certificate.png") : (g_getenv("CWC_TEST_PROXY_TLS") ? "authentication-proxy-certificate.png":"authentication-certificate.png")); if(destroy_parent) {destroy_parent=FALSE;gtk_widget_destroy(login_parent);}
      else gtk_dialog_response(GTK_DIALOG(dialog), trust_response);
      break; }
  }
  g_list_free(windows); return G_SOURCE_CONTINUE;
}
static void wait_accounts(GtkWidget *accounts) {
  gint64 until = g_get_monotonic_time() + 20*G_USEC_PER_SEC;
  while (!gtk_widget_get_sensitive(accounts) && g_get_monotonic_time() < until) { pump(); g_usleep(1000); }
  g_assert_true(gtk_widget_get_sensitive(accounts));
}
static void select_source(GtkWidget *accounts, ESource *source) {
  GtkListBox *list = GTK_LIST_BOX(widget(accounts, "accounts-list")); GList *rows = gtk_container_get_children(GTK_CONTAINER(list)); GtkListBoxRow *chosen = NULL;
  for (GList *it = rows; it; it = it->next) if (e_source_equal(source, g_object_get_data(G_OBJECT(it->data), "source"))) chosen = it->data;
  g_list_free(rows); g_assert_nonnull(chosen); gtk_list_box_select_row(list, chosen);
}
static void completed(GObject *object G_GNUC_UNUSED, GAsyncResult *result, gpointer data G_GNUC_UNUSED) {
  success = cwc_authenticate_finish(result, &failure); finished = TRUE;
}
static void run_direct(GtkWidget *parent, const gchar *uid) {
  finished = FALSE; success = FALSE; g_clear_error(&failure); login_parent = parent;
  cwc_authenticate_async(GTK_WINDOW(parent), uid, request_cancel, completed, NULL);
  gint64 until = g_get_monotonic_time() + 20*G_USEC_PER_SEC;
  while (!finished && g_get_monotonic_time() < until) { pump(); g_usleep(1000); }
  g_assert_true(finished);
}
static void recovered_crud(ESource *source) {
  g_autoptr(GError) error = NULL; g_autoptr(ECalClient) client = cwc_calendar_connect(source, NULL, &error); g_assert_no_error(error); g_assert_nonnull(client);
  g_autoptr(GDateTime) start = g_date_time_new_utc(2026, 11, 19, 12, 0, 0), end = g_date_time_add_hours(start, 1);
  g_autoptr(ICalComponent) comp = cwc_event_build("Restored calendar access", start, end, FALSE, &error); g_assert_no_error(error);
  gboolean saved=cwc_calendar_save(client, comp, TRUE, E_CAL_OBJ_MOD_ALL, NULL, &error); g_assert_no_error(error);g_assert_true(saved);
  g_autoptr(GPtrArray) events = cwc_calendar_query(client, g_date_time_to_unix(start), g_date_time_to_unix(end), NULL, &error); g_assert_no_error(error);
  g_assert_cmpuint(events->len, ==, 1);
  CwcEvent *event = events->pdata[0]; g_assert_cmpstr(i_cal_component_get_uid(event->component), ==, i_cal_component_get_uid(comp));
  g_assert_true(cwc_calendar_remove(client, event->component, E_CAL_OBJ_MOD_ALL, NULL, &error)); g_assert_no_error(error);
}
static void password_recovery(void) {
  g_autoptr(GError) error = NULL; g_autoptr(ESourceRegistry) registry = cwc_registry_open(NULL, &error); g_assert_no_error(error);
  g_autoptr(ESource) source = cwc_calendar_create_dav(registry, "Authentication fixture", g_getenv("CWC_TEST_DAV_URL"), "test", "wrong-password", NULL, &error); g_assert_no_error(error);
  g_autoptr(ESource) registered = e_source_registry_ref_source(registry, e_source_get_uid(source)); g_assert_nonnull(registered);
  g_clear_object(&source); source = g_steal_pointer(&registered);
  ESourceAuthentication *auth = e_source_get_extension(source, E_SOURCE_EXTENSION_AUTHENTICATION); e_source_authentication_set_remember_password(auth, TRUE);
  g_assert_true(e_source_write_sync(source, NULL, &error)); g_assert_no_error(error);
  GtkWidget *accounts = cwc_accounts_open(NULL, G_CALLBACK(changed), NULL); g_object_ref(accounts); wait_accounts(accounts); select_source(accounts, source);
  answer_password = "wrong-password"; guint timer = g_timeout_add(20, respond, NULL);
  gtk_button_clicked(GTK_BUTTON(widget(accounts, "accounts-sign-in"))); wait_accounts(accounts);
  g_assert_cmpuint(changes, ==, 0); g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(widget(accounts, "accounts-status"))), !=, "");
  answer_password = g_getenv("CWC_TEST_DAV_PASSWORD");
  gtk_button_clicked(GTK_BUTTON(widget(accounts, "accounts-sign-in"))); wait_accounts(accounts);
  g_assert_cmpuint(changes, ==, 1); g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(widget(accounts, "accounts-status"))), ==, "");
  g_autofree gchar *password = NULL; g_assert_true(e_source_lookup_password_sync(source, NULL, &password, &error)); g_assert_no_error(error); g_assert_cmpstr(password, ==, answer_password);
  recovered_crud(source);
  password_response = GTK_RESPONSE_CANCEL; run_direct(accounts, e_source_get_uid(source));
  g_assert_false(success); g_assert_error(failure, G_IO_ERROR, G_IO_ERROR_CANCELLED); g_clear_error(&failure);
  password_response = GTK_RESPONSE_OK; request_cancel = g_cancellable_new(); cancel_request = TRUE;
  run_direct(accounts, e_source_get_uid(source)); g_assert_false(success); g_assert_error(failure, G_IO_ERROR, G_IO_ERROR_CANCELLED); g_clear_error(&failure);
  g_clear_object(&request_cancel);
  password_response = GTK_RESPONSE_OK; destroy_parent = TRUE;
  run_direct(accounts, e_source_get_uid(source)); g_assert_false(success); g_assert_error(failure, G_IO_ERROR, G_IO_ERROR_CANCELLED); g_clear_error(&failure);
  g_assert_cmpuint(password_prompts, ==, 5); g_object_unref(accounts); g_source_remove(timer);
}
static void certificate_recovery(void) {
  trust_prompts=0;password_prompts=0;
  g_autoptr(GError) error = NULL; g_autoptr(ESourceRegistry) registry = cwc_registry_open(NULL, &error); g_assert_no_error(error);
  g_autoptr(ESource) source = cwc_calendar_create_dav(registry, "TLS fixture", g_getenv("CWC_TEST_PROXY_TLS") ? g_getenv("CWC_TEST_PROXY_ORIGIN") : g_getenv("CWC_TEST_DAV_URL"), "test", g_getenv("CWC_TEST_DAV_PASSWORD"), NULL, &error); g_assert_no_error(error);
  if(g_getenv("CWC_TEST_PROXY_TLS")) {
    g_autoptr(ESource) registered=e_source_registry_ref_source(registry,e_source_get_uid(source));g_assert_nonnull(registered);
    g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,registered);cwc_proxy_settings_clear(&settings->proxy);
    settings->proxy.mode=CWC_PROXY_MANUAL;settings->proxy.https_host=g_strdup("127.0.0.1");settings->proxy.https_port=g_ascii_strtoull(g_getenv("CWC_TEST_PROXY_PORT"),NULL,10);
    g_assert_true(cwc_source_settings_save(registry,registered,settings,NULL,&error));g_assert_no_error(error);g_set_object(&source,registered);
  }
  GtkWidget *window = gtk_window_new(GTK_WINDOW_TOPLEVEL); g_object_ref_sink(window); gtk_widget_show(window);
  answer_password = g_getenv("CWC_TEST_DAV_PASSWORD"); trust_response = GTK_RESPONSE_REJECT; guint timer = g_timeout_add(20, respond, NULL);
  run_direct(window, e_source_get_uid(source)); g_assert_false(success); g_assert_error(failure, G_IO_ERROR, G_IO_ERROR_CANCELLED); g_clear_error(&failure);
  g_assert_cmpuint(trust_prompts, ==, 1);
  trust_response = GTK_RESPONSE_ACCEPT; run_direct(window, e_source_get_uid(source));
  g_assert_true(success); g_assert_no_error(failure); g_assert_cmpuint(trust_prompts, ==, 2);
  recovered_crud(source);
  run_direct(window, e_source_get_uid(source)); g_assert_true(success); g_assert_no_error(failure); g_assert_cmpuint(trust_prompts, ==, 2);
  g_source_remove(timer); gtk_widget_destroy(window); g_object_unref(window);
}
static ESource *find_account(ESourceRegistry *registry,const gchar *name) {
  GList *sources=e_source_registry_list_sources(registry,E_SOURCE_EXTENSION_COLLECTION);ESource *found=NULL;
  for(GList *it=sources;it && !found;it=it->next) if(!g_strcmp0(e_source_get_display_name(it->data),name)) found=g_object_ref(it->data);
  g_list_free_full(sources,g_object_unref);return found;
}
static GtkWidget *new_account_form(const gchar *name) {
  GtkWidget *accounts=cwc_accounts_open(NULL,G_CALLBACK(changed),NULL);g_object_ref(accounts);wait_accounts(accounts);
  gtk_entry_set_text(GTK_ENTRY(widget(accounts,"accounts-name")),name);
  gtk_entry_set_text(GTK_ENTRY(widget(accounts,"accounts-url")),g_getenv("CWC_TEST_PROXY_TLS") ? g_getenv("CWC_TEST_PROXY_ORIGIN"):g_getenv("CWC_TEST_DAV_URL"));
  gtk_entry_set_text(GTK_ENTRY(widget(accounts,"accounts-user")),"test");
  gtk_entry_set_text(GTK_ENTRY(widget(accounts,"accounts-password")),g_getenv("CWC_TEST_DAV_PASSWORD"));
  if(g_getenv("CWC_TEST_PROXY_TLS")) {
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(widget(accounts,"source-proxy-mode")),"3");
    gtk_entry_set_text(GTK_ENTRY(widget(accounts,"source-proxy-https")),"127.0.0.1");
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(widget(accounts,"source-proxy-https-port")),g_ascii_strtoull(g_getenv("CWC_TEST_PROXY_PORT"),NULL,10));
  }
  return accounts;
}
static void first_connection(void) {
  gboolean tls=g_getenv("CWC_TEST_DAV_TLS")!=NULL;trust_prompts=0;password_prompts=0;first_connection_prompt=TRUE;
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  g_autoptr(CwcProxySync) proxy_sync=cwc_proxy_sync_new(registry);
  const gchar *name="First connection fixture";guint before=changes;
  GtkWidget *accounts=new_account_form(name);guint timer=g_timeout_add(20,respond,NULL);
  if(tls) {
    trust_response=GTK_RESPONSE_CANCEL;gtk_button_clicked(GTK_BUTTON(widget(accounts,"accounts-discover")));wait_accounts(accounts);
    g_assert_cmpuint(changes,==,before);g_assert_cmpuint(trust_prompts,==,1);g_assert_null(find_account(registry,name));
    trust_response=GTK_RESPONSE_REJECT;gtk_button_clicked(GTK_BUTTON(widget(accounts,"accounts-add")));wait_accounts(accounts);
    g_assert_cmpuint(changes,==,before);g_assert_cmpuint(trust_prompts,==,2);
    g_assert_null(find_account(registry,name));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(widget(accounts,"accounts-status"))),!=,"");
    g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(widget(accounts,"accounts-password"))),==,g_getenv("CWC_TEST_DAV_PASSWORD"));
  }
  gtk_entry_set_text(GTK_ENTRY(widget(accounts,"accounts-name")),"");
  trust_response=GTK_RESPONSE_ACCEPT;gtk_button_clicked(GTK_BUTTON(widget(accounts,"accounts-discover")));wait_accounts(accounts);
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(widget(accounts,"accounts-status"))),==,"");
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(widget(accounts,"accounts-results"))),!=,"");
  g_assert_null(find_account(registry,name));g_assert_cmpuint(changes,==,before);
  gtk_entry_set_text(GTK_ENTRY(widget(accounts,"accounts-name")),name);
  gtk_button_clicked(GTK_BUTTON(widget(accounts,"accounts-add")));wait_accounts(accounts);
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(widget(accounts,"accounts-status"))),==,"");
  g_assert_cmpuint(changes,==,before+1);g_assert_cmpuint(trust_prompts,==,tls ? 4:0);
  g_assert_cmpuint(password_prompts,==,0);
  g_autoptr(ESource) source=find_account(registry,name);g_assert_nonnull(source);
  g_autofree gchar *password=NULL;g_assert_true(e_source_lookup_password_sync(source,NULL,&password,&error));g_assert_no_error(error);
  g_assert_cmpstr(password,==,g_getenv("CWC_TEST_DAV_PASSWORD"));
  if(tls) {ESourceWebdav *dav=e_source_get_extension(source,E_SOURCE_EXTENSION_WEBDAV_BACKEND);g_assert_cmpstr(e_source_webdav_get_ssl_trust(dav),!=,NULL);}
  g_autoptr(ESource) child=NULL;gint64 until=g_get_monotonic_time()+15*G_USEC_PER_SEC;
  while(!child && g_get_monotonic_time()<until) {
    GList *sources=e_source_registry_list_sources(registry,E_SOURCE_EXTENSION_CALENDAR);
    for(GList *it=sources;it && !child;it=it->next) if(!g_strcmp0(e_source_get_parent(it->data),e_source_get_uid(source))) child=g_object_ref(it->data);
    g_list_free_full(sources,g_object_unref);if(!child) {pump();g_usleep(10000);}
  }
  g_assert_nonnull(child);
  if(g_getenv("CWC_TEST_PROXY_TLS")) {
    ESourceAuthentication *auth=e_source_get_extension(child,E_SOURCE_EXTENSION_AUTHENTICATION);
    until=g_get_monotonic_time()+10*G_USEC_PER_SEC;
    while(g_strcmp0(e_source_authentication_get_proxy_uid(auth),e_source_get_uid(source)) && g_get_monotonic_time()<until) {pump();g_usleep(10000);}
    g_assert_cmpstr(e_source_authentication_get_proxy_uid(auth),==,e_source_get_uid(source));
  }
  recovered_crud(child);
  g_assert_true(e_source_delete_password_sync(source,NULL,&error));g_assert_no_error(error);
  g_assert_true(e_source_remove_sync(source,NULL,&error));g_assert_no_error(error);
  gtk_widget_destroy(accounts);g_object_unref(accounts);
  if(tls) {
    accounts=new_account_form("Destroyed first connection");login_parent=accounts;destroy_parent=TRUE;
    gtk_button_clicked(GTK_BUTTON(widget(accounts,"accounts-discover")));
    until=g_get_monotonic_time()+10*G_USEC_PER_SEC;
    while(gtk_widget_get_visible(accounts) && g_get_monotonic_time()<until) {pump();g_usleep(1000);}
    g_assert_false(gtk_widget_get_visible(accounts));g_assert_false(destroy_parent);
    until=g_get_monotonic_time()+300000;while(g_get_monotonic_time()<until) {pump();g_usleep(1000);}
    g_assert_null(find_account(registry,"Destroyed first connection"));g_object_unref(accounts);
  }
  g_source_remove(timer);first_connection_prompt=FALSE;
}
static void authenticate_signal(ESource *source G_GNUC_UNUSED, const ENamedParameters *credentials G_GNUC_UNUSED, gpointer data) { (*(guint *)data)++; }
static void background_recovery(void) {
  g_autoptr(GError) error = NULL; g_autoptr(ESourceRegistry) registry = cwc_registry_open(NULL, &error); g_assert_no_error(error);
  g_autoptr(ESource) created = cwc_calendar_create_dav(registry, "Background credentials", g_getenv("CWC_TEST_DAV_URL"), "test", g_getenv("CWC_TEST_DAV_PASSWORD"), NULL, &error); g_assert_no_error(error);
  g_autoptr(ESource) source = e_source_registry_ref_source(registry, e_source_get_uid(created)); g_assert_nonnull(source);
  g_autoptr(CwcAuthentication) service = cwc_authentication_new(registry);
  guint calls = 0; gulong handler = g_signal_connect(source, "authenticate", G_CALLBACK(authenticate_signal), &calls);
  e_source_emit_credentials_required(source, E_SOURCE_CREDENTIALS_REASON_REQUIRED, NULL, 0, NULL);
  gint64 until = g_get_monotonic_time() + 10*G_USEC_PER_SEC;
  while (!calls && g_get_monotonic_time() < until) { pump(); g_usleep(1000); }
  g_assert_cmpuint(calls, ==, 1);
  e_source_emit_credentials_required(source, E_SOURCE_CREDENTIALS_REASON_REJECTED, NULL, 0, NULL);
  until = g_get_monotonic_time() + 200000; while (g_get_monotonic_time() < until) { pump(); g_usleep(1000); }
  g_assert_cmpuint(calls, ==, 1);
  e_source_set_enabled(source, FALSE); g_assert_true(e_source_write_sync(source, NULL, &error)); g_assert_no_error(error);
  e_source_emit_credentials_required(source, E_SOURCE_CREDENTIALS_REASON_REQUIRED, NULL, 0, NULL);
  until = g_get_monotonic_time() + 200000; while (g_get_monotonic_time() < until) { pump(); g_usleep(1000); }
  g_assert_cmpuint(calls, ==, 1); g_signal_handler_disconnect(source, handler);
  GList *windows = gtk_window_list_toplevels();
  for (GList *it = windows; it; it = it->next) g_assert_false(gtk_widget_get_visible(it->data));
  g_list_free(windows);
}
int main(int argc, char **argv) {
  gtk_test_init(&argc, &argv, NULL);
  if (g_getenv("CWC_TEST_DAV_TLS")) g_test_add_func("/authentication/certificate-reject-accept-and-reuse", certificate_recovery);
  else {
    g_test_add_func("/authentication/password-recovery-cancel-and-parent-destroy", password_recovery);
    g_test_add_func("/authentication/background-stored-credentials", background_recovery);
  }
  g_test_add_func("/authentication/first-connection-discovery-and-add",first_connection);
  return g_test_run();
}
