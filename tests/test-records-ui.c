/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "screenshot.h"
#include "app/records.h"
#include "app/record-review.h"
#include "app/pending.h"
#include "app/attachment-editor.h"
#include <glib/gstdio.h>
#include "records-fixture.h"
#include "backends/records-pending.h"
#include "service/synchronization.h"
#include "calendar/watch.h"
#include <libintl.h>
#include <locale.h>
#include <gio/gunixsocketaddress.h>
static const gchar *program;
static void pump(void) { while(g_main_context_iteration(NULL,FALSE)); }
static GtkWidget *find(GtkWidget *root,const gchar *name) {
  if(!g_strcmp0(gtk_widget_get_name(root),name)) return root;
  if(GTK_IS_CONTAINER(root)) { GList *children=gtk_container_get_children(GTK_CONTAINER(root)); GtkWidget *found=NULL; for(GList *it=children;it && !found;it=it->next) found=find(it->data,name); g_list_free(children); return found; } return NULL;
}
static GtkWidget *widget(GtkWidget *root,const gchar *name) { GtkWidget *w=find(root,name); g_assert_nonnull(w); return w; }
static void ready(GtkWidget *dialog) {
  gint64 start=g_get_monotonic_time(),until=start+(g_getenv("CWC_TEST_WRITE_STATS") ? 45:15)*G_USEC_PER_SEC;
  do {pump();if(gtk_widget_get_sensitive(widget(dialog,"records-refresh"))) {
    if(g_get_monotonic_time()-start>15*G_USEC_PER_SEC) g_test_message("Records operation became ready after %.1f seconds: %s",(g_get_monotonic_time()-start)/(double)G_USEC_PER_SEC,gtk_label_get_text(GTK_LABEL(widget(dialog,"records-status"))));
    return;
  }g_usleep(1000);} while(g_get_monotonic_time()<until);
  g_error("Records operation remained busy for %.1f seconds: %s",(g_get_monotonic_time()-start)/(double)G_USEC_PER_SEC,gtk_label_get_text(GTK_LABEL(widget(dialog,"records-status"))));
}
static void click(GtkWidget *dialog,const gchar *name) { ready(dialog); if(g_getenv("CWC_TEST_WRITE_STATS")) g_test_message("Records operation: %s",name); gtk_button_clicked(GTK_BUTTON(widget(dialog,name))); ready(dialog); }
static gboolean confirm(gpointer data) { GList *windows=gtk_window_list_toplevels(); gboolean found=FALSE; for(GList *it=windows;it;it=it->next) if(GTK_IS_MESSAGE_DIALOG(it->data) && gtk_widget_get_visible(it->data)) { gtk_dialog_response(GTK_DIALOG(it->data),GPOINTER_TO_INT(data)); found=TRUE; } g_list_free(windows); return found ? G_SOURCE_REMOVE:G_SOURCE_CONTINUE; }
static void choose_first(GtkWidget *dialog) { GtkListBox *list=GTK_LIST_BOX(widget(dialog,"records-list")); GtkListBoxRow *row=gtk_list_box_get_row_at_index(list,0); g_assert_nonnull(row); gtk_list_box_select_row(list,row); pump(); }
static void set_title(GtkWidget *dialog,const gchar *value) { gtk_notebook_set_current_page(GTK_NOTEBOOK(widget(dialog,"records-pages")),0); pump(); g_assert_true(gtk_widget_is_sensitive(widget(dialog,"records-title"))); gtk_entry_set_text(GTK_ENTRY(widget(dialog,"records-title")),value); }
static void screenshot(GtkWidget *dialog,const gchar *name) { const gchar *dir=g_getenv("CWC_TEST_ARTIFACT_DIR"); if(!dir) return; gint64 until=g_get_monotonic_time()+250000; while(g_get_monotonic_time()<until) { pump(); g_usleep(1000); } gint w,h; gtk_window_get_size(GTK_WINDOW(dialog),&w,&h); g_autoptr(GdkPixbuf) image=cwc_test_pixbuf_from_window(gtk_widget_get_window(dialog),0,0,w,h); g_autofree gchar *localized=g_getenv("CWC_TEST_LOCALEDIR") ? g_strdup_printf("%.*s-zh.png",(gint)strlen(name)-4,name):g_strdup(name); g_autofree gchar *path=g_build_filename(dir,localized,NULL); g_autoptr(GError) error=NULL; g_assert_true(gdk_pixbuf_save(image,path,"png",&error,NULL)); g_assert_no_error(error); }
static void embed(GtkWidget *dialog) {
  g_autoptr(GError) error=NULL; g_autofree gchar *path=g_build_filename(g_get_user_runtime_dir(),"record-attachment.bin",NULL); g_assert_true(g_file_set_contents(path,"record bytes",12,&error)); g_assert_no_error(error); g_autoptr(GFile) file=g_file_new_for_path(path);
  CwcAttachmentEditor *editor=CWC_ATTACHMENT_EDITOR(gtk_bin_get_child(GTK_BIN(widget(dialog,"records-attachments")))); cwc_attachment_editor_add_file(editor,file); GtkWidget *button=widget(dialog,"attachment-add-file"); gint64 until=g_get_monotonic_time()+5*G_USEC_PER_SEC; while(!gtk_widget_get_sensitive(button) && g_get_monotonic_time()<until) { pump(); g_usleep(1000); } g_assert_true(gtk_widget_get_sensitive(button)); g_remove(path);
}
static void check_attachment(ICalComponent *comp) { g_autoptr(ICalProperty) property=i_cal_component_get_first_property(comp,I_CAL_ATTACH_PROPERTY); g_assert_nonnull(property); g_autoptr(GError) error=NULL; g_autoptr(GBytes) data=cwc_attachment_data(property,&error); g_assert_no_error(error); gsize size=0; const gchar *bytes=g_bytes_get_data(data,&size); g_assert_cmpmem(bytes,size,"record bytes",12); }
static void workflow(void) {
  g_autoptr(GError) error=NULL; g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error);
  g_autoptr(ESource) source=records_test_source(registry,I_CAL_VTODO_COMPONENT,g_getenv("CWC_TEST_DAV_URL")!=NULL); g_assert_no_error(error);
  g_autoptr(ECalClient) client=cwc_records_connect(source,I_CAL_VTODO_COMPONENT,NULL,&error); g_assert_no_error(error);
  GtkWidget *dialog=cwc_records_open(NULL); g_object_ref_sink(dialog); ready(dialog);
  if(g_getenv("CWC_TEST_LOCALEDIR")) { g_assert_cmpstr(gtk_window_get_title(GTK_WINDOW(dialog)),==,"任务与日志"); g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(widget(dialog,"records-new"))),==,"新建条目"); }
  g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(widget(dialog,"records-source")),e_source_get_uid(source))); ready(dialog);
  click(dialog,"records-new"); set_title(dialog,"完成任务 ✓"); gtk_spin_button_set_value(GTK_SPIN_BUTTON(widget(dialog,"records-percent")),42);
  gtk_entry_set_text(GTK_ENTRY(widget(dialog,"records-start")),"2030-01-02"); gtk_entry_set_text(GTK_ENTRY(widget(dialog,"records-due")),"2030-01-01"); click(dialog,"records-save"); g_assert_true(gtk_widget_get_sensitive(widget(dialog,"records-save")));
  gtk_entry_set_text(GTK_ENTRY(widget(dialog,"records-due")),"2030-01-03"); embed(dialog); click(dialog,"records-save");
  g_autoptr(GPtrArray) saved=cwc_records_load(client,I_CAL_VTODO_COMPONENT,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(saved->len,==,1);
  g_autoptr(ICalComponent) comp=cwc_record_component(saved->pdata[0],I_CAL_VTODO_COMPONENT); g_assert_cmpstr(i_cal_component_get_summary(comp),==,"完成任务 ✓"); check_attachment(comp);
  choose_first(dialog);
  g_autoptr(ICalComponent) external=cwc_component_clone(((CwcRecord *)saved->pdata[0])->calendar),external_part=cwc_record_primary(external,I_CAL_VTODO_COMPONENT); i_cal_component_set_summary(external_part,"External task title");
  g_assert_true(cwc_records_write(client,I_CAL_VTODO_COMPONENT,external,saved->pdata[0],NULL,&error)); g_assert_no_error(error);
  set_title(dialog,"Concurrent draft"); click(dialog,"records-save"); g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(widget(dialog,"records-title"))),==,"Concurrent draft"); g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(widget(dialog,"records-status"))),!=,"");
  g_autoptr(GPtrArray) pending=cwc_outbox_list(NULL,&error);g_assert_no_error(error);g_assert_cmpuint(pending->len,==,1);g_assert_true(((CwcPending *)pending->pdata[0])->blocked);
  g_autoptr(GPtrArray) untouched=cwc_records_load(client,I_CAL_VTODO_COMPONENT,NULL,&error);g_assert_no_error(error);g_autoptr(ICalComponent) server=cwc_record_component(untouched->pdata[0],I_CAL_VTODO_COMPONENT);g_assert_cmpstr(i_cal_component_get_summary(server),==,"External task title");
  g_timeout_add(10,confirm,GINT_TO_POINTER(GTK_RESPONSE_OK));click(dialog,"records-discard-pending");choose_first(dialog);g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(widget(dialog,"records-title"))),==,"External task title");
  GtkListBoxRow *visible=gtk_list_box_get_row_at_index(GTK_LIST_BOX(widget(dialog,"records-list")),0);
  gtk_entry_set_text(GTK_ENTRY(widget(dialog,"records-search")),"missing search word"); g_signal_emit_by_name(widget(dialog,"records-search"),"search-changed"); pump(); g_assert_false(gtk_widget_get_child_visible(GTK_WIDGET(visible)));
  gtk_entry_set_text(GTK_ENTRY(widget(dialog,"records-search")),"EXTERNAL"); g_signal_emit_by_name(widget(dialog,"records-search"),"search-changed"); pump(); g_assert_true(gtk_widget_get_child_visible(GTK_WIDGET(visible)));
  gtk_entry_set_text(GTK_ENTRY(widget(dialog,"records-search")),""); g_signal_emit_by_name(widget(dialog,"records-search"),"search-changed");
  choose_first(dialog); set_title(dialog,"Draft retained"); g_timeout_add(10,confirm,GINT_TO_POINTER(GTK_RESPONSE_CANCEL)); click(dialog,"records-refresh"); g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(widget(dialog,"records-title"))),==,"Draft retained");
  g_timeout_add(10,confirm,GINT_TO_POINTER(GTK_RESPONSE_CANCEL)); gtk_combo_box_set_active(GTK_COMBO_BOX(widget(dialog,"records-kind")),1); pump(); g_assert_cmpint(gtk_combo_box_get_active(GTK_COMBO_BOX(widget(dialog,"records-kind"))),==,0);
  g_timeout_add(10,confirm,GINT_TO_POINTER(GTK_RESPONSE_CANCEL)); gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CLOSE); g_assert_true(gtk_widget_get_visible(dialog));
  g_autofree gchar *completed=g_strdup_printf("%d",I_CAL_STATUS_COMPLETED); gtk_combo_box_set_active_id(GTK_COMBO_BOX(widget(dialog,"records-state")),completed); click(dialog,"records-save"); choose_first(dialog);
  g_autoptr(GPtrArray) done=cwc_records_load(client,I_CAL_VTODO_COMPONENT,NULL,&error); g_assert_no_error(error); g_autoptr(ICalComponent) finished=cwc_record_component(done->pdata[0],I_CAL_VTODO_COMPONENT); g_assert_cmpint(i_cal_component_get_status(finished),==,I_CAL_STATUS_COMPLETED); g_autoptr(ICalProperty) stamp=i_cal_component_get_first_property(finished,I_CAL_COMPLETED_PROPERTY); g_assert_nonnull(stamp);
  screenshot(dialog,"records-tasks.png");
  set_title(dialog,"Advanced resource title"); gtk_notebook_set_current_page(GTK_NOTEBOOK(widget(dialog,"records-pages")),1); pump();
  GtkTextBuffer *advanced=gtk_text_view_get_buffer(GTK_TEXT_VIEW(widget(dialog,"records-ical"))); GtkTextIter a,z; gtk_text_buffer_get_bounds(advanced,&a,&z); g_autofree gchar *advanced_text=gtk_text_buffer_get_text(advanced,&a,&z,FALSE); g_assert_nonnull(strstr(advanced_text,"Advanced resource title"));
  g_autoptr(ICalComponent) full=i_cal_component_new_from_string(advanced_text),primary=cwc_record_primary(full,I_CAL_VTODO_COMPONENT); g_autoptr(ICalProperty) extra=i_cal_property_new_x("complete resource"); i_cal_property_set_x_name(extra,"X-RECORD-UI"); i_cal_component_add_property(primary,extra); g_autofree gchar *wire=cwc_component_serialize(full); gtk_text_buffer_set_text(advanced,wire,-1); g_assert_false(gtk_widget_get_sensitive(widget(dialog,"records-title"))); click(dialog,"records-save"); choose_first(dialog);
  g_autoptr(GPtrArray) roundtrip=cwc_records_load(client,I_CAL_VTODO_COMPONENT,NULL,&error); g_assert_no_error(error); g_autoptr(ICalComponent) returned=cwc_record_component(roundtrip->pdata[0],I_CAL_VTODO_COMPONENT); g_autofree gchar *retained=e_cal_util_component_dup_x_property(returned,"X-RECORD-UI"); g_assert_cmpstr(retained,==,"complete resource");
  GtkTextBuffer *raw=gtk_text_view_get_buffer(GTK_TEXT_VIEW(widget(dialog,"records-ical"))); gtk_text_buffer_set_text(raw,"invalid calendar data",-1); click(dialog,"records-save"); g_assert_true(gtk_widget_get_sensitive(widget(dialog,"records-save"))); g_assert_nonnull(strstr(gtk_label_get_text(GTK_LABEL(widget(dialog,"records-status"))),"UID"));
  g_timeout_add(10,confirm,GINT_TO_POINTER(GTK_RESPONSE_OK)); click(dialog,"records-refresh"); choose_first(dialog); g_timeout_add(10,confirm,GINT_TO_POINTER(GTK_RESPONSE_CANCEL)); click(dialog,"records-delete");
  g_assert_nonnull(gtk_list_box_get_row_at_index(GTK_LIST_BOX(widget(dialog,"records-list")),0)); g_timeout_add(10,confirm,GINT_TO_POINTER(GTK_RESPONSE_OK)); click(dialog,"records-delete"); g_assert_null(gtk_list_box_get_row_at_index(GTK_LIST_BOX(widget(dialog,"records-list")),0));
  gtk_combo_box_set_active(GTK_COMBO_BOX(widget(dialog,"records-kind")),1); ready(dialog);
  if(g_getenv("CWC_TEST_DAV_URL")) {
    g_autoptr(ESource) journal=records_test_source(registry,I_CAL_VJOURNAL_COMPONENT,TRUE);
    click(dialog,"records-refresh"); g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(widget(dialog,"records-source")),e_source_get_uid(journal))); ready(dialog);
  } else click(dialog,"records-local");
  click(dialog,"records-new"); set_title(dialog,"Journal entry"); embed(dialog); click(dialog,"records-save"); choose_first(dialog); screenshot(dialog,"records-journal.png");
  g_autoptr(ESource) journal_source=e_source_registry_ref_source(registry,gtk_combo_box_get_active_id(GTK_COMBO_BOX(widget(dialog,"records-source")))); g_autoptr(ECalClient) journal_client=cwc_records_connect(journal_source,I_CAL_VJOURNAL_COMPONENT,NULL,&error); g_assert_no_error(error); g_autoptr(GPtrArray) journals=cwc_records_load(journal_client,I_CAL_VJOURNAL_COMPONENT,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(journals->len,==,1); g_autoptr(ICalComponent) journal_comp=cwc_record_component(journals->pdata[0],I_CAL_VJOURNAL_COMPONENT); check_attachment(journal_comp);
  if(g_getenv("CWC_TEST_DAV_URL")) {
    g_autoptr(ESource) readonly=cwc_records_create_dav(registry,"Read-only tasks",g_object_get_data(G_OBJECT(source),"records-test-url"),"readonly","calendar-test-password",I_CAL_VTODO_COMPONENT,NULL,&error); g_assert_no_error(error);
    gtk_combo_box_set_active(GTK_COMBO_BOX(widget(dialog,"records-kind")),0); ready(dialog); click(dialog,"records-refresh");
    g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(widget(dialog,"records-source")),e_source_get_uid(readonly))); ready(dialog);
    g_assert_false(gtk_widget_get_sensitive(widget(dialog,"records-new"))); g_assert_false(gtk_widget_get_sensitive(widget(dialog,"records-save"))); g_assert_false(gtk_widget_get_sensitive(widget(dialog,"records-delete")));
  }
  gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CLOSE); g_object_unref(dialog);
  GtkWidget *parent=gtk_window_new(GTK_WINDOW_TOPLEVEL); dialog=cwc_records_open(GTK_WINDOW(parent)); g_object_ref_sink(dialog); gtk_widget_destroy(parent); gint64 until=g_get_monotonic_time()+500000; while(g_get_monotonic_time()<until) { pump(); g_usleep(1000); } g_object_unref(dialog);
}
static void control(const gchar *command) {
  g_autoptr(GError) error = NULL; g_autoptr(GSocketClient) client = g_socket_client_new(); g_socket_client_set_timeout(client, 15);
  g_autoptr(GSocketAddress) address = g_unix_socket_address_new(g_getenv("CWC_TEST_DAV_CONTROL"));
  g_autoptr(GSocketConnection) connection = g_socket_client_connect(client, G_SOCKET_CONNECTABLE(address), NULL, &error); g_assert_no_error(error);
  g_autofree gchar *request = g_strconcat(command, "\n", NULL); gsize written;
  g_assert_true(g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(connection)), request, strlen(request), &written, NULL, &error)); g_assert_no_error(error);
  g_autoptr(GDataInputStream) input = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(connection)));
  g_autofree gchar *response = g_data_input_stream_read_line(input, NULL, NULL, &error); g_assert_no_error(error); g_assert_cmpstr(response, ==, "OK");
}
static void offline_view(void) {
  if(!g_getenv("CWC_TEST_DAV_CONTROL")) {g_test_skip("Controlled private CalDAV fixture required");return;}
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  const ICalComponentKind kinds[]={I_CAL_VTODO_COMPONENT,I_CAL_VJOURNAL_COMPONENT};
  for(guint i=0;i<G_N_ELEMENTS(kinds);i++) {
    ICalComponentKind kind=kinds[i];g_autoptr(ESource) source=records_test_source(registry,kind,TRUE);
    g_autoptr(ECalClient) client=cwc_records_connect(source,kind,NULL,&error);g_assert_no_error(error);
    g_autoptr(ICalComponent) calendar=cwc_record_new(kind);g_autoptr(ICalComponent) comp=cwc_record_primary(calendar,kind);i_cal_component_set_summary(comp,"Saved list entry ✓");
    g_assert_true(cwc_records_write(client,kind,calendar,NULL,NULL,&error));g_assert_no_error(error);
    GtkWidget *dialog=cwc_records_open(NULL);g_object_ref_sink(dialog);ready(dialog);
    if(kind==I_CAL_VJOURNAL_COMPONENT) {gtk_combo_box_set_active(GTK_COMBO_BOX(widget(dialog,"records-kind")),1);ready(dialog);}
    g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(widget(dialog,"records-source")),e_source_get_uid(source)));ready(dialog);
    control("stop");click(dialog,"records-refresh");choose_first(dialog);
    const gchar *status=gtk_label_get_text(GTK_LABEL(widget(dialog,"records-status")));
    g_assert_nonnull(strstr(status,g_getenv("CWC_TEST_LOCALEDIR") ? "离线副本":"Showing a saved copy"));
    g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(widget(dialog,"records-title"))),==,"Saved list entry ✓");
    screenshot(dialog,kind==I_CAL_VTODO_COMPONENT ? "records-offline-tasks.png":"records-offline-journal.png");
    set_title(dialog,"First offline draft");click(dialog,"records-save");
    g_autoptr(GPtrArray) first=cwc_outbox_list(NULL,&error);g_assert_no_error(error);g_assert_cmpuint(first->len,==,1);g_autofree gchar *operation=g_strdup(((CwcPending *)first->pdata[0])->id);
    set_title(dialog,"Retained offline draft");click(dialog,"records-save");
    g_autoptr(GPtrArray) last=cwc_outbox_list(NULL,&error);g_assert_no_error(error);g_assert_cmpuint(last->len,==,1);g_assert_cmpstr(((CwcPending *)last->pdata[0])->id,==,operation);
    g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(widget(dialog,"records-title"))),==,"Retained offline draft");
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(widget(dialog,"records-status"))),!=,"");
    gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CLOSE);g_assert_false(gtk_widget_get_visible(dialog));g_object_unref(dialog);
    /* A new manager and client read the durable snapshot while the server is stopped. */
    dialog=cwc_records_open(NULL);g_object_ref_sink(dialog);ready(dialog);
    if(kind==I_CAL_VJOURNAL_COMPONENT) {gtk_combo_box_set_active(GTK_COMBO_BOX(widget(dialog,"records-kind")),1);ready(dialog);}
    g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(widget(dialog,"records-source")),e_source_get_uid(source)));ready(dialog);choose_first(dialog);
    g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(widget(dialog,"records-title"))),==,"Retained offline draft");
    control("start");g_autoptr(CwcSynchronization) synchronization=cwc_synchronization_new(registry);
    gint64 until=g_get_monotonic_time()+25*G_USEC_PER_SEC;gboolean completed=FALSE;
    while(!completed && g_get_monotonic_time()<until) {pump();g_autoptr(GPtrArray) operations=cwc_outbox_list(NULL,&error);g_assert_no_error(error);completed=operations->len==0;if(!completed) g_usleep(10000);}
    g_assert_true(completed);g_autoptr(GPtrArray) actual=cwc_records_load(client,kind,NULL,&error);g_assert_no_error(error);g_autoptr(ICalComponent) uploaded=cwc_record_component(actual->pdata[0],kind);g_assert_cmpstr(i_cal_component_get_summary(uploaded),==,"Retained offline draft");
    click(dialog,"records-refresh");choose_first(dialog);
    g_assert_null(strstr(gtk_label_get_text(GTK_LABEL(widget(dialog,"records-status"))),g_getenv("CWC_TEST_LOCALEDIR") ? "离线副本":"Showing a saved copy"));
    gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CLOSE);g_object_unref(dialog);
  }
}
static void review_ready(GtkWidget *dialog) {
  GtkWidget *reload=gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog),1001);gint64 until=g_get_monotonic_time()+15*G_USEC_PER_SEC;
  while(!gtk_widget_get_sensitive(reload) && g_get_monotonic_time()<until) {pump();g_usleep(1000);}g_assert_true(gtk_widget_get_sensitive(reload));pump();
}
static void review_contains(GtkWidget *dialog,const gchar *name,const gchar *value) {
  GtkTextBuffer *buffer=gtk_text_view_get_buffer(GTK_TEXT_VIEW(widget(dialog,name)));GtkTextIter a,z;gtk_text_buffer_get_bounds(buffer,&a,&z);g_autofree gchar *text=gtk_text_buffer_get_text(buffer,&a,&z,FALSE);g_assert_nonnull(strstr(text,value));
}
static void pending_review(void) {
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  const ICalComponentKind kinds[]={I_CAL_VTODO_COMPONENT,I_CAL_VJOURNAL_COMPONENT};
  for(guint i=0;i<2;i++) {
    ICalComponentKind kind=kinds[i];g_autoptr(ESource) source=records_test_source(registry,kind,g_getenv("CWC_TEST_DAV_URL")!=NULL);
    g_autoptr(ECalClient) client=cwc_records_connect(source,kind,NULL,&error);g_assert_no_error(error);
    g_autoptr(ICalComponent) calendar=cwc_record_new(kind),part=cwc_record_primary(calendar,kind);i_cal_component_set_summary(part,"Original resource title");
    g_assert_true(cwc_records_write(client,kind,calendar,NULL,NULL,&error));g_assert_no_error(error);
    g_autoptr(GPtrArray) rows=cwc_records_load(client,kind,NULL,&error);g_assert_no_error(error);
    g_autoptr(ICalComponent) draft=cwc_component_clone(((CwcRecord *)rows->pdata[0])->calendar),draft_part=cwc_record_primary(draft,kind);i_cal_component_set_summary(draft_part,"Reviewed draft title");
    g_autoptr(CwcPending) pending=cwc_records_pending_new(client,kind,draft,rows->pdata[0],&error);g_assert_no_error(error);g_assert_true(cwc_outbox_store(NULL,pending,&error));g_assert_no_error(error);
    g_autoptr(ICalComponent) external=cwc_component_clone(((CwcRecord *)rows->pdata[0])->calendar),external_part=cwc_record_primary(external,kind);i_cal_component_set_summary(external_part,"First external version");
    g_assert_true(cwc_records_write(client,kind,external,rows->pdata[0],NULL,&error));g_assert_no_error(error);
    GtkWidget *dialog=cwc_record_review_open(NULL,pending->id,pending->generation);g_object_ref_sink(dialog);review_ready(dialog);
    review_contains(dialog,"record-review-original","Original resource title");review_contains(dialog,"record-review-draft","Reviewed draft title");review_contains(dialog,"record-review-current","First external version");
    CwcReplayResult *busy=cwc_replay_batch(registry,NULL,NULL,&error);g_assert_no_error(error);g_assert_cmpuint(busy->busy,==,1);g_free(busy);
    g_clear_pointer(&rows,g_ptr_array_unref);rows=cwc_records_load(client,kind,NULL,&error);g_assert_no_error(error);i_cal_component_set_summary(external_part,"Second external version");
    g_assert_true(cwc_records_write(client,kind,external,rows->pdata[0],NULL,&error));g_assert_no_error(error);
    g_timeout_add(10,confirm,GINT_TO_POINTER(GTK_RESPONSE_OK));gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY);review_ready(dialog);
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(widget(dialog,"record-review-status"))),!=,"");
    g_clear_pointer(&rows,g_ptr_array_unref);rows=cwc_records_load(client,kind,NULL,&error);g_assert_no_error(error);g_autoptr(ICalComponent) still_external=cwc_record_component(rows->pdata[0],kind);g_assert_cmpstr(i_cal_component_get_summary(still_external),==,"Second external version");
    gtk_dialog_response(GTK_DIALOG(dialog),1001);review_ready(dialog);review_contains(dialog,"record-review-current","Second external version");
    screenshot(dialog,kind==I_CAL_VTODO_COMPONENT ? "record-review-task.png":"record-review-journal.png");
    g_timeout_add(10,confirm,GINT_TO_POINTER(GTK_RESPONSE_CANCEL));gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY);review_ready(dialog);
    g_clear_pointer(&rows,g_ptr_array_unref);rows=cwc_records_load(client,kind,NULL,&error);g_assert_no_error(error);
    g_autoptr(ICalComponent) metadata=cwc_component_clone(((CwcRecord *)rows->pdata[0])->calendar),metadata_part=cwc_record_primary(metadata,kind);i_cal_component_set_sequence(metadata_part,i_cal_component_get_sequence(metadata_part)+10);
    g_assert_true(cwc_records_write(client,kind,metadata,rows->pdata[0],NULL,&error));g_assert_no_error(error);
    g_timeout_add(10,confirm,GINT_TO_POINTER(GTK_RESPONSE_OK));gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY);review_ready(dialog);
    g_clear_pointer(&rows,g_ptr_array_unref);rows=cwc_records_load(client,kind,NULL,&error);g_assert_no_error(error);g_autoptr(ICalComponent) metadata_server=cwc_record_component(rows->pdata[0],kind);g_assert_cmpstr(i_cal_component_get_summary(metadata_server),==,"Second external version");
    gtk_dialog_response(GTK_DIALOG(dialog),1001);review_ready(dialog);
    g_timeout_add(10,confirm,GINT_TO_POINTER(GTK_RESPONSE_OK));gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY);review_ready(dialog);g_assert_true(cwc_record_review_changed(dialog));
    g_autoptr(GPtrArray) queued=cwc_outbox_list(NULL,&error);g_assert_no_error(error);g_assert_cmpuint(queued->len,==,0);
    g_clear_pointer(&rows,g_ptr_array_unref);rows=cwc_records_load(client,kind,NULL,&error);g_assert_no_error(error);g_autoptr(ICalComponent) replaced=cwc_record_component(rows->pdata[0],kind);g_assert_cmpstr(i_cal_component_get_summary(replaced),==,"Reviewed draft title");
    gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CLOSE);g_object_unref(dialog);
    g_autoptr(CwcPending) deleted=cwc_records_pending_new(client,kind,NULL,rows->pdata[0],&error);g_assert_no_error(error);g_assert_true(cwc_outbox_store(NULL,deleted,&error));g_assert_no_error(error);
    g_assert_true(cwc_records_write(client,kind,NULL,rows->pdata[0],NULL,&error));g_assert_no_error(error);
    dialog=cwc_record_review_open(NULL,deleted->id,deleted->generation);g_object_ref_sink(dialog);review_ready(dialog);
    if(!g_getenv("CWC_TEST_LOCALEDIR")) g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY))),==,"Confirm deletion");
    g_timeout_add(10,confirm,GINT_TO_POINTER(GTK_RESPONSE_OK));gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY);review_ready(dialog);g_assert_true(cwc_record_review_changed(dialog));gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CLOSE);g_object_unref(dialog);
    g_autoptr(CwcPending) next=cwc_records_pending_new(client,kind,draft,NULL,&error);g_assert_no_error(error);g_assert_true(cwc_outbox_store(NULL,next,&error));g_assert_no_error(error);
    GtkWidget *parent=gtk_window_new(GTK_WINDOW_TOPLEVEL);dialog=cwc_record_review_open(GTK_WINDOW(parent),next->id,next->generation);g_object_ref_sink(dialog);gtk_widget_destroy(parent);
    gint64 until=g_get_monotonic_time()+500000;while(g_get_monotonic_time()<until) {pump();g_usleep(1000);}g_assert_false(gtk_widget_get_visible(dialog));g_object_unref(dialog);
    g_assert_true(cwc_records_pending_discard(next->id,next->generation,&error));g_assert_no_error(error);
  }
}
static gboolean row_has(GtkWidget *dialog,const gchar *uid,const gchar *title,gboolean pending) {
  GList *rows=gtk_container_get_children(GTK_CONTAINER(widget(dialog,"records-list")));gboolean found=FALSE;
  for(GList *it=rows;it;it=it->next) {CwcRecord *r=g_object_get_data(G_OBJECT(it->data),"record");if(g_strcmp0(r->uid,uid)) continue;
    g_autofree gchar *wire=cwc_component_serialize(r->calendar);found=(!title || strstr(wire,title)) && (!!r->pending_id==pending);
  }g_list_free(rows);return found;
}
static void wait_row(GtkWidget *dialog,const gchar *uid,const gchar *title,gboolean present,gboolean pending) {
  gint64 until=g_get_monotonic_time()+15*G_USEC_PER_SEC;
  while(row_has(dialog,uid,title,pending)!=present && g_get_monotonic_time()<until) {pump();g_usleep(1000);}
  g_assert_cmpint(row_has(dialog,uid,title,pending),==,present);ready(dialog);
}
static void live_refresh(ECalClient *client) {if(!g_getenv("CWC_TEST_DAV_URL")) return;g_autoptr(GError) error=NULL;g_assert_true(e_client_refresh_sync(E_CLIENT(client),NULL,&error));g_assert_no_error(error);}
static void live_updates(void) {
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  const ICalComponentKind kinds[]={I_CAL_VTODO_COMPONENT,I_CAL_VJOURNAL_COMPONENT};
  for(guint i=0;i<2;i++) {
    ICalComponentKind kind=kinds[i];g_autoptr(ESource) source=records_test_source(registry,kind,g_getenv("CWC_TEST_DAV_URL")!=NULL);
    g_autoptr(ECalClient) client=cwc_records_connect(source,kind,NULL,&error);g_assert_no_error(error);
    g_autoptr(ICalComponent) calendar=cwc_record_new(kind),part=cwc_record_primary(calendar,kind);i_cal_component_set_summary(part,"Live original");
    CwcPending entry={.record_kind=kind,.calendar_uid=(gchar *)e_source_get_uid(source),.draft=part};
    GtkWidget *dialog=cwc_records_open_pending(NULL,&entry);g_object_ref_sink(dialog);ready(dialog);
    g_autoptr(CwcCalendarWatch) watch=cwc_calendar_watch_new_for_kind(kind),shared=cwc_calendar_watch_new_for_kind(kind),events=cwc_calendar_watch_new();g_assert_true(watch==shared);g_assert_true(watch!=events);
    gint64 until=g_get_monotonic_time()+10*G_USEC_PER_SEC;while(!cwc_calendar_watch_ready(watch,e_source_get_uid(source)) && g_get_monotonic_time()<until) {pump();g_usleep(1000);}g_assert_true(cwc_calendar_watch_ready(watch,e_source_get_uid(source)));
    g_assert_true(cwc_records_write(client,kind,calendar,NULL,NULL,&error));g_assert_no_error(error);live_refresh(client);
    wait_row(dialog,i_cal_component_get_uid(part),"Live original",TRUE,FALSE);choose_first(dialog);set_title(dialog,"Unsaved live draft");
    g_autoptr(GPtrArray) rows=cwc_records_load(client,kind,NULL,&error);g_assert_no_error(error);i_cal_component_set_summary(part,"Live externally modified");
    g_assert_true(cwc_records_write(client,kind,calendar,rows->pdata[0],NULL,&error));g_assert_no_error(error);live_refresh(client);
    wait_row(dialog,i_cal_component_get_uid(part),"Live externally modified",TRUE,FALSE);g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(widget(dialog,"records-title"))),==,"Unsaved live draft");
    GtkTextBuffer *raw=gtk_text_view_get_buffer(GTK_TEXT_VIEW(widget(dialog,"records-ical")));gtk_text_buffer_set_text(raw,"invalid retained draft",-1);
    g_clear_pointer(&rows,g_ptr_array_unref);rows=cwc_records_load(client,kind,NULL,&error);g_assert_no_error(error);
    g_assert_true(cwc_records_write(client,kind,NULL,rows->pdata[0],NULL,&error));g_assert_no_error(error);live_refresh(client);
    wait_row(dialog,i_cal_component_get_uid(part),NULL,FALSE,FALSE);GtkTextIter a,z;gtk_text_buffer_get_bounds(raw,&a,&z);g_autofree gchar *text=gtk_text_buffer_get_text(raw,&a,&z,FALSE);g_assert_cmpstr(text,==,"invalid retained draft");g_assert_true(gtk_text_buffer_get_modified(raw));
    g_autoptr(ESource) registered=e_source_registry_ref_source(registry,e_source_get_uid(source));g_assert_nonnull(registered);e_source_set_enabled(registered,FALSE);g_assert_true(e_source_write_sync(registered,NULL,&error));g_assert_no_error(error);
    until=g_get_monotonic_time()+10*G_USEC_PER_SEC;while(!GPOINTER_TO_INT(g_object_get_data(G_OBJECT(dialog),"readonly")) && g_get_monotonic_time()<until) {pump();g_usleep(1000);}ready(dialog);g_assert_false(gtk_widget_get_sensitive(widget(dialog,"records-save")));g_assert_cmpstr(gtk_combo_box_get_active_id(GTK_COMBO_BOX(widget(dialog,"records-source"))),==,e_source_get_uid(source));
    e_source_set_enabled(registered,TRUE);g_assert_true(e_source_write_sync(registered,NULL,&error));g_assert_no_error(error);
    until=g_get_monotonic_time()+10*G_USEC_PER_SEC;while(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(dialog),"readonly")) && g_get_monotonic_time()<until) {pump();g_usleep(1000);}ready(dialog);g_assert_true(gtk_widget_get_sensitive(widget(dialog,"records-save")));
    g_timeout_add(10,confirm,GINT_TO_POINTER(GTK_RESPONSE_OK));click(dialog,"records-refresh");
    g_autoptr(CwcPending) pending=cwc_records_pending_new(client,kind,calendar,NULL,&error);g_assert_no_error(error);g_assert_true(cwc_outbox_store(NULL,pending,&error));g_assert_no_error(error);
    wait_row(dialog,i_cal_component_get_uid(part),"Live externally modified",TRUE,TRUE);
    CwcReplayResult *replayed=cwc_replay_batch(registry,NULL,NULL,&error);g_assert_no_error(error);g_assert_cmpuint(replayed->completed,==,1);g_free(replayed);
    wait_row(dialog,i_cal_component_get_uid(part),"Live externally modified",TRUE,FALSE);
    if(g_getenv("CWC_TEST_DAV_URL")) {
      choose_first(dialog);set_title(dialog,"Connection-bound live draft");
      ESourceAuthentication *auth=e_source_get_extension(registered,E_SOURCE_EXTENSION_AUTHENTICATION);g_autofree gchar *original_user=e_source_authentication_dup_user(auth);e_source_authentication_set_user(auth,"readonly");g_assert_true(e_source_write_sync(registered,NULL,&error));g_assert_no_error(error);
      until=g_get_monotonic_time()+15*G_USEC_PER_SEC;
      const gchar *notice=g_getenv("CWC_TEST_LOCALEDIR") ? "列表的连接已改变":"The list connection changed";
      while(!strstr(gtk_label_get_text(GTK_LABEL(widget(dialog,"records-status"))),notice) && g_get_monotonic_time()<until) {pump();g_usleep(1000);}ready(dialog);
      g_assert_nonnull(strstr(gtk_label_get_text(GTK_LABEL(widget(dialog,"records-status"))),notice));g_assert_false(gtk_widget_get_sensitive(widget(dialog,"records-save")));g_assert_false(gtk_widget_get_sensitive(widget(dialog,"record-managed-attachments")));g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(widget(dialog,"records-title"))),==,"Connection-bound live draft");
      g_signal_emit_by_name(widget(dialog,"records-save"),"clicked");ready(dialog);
      g_autoptr(GPtrArray) blocked=cwc_outbox_list(NULL,&error);g_assert_no_error(error);g_assert_cmpuint(blocked->len,==,0);
      e_source_authentication_set_user(auth,original_user);g_assert_true(e_source_write_sync(registered,NULL,&error));g_assert_no_error(error);
      until=g_get_monotonic_time()+15*G_USEC_PER_SEC;while(!gtk_widget_get_sensitive(widget(dialog,"records-save")) && g_get_monotonic_time()<until) {pump();g_usleep(1000);}ready(dialog);g_test_message("Restored connection: %s (readonly %d)",gtk_label_get_text(GTK_LABEL(widget(dialog,"records-status"))),GPOINTER_TO_INT(g_object_get_data(G_OBJECT(dialog),"readonly")));g_assert_true(gtk_widget_get_sensitive(widget(dialog,"records-save")));
      click(dialog,"records-save");
      g_autoptr(GPtrArray) restored=cwc_records_load(client,kind,NULL,&error);g_assert_no_error(error);g_assert_cmpuint(restored->len,==,1);g_autoptr(ICalComponent) restored_part=cwc_record_component(restored->pdata[0],kind);g_assert_cmpstr(i_cal_component_get_summary(restored_part),==,"Connection-bound live draft");
      g_autoptr(GPtrArray) remaining=cwc_outbox_list(NULL,&error);g_assert_no_error(error);g_assert_cmpuint(remaining->len,==,0);
    }
    gtk_widget_destroy(dialog);g_object_unref(dialog);pump();
    dialog=cwc_records_open_pending(NULL,&entry);g_object_ref_sink(dialog);gtk_widget_destroy(dialog);g_object_unref(dialog);pump();
  }
}
static void fault_mode(const gchar *mode) {g_autoptr(GError) error=NULL;g_assert_true(g_file_set_contents(g_getenv("CWC_TEST_SYNC_MODE"),mode,-1,&error));g_assert_no_error(error);}
static guint64 fault_count(const gchar *key) {g_autoptr(GKeyFile) file=g_key_file_new();g_autoptr(GError) error=NULL;g_assert_true(g_key_file_load_from_file(file,g_getenv("CWC_TEST_WRITE_STATS"),G_KEY_FILE_NONE,&error));g_assert_no_error(error);guint64 count=g_key_file_get_uint64(file,"fault",key,&error);g_assert_no_error(error);return count;}
static void saved_error_pending(const gchar *source,const gchar *title,gboolean remove,ICalComponentKind kind,const gchar *code) {
  g_autoptr(GError) error=NULL;g_autoptr(GPtrArray) pending=cwc_outbox_list(NULL,&error);g_assert_no_error(error);g_assert_cmpuint(pending->len,==,1);CwcPending *p=pending->pdata[0];g_assert_cmpstr(p->calendar_uid,==,source);g_assert_cmpint(p->record_kind,==,kind);g_assert_cmpint(p->remove,==,remove);g_assert_false(p->blocked);g_assert_cmpuint(p->attempts,>=,1);g_assert_cmpint(p->retry_at,>,0);g_assert_nonnull(strstr(p->last_error,code));g_assert_cmpstr(i_cal_component_get_summary(p->draft),==,title);g_assert_nonnull(p->record_binding);g_assert_nonnull(p->record_connection);
}
static void error_pending_child_status(const gchar *source,const gchar *title,gboolean remove,ICalComponentKind kind,const gchar *code) {
  saved_error_pending(source,title,remove,kind,code);g_autoptr(GError) error=NULL;gchar *args[]={(gchar *)program,"--check-error-pending",(gchar *)source,(gchar *)title,remove ? "1":"0",kind==I_CAL_VJOURNAL_COMPONENT ? "journal":"task",(gchar *)code,NULL};gint status;g_assert_true(g_spawn_sync(NULL,args,NULL,0,NULL,NULL,NULL,NULL,&status,&error));g_assert_no_error(error);g_assert_true(g_spawn_check_wait_status(status,&error));g_assert_no_error(error);
}
static void error_pending_child(const gchar *source,const gchar *title,gboolean remove,ICalComponentKind kind) {error_pending_child_status(source,title,remove,kind,"500");}
static void recover_server_error(ESourceRegistry *registry) {
  fault_mode("normal");g_autoptr(CwcSynchronization) synchronization=cwc_synchronization_new(registry);gint64 until=g_get_monotonic_time()+60*G_USEC_PER_SEC;gboolean complete=FALSE;
  while(g_get_monotonic_time()<until) {pump();g_autoptr(GError) error=NULL;g_autoptr(GPtrArray) pending=cwc_outbox_list(NULL,&error);g_assert_no_error(error);if(!pending->len) {complete=TRUE;break;}g_usleep(10000);}
  if(!complete) {g_autoptr(GPtrArray) pending=cwc_outbox_list(NULL,NULL);for(guint i=0;pending && i<pending->len;i++) {CwcPending *p=pending->pdata[i];g_test_message("Recovery timeout: attempts=%u blocked=%d remaining=%" G_GINT64_FORMAT " error=%s",p->attempts,p->blocked,p->retry_at-g_get_real_time()/G_USEC_PER_SEC,p->last_error);}}
  g_assert_true(complete);cwc_synchronization_stop(synchronization);
}
/* Keep the real scheduler running while the server rejects consecutive writes.
 * The durable operation identity survives failure accounting and timer wakes. */
