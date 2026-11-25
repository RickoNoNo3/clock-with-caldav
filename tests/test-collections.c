/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "screenshot.h"
#include "app/accounts.h"
#include "app/collections.h"
#include "backends/dav-collections.h"
static guint changes;
static void changed(gpointer data G_GNUC_UNUSED) { changes++; }
static void pump(void) { while (g_main_context_iteration(NULL, FALSE)); }
static GtkWidget *find(GtkWidget *root, const gchar *name) {
  if (!g_strcmp0(gtk_widget_get_name(root), name)) return root;
  if (GTK_IS_CONTAINER(root)) {
    GList *children = gtk_container_get_children(GTK_CONTAINER(root)); GtkWidget *result = NULL;
    for (GList *it = children; it && !result; it = it->next) result = find(it->data, name);
    g_list_free(children); return result;
  }
  return NULL;
}
static GtkWidget *widget(GtkWidget *root, const gchar *name) { GtkWidget *result = find(root, name); g_assert_nonnull(result); return result; }
static void wait_ready(GtkWidget *dialog) {
  GtkWidget *list = widget(dialog, "collections-list"); gint64 until = g_get_monotonic_time() + 20*G_USEC_PER_SEC;
  while (!gtk_widget_get_sensitive(list) && g_get_monotonic_time() < until) { pump(); g_usleep(1000); }
  g_assert_true(gtk_widget_get_sensitive(list));
}
static void click(GtkWidget *dialog, const gchar *name) { gtk_button_clicked(GTK_BUTTON(widget(dialog, name))); wait_ready(dialog); }
static const gchar *text(GtkWidget *dialog, const gchar *name) { return gtk_entry_get_text(GTK_ENTRY(widget(dialog, name))); }
static void set(GtkWidget *dialog, const gchar *name, const gchar *value) { gtk_entry_set_text(GTK_ENTRY(widget(dialog, name)), value); }
static void description_is(GtkWidget *dialog,const gchar *expected) {
  GtkTextBuffer *buffer=gtk_text_view_get_buffer(GTK_TEXT_VIEW(widget(dialog,"collection-description")));GtkTextIter a,b;gtk_text_buffer_get_bounds(buffer,&a,&b);g_autofree gchar *actual=gtk_text_buffer_get_text(buffer,&a,&b,FALSE);g_assert_cmpstr(actual,==,expected);
}
static gboolean confirm(gpointer data) {
  GList *windows = gtk_window_list_toplevels();
  for (GList *it = windows; it; it = it->next) if (GTK_IS_MESSAGE_DIALOG(it->data)) gtk_dialog_response(GTK_DIALOG(it->data), GPOINTER_TO_INT(data));
  g_list_free(windows); return G_SOURCE_REMOVE;
}
static void workflow(void) {
  g_autoptr(GError) error = NULL;
  g_autoptr(ESourceRegistry) registry = cwc_registry_open(NULL, &error); g_assert_no_error(error);
  g_autoptr(ESource) account = cwc_account_create(registry, "UI account", g_getenv("CWC_TEST_DAV_URL"),
    g_getenv("CWC_TEST_DAV_USER"), g_getenv("CWC_TEST_DAV_PASSWORD"), NULL, &error); g_assert_no_error(error);
  GtkWidget *accounts = cwc_accounts_open(NULL, G_CALLBACK(changed), NULL); g_object_ref(accounts);
  gint64 until = g_get_monotonic_time() + 20*G_USEC_PER_SEC;
  while ((!gtk_widget_get_sensitive(accounts) || !gtk_widget_get_sensitive(widget(accounts,"accounts-controls"))) && g_get_monotonic_time() < until) { pump(); g_usleep(1000); }
  GtkListBox *list = GTK_LIST_BOX(widget(accounts, "accounts-list")); GList *rows = gtk_container_get_children(GTK_CONTAINER(list)); GtkListBoxRow *chosen = NULL;
  for (GList *it = rows; it; it = it->next) if (e_source_equal(account, g_object_get_data(G_OBJECT(it->data), "source"))) chosen = it->data;
  g_list_free(rows); g_assert_nonnull(chosen); gtk_list_box_select_row(list, chosen);
  gtk_button_clicked(GTK_BUTTON(widget(accounts, "accounts-server-calendars"))); pump();
  GtkWidget *dialog = NULL; GList *windows = gtk_window_list_toplevels();
  for (GList *it = windows; it; it = it->next) if (!g_strcmp0(gtk_widget_get_name(it->data), "server-calendars")) dialog = it->data;
  g_list_free(windows); g_assert_nonnull(dialog); g_object_ref(dialog); wait_ready(dialog);
  g_assert_cmpstr(text(dialog, "collection-home"), !=, "");
  click(dialog, "collection-new");
  click(dialog, "collection-save");
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(widget(dialog, "collection-status"))), !=, ""); g_assert_cmpuint(changes, ==, 0);
  set(dialog, "collection-name", "GTK 创建日历");
  gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(widget(dialog, "collection-description"))), "First line\n第二行", -1);
  g_autofree gchar *home = g_strdup(text(dialog, "collection-home"));
  set(dialog, "collection-home", g_getenv("CWC_TEST_DAV_URL")); click(dialog, "collection-save");
  g_assert_cmpuint(changes, ==, 0); g_assert_cmpstr(text(dialog, "collection-name"), ==, "GTK 创建日历");
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(widget(dialog, "collection-status"))), !=, "");
  GtkTextBuffer *description = gtk_text_view_get_buffer(GTK_TEXT_VIEW(widget(dialog, "collection-description")));
  GtkTextIter a, b; gtk_text_buffer_get_bounds(description, &a, &b);
  g_autofree gchar *retained = gtk_text_buffer_get_text(description, &a, &b, FALSE); g_assert_cmpstr(retained, ==, "First line\n第二行");
  set(dialog, "collection-home", home);
  click(dialog, "collection-save"); g_assert_cmpuint(changes, ==, 1); g_assert_cmpstr(text(dialog, "collection-name"), ==, "GTK 创建日历");
  description_is(dialog,"First line\n第二行");
  g_assert_true(gtk_widget_get_sensitive(widget(dialog, "collection-delete")));
  g_assert_false(gtk_widget_get_sensitive(widget(dialog, "collection-home-choice")));
  set(dialog, "collection-name", "GTK 修改日历"); click(dialog, "collection-save");
  g_assert_cmpuint(changes, ==, 2); g_assert_cmpstr(text(dialog, "collection-name"), ==, "GTK 修改日历");
  description_is(dialog,"First line\n第二行");
  g_autoptr(CwcDavCatalog) saved=cwc_dav_catalog_load(registry,account,NULL,&error);g_assert_no_error(error);gboolean metadata_found=FALSE;
  for(guint i=0;i<saved->calendars->len;i++) {EWebDAVDiscoveredSource *item=saved->calendars->pdata[i];if(!g_strcmp0(item->display_name,"GTK 修改日历")) {g_assert_cmpstr(item->description,==,"First line\n第二行");metadata_found=TRUE;}}g_assert_true(metadata_found);
  const gchar *artifacts = g_getenv("CWC_TEST_ARTIFACTS");
  if (artifacts) {
    gint64 frame = g_get_monotonic_time() + 250000; while (g_get_monotonic_time() < frame) { pump(); g_usleep(1000); }
    gint width, height; gtk_window_get_size(GTK_WINDOW(dialog), &width, &height);
    g_autoptr(GdkPixbuf) image = cwc_test_pixbuf_from_window(gtk_widget_get_window(dialog), 0, 0, width, height);
    g_autofree gchar *path = g_build_filename(artifacts, "server-calendars.png", NULL);
    g_assert_true(gdk_pixbuf_save(image, path, "png", &error, NULL)); g_assert_no_error(error);
  }
  g_idle_add(confirm, GINT_TO_POINTER(GTK_RESPONSE_CANCEL)); click(dialog, "collection-delete"); g_assert_cmpuint(changes, ==, 2);
  g_idle_add(confirm, GINT_TO_POINTER(GTK_RESPONSE_OK)); click(dialog, "collection-delete"); g_assert_cmpuint(changes, ==, 3);
  g_assert_cmpstr(text(dialog, "collection-name"), ==, "");
  g_autoptr(CwcDavCatalog) catalog = cwc_dav_catalog_load(registry, account, NULL, &error); g_assert_no_error(error); g_assert_cmpuint(catalog->calendars->len, ==, 1);
  gtk_widget_destroy(dialog); g_object_unref(dialog); gtk_widget_destroy(accounts); g_object_unref(accounts);
  g_autoptr(ESource) readonly = cwc_calendar_create_dav(registry, "Read-only UI", g_getenv("CWC_TEST_DAV_URL"), "readonly", "calendar-test-password", NULL, &error); g_assert_no_error(error);
  dialog = cwc_collections_open(NULL, readonly, NULL, NULL); g_object_ref(dialog); wait_ready(dialog);
  list = GTK_LIST_BOX(widget(dialog, "collections-list"));
  GtkListBoxRow *first = gtk_list_box_get_row_at_index(list, 0); g_assert_nonnull(first); gtk_list_box_select_row(list, first); pump();
  g_assert_false(gtk_widget_get_sensitive(widget(dialog, "collection-save")));
  g_assert_false(gtk_widget_get_sensitive(widget(dialog, "collection-delete")));
  click(dialog, "collection-new"); g_assert_false(gtk_widget_get_sensitive(widget(dialog, "collection-save")));
  gtk_widget_destroy(dialog); g_object_unref(dialog);
}
int main(int argc, char **argv) {
  gtk_test_init(&argc, &argv, NULL); g_test_add_func("/collections/account-entry-server-crud", workflow); return g_test_run();
}
