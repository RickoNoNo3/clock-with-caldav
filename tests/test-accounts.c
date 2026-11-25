/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/eds-compat.h"
#include "backends/dav-sync-state.h"
#include "screenshot.h"
#include <locale.h>
#include <libintl.h>
#include "app/accounts.h"
#include "app/source-properties.h"
#include "app/editor.h"
#include "app/pending.h"
#include "calendar/revision.h"
#include "backends/resource-cache.h"
#include "backends/inbox-cache.h"
static gchar *launched_uri;
static guint browser_launches;
static gboolean fail_browser;
gboolean __wrap_gtk_show_uri_on_window(GtkWindow *parent G_GNUC_UNUSED,const gchar *uri,guint32 timestamp G_GNUC_UNUSED,GError **error) {
  g_free(launched_uri);launched_uri=g_strdup(uri);browser_launches++;
  if(fail_browser) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_FAILED,"Fixture browser unavailable");return FALSE;}
  return TRUE;
}
static guint provider_invocations, provider_password_lookups;
static gboolean provider_source(ESource *source) {
  if(!e_source_has_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION)) return FALSE;
  const gchar *method=e_source_authentication_get_method(e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION));
  return !g_strcmp0(method,"Google") || !g_strcmp0(method,"Outlook") || !g_strcmp0(method,"FixtureAuth");
}
extern gboolean __real_e_source_lookup_password_sync(ESource *,GCancellable *,gchar **,GError **);
gboolean __wrap_e_source_lookup_password_sync(ESource *source,GCancellable *cancel,gchar **password,GError **error) {
  if(provider_source(source)) {provider_password_lookups++;*password=g_strdup("password lookup sentinel");return TRUE;}
  return __real_e_source_lookup_password_sync(source,cancel,password,error);
}
extern gboolean __real_e_source_invoke_authenticate_sync(ESource *,const ENamedParameters *,GCancellable *,GError **);
gboolean __wrap_e_source_invoke_authenticate_sync(ESource *source,const ENamedParameters *credentials,GCancellable *cancel,GError **error) {
  if(provider_source(source)) {
    provider_invocations++;g_assert_cmpstr(e_named_parameters_get(credentials,E_SOURCE_CREDENTIAL_USERNAME),==,"changed-user");
    g_assert_null(e_named_parameters_get(credentials,E_SOURCE_CREDENTIAL_PASSWORD));return TRUE;
  }
  return __real_e_source_invoke_authenticate_sync(source,credentials,cancel,error);
}
static guint changes;
static void changed(gpointer data G_GNUC_UNUSED) { changes++; }
static void pump(void) { while (g_main_context_iteration(NULL, FALSE)); }
static GtkWidget *named(GtkWidget *root, const gchar *name) {
  if (!g_strcmp0(gtk_widget_get_name(root), name)) return root;
  if (GTK_IS_CONTAINER(root)) {
    GList *children = gtk_container_get_children(GTK_CONTAINER(root)); GtkWidget *found = NULL;
    for (GList *it = children; it && !found; it = it->next) found = named(it->data, name);
    g_list_free(children); return found;
  }
  return NULL;
}
static GtkWidget *widget(GtkWidget *root, const gchar *name) {
  GtkWidget *result = named(root, name); g_assert_nonnull(result); return result;
}
static void wait_accounts(GtkWidget *dialog) {
  gint64 until = g_get_monotonic_time() + 15*G_USEC_PER_SEC;
  while ((!gtk_widget_get_sensitive(dialog) || !gtk_widget_get_sensitive(widget(dialog,"accounts-controls"))) && g_get_monotonic_time() < until) { pump(); g_usleep(1000); }
  g_assert_true(gtk_widget_get_sensitive(dialog));g_assert_true(gtk_widget_get_sensitive(widget(dialog,"accounts-controls")));
}
static CwcSnapshot *snapshot;
static void loaded(GObject *source G_GNUC_UNUSED, GAsyncResult *result, gpointer data G_GNUC_UNUSED) {
  g_autoptr(GError) error = NULL; snapshot = cwc_snapshot_load_finish(result, &error); g_assert_no_error(error);
}
static gboolean confirm_removal(gpointer data G_GNUC_UNUSED) {
  GList *windows = gtk_window_list_toplevels(); gboolean found = FALSE;
  for (GList *it = windows; it; it = it->next) if (GTK_IS_MESSAGE_DIALOG(it->data) && gtk_widget_get_visible(it->data)) {
    gtk_dialog_response(GTK_DIALOG(it->data), GTK_RESPONSE_OK); found = TRUE;
  }
  g_list_free(windows); return found ? G_SOURCE_REMOVE : G_SOURCE_CONTINUE;
}
static void workflow(void) {
  g_autoptr(GError) error = NULL;
  g_autoptr(ESourceRegistry) registry = cwc_registry_open(NULL, &error); g_assert_no_error(error);
  g_autoptr(ESource) source = cwc_calendar_create_local(registry, "Settings fixture", NULL, &error); g_assert_no_error(error);
  GtkWidget *accounts = cwc_accounts_open(NULL, G_CALLBACK(changed), NULL); g_object_ref(accounts); wait_accounts(accounts);
  g_assert_true(cwc_accounts_open(NULL,G_CALLBACK(changed),NULL)==accounts);
  gtk_button_clicked(GTK_BUTTON(widget(accounts,"accounts-add-open")));
  for (guint provider=0;provider<4;provider++) {
    g_autofree gchar *id=g_strdup_printf("accounts-provider-%u",provider);
    gtk_button_clicked(GTK_BUTTON(widget(accounts,id)));
    g_assert_cmpint(gtk_widget_get_visible(widget(accounts,"accounts-url")),==,provider>=2);
    g_assert_cmpint(gtk_widget_get_visible(widget(accounts,"accounts-user")),==,provider!=3);
    g_assert_cmpint(gtk_widget_get_visible(widget(accounts,"accounts-password")),==,provider==1 || provider==2);
    gtk_entry_set_text(GTK_ENTRY(widget(accounts,"accounts-password")),"discard-this-secret");
  }
  gtk_button_clicked(GTK_BUTTON(widget(accounts,"accounts-provider-0")));
  g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(widget(accounts,"accounts-password"))),==,"");
  g_assert_true(gtk_widget_get_sensitive(accounts));
  GtkListBox *list = GTK_LIST_BOX(widget(accounts, "accounts-list"));
  GList *rows = gtk_container_get_children(GTK_CONTAINER(list)); GtkListBoxRow *selected = NULL;
  for (GList *it = rows; it; it = it->next) {
    ESource *candidate = g_object_get_data(G_OBJECT(it->data), "source");
    if (e_source_equal(candidate, source)) selected = it->data;
  }
  g_list_free(rows); g_assert_nonnull(selected); gtk_list_box_select_row(list, selected);
  gtk_button_clicked(GTK_BUTTON(widget(accounts, "accounts-settings"))); pump();
  gtk_button_clicked(GTK_BUTTON(widget(accounts, "accounts-settings")));pump();
  GList *windows = gtk_window_list_toplevels(); GtkWidget *dialog = NULL;guint property_windows=0;
  for (GList *it = windows; it; it = it->next) if (!g_strcmp0(gtk_widget_get_name(it->data), "source-properties")) {dialog = it->data;property_windows++;}
  g_list_free(windows);g_assert_cmpuint(property_windows,==,1);g_assert_nonnull(dialog); g_object_ref(dialog);
  gtk_entry_set_text(GTK_ENTRY(widget(dialog, "source-name")), "");
  gtk_dialog_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);
  gint64 until = g_get_monotonic_time() + 10*G_USEC_PER_SEC;
  while (!gtk_widget_get_sensitive(widget(dialog, "source-form")) && g_get_monotonic_time() < until) { pump(); g_usleep(1000); }
  g_assert_true(gtk_widget_get_visible(dialog)); g_assert_cmpuint(changes, ==, 0);
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(widget(dialog, "source-error"))), !=, "");
  gtk_entry_set_text(GTK_ENTRY(widget(dialog, "source-name")), "日历设置 ✓");
  GdkRGBA color; g_assert_true(gdk_rgba_parse(&color, "#a13d52"));
  gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(widget(dialog, "source-color")), &color);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(widget(dialog, "source-selected")), FALSE);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(widget(dialog, "source-default")), TRUE);
  gtk_dialog_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);
  until = g_get_monotonic_time() + 15*G_USEC_PER_SEC;
  while (gtk_widget_get_visible(dialog) && g_get_monotonic_time() < until) { pump(); g_usleep(1000); }
  g_assert_false(gtk_widget_get_visible(dialog)); g_assert_cmpuint(changes, ==, 1); g_object_unref(dialog); wait_accounts(accounts);
  g_autoptr(ESourceRegistry) fresh = cwc_registry_open(NULL, &error); g_assert_no_error(error);
  g_autoptr(ESource) reread = e_source_registry_ref_source(fresh, e_source_get_uid(source)); g_assert_nonnull(reread);
  g_autoptr(CwcSourceSettings) settings = cwc_source_settings_read(fresh, reread);
  g_assert_cmpstr(settings->name, ==, "日历设置 ✓"); g_assert_cmpstr(settings->color, ==, "#a13d52");
  g_assert_false(settings->selected); g_assert_true(settings->default_calendar);
  const gchar *artifacts = g_getenv("CWC_TEST_ARTIFACTS");
  if (artifacts) {
    GtkWidget *preview = cwc_source_properties_open(GTK_WINDOW(accounts), reread, settings, NULL, NULL);
    gint64 frame = g_get_monotonic_time() + 250000;
    while (g_get_monotonic_time() < frame) { pump(); g_usleep(1000); }
    gint width, height; gtk_window_get_size(GTK_WINDOW(preview), &width, &height);
    g_autoptr(GdkPixbuf) image = cwc_test_pixbuf_from_window(gtk_widget_get_window(preview), 0, 0, width, height);
    g_autofree gchar *path = g_build_filename(artifacts, "calendar-settings.png", NULL);
    g_assert_true(gdk_pixbuf_save(image, path, "png", &error, NULL)); g_assert_no_error(error); gtk_widget_destroy(preview);
  }
  g_autoptr(GCancellable) cancel = g_cancellable_new();
  cwc_snapshot_load_async(0, 24*3600, "UTC", cancel, loaded, NULL);
  until = g_get_monotonic_time() + 15*G_USEC_PER_SEC;
  while (!snapshot && g_get_monotonic_time() < until) { pump(); g_usleep(1000); }
  g_assert_nonnull(snapshot); g_assert_true(cwc_snapshot_calendar(snapshot, e_source_get_uid(source))->default_calendar);
  GtkWidget *editor = cwc_editor_open(NULL, snapshot, NULL, NULL, NULL, NULL);
  g_assert_cmpstr(gtk_combo_box_get_active_id(GTK_COMBO_BOX(widget(editor, "event-calendar"))), ==, e_source_get_uid(source));
  gtk_widget_destroy(editor); cwc_snapshot_free(snapshot); snapshot = NULL;
  g_autoptr(CwcResourceCache) cache = cwc_resource_cache_open(e_source_get_uid(source), "https://cache.invalid/", "fixture", "cache-event", NULL, &error); g_assert_no_error(error);
  g_assert_true(cwc_resource_cache_store(cache, "fixture", "BEGIN:VEVENT\r\nUID:cache-event\r\nDTSTART:20260301T090000Z\r\nSUMMARY:Account cache\r\nEND:VEVENT\r\n", &error)); g_assert_no_error(error);
  g_clear_pointer(&cache, cwc_resource_cache_close);
  g_autoptr(GPtrArray) inbox_messages=g_ptr_array_new_with_free_func((GDestroyNotify)cwc_inbox_message_unref);
  g_assert_true(cwc_inbox_cache_store(e_source_get_uid(source),"https://cache.invalid/","fixture",inbox_messages,NULL,&error)); g_assert_no_error(error);
  rows = gtk_container_get_children(GTK_CONTAINER(list)); selected = NULL;
  for (GList *it = rows; it; it = it->next) if (e_source_equal(g_object_get_data(G_OBJECT(it->data), "source"), source)) selected = it->data;
  g_list_free(rows); g_assert_nonnull(selected); gtk_list_box_select_row(list, selected);
  g_autofree gchar *sync_binding=g_compute_checksum_for_string(G_CHECKSUM_SHA256,"account-test",-1);
  g_autoptr(CwcDavSyncState) sync_state=cwc_dav_sync_state_open(e_source_get_uid(source),sync_binding,"https://example.test/cal/",NULL,&error);g_assert_no_error(error);g_assert_nonnull(sync_state);
  CwcDavDelta sync_inventory={.token="urn:sync:account",.reset=TRUE,.changes=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,g_free)};
  g_hash_table_insert(sync_inventory.changes,g_strdup("https://example.test/cal/a.ics"),g_strdup("\"a\""));
  g_assert_true(cwc_dav_sync_state_commit(sync_state,&sync_inventory,NULL,&error));g_assert_no_error(error);g_hash_table_unref(sync_inventory.changes);g_clear_pointer(&sync_state,cwc_dav_sync_state_free);
  g_timeout_add(20, confirm_removal, NULL); gtk_button_clicked(GTK_BUTTON(widget(accounts, "accounts-remove"))); wait_accounts(accounts);
  sync_state=cwc_dav_sync_state_open(e_source_get_uid(source),sync_binding,"https://example.test/cal/",NULL,&error);g_assert_null(sync_state);g_assert_error(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND);g_clear_error(&error);
  g_assert_cmpuint(changes, ==, 2);
  cache = cwc_resource_cache_open(e_source_get_uid(source), "https://cache.invalid/", "fixture", "cache-event", NULL, &error);
  g_assert_null(cache); g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND); g_clear_error(&error);
  g_autoptr(CwcInboxCopy) inbox_copy=cwc_inbox_cache_read(e_source_get_uid(source),"https://cache.invalid/","fixture",NULL,&error); g_assert_null(inbox_copy); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND); g_clear_error(&error);
  gtk_widget_destroy(accounts); g_object_unref(accounts);
}
static void provider_capture(GtkWidget *dialog) {
  const gchar *artifacts=g_getenv("CWC_TEST_ARTIFACTS");if(!artifacts) return;
  gint64 until=g_get_monotonic_time()+250000;while(g_get_monotonic_time()<until) {pump();g_usleep(1000);}
  gint width,height;gtk_window_get_size(GTK_WINDOW(dialog),&width,&height);
  g_autoptr(GdkPixbuf) image=cwc_test_pixbuf_from_window(gtk_widget_get_window(dialog),0,0,width,height);g_assert_nonnull(image);
  g_autofree gchar *path=g_build_filename(artifacts,g_getenv("CWC_TEST_LOCALEDIR") ? "provider-auth-settings-zh.png":"provider-auth-settings.png",NULL);
  g_assert_true(gdk_pixbuf_save(image,path,"png",NULL,NULL));
}
static void provider_settings(void) {
  g_autoptr(GError) error=NULL;
  g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  const gchar *methods[]={"Google","Outlook","FixtureAuth"};
  for(guint i=0;i<G_N_ELEMENTS(methods);i++) {
    g_autoptr(ESource) prepared=cwc_dav_source("Authorization fixture","https://127.0.0.1:9/dav/","initial-user",&error);g_assert_no_error(error);
    e_source_set_enabled(prepared,FALSE);
    e_source_authentication_set_method(e_source_get_extension(prepared,E_SOURCE_EXTENSION_AUTHENTICATION),methods[i]);
    g_assert_true(e_source_registry_commit_source_sync(registry,prepared,NULL,&error));g_assert_no_error(error);
    g_autoptr(ESource) source=e_source_registry_ref_source(registry,e_source_get_uid(prepared));g_assert_nonnull(source);
    g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,source);
    g_assert_false(settings->password_auth);g_assert_cmpstr(settings->auth_method,==,methods[i]);g_assert_nonnull(settings->auth_name);
    GtkWidget *dialog=cwc_source_properties_open(NULL,source,settings,NULL,NULL);g_object_ref_sink(dialog);
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(widget(dialog,"source-authentication"))),==,settings->auth_name);
    g_assert_null(named(dialog,"source-password"));if(i==0) provider_capture(dialog);
    gtk_entry_set_text(GTK_ENTRY(widget(dialog,"source-name")),"Authorized account label");
    gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_ACCEPT);
    gint64 until=g_get_monotonic_time()+10*G_USEC_PER_SEC;
    while(gtk_widget_get_visible(dialog) && g_get_monotonic_time()<until) {pump();g_usleep(1000);}
    g_assert_false(gtk_widget_get_visible(dialog));g_object_unref(dialog);
    g_assert_cmpstr(e_source_authentication_get_method(e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION)),==,methods[i]);
    g_clear_pointer(&settings,cwc_source_settings_free);settings=cwc_source_settings_read(registry,source);
    g_assert_cmpstr(settings->name,==,"Authorized account label");
    settings->password=g_strdup("must not enter provider credentials");
    g_assert_false(cwc_source_settings_save(registry,source,settings,NULL,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT);
    g_assert_cmpstr(error->message,==,g_dgettext(GETTEXT_PACKAGE,"Use Sign in / Reconnect to authorize this account"));g_clear_error(&error);
    g_clear_pointer(&settings->password,g_free);
    g_free(settings->url);settings->url=g_strdup("https://127.0.0.1:9/changed/");g_free(settings->user);settings->user=g_strdup("changed-user");
    guint before=provider_invocations;
    g_assert_true(cwc_source_settings_save(registry,source,settings,NULL,&error));g_assert_no_error(error);
    g_assert_cmpuint(provider_invocations,==,before+1);g_assert_cmpuint(provider_password_lookups,==,0);
    g_autoptr(CwcSourceSettings) saved=cwc_source_settings_read(registry,source);
    g_assert_cmpstr(saved->url,==,settings->url);g_assert_cmpstr(saved->user,==,"changed-user");g_assert_cmpstr(saved->auth_method,==,methods[i]);
    g_free(settings->url);settings->url=g_strdup("https://127.0.0.1:9/cancelled/");
    g_autoptr(GCancellable) cancel=g_cancellable_new();g_cancellable_cancel(cancel);
    g_assert_false(cwc_source_settings_save(registry,source,settings,cancel,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_CANCELLED);g_clear_error(&error);
    g_autoptr(CwcSourceSettings) restored=cwc_source_settings_read(registry,source);
    g_assert_cmpstr(restored->url,==,saved->url);g_assert_cmpstr(restored->auth_method,==,methods[i]);g_assert_cmpuint(provider_invocations,==,before+1);
    g_assert_true(e_source_remove_sync(source,NULL,&error));g_assert_no_error(error);
  }
  g_test_message("Provider methods preserved across GUI saves, connection edits and cancellation; password access excluded from provider authentication");
}
static void provider_authorization(void) {
  const gchar *methods[]={"Google","Outlook","Yahoo","FixtureAuth"};g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  g_autoptr(GPtrArray) sources=g_ptr_array_new_with_free_func(g_object_unref);
  for(guint i=0;i<G_N_ELEMENTS(methods);i++) {
    g_autofree gchar *name=g_strconcat("Authorization ",methods[i],NULL),*url=g_strdup_printf("https://127.0.0.1:9/provider-%u/",i);
    ESource *source=cwc_account_prepare(registry,name,url,"provider-user",NULL,&error);g_assert_no_error(error);g_assert_nonnull(source);e_source_set_enabled(source,FALSE);
    e_source_authentication_set_method(e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION),methods[i]);g_assert_true(e_source_registry_commit_source_sync(registry,source,NULL,&error));g_assert_no_error(error);ESource *registered=e_source_registry_ref_source(registry,e_source_get_uid(source));g_assert_nonnull(registered);g_ptr_array_add(sources,registered);g_object_unref(source);
  }
  GtkWidget *accounts=cwc_accounts_open(NULL,G_CALLBACK(changed),NULL);g_object_ref(accounts);wait_accounts(accounts);guint before_changes=changes,before_password=provider_password_lookups,before_auth=provider_invocations;
  for(guint i=0;i<sources->len;i++) {
    GtkListBox *list=GTK_LIST_BOX(widget(accounts,"accounts-list"));GList *rows=gtk_container_get_children(GTK_CONTAINER(list));GtkListBoxRow *selected=NULL;
    for(GList *it=rows;it;it=it->next) if(e_source_equal(g_object_get_data(G_OBJECT(it->data),"source"),sources->pdata[i])) selected=it->data;
    g_list_free(rows);g_assert_nonnull(selected);gtk_list_box_select_row(list,selected);gtk_button_clicked(GTK_BUTTON(widget(accounts,"accounts-provider-authorization")));pump();g_assert_false(gtk_widget_get_sensitive(accounts));
    GList *windows=gtk_window_list_toplevels();GtkWidget *dialog=NULL;for(GList *it=windows;it;it=it->next) if(!g_strcmp0(gtk_widget_get_name(it->data),"provider-authorization")) dialog=it->data;
    g_list_free(windows);g_assert_nonnull(dialog);g_object_ref(dialog);g_assert_nonnull(strstr(gtk_label_get_text(GTK_LABEL(widget(dialog,"provider-authorization-identity"))),"provider-user"));
    if(i==0) {
      fail_browser=TRUE;gtk_button_clicked(GTK_BUTTON(widget(dialog,"provider-authorization-website")));g_assert_cmpstr(launched_uri,==,"https://myaccount.google.com/linkedapps");g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(widget(dialog,"provider-authorization-status"))),==,"Fixture browser unavailable");
      fail_browser=FALSE;gtk_button_clicked(GTK_BUTTON(widget(dialog,"provider-authorization-website")));g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(widget(dialog,"provider-authorization-status"))),==,"");
      if(g_getenv("CWC_TEST_ARTIFACTS")) {
        gint64 frame=g_get_monotonic_time()+250000;while(g_get_monotonic_time()<frame) {pump();g_usleep(1000);}gint width,height;gtk_window_get_size(GTK_WINDOW(dialog),&width,&height);
        g_autoptr(GdkPixbuf) image=cwc_test_pixbuf_from_window(gtk_widget_get_window(dialog),0,0,width,height);g_autofree gchar *path=g_build_filename(g_getenv("CWC_TEST_ARTIFACTS"),g_getenv("CWC_TEST_LOCALEDIR") ? "provider-authorization-zh.png":"provider-authorization.png",NULL);
        g_assert_true(gdk_pixbuf_save(image,path,"png",&error,NULL));g_assert_no_error(error);
      }
    } else if(i==1) {
      gtk_button_clicked(GTK_BUTTON(widget(dialog,"provider-authorization-personal")));g_assert_cmpstr(launched_uri,==,"https://account.live.com/consent/Manage");
      gtk_button_clicked(GTK_BUTTON(widget(dialog,"provider-authorization-organization")));g_assert_cmpstr(launched_uri,==,"https://myapplications.microsoft.com/");
    } else if(i==2) {gtk_button_clicked(GTK_BUTTON(widget(dialog,"provider-authorization-website")));g_assert_cmpstr(launched_uri,==,"https://login.yahoo.com/account/security");}
    else {g_assert_null(named(dialog,"provider-authorization-website"));g_assert_null(named(dialog,"provider-authorization-personal"));g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(widget(dialog,"provider-authorization-status"))),!=,"");}
    gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CLOSE);pump();g_assert_true(gtk_widget_get_sensitive(accounts));g_object_unref(dialog);g_assert_false(e_source_get_enabled(sources->pdata[i]));
  }
  g_assert_cmpuint(browser_launches,==,5);g_assert_cmpuint(changes,==,before_changes);g_assert_cmpuint(provider_password_lookups,==,before_password);g_assert_cmpuint(provider_invocations,==,before_auth);
  gtk_widget_destroy(accounts);g_object_unref(accounts);pump();for(guint i=0;i<sources->len;i++) {g_assert_true(e_source_remove_sync(sources->pdata[i],NULL,&error));g_assert_no_error(error);}g_clear_pointer(&launched_uri,g_free);
  g_test_message("Provider permission pages, account identity, launch failure/retry and custom-provider guidance verified without credential access or account changes");
}
static ESource *account_named(ESourceRegistry *registry,const gchar *name) {
  ESource *found=NULL;GList *sources=e_source_registry_list_sources(registry,E_SOURCE_EXTENSION_COLLECTION);
  for(GList *it=sources;it;it=it->next) if(!g_strcmp0(e_source_get_display_name(it->data),name)) {found=g_object_ref(it->data);break;}
  g_list_free_full(sources,g_object_unref);return found;
}
static void select_account(GtkWidget *accounts,const gchar *uid) {
  GtkListBox *list=GTK_LIST_BOX(widget(accounts,"accounts-list"));GList *rows=gtk_container_get_children(GTK_CONTAINER(list));GtkListBoxRow *selected=NULL;
  for(GList *it=rows;it;it=it->next) {ESource *source=g_object_get_data(G_OBJECT(it->data),"source");if(!g_strcmp0(e_source_get_uid(source),uid)) {selected=it->data;break;}}
  g_list_free(rows);g_assert_nonnull(selected);gtk_list_box_select_row(list,selected);pump();
}
static ESource *account_calendar(ESourceRegistry *registry,const gchar *uid) {
  gint64 until=g_get_monotonic_time()+30*G_USEC_PER_SEC;
  do {
    pump();ESource *found=NULL;GList *sources=e_source_registry_list_sources(registry,E_SOURCE_EXTENSION_CALENDAR);
    for(GList *it=sources;it;it=it->next) if(!g_strcmp0(e_source_get_parent(it->data),uid)) {found=g_object_ref(it->data);break;}
    g_list_free_full(sources,g_object_unref);if(found) return found;g_usleep(10000);
  } while(g_get_monotonic_time()<until);
  g_error("The account calendar did not appear");return NULL;
}
static gchar *account_resource(const gchar *url,const gchar *uid) {
  g_autoptr(GError) error=NULL;
  g_autoptr(ESource) source=cwc_dav_source("Independent account verification",url,g_getenv("CWC_TEST_DAV_USER"),&error);g_assert_no_error(error);
  g_autoptr(EWebDAVSession) session=e_webdav_session_new(source);ENamedParameters *credentials=e_named_parameters_new();
  e_named_parameters_set(credentials,E_SOURCE_CREDENTIAL_USERNAME,g_getenv("CWC_TEST_DAV_USER"));
  e_named_parameters_set(credentials,E_SOURCE_CREDENTIAL_PASSWORD,g_getenv("CWC_TEST_DAV_PASSWORD"));
  e_soup_session_set_credentials(E_SOUP_SESSION(session),credentials);e_named_parameters_free(credentials);
  g_autofree gchar *href=g_strdup_printf("%s%s.ics",url,uid);
  g_autoptr(CwcHttpMessage) request=e_webdav_session_new_message(session,"GET",href,&error);g_assert_no_error(error);
  g_autoptr(GByteArray) bytes=e_soup_session_send_message_simple_sync(E_SOUP_SESSION(session),request,NULL,&error);g_assert_no_error(error);g_assert_nonnull(bytes);
  return g_strndup((const gchar *)bytes->data,bytes->len);
}
static gboolean confirm_local_removal(gpointer data G_GNUC_UNUSED) {
  GList *windows=gtk_window_list_toplevels();gboolean found=FALSE;
  for(GList *it=windows;it;it=it->next) if(GTK_IS_MESSAGE_DIALOG(it->data) && gtk_widget_get_visible(it->data)) {
    g_autofree gchar *text=NULL;g_object_get(it->data,"text",&text,NULL);
    g_assert_cmpstr(text,==,g_dgettext(GETTEXT_PACKAGE,"Remove this account or calendar from this computer? Server data will be retained."));
    g_autofree gchar *detail=NULL;g_object_get(it->data,"secondary-text",&detail,NULL);
    g_assert_cmpstr(detail,==,g_dgettext(GETTEXT_PACKAGE,"Pending changes are retained locally. Review them from Pending changes in the calendar menu."));
    gtk_dialog_response(GTK_DIALOG(it->data),GTK_RESPONSE_OK);found=TRUE;break;
  }
  g_list_free(windows);return found ? G_SOURCE_REMOVE:G_SOURCE_CONTINUE;
}
static void remote_account_lifecycle(void) {
  const gchar *url=g_getenv("CWC_TEST_DAV_URL");if(!url) {g_test_skip("Run through the private CalDAV fixture");return;}
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  const gchar *scheme=strstr(url,"://"),*path=scheme ? strchr(scheme+3,'/'):NULL;g_assert_nonnull(path);
  g_autofree gchar *origin=g_strndup(url,path-url+1);
  GtkWidget *accounts=cwc_accounts_open(NULL,NULL,NULL);g_object_ref(accounts);wait_accounts(accounts);
  const gchar *names[]={"Account lifecycle root","Account lifecycle collection"};g_autoptr(GPtrArray) added=g_ptr_array_new_with_free_func(g_object_unref);
  for(guint i=0;i<2;i++) {
    gtk_button_clicked(GTK_BUTTON(widget(accounts,"accounts-add-open")));
    gtk_button_clicked(GTK_BUTTON(widget(accounts,"accounts-provider-2")));
    gtk_entry_set_text(GTK_ENTRY(widget(accounts,"accounts-name")),names[i]);
    gtk_entry_set_text(GTK_ENTRY(widget(accounts,"accounts-url")),i ? url:origin);
    gtk_entry_set_text(GTK_ENTRY(widget(accounts,"accounts-user")),g_getenv("CWC_TEST_DAV_USER"));
    gtk_entry_set_text(GTK_ENTRY(widget(accounts,"accounts-password")),g_getenv("CWC_TEST_DAV_PASSWORD"));
    gtk_button_clicked(GTK_BUTTON(widget(accounts,"accounts-add")));wait_accounts(accounts);
    ESource *source=account_named(registry,names[i]);g_assert_nonnull(source);g_ptr_array_add(added,source);
    g_autoptr(ESource) child=account_calendar(registry,e_source_get_uid(source));g_assert_nonnull(child);
    g_autofree gchar *password=NULL;g_assert_true(e_source_lookup_password_sync(source,NULL,&password,&error));g_assert_no_error(error);
    g_assert_cmpstr(password,==,g_getenv("CWC_TEST_DAV_PASSWORD"));
  }
  ESource *first=added->pdata[0],*second=added->pdata[1];g_assert_cmpstr(e_source_get_uid(first),!=,e_source_get_uid(second));
  g_test_message("Two accounts discovered from root and explicit collection URLs");
  select_account(accounts,e_source_get_uid(first));gtk_button_clicked(GTK_BUTTON(widget(accounts,"accounts-settings")));pump();
  GList *windows=gtk_window_list_toplevels();GtkWidget *properties=NULL;
  for(GList *it=windows;it;it=it->next) if(!g_strcmp0(gtk_widget_get_name(it->data),"source-properties")) properties=it->data;
  g_list_free(windows);g_assert_nonnull(properties);g_object_ref(properties);
  gtk_entry_set_text(GTK_ENTRY(widget(properties,"source-name")),"Account lifecycle edited");
  gtk_entry_set_text(GTK_ENTRY(widget(properties,"source-url")),url);
  gtk_entry_set_text(GTK_ENTRY(widget(properties,"source-password")),g_getenv("CWC_TEST_DAV_PASSWORD"));
  gtk_dialog_response(GTK_DIALOG(properties),GTK_RESPONSE_ACCEPT);
  gint64 until=g_get_monotonic_time()+30*G_USEC_PER_SEC;
  while(gtk_widget_get_visible(properties) && g_get_monotonic_time()<until) {pump();g_usleep(1000);}
  g_assert_false(gtk_widget_get_visible(properties));g_object_unref(properties);wait_accounts(accounts);
  g_autoptr(ESource) edited=account_named(registry,"Account lifecycle edited");g_assert_nonnull(edited);
  g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,edited);g_assert_cmpstr(settings->url,==,url);
  select_account(accounts,e_source_get_uid(edited));gtk_button_clicked(GTK_BUTTON(widget(accounts,"accounts-toggle")));wait_accounts(accounts);
  g_assert_false(e_source_get_enabled(edited));g_assert_true(e_source_get_enabled(second));
  select_account(accounts,e_source_get_uid(edited));gtk_button_clicked(GTK_BUTTON(widget(accounts,"accounts-toggle")));wait_accounts(accounts);g_assert_true(e_source_get_enabled(edited));
  g_test_message("Editing and enable/disable remain isolated between accounts");
  g_autoptr(ESource) child=account_calendar(registry,e_source_get_uid(second));
  g_autoptr(ECalClient) client=cwc_calendar_connect(child,NULL,&error);g_assert_no_error(error);
  g_autoptr(GDateTime) start=g_date_time_new_utc(2026,11,23,9,0,0),end=g_date_time_add_hours(start,1);
  g_autoptr(ICalComponent) event=cwc_event_build("Account lifecycle server data",start,end,FALSE,&error);g_assert_no_error(error);
  g_assert_true(cwc_calendar_save(client,event,TRUE,E_CAL_OBJ_MOD_ALL,NULL,&error));g_assert_no_error(error);
  until=g_get_monotonic_time()+15*G_USEC_PER_SEC;
  while(e_source_get_connection_status(child)!=E_SOURCE_CONNECTION_STATUS_CONNECTED && g_get_monotonic_time()<until) {pump();g_usleep(1000);}
  select_account(accounts,e_source_get_uid(child));
  GtkListBoxRow *connected=gtk_list_box_get_selected_row(GTK_LIST_BOX(widget(accounts,"accounts-list")));
  g_assert_nonnull(strstr(gtk_label_get_text(GTK_LABEL(gtk_bin_get_child(GTK_BIN(connected)))),g_dgettext(GETTEXT_PACKAGE,"Connected")));
  const gchar *event_uid=i_cal_component_get_uid(event);
  g_autofree gchar *before=account_resource(url,event_uid);g_assert_nonnull(strstr(before,"Account lifecycle server data"));
  g_autoptr(ESource) original_calendar=account_calendar(registry,e_source_get_uid(edited));
  g_autoptr(CwcPending) queued=g_new0(CwcPending,1);queued->calendar_uid=g_strdup(e_source_get_uid(original_calendar));queued->create=TRUE;queued->scope=E_CAL_OBJ_MOD_ALL;queued->draft=cwc_component_clone(event);
  g_autofree gchar *draft_uid=g_uuid_string_random();i_cal_component_set_uid(queued->draft,draft_uid);i_cal_component_set_summary(queued->draft,"Retained account draft");
  g_autoptr(ICalProperty) opaque=i_cal_property_new_x("preserve me");i_cal_property_set_x_name(opaque,"X-ACCOUNT-DRAFT");i_cal_component_add_property(queued->draft,opaque);
  g_assert_true(cwc_outbox_store(NULL,queued,&error));g_assert_no_error(error);
  select_account(accounts,e_source_get_uid(edited));g_timeout_add(20,confirm_local_removal,NULL);gtk_button_clicked(GTK_BUTTON(widget(accounts,"accounts-remove")));wait_accounts(accounts);
  g_autoptr(ESource) missing=e_source_registry_ref_source(registry,e_source_get_uid(edited));g_assert_null(missing);
  g_autoptr(ESource) retained=e_source_registry_ref_source(registry,e_source_get_uid(second));g_assert_nonnull(retained);g_assert_true(e_source_get_enabled(retained));
  g_autoptr(CwcPending) saved_draft=cwc_outbox_read(NULL,queued->id,&error);g_assert_no_error(error);g_assert_nonnull(saved_draft);
  g_assert_cmpstr(saved_draft->calendar_uid,==,queued->calendar_uid);g_assert_cmpuint(saved_draft->generation,==,queued->generation);g_assert_true(cwc_component_content_equal(saved_draft->draft,queued->draft));
  g_autofree gchar *retained_password=NULL;g_assert_true(e_source_lookup_password_sync(second,NULL,&retained_password,&error));g_assert_no_error(error);g_assert_cmpstr(retained_password,==,g_getenv("CWC_TEST_DAV_PASSWORD"));
  g_autoptr(GPtrArray) remaining=g_ptr_array_new();CwcCalendar calendar={.uid=(gchar *)e_source_get_uid(child),.name="Remaining account",.writable=TRUE};g_ptr_array_add(remaining,&calendar);CwcSnapshot view={.calendars=remaining};
  GtkWidget *pending_window=cwc_pending_open(NULL,&view,NULL,NULL);g_object_ref_sink(pending_window);
  GtkListBox *pending_list=GTK_LIST_BOX(widget(pending_window,"pending-list"));GtkListBoxRow *pending_row=NULL;until=g_get_monotonic_time()+15*G_USEC_PER_SEC;
  while(!(pending_row=gtk_list_box_get_row_at_index(pending_list,0)) && g_get_monotonic_time()<until) {pump();g_usleep(1000);}g_assert_nonnull(pending_row);gtk_list_box_select_row(pending_list,pending_row);
  gtk_dialog_response(GTK_DIALOG(pending_window),1002);pump();
  windows=gtk_window_list_toplevels();GtkWidget *recovered=NULL;
  for(GList *it=windows;it;it=it->next) if(g_object_get_data(G_OBJECT(it->data),"editor")) recovered=it->data;
  g_list_free(windows);g_assert_nonnull(recovered);g_object_ref_sink(recovered);
  g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(widget(recovered,"event-title"))),==,"Retained account draft");
  g_assert_false(gtk_widget_get_sensitive(gtk_dialog_get_widget_for_response(GTK_DIALOG(recovered),GTK_RESPONSE_ACCEPT)));
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(widget(recovered,"event-error"))),==,g_dgettext(GETTEXT_PACKAGE,"The original calendar is unavailable. The saved draft can be reviewed and copied from the iCalendar page."));
  gtk_notebook_set_current_page(GTK_NOTEBOOK(widget(recovered,"event-pages")),1);GtkTextBuffer *buffer=gtk_text_view_get_buffer(GTK_TEXT_VIEW(widget(recovered,"event-icalendar")));GtkTextIter begin,finish;gtk_text_buffer_get_bounds(buffer,&begin,&finish);g_autofree gchar *raw=gtk_text_buffer_get_text(buffer,&begin,&finish,FALSE);
  g_assert_nonnull(strstr(raw,"X-ACCOUNT-DRAFT:preserve me"));g_assert_nonnull(strstr(raw,draft_uid));
  gtk_widget_destroy(recovered);g_object_unref(recovered);gtk_widget_destroy(pending_window);g_object_unref(pending_window);pump();
  g_autofree gchar *after=account_resource(url,event_uid);g_assert_cmpstr(after,==,before);
  select_account(accounts,e_source_get_uid(second));g_timeout_add(20,confirm_local_removal,NULL);gtk_button_clicked(GTK_BUTTON(widget(accounts,"accounts-remove")));wait_accounts(accounts);
  g_autofree gchar *final=account_resource(url,event_uid);g_assert_cmpstr(final,==,before);
  g_clear_pointer(&saved_draft,cwc_pending_free);saved_draft=cwc_outbox_read(NULL,queued->id,&error);g_assert_no_error(error);g_assert_true(cwc_component_content_equal(saved_draft->draft,queued->draft));
  g_assert_true(cwc_outbox_remove(NULL,queued->id,queued->generation,&error));g_assert_no_error(error);
  g_test_message("Local removal retains the full queued draft for review and keeps the other account credential");
  g_test_message("Removing both local accounts preserves the independently fetched server resource");
  gtk_widget_destroy(accounts);g_object_unref(accounts);
}

int main(int argc, char **argv) {
  gtk_test_init(&argc, &argv, NULL); const gchar *locale=g_getenv("CWC_TEST_LOCALEDIR");if(locale) {g_assert_nonnull(setlocale(LC_ALL,""));bindtextdomain(GETTEXT_PACKAGE,locale);bind_textdomain_codeset(GETTEXT_PACKAGE,"UTF-8");
    g_assert_cmpstr(g_dgettext(GETTEXT_PACKAGE,"Authentication"),==,"认证方式");
    g_assert_cmpstr(g_dgettext(GETTEXT_PACKAGE,"No authentication"),==,"无需认证");
    g_assert_cmpstr(g_dgettext(GETTEXT_PACKAGE,"Use Sign in / Reconnect to authorize this account"),==,"请使用“登录／重新连接”授权此账号");} g_test_add_func("/accounts/remote-account-lifecycle",remote_account_lifecycle);g_test_add_func("/accounts/settings-and-default-calendar", workflow); g_test_add_func("/accounts/provider-authentication-settings",provider_settings);g_test_add_func("/accounts/provider-authorization",provider_authorization);return g_test_run();
}
