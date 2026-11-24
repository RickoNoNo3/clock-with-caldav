/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "screenshot.h"
#include "app/transfer.h"
#include "backends/import.h"
#include "backends/transfer.h"
#include "backends/replay.h"
#include "backends/edit.h"
#include "calendar/import.h"
#include "import-fixture.h"
#include <locale.h>
#include <libintl.h>
#include <string.h>
static void pump(guint ms) { gint64 until=g_get_monotonic_time()+ms*1000; do { while(g_main_context_iteration(NULL,FALSE)); g_usleep(1000); } while(g_get_monotonic_time()<until); }
static GtkWidget *named(GtkWidget *root,const gchar *name) { if(!g_strcmp0(gtk_widget_get_name(root),name)) return root; if(!GTK_IS_CONTAINER(root)) return NULL; GList *children=gtk_container_get_children(GTK_CONTAINER(root)); GtkWidget *found=NULL; for(GList *it=children;it && !found;it=it->next) found=named(it->data,name); g_list_free(children); return found; }
static GtkWidget *window(const gchar *name) { GList *windows=gtk_window_list_toplevels(); GtkWidget *found=NULL; for(GList *it=windows;it;it=it->next) if(!g_strcmp0(gtk_widget_get_name(it->data),name)) found=it->data; g_list_free(windows); g_assert_nonnull(found); return found; }
static void shot(GtkWidget *widget,const gchar *name) {
  const gchar *dir=g_getenv("CWC_TEST_ARTIFACTS"); if(!dir) return; gtk_widget_queue_draw(widget); gdk_window_invalidate_rect(gtk_widget_get_window(widget),NULL,TRUE); pump(180);
  gint w,h; gtk_window_get_size(GTK_WINDOW(widget),&w,&h); g_autoptr(GdkPixbuf) image=cwc_test_pixbuf_from_window(gtk_widget_get_window(widget),0,0,w,h); g_autofree gchar *filename=g_strdup_printf("%s%s.png",name,g_getenv("CWC_TEST_LOCALEDIR")?"-zh":""),*path=g_build_filename(dir,filename,NULL); g_autoptr(GError) error=NULL; g_assert_true(gdk_pixbuf_save(image,path,"png",&error,NULL)); g_assert_no_error(error);
}
static void submit(GtkWidget *dialog) { g_object_ref(dialog); gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_ACCEPT); gint64 until=g_get_monotonic_time()+15*G_TIME_SPAN_SECOND; while(gtk_widget_get_visible(dialog) && g_get_monotonic_time()<until) pump(10); if(gtk_widget_get_visible(dialog)) g_test_message("Transfer: %s",gtk_label_get_text(GTK_LABEL(named(dialog,"transfer-status")))); g_assert_false(gtk_widget_get_visible(dialog)); g_object_unref(dialog); }
static void batch(ESourceRegistry *registry) { g_autoptr(GError) error=NULL; CwcReplayResult *r=cwc_replay_batch(registry,NULL,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(r->completed,==,1); g_assert_cmpuint(r->failed,==,0); g_free(r); }
static void workflow(void) {
  g_autoptr(GError) error=NULL; g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error);
  g_autoptr(ESource) from=cwc_calendar_create_local(registry,"Transfer source",NULL,&error); g_assert_no_error(error);
  const gchar *url=g_getenv("CWC_TEST_DAV_URL"); g_autoptr(ESource) to=url ? cwc_calendar_create_dav(registry,"Transfer target",url,g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD"),NULL,&error) : cwc_calendar_create_local(registry,"Transfer target",NULL,&error); g_assert_no_error(error);
  g_autoptr(ECalClient) source=cwc_calendar_connect(from,NULL,&error); g_assert_no_error(error); g_autoptr(ECalClient) target=cwc_calendar_connect(to,NULL,&error); g_assert_no_error(error);
  g_autoptr(GPtrArray) resources=cwc_ical_import_parse(import_fixture,strlen(import_fixture),&error); g_assert_no_error(error);
  g_autoptr(CwcPending) seed=cwc_import_pending(e_source_get_uid(from),resources->pdata[0],&error); g_assert_no_error(error); g_assert_true(cwc_import_apply(source,seed,NULL,&error)); g_assert_no_error(error);
  CwcCalendar a={.uid=(gchar *)e_source_get_uid(from),.name="Transfer source",.writable=TRUE},b={.uid=(gchar *)e_source_get_uid(to),.name="Transfer target",.writable=TRUE};
  g_autoptr(GPtrArray) calendars=g_ptr_array_new(); g_ptr_array_add(calendars,&a); g_ptr_array_add(calendars,&b); CwcSnapshot snapshot={.calendars=calendars};
  g_autoptr(ICalComponent) identity=cwc_ical_resource_identity(resources->pdata[0]); CwcEvent event={.calendar_uid=a.uid,.component=identity};
  GtkWidget *parent=gtk_window_new(GTK_WINDOW_TOPLEVEL); g_object_ref_sink(parent); gtk_widget_show(parent);
  GtkWidget *editor=cwc_editor_open(GTK_WINDOW(parent),&snapshot,&event,NULL,NULL,NULL); gtk_entry_set_text(GTK_ENTRY(named(editor,"event-title")),"Unsaved transfer text");
  gtk_button_clicked(GTK_BUTTON(named(editor,"event-copy-series"))); pump(100); GtkWidget *dialog=window("calendar-transfer"); g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(named(dialog,"transfer-target")),b.uid)); shot(dialog,"copy-calendar"); submit(dialog);
  g_autoptr(GPtrArray) list=cwc_outbox_list(NULL,&error); g_assert_no_error(error); g_assert_cmpuint(list->len,==,1); CwcPending *copy=list->pdata[0]; g_assert_null(copy->move_calendar); g_assert_true(copy->copy); g_assert_cmpstr(i_cal_component_get_uid(copy->draft),!=,"import-recurring"); g_assert_cmpstr(i_cal_component_get_summary(copy->draft),!=,"Unsaved transfer text"); batch(registry);
  g_autoptr(CwcFamily) copied=cwc_calendar_family_read(target,i_cal_component_get_uid(copy->draft),NULL,&error); g_assert_no_error(error); g_assert_cmpuint(copied->family->len,==,2);
  gtk_button_clicked(GTK_BUTTON(named(editor,"event-move-series"))); pump(100); dialog=window("calendar-transfer"); g_assert_false(gtk_combo_box_set_active_id(GTK_COMBO_BOX(named(dialog,"transfer-target")),a.uid)); g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(named(dialog,"transfer-target")),b.uid)); shot(dialog,"move-calendar"); submit(dialog);
  g_clear_pointer(&list,g_ptr_array_unref); list=cwc_outbox_list(NULL,&error); g_assert_no_error(error); g_assert_cmpuint(list->len,==,1); CwcPending *move=list->pdata[0]; g_assert_nonnull(move->move_calendar);
  g_autoptr(GDateTime) range_start=g_date_time_new_utc(2026,3,1,0,0,0),range_end=g_date_time_add_days(range_start,4);
  g_autoptr(GPtrArray) preview=cwc_calendar_query_pending(source,g_date_time_to_unix(range_start),g_date_time_to_unix(range_end),list,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(preview->len,>,0);
  for(guint k=0;k<preview->len;k++) { CwcEvent *item=preview->pdata[k]; g_assert_cmpstr(item->pending_id,==,move->id); }
  dialog=cwc_editor_recover(GTK_WINDOW(parent),&snapshot,move,NULL,NULL); g_assert_cmpstr(gtk_widget_get_name(dialog),==,"calendar-transfer-review"); g_assert_nonnull(named(dialog,"transfer-resource")); shot(dialog,"move-calendar-review");
  GtkWidget *other=cwc_editor_recover(GTK_WINDOW(parent),&snapshot,move,NULL,NULL); g_assert_false(gtk_widget_get_sensitive(named(other,"transfer-confirm"))); gtk_widget_destroy(other);
  submit(dialog); batch(registry);
  g_autoptr(CwcFamily) gone=cwc_calendar_family_read(source,"import-recurring",NULL,&error); g_assert_no_error(error); g_assert_cmpuint(gone->family->len,==,0);
  g_autoptr(CwcFamily) moved=cwc_calendar_family_read(target,"import-recurring",NULL,&error); g_assert_no_error(error); g_assert_cmpuint(moved->family->len,==,2); g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(editor,"event-title"))),==,"Unsaved transfer text"); gtk_widget_destroy(editor);
  /* Keeping calendars discards only the pending record. */
  g_autoptr(CwcPending) keep=cwc_transfer_prepare(target,a.uid,"import-recurring",TRUE,NULL,&error); g_assert_no_error(error); g_assert_true(cwc_outbox_store(NULL,keep,&error)); g_assert_no_error(error);
  dialog=cwc_editor_recover(GTK_WINDOW(parent),&snapshot,keep,NULL,NULL); g_object_ref(dialog); gtk_button_clicked(GTK_BUTTON(named(dialog,"transfer-keep"))); gint64 until=g_get_monotonic_time()+5*G_TIME_SPAN_SECOND; while(gtk_widget_get_visible(dialog) && g_get_monotonic_time()<until) pump(10); g_assert_false(gtk_widget_get_visible(dialog)); g_object_unref(dialog);
  g_clear_pointer(&list,g_ptr_array_unref); list=cwc_outbox_list(NULL,&error); g_assert_no_error(error); g_assert_cmpuint(list->len,==,0);
  a.writable=FALSE; editor=cwc_editor_open(GTK_WINDOW(parent),&snapshot,&event,NULL,NULL,NULL); g_assert_true(gtk_widget_get_sensitive(named(editor,"event-copy-series"))); g_assert_false(gtk_widget_get_sensitive(named(editor,"event-move-series"))); gtk_widget_destroy(editor);
  GtkWidget *draft=cwc_editor_open(GTK_WINDOW(parent),&snapshot,NULL,NULL,NULL,NULL); g_assert_false(gtk_widget_get_sensitive(named(draft,"event-copy-series"))); g_assert_false(gtk_widget_get_sensitive(named(draft,"event-move-series"))); gtk_widget_destroy(draft);
  dialog=cwc_transfer_open(GTK_WINDOW(parent),&snapshot,b.uid,"import-recurring",FALSE,NULL,NULL); g_object_ref(dialog); gtk_widget_destroy(parent); pump(100); g_assert_false(gtk_widget_get_visible(dialog)); g_object_unref(dialog); g_object_unref(parent);
}
int main(int argc,char **argv) { gtk_test_init(&argc,&argv,NULL); const gchar *locale=g_getenv("CWC_TEST_LOCALEDIR"); if(locale) { g_assert_nonnull(setlocale(LC_ALL,"")); bindtextdomain("clock-with-caldav",locale); bind_textdomain_codeset("clock-with-caldav","UTF-8"); g_assert_cmpstr(g_dgettext("clock-with-caldav","Move saved series"),==,"移动已保存系列"); } g_test_add_func("/transfer-ui/editor-and-recovery",workflow); return g_test_run(); }
