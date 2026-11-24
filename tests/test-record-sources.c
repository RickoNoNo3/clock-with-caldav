/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "screenshot.h"
#include "app/accounts.h"
#include "app/records.h"
#include "app/source-properties.h"
#include "backends/source-settings.h"
#include "records-fixture.h"
#include "backends/records-cache.h"
#include <libintl.h>
#include <locale.h>
static void pump(void) { while(g_main_context_iteration(NULL,FALSE)); }
static GtkWidget *find(GtkWidget *root,const gchar *name) {
  if(!g_strcmp0(gtk_widget_get_name(root),name)) return root;
  if(GTK_IS_CONTAINER(root)) { GList *children=gtk_container_get_children(GTK_CONTAINER(root)); GtkWidget *found=NULL; for(GList *it=children;it && !found;it=it->next) found=find(it->data,name); g_list_free(children); return found; } return NULL;
}
static GtkWidget *widget(GtkWidget *root,const gchar *name) { GtkWidget *w=find(root,name); g_assert_nonnull(w); return w; }
static void ready(GtkWidget *root) { gint64 until=g_get_monotonic_time()+15*G_USEC_PER_SEC; while(!gtk_widget_get_sensitive(root) && g_get_monotonic_time()<until) { pump(); g_usleep(1000); } g_assert_true(gtk_widget_get_sensitive(root)); pump(); }
static void record_ready(GtkWidget *root) { ready(widget(root,"records-refresh")); }
static GtkListBoxRow *choose(GtkWidget *accounts,ESource *source) {
  GtkListBox *list=GTK_LIST_BOX(widget(accounts,"accounts-list")); GList *rows=gtk_container_get_children(GTK_CONTAINER(list)); GtkListBoxRow *row=NULL;
  for(GList *it=rows;it;it=it->next) if(e_source_equal(g_object_get_data(G_OBJECT(it->data),"source"),source)) row=it->data;
  g_list_free(rows); g_assert_nonnull(row); gtk_list_box_select_row(list,row); return row;
}
static GtkWidget *properties(void) { GList *windows=gtk_window_list_toplevels(); GtkWidget *result=NULL; for(GList *it=windows;it;it=it->next) if(!g_strcmp0(gtk_widget_get_name(it->data),"source-properties")) result=it->data; g_list_free(windows); g_assert_nonnull(result); return result; }
static gboolean confirm(gpointer data G_GNUC_UNUSED) { GList *windows=gtk_window_list_toplevels(); gboolean found=FALSE; for(GList *it=windows;it;it=it->next) if(GTK_IS_MESSAGE_DIALOG(it->data)) { gtk_dialog_response(GTK_DIALOG(it->data),GTK_RESPONSE_OK); found=TRUE; } g_list_free(windows); return found ? G_SOURCE_REMOVE:G_SOURCE_CONTINUE; }
static void screenshot(GtkWidget *dialog,guint kind) {
  const gchar *dir=g_getenv("CWC_TEST_ARTIFACT_DIR"); if(!dir) return;
  gint64 until=g_get_monotonic_time()+200000; while(g_get_monotonic_time()<until) { pump(); g_usleep(1000); }
  gint w,h; gtk_window_get_size(GTK_WINDOW(dialog),&w,&h); g_autoptr(GdkPixbuf) image=cwc_test_pixbuf_from_window(gtk_widget_get_window(dialog),0,0,w,h);
  g_autofree gchar *name=g_strdup_printf("%s-source-settings%s.png",kind==0 ? "task":"journal",g_getenv("CWC_TEST_LOCALEDIR") ? "-zh":""),*path=g_build_filename(dir,name,NULL); g_autoptr(GError) error=NULL; g_assert_true(gdk_pixbuf_save(image,path,"png",&error,NULL)); g_assert_no_error(error);
}
static void workflow(void) {
  g_autoptr(GError) error=NULL; g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error);
  g_autoptr(ESource) original_default=e_source_registry_ref_default_calendar(registry);
  ICalComponentKind kinds[]={I_CAL_VTODO_COMPONENT,I_CAL_VJOURNAL_COMPONENT};
  for(guint i=0;i<2;i++) {
    g_autoptr(ESource) scratch=records_test_source(registry,kinds[i],g_getenv("CWC_TEST_DAV_URL")!=NULL);
    g_autoptr(ESource) source=e_source_registry_ref_source(registry,e_source_get_uid(scratch)); g_assert_nonnull(source);
    g_autoptr(CwcSourceSettings) before=cwc_source_settings_read(registry,source); g_assert_false(before->calendar); g_assert_cmpstr(before->extension,==,cwc_record_extension(kinds[i])); g_assert_false(e_source_has_extension(source,E_SOURCE_EXTENSION_CALENDAR));
    GtkWidget *accounts=cwc_accounts_open(NULL,NULL,NULL); g_object_ref_sink(accounts); ready(accounts); choose(accounts,source); gtk_button_clicked(GTK_BUTTON(widget(accounts,"accounts-settings"))); pump(); GtkWidget *dialog=properties(); g_object_ref_sink(dialog);
    if(g_getenv("CWC_TEST_LOCALEDIR")) { g_assert_cmpstr(gtk_window_get_title(GTK_WINDOW(dialog)),==,i==0 ? "任务列表设置":"日志列表设置"); }
    if(before->remote) {
      g_assert_true(before->connection_editable);
      gtk_entry_set_text(GTK_ENTRY(widget(dialog,"source-url")),"file:///invalid-calendar"); gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_ACCEPT); ready(widget(dialog,"source-form")); g_assert_true(gtk_widget_get_visible(dialog)); g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(widget(dialog,"source-error"))),!=,"");
      gtk_entry_set_text(GTK_ENTRY(widget(dialog,"source-url")),before->url); gtk_spin_button_set_value(GTK_SPIN_BUTTON(widget(dialog,"source-refresh-minutes")),17); gtk_spin_button_set_value(GTK_SPIN_BUTTON(widget(dialog,"source-timeout")),45);
    }
    gtk_entry_set_text(GTK_ENTRY(widget(dialog,"source-name")),i==0 ? "Task source ✓":"Journal source ✓"); GdkRGBA color; g_assert_true(gdk_rgba_parse(&color,"#ad3152")); gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(widget(dialog,"source-color")),&color);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(widget(dialog,"source-default")),TRUE); gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(widget(dialog,"source-selected")),FALSE); gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(widget(dialog,"source-enabled")),FALSE);
    screenshot(dialog,i);
    gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_ACCEPT); gint64 until=g_get_monotonic_time()+15*G_USEC_PER_SEC; while(gtk_widget_get_visible(dialog) && g_get_monotonic_time()<until) { pump(); g_usleep(1000); } g_assert_false(gtk_widget_get_visible(dialog)); g_object_unref(dialog); ready(accounts);
    g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,source); g_assert_false(settings->enabled); g_assert_false(settings->selected); g_assert_true(settings->default_calendar); g_assert_cmpstr(settings->color,==,"#ad3152"); g_assert_false(e_source_has_extension(source,E_SOURCE_EXTENSION_CALENDAR));
    if(before->remote) { g_assert_cmpuint(settings->refresh_minutes,==,17); g_assert_cmpuint(settings->timeout,==,45); g_assert_cmpstr(settings->url,==,before->url); gchar *password=NULL; g_assert_true(e_source_lookup_password_sync(source,NULL,&password,&error)); g_assert_no_error(error); g_assert_cmpstr(password,==,g_getenv("CWC_TEST_DAV_PASSWORD")); g_free(password); }
    g_autoptr(ESource) event_default=e_source_registry_ref_default_calendar(registry); g_assert_true(e_source_equal(original_default,event_default));
    settings->enabled=TRUE; settings->selected=TRUE; g_assert_true(cwc_source_settings_save(registry,source,settings,NULL,&error)); g_assert_no_error(error);
    GtkWidget *records=cwc_records_open(NULL); g_object_ref_sink(records); record_ready(records); if(i==1) { gtk_combo_box_set_active(GTK_COMBO_BOX(widget(records,"records-kind")),1); record_ready(records); }
    g_assert_cmpstr(gtk_combo_box_get_active_id(GTK_COMBO_BOX(widget(records,"records-source"))),==,e_source_get_uid(source)); gtk_widget_destroy(records); g_object_unref(records);
    choose(accounts,source); gtk_button_clicked(GTK_BUTTON(widget(accounts,"accounts-toggle"))); ready(accounts); g_autoptr(CwcSourceSettings) hidden=cwc_source_settings_read(registry,source); g_assert_false(hidden->selected); g_assert_true(hidden->enabled);
    records=cwc_records_open(NULL); g_object_ref_sink(records); record_ready(records); if(i==1) { gtk_combo_box_set_active(GTK_COMBO_BOX(widget(records,"records-kind")),1); record_ready(records); }
    g_assert_false(gtk_combo_box_set_active_id(GTK_COMBO_BOX(widget(records,"records-source")),e_source_get_uid(source))); gtk_widget_destroy(records); g_object_unref(records);
    choose(accounts,source); gtk_button_clicked(GTK_BUTTON(widget(accounts,"accounts-toggle"))); ready(accounts);
    settings->default_calendar=FALSE; g_assert_true(cwc_source_settings_save(registry,source,settings,NULL,&error)); g_assert_no_error(error); g_autoptr(ESource) fallback=cwc_source_ref_default(registry,cwc_record_extension(kinds[i])); g_assert_false(e_source_equal(fallback,source));
    if(g_getenv("CWC_TEST_DAV_URL")) {
      g_autoptr(ECalClient) client=cwc_records_connect(source,kinds[i],NULL,&error); g_assert_no_error(error); g_autoptr(ICalComponent) entry=cwc_record_new(kinds[i]); g_assert_true(cwc_records_write(client,kinds[i],entry,NULL,NULL,&error)); g_assert_no_error(error);
    }
    g_autoptr(GPtrArray) cache_rows=g_ptr_array_new_with_free_func((GDestroyNotify)cwc_record_free);
    g_assert_true(cwc_records_cache_store(e_source_get_uid(source),"https://removed.invalid/list/","fixture",kinds[i],cache_rows,FALSE,g_get_monotonic_time(),NULL,&error));g_assert_no_error(error);
    choose(accounts,source); g_idle_add(confirm,NULL); gtk_button_clicked(GTK_BUTTON(widget(accounts,"accounts-remove"))); ready(accounts); g_assert_null(e_source_registry_ref_source(registry,e_source_get_uid(source)));
    g_assert_null(cwc_records_cache_read(e_source_get_uid(source),"https://removed.invalid/list/","fixture",kinds[i],NULL,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND);g_clear_error(&error);
    g_assert_false(cwc_records_cache_store(e_source_get_uid(source),"https://removed.invalid/list/","fixture",kinds[i],cache_rows,FALSE,g_get_monotonic_time(),NULL,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND);g_clear_error(&error);
    if(g_getenv("CWC_TEST_DAV_URL")) {
      g_autoptr(ESource) restored=cwc_records_create_dav(registry,"Server retained",g_object_get_data(G_OBJECT(scratch),"records-test-url"),g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD"),kinds[i],NULL,&error); g_assert_no_error(error); g_autoptr(ECalClient) client=cwc_records_connect(restored,kinds[i],NULL,&error); g_assert_no_error(error); g_autoptr(GPtrArray) entries=cwc_records_load(client,kinds[i],NULL,&error); g_assert_no_error(error); g_assert_cmpuint(entries->len,==,1);
    }
    gtk_widget_destroy(accounts); g_object_unref(accounts);
  }
}
int main(int argc,char **argv) { g_assert_cmpstr(g_getenv("CWC_TEST_ISOLATED"),==,"1"); gtk_test_init(&argc,&argv,NULL); const gchar *locale=g_getenv("CWC_TEST_LOCALEDIR"); if(locale) { g_assert_nonnull(setlocale(LC_ALL,"")); bindtextdomain("clock-with-caldav",locale); bind_textdomain_codeset("clock-with-caldav","UTF-8"); } g_test_add_func("/record-sources/settings-defaults-and-removal",workflow); return g_test_run(); }
