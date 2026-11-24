/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "screenshot.h"
#include "app/window.h"
#include "app/import.h"
#include "backends/import.h"
#include "backends/replay.h"
#include "backends/edit.h"
#include "calendar/import.h"
#include "import-fixture.h"
#include <glib/gstdio.h>
#include <locale.h>
#include <libintl.h>
#define T(s) g_dgettext("clock-with-caldav",s)
static guint loads;
static void pump(guint ms) { gint64 end=g_get_monotonic_time()+ms*1000; do { while(g_main_context_iteration(NULL,FALSE)); g_usleep(1000); } while(g_get_monotonic_time()<end); }
static GtkWidget *named(GtkWidget *root,const gchar *name) {
  if(GTK_IS_MENU_BUTTON(root)) {GtkWidget *menu=GTK_WIDGET(gtk_menu_button_get_popup(GTK_MENU_BUTTON(root)));GtkWidget *item=menu ? named(menu,name):NULL;if(item) return item;}
 if(!g_strcmp0(gtk_widget_get_name(root),name)) return root; if(!GTK_IS_CONTAINER(root)) return NULL; GList *children=gtk_container_get_children(GTK_CONTAINER(root)); GtkWidget *found=NULL; for(GList *it=children;it&&!found;it=it->next) found=named(it->data,name); g_list_free(children); return found; }