static void consecutive_server_errors(ESourceRegistry *registry) {
  g_autoptr(GError) error=NULL;
  g_autoptr(GPtrArray) initial=cwc_outbox_list(NULL,&error);g_assert_no_error(error);g_assert_cmpuint(initial->len,==,1);
  CwcPending *original=initial->pdata[0];g_assert_cmpuint(original->attempts,==,1);
  gint64 now=g_get_real_time()/G_USEC_PER_SEC;
  g_assert_cmpint(original->retry_at,<=,now+5);
  g_autoptr(CwcSynchronization) synchronization=cwc_synchronization_new(registry);
  guint attempts=1;gint64 due=original->retry_at,until=g_get_monotonic_time()+45*G_USEC_PER_SEC;
  while(attempts<3 && g_get_monotonic_time()<until) {
    pump();
    g_autoptr(GPtrArray) pending=cwc_outbox_list(NULL,&error);g_assert_no_error(error);g_assert_cmpuint(pending->len,==,1);
    CwcPending *p=pending->pdata[0];now=g_get_real_time()/G_USEC_PER_SEC;
    g_assert_cmpstr(p->id,==,original->id);g_assert_cmpuint(p->generation,==,original->generation+p->attempts-original->attempts);
    g_assert_cmpstr(i_cal_component_get_uid(p->draft),==,i_cal_component_get_uid(original->draft));
    g_assert_false(p->blocked);g_assert_cmpuint(fault_count("puts"),==,0);
    if(now<due-1) g_assert_cmpuint(p->attempts,==,attempts);
    if(p->attempts!=attempts) {
      g_assert_cmpuint(p->attempts,==,attempts+1);attempts=p->attempts;
      guint delay=attempts==2 ? 10:20;
      g_assert_cmpint(p->retry_at,>=,now+delay-1);g_assert_cmpint(p->retry_at,<=,now+delay);
      g_assert_cmpuint(fault_count("rejected"),==,attempts);due=p->retry_at;
      g_test_message("Consecutive HTTP 500 attempt %u: %u-second durable backoff",attempts,delay);
    }
    g_usleep(10000);
  }
  g_assert_cmpuint(attempts,==,3);cwc_synchronization_stop(synchronization);
}
static GtkWidget *error_manager(ESource *source,ICalComponentKind kind) {GtkWidget *dialog=cwc_records_open(NULL);g_object_ref_sink(dialog);ready(dialog);gtk_combo_box_set_active(GTK_COMBO_BOX(widget(dialog,"records-kind")),kind==I_CAL_VJOURNAL_COMPONENT ? 1:0);ready(dialog);g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(widget(dialog,"records-source")),e_source_get_uid(source)));ready(dialog);return dialog;}
static void error_edit_ready(GtkWidget *dialog) {
  gint64 until=g_get_monotonic_time()+20*G_USEC_PER_SEC;
  while(g_get_monotonic_time()<until) {pump();if(gtk_widget_is_sensitive(widget(dialog,"records-title")) && gtk_widget_get_sensitive(widget(dialog,"records-refresh"))) return;g_usleep(1000);}
  g_error("Recovered record did not become editable: %s",gtk_label_get_text(GTK_LABEL(widget(dialog,"records-status"))));
}
static void server_error_recovery_kind(ICalComponentKind kind) {
  if(!g_getenv("CWC_TEST_WRITE_STATS")) {g_test_skip("Controlled write-failure fixture required");return;}
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) source=records_test_source(registry,kind,TRUE);g_autoptr(ECalClient) client=cwc_records_connect(source,kind,NULL,&error);g_assert_no_error(error);
  GtkWidget *dialog=error_manager(source,kind);click(dialog,"records-new");set_title(dialog,"Retry after server error ✓");fault_mode("put-500");click(dialog,"records-save");error_pending_child(e_source_get_uid(source),"Retry after server error ✓",FALSE,kind);g_assert_cmpuint(fault_count("rejected"),==,1);g_assert_cmpuint(fault_count("puts"),==,0);
  g_autoptr(GPtrArray) absent=cwc_records_load(client,kind,NULL,&error);g_assert_no_error(error);g_assert_cmpuint(absent->len,==,0);screenshot(dialog,kind==I_CAL_VJOURNAL_COMPONENT ? "journal-server-error.png":"records-server-error.png");gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CLOSE);g_object_unref(dialog);
  dialog=error_manager(source,kind);choose_first(dialog);g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(widget(dialog,"records-title"))),==,"Retry after server error ✓");consecutive_server_errors(registry);error_pending_child(e_source_get_uid(source),"Retry after server error ✓",FALSE,kind);recover_server_error(registry);click(dialog,"records-refresh");choose_first(dialog);g_autoptr(GPtrArray) created=cwc_records_load(client,kind,NULL,&error);g_assert_no_error(error);g_assert_cmpuint(created->len,==,1);g_autofree gchar *uid=g_strdup(((CwcRecord *)created->pdata[0])->uid);g_assert_cmpuint(fault_count("puts"),==,1);
  error_edit_ready(dialog);g_test_message("Initial HTTP 500 draft recovered; ready to edit");set_title(dialog,"Committed response failure ✓");fault_mode("put-500-after");click(dialog,"records-save");error_pending_child(e_source_get_uid(source),"Committed response failure ✓",FALSE,kind);g_assert_cmpuint(fault_count("committed_failures"),==,1);g_assert_cmpuint(fault_count("puts"),==,2);
  g_autoptr(GPtrArray) committed=cwc_records_load(client,kind,NULL,&error);g_assert_no_error(error);g_assert_cmpuint(committed->len,==,1);g_assert_cmpstr(((CwcRecord *)committed->pdata[0])->uid,==,uid);g_autoptr(ICalComponent) committed_part=cwc_record_component(committed->pdata[0],kind);g_assert_cmpstr(i_cal_component_get_summary(committed_part),==,"Committed response failure ✓");recover_server_error(registry);g_assert_cmpuint(fault_count("puts"),==,2);click(dialog,"records-refresh");choose_first(dialog);error_edit_ready(dialog);
  fault_mode("delete-500");g_timeout_add(10,confirm,GINT_TO_POINTER(GTK_RESPONSE_OK));click(dialog,"records-delete");error_pending_child(e_source_get_uid(source),"Committed response failure ✓",TRUE,kind);g_assert_cmpuint(fault_count("rejected"),==,4);g_assert_cmpuint(fault_count("deletes"),==,0);recover_server_error(registry);g_assert_cmpuint(fault_count("deletes"),==,1);
  g_autoptr(GPtrArray) empty=cwc_records_load(client,kind,NULL,&error);g_assert_no_error(error);g_assert_cmpuint(empty->len,==,0);click(dialog,"records-refresh");g_assert_null(gtk_list_box_get_row_at_index(GTK_LIST_BOX(widget(dialog,"records-list")),0));gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CLOSE);g_object_unref(dialog);
  g_test_message("HTTP 500 before write, after committed write, and before deletion: durable drafts, independent process reads, background recovery and exactly one server resource verified");
}
static void server_error_recovery(void) {server_error_recovery_kind(I_CAL_VTODO_COMPONENT);}
static void journal_server_error_recovery(void) {server_error_recovery_kind(I_CAL_VJOURNAL_COMPONENT);}
static void rate_limit_recovery_kind(ICalComponentKind kind) {
  if(!g_getenv("CWC_TEST_WRITE_STATS")) {g_test_skip("Controlled write-failure fixture required");return;}
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) source=records_test_source(registry,kind,TRUE);g_autoptr(ECalClient) client=cwc_records_connect(source,kind,NULL,&error);g_assert_no_error(error);
  GtkWidget *dialog=error_manager(source,kind);
  const gchar *modes[]={"put-429","put-503-date"},*codes[]={"429","503"};
  for(guint round=0;round<2;round++) {
    click(dialog,"records-new");set_title(dialog,"Rate limited entry ✓");fault_mode(modes[round]);
    gint64 before=g_get_real_time()/G_USEC_PER_SEC;click(dialog,"records-save");
    error_pending_child_status(e_source_get_uid(source),"Rate limited entry ✓",FALSE,kind,codes[round]);
    g_autoptr(GPtrArray) operations=cwc_outbox_list(NULL,&error);g_assert_no_error(error);g_assert_cmpuint(operations->len,==,1);
    CwcPending *p=operations->pdata[0];gint64 due=p->retry_at;g_assert_cmpint(due,>=,before+20);
    g_autofree gchar *uid=g_strdup(i_cal_component_get_uid(p->draft));g_assert_cmpuint(fault_count("rejected"),==,round+1);
    gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CLOSE);g_object_unref(dialog);
    dialog=error_manager(source,kind);choose_first(dialog);g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(widget(dialog,"records-title"))),==,"Rate limited entry ✓");
    fault_mode("normal");g_autoptr(CwcSynchronization) synchronization=cwc_synchronization_new(registry);
    gboolean complete=FALSE;gint64 until=g_get_monotonic_time()+60*G_USEC_PER_SEC;
    while(g_get_monotonic_time()<until) {
      pump();g_autoptr(GPtrArray) waiting=cwc_outbox_list(NULL,&error);g_assert_no_error(error);
      if(g_get_real_time()/G_USEC_PER_SEC<due-1) {g_assert_cmpuint(waiting->len,==,1);g_assert_cmpuint(fault_count("puts"),==,round);}
      if(!waiting->len) {complete=TRUE;break;}g_usleep(10000);
    }
    g_assert_true(complete);cwc_synchronization_stop(synchronization);g_assert_cmpuint(fault_count("puts"),==,round+1);
    g_autoptr(GPtrArray) rows=cwc_records_load(client,kind,NULL,&error);g_assert_no_error(error);g_assert_cmpuint(rows->len,==,1);g_assert_cmpstr(((CwcRecord *)rows->pdata[0])->uid,==,uid);
    click(dialog,"records-refresh");choose_first(dialog);error_edit_ready(dialog);
    g_timeout_add(10,confirm,GINT_TO_POINTER(GTK_RESPONSE_OK));click(dialog,"records-delete");g_assert_cmpuint(fault_count("deletes"),==,round+1);
    g_autoptr(GPtrArray) empty=cwc_records_load(client,kind,NULL,&error);g_assert_no_error(error);g_assert_cmpuint(empty->len,==,0);
    g_test_message("HTTP %s Retry-After: persistent deadline, independent process read, window reopen, no early PUT, single-resource recovery and deletion verified",codes[round]);
  }
  g_assert_cmpuint(fault_count("committed_failures"),==,0);gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CLOSE);g_object_unref(dialog);
}
static void rate_limit_recovery(void) {rate_limit_recovery_kind(I_CAL_VTODO_COMPONENT);}
static void journal_rate_limit_recovery(void) {rate_limit_recovery_kind(I_CAL_VJOURNAL_COMPONENT);}