static GtkWidget *window(const gchar *name) { GList *all=gtk_window_list_toplevels(); GtkWidget *found=NULL; for(GList *it=all;it;it=it->next) if(!g_strcmp0(gtk_widget_get_name(it->data),name)) found=it->data; g_list_free(all); g_assert_nonnull(found); return found; }
static void loaded(GtkWidget *widget G_GNUC_UNUSED,gpointer data G_GNUC_UNUSED) { loads++; }
static void wait_load(guint before) { gint64 end=g_get_monotonic_time()+10*G_TIME_SPAN_SECOND; while(loads<=before && g_get_monotonic_time()<end) pump(10); g_assert_cmpuint(loads,>,before); pump(100); }
static guint rows(GtkWidget *dialog) { GList *all=gtk_container_get_children(GTK_CONTAINER(named(dialog,"ical-import-series"))); guint size=g_list_length(all); g_list_free(all); return size; }
static void preview(GtkWidget *dialog,const gchar *file) { GtkWidget *chooser=named(dialog,"ical-import-file"); g_assert_true(gtk_file_chooser_set_filename(GTK_FILE_CHOOSER(chooser),file)); g_signal_emit_by_name(chooser,"file-set"); gtk_dialog_response(GTK_DIALOG(dialog),1001); gint64 end=g_get_monotonic_time()+5*G_TIME_SPAN_SECOND; while(rows(dialog)!=2 && g_get_monotonic_time()<end) pump(10); g_assert_cmpuint(rows(dialog),==,2); }
static GPtrArray *records(guint expected) { gint64 end=g_get_monotonic_time()+5*G_TIME_SPAN_SECOND; do { g_autoptr(GError) error=NULL; GPtrArray *all=cwc_outbox_list(NULL,&error); g_assert_no_error(error); if(all->len==expected) return all; g_ptr_array_unref(all); pump(10); } while(g_get_monotonic_time()<end); g_error("Expected %u import records",expected); return NULL; }
static void select_row(GtkWidget *dialog,guint index) { GtkListBox *list=GTK_LIST_BOX(named(dialog,"ical-import-series")); gtk_list_box_unselect_all(list); GtkListBoxRow *row=gtk_list_box_get_row_at_index(list,index); g_assert_nonnull(row); gtk_list_box_select_row(list,row); }
static gchar *buffer(GtkWidget *review) { GtkTextBuffer *b=gtk_text_view_get_buffer(GTK_TEXT_VIEW(named(review,"import-review-text"))); GtkTextIter a,z; gtk_text_buffer_get_bounds(b,&a,&z); return gtk_text_buffer_get_text(b,&a,&z,FALSE); }
static void retry(GtkWidget *review,gint response) { g_object_ref(review); gtk_dialog_response(GTK_DIALOG(review),response); gint64 end=g_get_monotonic_time()+15*G_TIME_SPAN_SECOND; while(gtk_widget_get_visible(review) && g_get_monotonic_time()<end) pump(10); if(gtk_widget_get_visible(review)) g_test_message("Review status: %s",gtk_label_get_text(GTK_LABEL(named(review,"import-review-status")))); g_assert_false(gtk_widget_get_visible(review)); g_object_unref(review); }
static GtkWidget *pending_event(GtkWidget *root,const gchar *uid) { CwcEvent *event=g_object_get_data(G_OBJECT(root),"event"); if(event && event->pending_id && !g_strcmp0(i_cal_component_get_uid(event->component),uid)) return root; if(!GTK_IS_CONTAINER(root)) return NULL; GList *children=gtk_container_get_children(GTK_CONTAINER(root)); GtkWidget *found=NULL; for(GList *it=children;it&&!found;it=it->next) found=pending_event(it->data,uid); g_list_free(children); return found; }
static void shot(GtkWidget *dialog,const gchar *name) { const gchar *dir=g_getenv("CWC_TEST_ARTIFACTS"); if(!dir) return; gtk_widget_queue_draw(dialog); gdk_window_invalidate_rect(gtk_widget_get_window(dialog),NULL,TRUE); pump(100); gint width,height; gtk_window_get_size(GTK_WINDOW(dialog),&width,&height); g_autoptr(GdkPixbuf) image=cwc_test_pixbuf_from_window(gtk_widget_get_window(dialog),0,0,width,height); g_autofree gchar *path=g_build_filename(dir,name,NULL); g_assert_true(gdk_pixbuf_save(image,path,"png",NULL,NULL)); }
static void workflow(void) {
  g_autoptr(GError) error=NULL; g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error); const gchar *url=g_getenv("CWC_TEST_DAV_URL");
  g_autoptr(ESource) source=url ? cwc_calendar_create_dav(registry,"Import target",url,g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD"),NULL,&error) : cwc_calendar_create_local(registry,"Import target",NULL,&error); g_assert_no_error(error);
  g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error); g_assert_no_error(error);
  g_autoptr(ESource) readonly=NULL;
  if(url) { readonly=cwc_calendar_create_dav(registry,"Read-only import target",url,"readonly","calendar-test-password",NULL,&error); g_assert_no_error(error); }
  g_autofree gchar *directory=g_dir_make_tmp("cwc-import-ui-XXXXXX",&error),*file=g_build_filename(directory,"events.ics",NULL),*invalid_file=g_build_filename(directory,"invalid.ics",NULL); g_assert_no_error(error);
  g_assert_true(g_file_set_contents(file,import_fixture,-1,&error)); g_assert_no_error(error); g_assert_true(g_file_set_contents(invalid_file,"broken",-1,&error)); g_assert_no_error(error);
  g_autoptr(GtkApplication) app=gtk_application_new("org.xfce.ClockWithCalDAV.ImportTest",G_APPLICATION_NON_UNIQUE); g_assert_true(g_application_register(G_APPLICATION(app),NULL,&error)); g_assert_no_error(error);
  GtkWidget *main=cwc_window_new(app); g_object_ref(main); g_assert_false(gtk_widget_get_sensitive(named(main,"calendar-import-open"))); g_signal_connect(main,"calendar-loaded",G_CALLBACK(loaded),NULL); cwc_window_set_date(CWC_WINDOW(main),"2026-03-01"); cwc_window_set_view(CWC_WINDOW(main),0); gtk_widget_show_all(main); wait_load(0);
  gtk_menu_item_activate(GTK_MENU_ITEM(named(main,"calendar-import-open"))); GtkWidget *dialog=window("ical-import"); preview(dialog,file); g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(named(dialog,"ical-import-calendar")),e_source_get_uid(source)));
  gint64 access_until=g_get_monotonic_time()+5*G_TIME_SPAN_SECOND; while(!g_strcmp0(gtk_label_get_text(GTK_LABEL(named(dialog,"ical-import-access"))),T("Checking calendar permissions…")) && g_get_monotonic_time()<access_until) pump(10);
  if(readonly) { g_assert_false(gtk_combo_box_set_active_id(GTK_COMBO_BOX(named(dialog,"ical-import-calendar")),e_source_get_uid(readonly))); g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(named(dialog,"ical-import-calendar")),e_source_get_uid(source))); }
  shot(dialog,g_getenv("CWC_TEST_LOCALEDIR") ? "import-preview-zh.png" : "import-preview.png"); select_row(dialog,0); guint before=loads; gtk_dialog_response(GTK_DIALOG(dialog),1002); g_autoptr(GPtrArray) queued=records(1); wait_load(before);
  CwcPending *pending=queued->pdata[0]; g_assert_nonnull(pending->resource); g_assert_cmpint(i_cal_component_count_components(pending->resource,I_CAL_VEVENT_COMPONENT),==,2);
  GtkWidget *event=pending_event(main,"import-recurring"); g_assert_nonnull(event); gtk_button_clicked(GTK_BUTTON(event)); GtkWidget *review=window("import-review"); g_autofree gchar *original=buffer(review); g_assert_nonnull(strstr(original,"X-EXCEPTION:preserved")); g_assert_null(strstr(original,"cwc-pending-"));
  GtkTextBuffer *raw=gtk_text_view_get_buffer(GTK_TEXT_VIEW(named(review,"import-review-text"))); gtk_text_buffer_set_text(raw,"broken",-1); gtk_dialog_response(GTK_DIALOG(review),1001); pump(150);
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(named(review,"import-review-status"))),==,T("Choose one complete UTF-8 VCALENDAR file")); g_autofree gchar *kept=buffer(review); g_assert_cmpstr(kept,==,"broken");
  gtk_text_buffer_set_text(raw,original,-1); shot(review,g_getenv("CWC_TEST_LOCALEDIR") ? "import-review-zh.png" : "import-review.png"); retry(review,1001); g_clear_pointer(&queued,g_ptr_array_unref); queued=records(0);
  g_autoptr(CwcFamily) family=cwc_calendar_family_read(client,"import-recurring",NULL,&error); g_assert_no_error(error); g_assert_cmpuint(family->family->len,==,2);
  GtkWidget *chooser=named(dialog,"ical-import-file"); g_assert_true(gtk_file_chooser_set_filename(GTK_FILE_CHOOSER(chooser),invalid_file)); g_signal_emit_by_name(chooser,"file-set"); gtk_dialog_response(GTK_DIALOG(dialog),1001); pump(150); g_assert_cmpuint(rows(dialog),==,0); g_assert_false(gtk_widget_get_sensitive(named(dialog,"ical-import-queue")));
  preview(dialog,file); select_row(dialog,0);
  g_autoptr(ICalComponent) changed=cwc_component_clone(family->calendar),identity=cwc_ical_resource_identity(changed); i_cal_component_set_summary(identity,"Existing import target"); g_assert_true(cwc_calendar_family_write(client,"import-recurring",changed,family->revision,NULL,&error)); g_assert_no_error(error);
  gtk_dialog_response(GTK_DIALOG(dialog),1002); g_clear_pointer(&queued,g_ptr_array_unref); queued=records(1); pending=queued->pdata[0];
  review=cwc_editor_recover(GTK_WINDOW(main),NULL,pending,NULL,NULL); gtk_dialog_response(GTK_DIALOG(review),1001); pump(300); g_assert_true(gtk_widget_get_visible(review)); g_assert_nonnull(strstr(gtk_label_get_text(GTK_LABEL(named(review,"import-review-status"))),T("An event with this UID already exists. Review the import or create a copy.")));
  retry(review,1002); g_clear_pointer(&queued,g_ptr_array_unref); queued=records(0);
  g_clear_pointer(&family,cwc_family_free); family=cwc_calendar_family_read(client,"import-recurring",NULL,&error); g_assert_no_error(error); g_clear_object(&identity); identity=cwc_ical_resource_identity(family->calendar); g_assert_cmpstr(i_cal_component_get_summary(identity),==,"Existing import target");
  GSList *all=NULL; g_assert_true(e_cal_client_get_object_list_sync(client,"#t",&all,NULL,&error)); g_assert_no_error(error); guint copies=0; gchar *copy_uid=NULL;
  for(GSList *it=all;it;it=it->next) if(g_strcmp0(i_cal_component_get_uid(it->data),"import-recurring")) { const gchar *uid=i_cal_component_get_uid(it->data); if(!copy_uid) copy_uid=g_strdup(uid); g_assert_cmpstr(uid,==,copy_uid); copies++; }
  g_slist_free_full(all,g_object_unref); g_free(copy_uid); g_assert_cmpuint(copies,==,2);
  preview(dialog,file); select_row(dialog,1); gtk_dialog_response(GTK_DIALOG(dialog),1002); g_clear_pointer(&queued,g_ptr_array_unref); queued=records(1); pending=queued->pdata[0]; g_assert_cmpstr(i_cal_component_get_uid(pending->draft),==,"import-all-day");
  GtkWidget *closing=cwc_import_open(GTK_WINDOW(main),NULL,NULL,NULL); gpointer weak=closing; g_object_add_weak_pointer(G_OBJECT(closing),&weak);
  g_assert_true(gtk_file_chooser_set_filename(GTK_FILE_CHOOSER(named(closing,"ical-import-file")),file)); gtk_dialog_response(GTK_DIALOG(closing),1001);
  gtk_widget_destroy(main); g_object_unref(main); gint64 until=g_get_monotonic_time()+3*G_TIME_SPAN_SECOND; while(weak && g_get_monotonic_time()<until) pump(10); g_assert_null(weak); pump(150); CwcReplayResult *result=cwc_replay_batch(registry,NULL,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(result->completed,==,1); g_free(result);
  g_clear_pointer(&family,cwc_family_free); family=cwc_calendar_family_read(client,"import-all-day",NULL,&error); g_assert_no_error(error); g_clear_object(&identity); identity=cwc_ical_resource_identity(family->calendar); g_autoptr(ICalTime) start=i_cal_component_get_dtstart(identity),end=i_cal_component_get_dtend(identity); g_assert_true(i_cal_time_is_date(start)); g_assert_cmpint(i_cal_time_get_day(end),==,6);
  g_unlink(file); g_unlink(invalid_file); g_rmdir(directory);
}
int main(int argc,char **argv) { gtk_test_init(&argc,&argv,NULL);cwc_test_prepare_ui_environment(); const gchar *locale=g_getenv("CWC_TEST_LOCALEDIR"); if(locale) { g_assert_nonnull(setlocale(LC_ALL,"")); bindtextdomain("clock-with-caldav",locale); bind_textdomain_codeset("clock-with-caldav","UTF-8"); g_assert_cmpstr(T("Import iCalendar file"),==,"导入 iCalendar 文件"); } g_test_add_func("/import-ui/preview-select-recover-and-copy",workflow); return g_test_run(); }