static gboolean heartbeat(gpointer data) {(*(guint *)data)++;return G_SOURCE_CONTINUE;}
static void refresh_delay(void) {
  if(!g_getenv("CWC_TEST_WRITE_STATS")) {g_test_skip("Controlled read-delay fixture required");return;}
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) source=records_test_source(registry,I_CAL_VJOURNAL_COMPONENT,TRUE);
  GtkWidget *dialog=error_manager(source,I_CAL_VJOURNAL_COMPONENT);
  guint delay=g_getenv("CWC_TEST_RECORDS_DELAY_SECONDS") ? (guint)g_ascii_strtoull(g_getenv("CWC_TEST_RECORDS_DELAY_SECONDS"),NULL,10):2;g_assert_cmpuint(delay,>=,1);g_assert_cmpuint(delay,<=,10);
  guint beats=0,timer=g_timeout_add(20,heartbeat,&beats);gint64 started=g_get_monotonic_time();fault_mode("delay-records");
  gtk_button_clicked(GTK_BUTTON(widget(dialog,"records-refresh")));g_assert_false(gtk_widget_get_sensitive(widget(dialog,"records-refresh")));ready(dialog);
  g_source_remove(timer);g_assert_cmpint(g_get_monotonic_time()-started,>=,(gint64)delay*G_USEC_PER_SEC);g_assert_cmpuint(beats,>=,20);
  g_test_message("Delayed journal query completed with %u GTK heartbeat callbacks",beats);
  click(dialog,"records-new");g_autoptr(CwcCalendarWatch) watch=cwc_calendar_watch_new_for_kind(I_CAL_VJOURNAL_COMPONENT);
  fault_mode("hold-records");g_signal_emit_by_name(watch,"changed");
  gint64 automatic_until=g_get_monotonic_time()+10*G_USEC_PER_SEC;
  while(!g_file_test(g_getenv("CWC_TEST_SYNC_HOLD"),G_FILE_TEST_EXISTS) && g_get_monotonic_time()<automatic_until) {pump();g_usleep(1000);}
  g_assert_true(g_file_test(g_getenv("CWC_TEST_SYNC_HOLD"),G_FILE_TEST_EXISTS));
  g_assert_false(gtk_widget_get_sensitive(widget(dialog,"records-refresh")));g_assert_false(gtk_widget_get_sensitive(widget(dialog,"records-save")));
  g_assert_true(gtk_widget_is_sensitive(widget(dialog,"records-title")));set_title(dialog,"Typing during automatic refresh ✓");
  fault_mode("normal");ready(dialog);g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(widget(dialog,"records-title"))),==,"Typing during automatic refresh ✓");
  g_test_message("Automatic refresh retained the new editor and text entered while its HTTP query was held");
  g_timeout_add(10,confirm,GINT_TO_POINTER(GTK_RESPONSE_OK));click(dialog,"records-new");
  fault_mode("hold-records");gtk_button_clicked(GTK_BUTTON(widget(dialog,"records-refresh")));
  gint64 until=g_get_monotonic_time()+10*G_USEC_PER_SEC;
  while(!g_file_test(g_getenv("CWC_TEST_SYNC_HOLD"),G_FILE_TEST_EXISTS) && g_get_monotonic_time()<until) {pump();g_usleep(1000);}
  g_assert_true(g_file_test(g_getenv("CWC_TEST_SYNC_HOLD"),G_FILE_TEST_EXISTS));g_assert_false(gtk_widget_get_sensitive(widget(dialog,"records-refresh")));
  GtkWidget *weak=dialog;g_object_add_weak_pointer(G_OBJECT(dialog),(gpointer *)&weak);started=g_get_monotonic_time();
  gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CLOSE);g_object_unref(dialog);
  until=started+5*G_USEC_PER_SEC;while(weak && g_get_monotonic_time()<until) {pump();g_usleep(1000);}g_assert_null(weak);
  g_test_message("Held journal request cancelled and window released after %.3f seconds",(g_get_monotonic_time()-started)/(double)G_USEC_PER_SEC);
  fault_mode("normal");dialog=error_manager(source,I_CAL_VJOURNAL_COMPONENT);g_assert_true(gtk_widget_get_sensitive(widget(dialog,"records-refresh")));
  g_assert_cmpuint(fault_count("puts"),==,0);g_assert_cmpuint(fault_count("deletes"),==,0);
  gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CLOSE);g_object_unref(dialog);
}

static void blank_draft_refresh(void) {
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  const ICalComponentKind kinds[]={I_CAL_VTODO_COMPONENT,I_CAL_VJOURNAL_COMPONENT};
  for(guint i=0;i<G_N_ELEMENTS(kinds);i++) {
    ICalComponentKind kind=kinds[i];g_autoptr(ESource) source=records_test_source(registry,kind,g_getenv("CWC_TEST_DAV_URL")!=NULL);
    g_autoptr(ECalClient) client=cwc_records_connect(source,kind,NULL,&error);g_assert_no_error(error);
    GtkWidget *dialog=error_manager(source,kind);click(dialog,"records-new");
    GtkTextBuffer *buffer=gtk_text_view_get_buffer(GTK_TEXT_VIEW(widget(dialog,"records-ical")));GtkTextIter a,b;gtk_text_buffer_get_bounds(buffer,&a,&b);g_autofree gchar *raw=gtk_text_buffer_get_text(buffer,&a,&b,FALSE);
    g_autoptr(ICalComponent) initial=i_cal_component_new_from_string(raw),part=cwc_record_primary(initial,kind);g_autofree gchar *uid=g_strdup(i_cal_component_get_uid(part));
    g_autoptr(CwcCalendarWatch) watch=cwc_calendar_watch_new_for_kind(kind);g_signal_emit_by_name(watch,"changed");
    gint64 until=g_get_monotonic_time()+G_USEC_PER_SEC;while(g_get_monotonic_time()<until) {pump();g_usleep(1000);}ready(dialog);
    g_assert_true(gtk_widget_is_sensitive(widget(dialog,"records-title")));g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(widget(dialog,"records-title"))),==,"");
    set_title(dialog,"New draft survives refresh ✓");g_signal_emit_by_name(watch,"changed");until=g_get_monotonic_time()+G_USEC_PER_SEC;while(g_get_monotonic_time()<until) {pump();g_usleep(1000);}ready(dialog);
    g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(widget(dialog,"records-title"))),==,"New draft survives refresh ✓");click(dialog,"records-save");
    g_autoptr(GPtrArray) rows=cwc_records_load(client,kind,NULL,&error);g_assert_no_error(error);g_assert_cmpuint(rows->len,==,1);g_assert_cmpstr(((CwcRecord *)rows->pdata[0])->uid,==,uid);
    choose_first(dialog);g_timeout_add(10,confirm,GINT_TO_POINTER(GTK_RESPONSE_OK));click(dialog,"records-delete");
    gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CLOSE);g_object_unref(dialog);
  }
}

int main(int argc,char **argv) { program=argv[0];if(argc==7 && !strcmp(argv[1],"--check-error-pending")) {g_assert_cmpstr(g_getenv("CWC_TEST_ISOLATED"),==,"1");saved_error_pending(argv[2],argv[3],!strcmp(argv[4],"1"),!strcmp(argv[5],"journal") ? I_CAL_VJOURNAL_COMPONENT:I_CAL_VTODO_COMPONENT,argv[6]);return 0;} gtk_test_init(&argc,&argv,NULL); const gchar *locale=g_getenv("CWC_TEST_LOCALEDIR"); if(locale) { g_assert_nonnull(setlocale(LC_ALL,"")); bindtextdomain("clock-with-caldav",locale); bind_textdomain_codeset("clock-with-caldav","UTF-8"); g_assert_cmpstr(g_dgettext("clock-with-caldav","Tasks and journal"),==,"任务与日志"); } g_test_add_func("/records-ui/workflow",workflow);g_test_add_func("/records-ui/live-updates",live_updates);g_test_add_func("/records-ui/offline",offline_view);g_test_add_func("/records-ui/pending-review",pending_review);g_test_add_func("/records-ui/server-error-recovery",server_error_recovery);g_test_add_func("/records-ui/journal-server-error-recovery",journal_server_error_recovery); g_test_add_func("/records-ui/rate-limit-recovery",rate_limit_recovery);g_test_add_func("/records-ui/journal-rate-limit-recovery",journal_rate_limit_recovery); g_test_add_func("/records-ui/refresh-delay",refresh_delay); g_test_add_func("/records-ui/blank-draft-refresh",blank_draft_refresh); return g_test_run(); }
