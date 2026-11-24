/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/records.h"
#include "backends/records-trace.h"
#include "app/record-review.h"
#include "app/attachment-editor.h"
#include "app/managed-attachments.h"
#include "backends/records.h"
#include "backends/records-pending.h"
#include "backends/source-settings.h"
#include "calendar/revision.h"
#include "calendar/watch.h"
#include "calendar/pending-watch.h"
#include <glib/gi18n-lib.h>
typedef struct {
  GtkWidget *dialog,*kind,*sources,*list,*search,*status,*fresh,*save,*remove,*local,*refresh,*form,*title,*description,*state,*percent,*raw,*start,*due,*dates,*attachments,*managed,*discard_pending,*review;
  GCancellable *cancel; GPtrArray *records; ICalComponent *draft; CwcRecord *selected,*pinned;
  CwcCalendarWatch *watch; CwcPendingWatch *pending_watch; guint refresh_timer; gboolean automatic,refresh_needed,modal,background;
  gboolean destroyed,busy,loading,advanced_page; ICalComponentKind type,loaded_type,watch_kind; gchar *loaded_connection,*editor_connection; gchar *source_id,*source_name,*reload_uid,*initial_source;
} Manager;
typedef struct { ICalComponentKind kind; gchar *source,*select_uid,*connection; ICalComponent *calendar; CwcRecord *expected; gboolean remove,local,discard_pending,automatic; } Work;
typedef struct { GPtrArray *sources,*records; gchar *source,*notice,*connection; gboolean readonly; } Result;
static gint percent(ICalComponent *comp) { g_autoptr(ICalProperty) p=i_cal_component_get_first_property(comp,I_CAL_PERCENTCOMPLETE_PROPERTY); return p ? i_cal_property_get_percentcomplete(p):0; }
static void set_percent(ICalComponent *comp,gint value) { cwc_component_remove_properties(comp,I_CAL_PERCENTCOMPLETE_PROPERTY); g_autoptr(ICalProperty) p=i_cal_property_new_percentcomplete(value); i_cal_component_add_property(comp,p); }
static void start(Manager *,gboolean,gboolean,gboolean);
static void live_changed(GObject *,Manager *);
static void watch_type(Manager *);
static void edit(Manager *,CwcRecord *);
static gboolean discard(Manager *);
static gboolean draft_changed(Manager *);
static void clear_child(GtkWidget *child,gpointer unused G_GNUC_UNUSED) { gtk_widget_destroy(child); }
static void free_manager(gpointer data) { Manager *m=data; g_clear_object(&m->cancel); g_clear_pointer(&m->records,g_ptr_array_unref); g_clear_object(&m->draft); g_free(m->source_id); g_free(m->source_name); g_free(m->reload_uid);g_free(m->initial_source);g_free(m->loaded_connection);g_free(m->editor_connection); cwc_record_free(m->pinned); g_clear_object(&m->watch); g_clear_object(&m->pending_watch); g_free(m); }
static void free_work(gpointer data) { Work *w=data; g_free(w->source); g_free(w->select_uid);g_free(w->connection); g_clear_object(&w->calendar); cwc_record_free(w->expected); g_free(w); }
static void free_result(gpointer data) { Result *r=data; g_ptr_array_unref(r->sources); g_ptr_array_unref(r->records); g_free(r->source);g_free(r->notice);g_free(r->connection); g_free(r); }
static CwcRecord *copy_record(CwcRecord *r) { if(!r) return NULL; CwcRecord *c=g_new0(CwcRecord,1); c->calendar=cwc_component_clone(r->calendar); c->uid=g_strdup(r->uid); c->href=g_strdup(r->href); c->version=g_strdup(r->version);c->pending_id=g_strdup(r->pending_id);c->pending_binding=g_strdup(r->pending_binding);c->pending_connection=g_strdup(r->pending_connection);c->pending_generation=r->pending_generation;c->pending_remove=r->pending_remove;c->pending_blocked=r->pending_blocked; return c; }
static gchar *connection_identity(ESourceRegistry *registry,ESource *source,ICalComponentKind kind) {
  g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,source);
  ESourceBackend *backend=e_source_get_extension(source,cwc_record_extension(kind));
  g_autofree gchar *parent=e_source_dup_parent(source),*backend_name=e_source_backend_dup_backend_name(backend);
  const gchar *values[]={e_source_get_uid(source),parent,backend_name,settings->url,settings->user};
  g_autoptr(GChecksum) sum=g_checksum_new(G_CHECKSUM_SHA256);for(guint i=0;i<G_N_ELEMENTS(values);i++) g_checksum_update(sum,(const guchar *)(values[i] ?: ""),strlen(values[i] ?: "")+1);return g_strdup(g_checksum_get_string(sum));
}
static gboolean connection_changed(Manager *m) {return m->draft && m->editor_connection && g_strcmp0(m->editor_connection,m->loaded_connection);}
static void work(GTask *task,gpointer object G_GNUC_UNUSED,gpointer data,GCancellable *cancel) {
  g_auto(CwcRecordsTrace) trace=cwc_records_trace_begin("manager");
  Work *w=data; g_autoptr(GError) error=NULL; g_autoptr(ESourceRegistry) registry=cwc_registry_open(cancel,&error);
  if(!registry) { g_task_return_error(task,g_steal_pointer(&error)); return; }
  if(w->local) { g_autoptr(ESource) made=cwc_records_create_local(registry,w->kind==I_CAL_VTODO_COMPONENT ? _("Local tasks") : _("Local journal"),w->kind,cancel,&error); if(!made) { g_task_return_error(task,g_steal_pointer(&error)); return; } g_free(w->source); w->source=e_source_dup_uid(made); }
  Result *r=g_new0(Result,1); r->sources=g_ptr_array_new_with_free_func(g_object_unref); r->records=g_ptr_array_new_with_free_func((GDestroyNotify)cwc_record_free);
  GList *sources=e_source_registry_list_sources(registry,cwc_record_extension(w->kind));
  for(GList *it=sources;it;it=it->next) if(e_source_registry_check_enabled(registry,it->data) && e_source_selectable_get_selected(e_source_get_extension(it->data,cwc_record_extension(w->kind)))) g_ptr_array_add(r->sources,g_object_ref(it->data));
  g_list_free_full(sources,g_object_unref); ESource *source=NULL;
  for(guint i=0;i<r->sources->len;i++) { ESource *s=r->sources->pdata[i]; if(!g_strcmp0(e_source_get_uid(s),w->source)) source=s; }
  if(!source && !w->source) {
    g_autoptr(ESource) preferred=cwc_source_ref_default(registry,cwc_record_extension(w->kind));
    for(guint i=0;preferred && i<r->sources->len;i++) if(e_source_equal(preferred,r->sources->pdata[i])) source=r->sources->pdata[i];
    if(!source && r->sources->len) source=r->sources->pdata[0];
  }
  if(!source) {
    if(w->source && w->automatic) {r->source=g_strdup(w->source);r->readonly=TRUE;r->notice=g_strdup(_("This list was removed, hidden or disabled. Choose another list."));g_task_return_pointer(task,r,free_result);return;}
    if(w->source) { free_result(r); g_task_return_new_error(task,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,"%s",_("This list was removed, hidden or disabled. Choose another list.")); return; }
    g_task_return_pointer(task,r,free_result); return;
  }
  r->source=e_source_dup_uid(source);r->connection=connection_identity(registry,source,w->kind);
  if(w->connection && g_strcmp0(w->connection,r->connection)) {free_result(r);g_task_return_new_error(task,G_IO_ERROR,G_IO_ERROR_WRONG_ETAG,"%s",_("The list connection changed. Reload the list before saving."));return;}
  g_autoptr(ECalClient) client=cwc_records_connect(source,w->kind,cancel,&error);
  CwcRecordsSubmitInfo submitted={0};
  if(client && (w->calendar || w->remove)) {
    if(!cwc_records_submit(client,w->kind,w->calendar,w->expected,&submitted,cancel,&error)) g_clear_object(&client);
    else {g_autoptr(ICalComponent) primary=w->calendar ? cwc_record_primary(w->calendar,w->kind):NULL;g_clear_pointer(&w->select_uid,g_free);w->select_uid=primary ? g_strdup(i_cal_component_get_uid(primary)):w->expected ? g_strdup(w->expected->uid):NULL;}
  }
  if(client && w->discard_pending && !cwc_records_pending_discard(w->expected->pending_id,w->expected->pending_generation,&error)) g_clear_object(&client);
  if(client) {
    CwcRecordsLoadInfo info={0};g_ptr_array_unref(r->records);
    r->records=cwc_records_load_for_display(client,w->kind,submitted.queued || !(w->calendar || w->remove),&info,cancel,&error);
    r->readonly=info.readonly;r->notice=g_steal_pointer(&info.message);cwc_records_load_info_clear(&info);
  }
  if(submitted.message) {g_free(r->notice);r->notice=g_strdup(submitted.message);}cwc_records_submit_info_clear(&submitted);
  if(client && r->records && !cwc_records_overlay(r->source,w->kind,r->records,&error)) g_clear_object(&client);
  if(!client || !r->records) { if(!r->records) r->records=g_ptr_array_new(); free_result(r); g_task_return_error(task,g_steal_pointer(&error)); return; }
  g_task_return_pointer(task,r,free_result);
}
static void controls(Manager *m,gboolean busy) {
  m->busy=busy;if(!busy) m->background=FALSE; gtk_widget_set_sensitive(m->kind,!busy); gtk_widget_set_sensitive(m->sources,!busy); gtk_widget_set_sensitive(m->list,!busy);
  gtk_widget_set_sensitive(m->refresh,!busy); gtk_widget_set_sensitive(m->local,!busy); gtk_widget_set_sensitive(m->form,(!busy || m->background) && m->draft);
  gboolean writable=!connection_changed(m) && !GPOINTER_TO_INT(g_object_get_data(G_OBJECT(m->dialog),"readonly"));
  gboolean source=gtk_combo_box_get_active_id(GTK_COMBO_BOX(m->sources))!=NULL;
  gtk_widget_set_sensitive(m->fresh,!busy && writable && source); gtk_widget_set_sensitive(m->save,!busy && writable && m->draft);
  gtk_widget_set_sensitive(m->remove,!busy && writable && m->selected);
  gtk_widget_set_sensitive(m->managed,!busy && !connection_changed(m) && m->selected && !m->selected->pending_id);
  gtk_widget_set_sensitive(m->discard_pending,!busy && m->selected && m->selected->pending_id);
  gtk_widget_set_sensitive(m->review,!busy && m->selected && m->selected->pending_id);
  if(m->attachments) cwc_attachment_editor_set_writable(CWC_ATTACHMENT_EDITOR(m->attachments),writable && !m->advanced_page && !gtk_text_buffer_get_modified(gtk_text_view_get_buffer(GTK_TEXT_VIEW(m->raw)))); 
}
static gchar *buffer_text(GtkWidget *view) { GtkTextBuffer *b=gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)); GtkTextIter a,z; gtk_text_buffer_get_bounds(b,&a,&z); return gtk_text_buffer_get_text(b,&a,&z,FALSE); }
static gchar *time_text(ICalComponent *comp,ICalPropertyKind kind) {
  g_autoptr(ICalProperty) p=i_cal_component_get_first_property(comp,kind);
  g_autoptr(ICalTime) t=p ? (kind==I_CAL_DUE_PROPERTY ? i_cal_property_get_due(p):i_cal_property_get_dtstart(p)):NULL;
  if(!t || i_cal_time_is_null_time(t)) return g_strdup("");
  if(i_cal_time_is_date(t)) return g_strdup_printf("%04d-%02d-%02d",i_cal_time_get_year(t),i_cal_time_get_month(t),i_cal_time_get_day(t));
  return g_strdup_printf("%04d-%02d-%02dT%02d:%02d:%02d%s",i_cal_time_get_year(t),i_cal_time_get_month(t),i_cal_time_get_day(t),i_cal_time_get_hour(t),i_cal_time_get_minute(t),i_cal_time_get_second(t),i_cal_time_is_utc(t) ? "Z":"");
}
static gboolean apply_time(ICalComponent *comp,ICalPropertyKind kind,GtkWidget *entry,GError **error) {
  const gchar *text=gtk_entry_get_text(GTK_ENTRY(entry)); g_autofree gchar *old=time_text(comp,kind); if(!g_strcmp0(text,old)) return TRUE;
  g_autoptr(ICalProperty) previous=i_cal_component_get_first_property(comp,kind);
  g_autoptr(ICalParameter) zone=previous ? i_cal_property_get_first_parameter(previous,I_CAL_TZID_PARAMETER):NULL;
  g_autoptr(ICalTime) time=NULL; gboolean floating=FALSE;
  if(*text) {
    guint y=0,m=0,d=0; gchar extra=0;
    if(strlen(text)==10 && sscanf(text,"%4u-%2u-%2u%c",&y,&m,&d,&extra)==3 && g_date_valid_dmy(d,m,y)) { g_autofree gchar *wire=g_strdup_printf("%04u%02u%02u",y,m,d); time=i_cal_time_new_from_string(wire); }
    else {
      g_autoptr(GTimeZone) utc=g_time_zone_new_utc(); g_autoptr(GDateTime) date=g_date_time_new_from_iso8601(text,utc);
      if(date) {
        gboolean offset=strlen(text)>10 && (strchr(text+10,'Z') || strchr(text+10,'+') || strchr(text+10,'-'));
        if(offset) time=i_cal_time_new_from_timet_with_zone(g_date_time_to_unix(date),FALSE,i_cal_timezone_get_utc_timezone());
        else { g_autofree gchar *wire=g_date_time_format(date,"%Y%m%dT%H%M%S"); time=i_cal_time_new_from_string(wire); floating=TRUE; }
      }
    }
    if(!time || i_cal_time_is_null_time(time) || !i_cal_time_is_valid_time(time)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Enter a date such as 2030-01-02 or a time such as 2030-01-02T14:30:00Z")); return FALSE; }
  }
  cwc_component_remove_properties(comp,kind); if(kind==I_CAL_DUE_PROPERTY) cwc_component_remove_properties(comp,I_CAL_DURATION_PROPERTY);
  if(time) { g_autoptr(ICalProperty) p=kind==I_CAL_DUE_PROPERTY ? i_cal_property_new_due(time):i_cal_property_new_dtstart(time); if(floating && zone) i_cal_property_add_parameter(p,zone); i_cal_component_add_property(comp,p); }
  return TRUE;
}
static ICalComponent *draft_value(Manager *m,GError **error) {
  GtkTextBuffer *raw=gtk_text_view_get_buffer(GTK_TEXT_VIEW(m->raw));
  if(gtk_text_buffer_get_modified(raw)) { g_autofree gchar *text=buffer_text(m->raw); ICalComponent *c=i_cal_component_new_from_string(text); if(!cwc_record_validate(c,m->type,error)) g_clear_object(&c); return c; }
  ICalComponent *calendar=cwc_component_clone(m->draft); g_autoptr(ICalComponent) comp=cwc_record_primary(calendar,m->type);
  const gchar *title=gtk_entry_get_text(GTK_ENTRY(m->title));
  if(*title) i_cal_component_set_summary(comp,title); else cwc_component_remove_properties(comp,I_CAL_SUMMARY_PROPERTY);
  g_autofree gchar *description=buffer_text(m->description);
  if(*description) i_cal_component_set_description(comp,description); else cwc_component_remove_properties(comp,I_CAL_DESCRIPTION_PROPERTY);
  if(!apply_time(comp,I_CAL_DTSTART_PROPERTY,m->start,error) || (m->type==I_CAL_VTODO_COMPONENT && !apply_time(comp,I_CAL_DUE_PROPERTY,m->due,error))) { g_object_unref(calendar); return NULL; }
  if(!cwc_attachment_editor_apply(CWC_ATTACHMENT_EDITOR(m->attachments),comp,error)) { g_object_unref(calendar); return NULL; }
  const gchar *id=gtk_combo_box_get_active_id(GTK_COMBO_BOX(m->state)); ICalPropertyStatus state=id ? atoi(id):I_CAL_STATUS_NONE; i_cal_component_set_status(comp,state);
  if(m->type==I_CAL_VTODO_COMPONENT) {
    set_percent(comp,state==I_CAL_STATUS_COMPLETED ? 100:gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(m->percent)));
    g_autoptr(ICalProperty) completed=i_cal_component_get_first_property(comp,I_CAL_COMPLETED_PROPERTY); g_autoptr(ICalTime) previous=completed ? i_cal_property_get_completed(completed):NULL;
    if(state==I_CAL_STATUS_COMPLETED && (!previous || i_cal_time_is_null_time(previous))) { g_autoptr(ICalTime) now=i_cal_time_new_current_with_zone(i_cal_timezone_get_utc_timezone()); g_autoptr(ICalProperty) p=i_cal_property_new_completed(now); cwc_component_remove_properties(comp,I_CAL_COMPLETED_PROPERTY); i_cal_component_add_property(comp,p); }
    else if(state!=I_CAL_STATUS_COMPLETED) cwc_component_remove_properties(comp,I_CAL_COMPLETED_PROPERTY);
  }
  g_autoptr(ICalTime) now=i_cal_time_new_current_with_zone(i_cal_timezone_get_utc_timezone()); i_cal_component_set_dtstamp(comp,now); cwc_component_remove_properties(comp,I_CAL_LASTMODIFIED_PROPERTY); g_autoptr(ICalProperty) modified=i_cal_property_new_lastmodified(now); i_cal_component_add_property(comp,modified);
  if(!cwc_record_validate(calendar,m->type,error)) g_clear_object(&calendar);
  return calendar;
}
static void raw_modified(GtkTextBuffer *buffer,Manager *m) {
  gboolean editable=!gtk_text_buffer_get_modified(buffer) && !m->advanced_page;
  GtkWidget *fields[]={m->title,m->description,m->state,m->percent,m->start,m->due};
  for(guint i=0;i<G_N_ELEMENTS(fields);i++) gtk_widget_set_sensitive(fields[i],editable);
  cwc_attachment_editor_set_writable(CWC_ATTACHMENT_EDITOR(m->attachments),editable && !GPOINTER_TO_INT(g_object_get_data(G_OBJECT(m->dialog),"readonly")));
}
static void page_changed(GtkNotebook *book G_GNUC_UNUSED,GtkWidget *page G_GNUC_UNUSED,guint index,Manager *m) {
  m->advanced_page=index==1;
  GtkTextBuffer *raw=gtk_text_view_get_buffer(GTK_TEXT_VIEW(m->raw)); raw_modified(raw,m);
  if(index!=1 || !m->draft) return;
  if(gtk_text_buffer_get_modified(raw)) return;
  g_autoptr(GError) error=NULL; g_autoptr(ICalComponent) value=draft_value(m,&error);
  if(!value) { gtk_label_set_text(GTK_LABEL(m->status),error->message); return; }
  g_autofree gchar *text=cwc_component_serialize(value); gtk_text_buffer_set_text(raw,text,-1); gtk_text_buffer_set_modified(raw,FALSE);
}
static gboolean filter(GtkListBoxRow *row,gpointer data) {
  Manager *m=data; CwcRecord *r=g_object_get_data(G_OBJECT(row),"record"); g_autofree gchar *raw=cwc_component_serialize(r->calendar),*text=g_utf8_casefold(raw,-1),*query=g_utf8_casefold(gtk_entry_get_text(GTK_ENTRY(m->search)),-1); return strstr(text,query)!=NULL;
}
static void search_changed(GtkSearchEntry *entry G_GNUC_UNUSED,Manager *m) { gtk_list_box_invalidate_filter(GTK_LIST_BOX(m->list)); }
static void done(GObject *dialog,GAsyncResult *result,gpointer unused G_GNUC_UNUSED) {
  Manager *m=g_object_get_data(dialog,"records"); g_autoptr(GError) error=NULL; Result *r=g_task_propagate_pointer(G_TASK(result),&error);
  if(m->destroyed) { if(r) free_result(r); return; }
  if(error) {
    Work *w=g_task_get_task_data(G_TASK(result));
    if(!w->calendar && !w->remove) { m->loading=TRUE; m->type=m->loaded_type; gtk_combo_box_set_active(GTK_COMBO_BOX(m->kind),m->type==I_CAL_VJOURNAL_COMPONENT ? 1:0); if(!gtk_combo_box_set_active_id(GTK_COMBO_BOX(m->sources),m->source_id) && m->source_id) { gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(m->sources),m->source_id,m->source_name ?: m->source_id); gtk_combo_box_set_active_id(GTK_COMBO_BOX(m->sources),m->source_id); } m->loading=FALSE; }
    watch_type(m);gtk_label_set_text(GTK_LABEL(m->status),error->message); controls(m,FALSE); return;
  }
  Work *operation=g_task_get_task_data(G_TASK(result));
  /* A new blank draft is an active editor, even before the first keystroke. */
  gboolean preserve=operation->automatic && m->draft && (!m->selected || draft_changed(m));
  CwcRecord *pinned=preserve ? copy_record(m->selected):NULL;
  m->loaded_type=m->type;g_free(m->loaded_connection);m->loaded_connection=g_strdup(r->connection); g_free(m->source_id); m->source_id=g_strdup(r->source);
  m->loading=TRUE; gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(m->sources));
  for(guint i=0;i<r->sources->len;i++) { ESource *s=r->sources->pdata[i]; gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(m->sources),e_source_get_uid(s),e_source_get_display_name(s)); if(!g_strcmp0(e_source_get_uid(s),r->source)) { g_free(m->source_name); m->source_name=e_source_dup_display_name(s); } }
  if(!gtk_combo_box_set_active_id(GTK_COMBO_BOX(m->sources),r->source) && r->source) {gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(m->sources),r->source,m->source_name ?: r->source);gtk_combo_box_set_active_id(GTK_COMBO_BOX(m->sources),r->source);} m->loading=FALSE;
  m->loading=TRUE; m->selected=NULL; cwc_record_free(m->pinned);m->pinned=pinned; if(!preserve) g_clear_object(&m->draft); gtk_container_foreach(GTK_CONTAINER(m->list),clear_child,NULL); g_clear_pointer(&m->records,g_ptr_array_unref); m->records=g_steal_pointer(&r->records); r->records=g_ptr_array_new();
  for(guint i=0;i<m->records->len;i++) {
    CwcRecord *record=m->records->pdata[i]; g_autoptr(ICalComponent) comp=cwc_record_component(record,m->type);
    const gchar *title=i_cal_component_get_summary(comp); g_autofree gchar *label=g_strdup_printf("%s%s%s",record->pending_id ? (record->pending_remove ? _("Pending deletion · "):record->pending_blocked ? _("Needs review · "):_("Pending · ")):"",i_cal_component_get_status(comp)==I_CAL_STATUS_COMPLETED ? "✓ ":"",title && *title ? title:_("Untitled entry"));
    GtkWidget *row=gtk_list_box_row_new(),*text=gtk_label_new(label); gtk_label_set_xalign(GTK_LABEL(text),0); gtk_label_set_ellipsize(GTK_LABEL(text),PANGO_ELLIPSIZE_END); gtk_container_add(GTK_CONTAINER(row),text); g_object_set_data(G_OBJECT(row),"record",record); gtk_container_add(GTK_CONTAINER(m->list),row);
  }
  g_object_set_data(dialog,"readonly",GINT_TO_POINTER(r->readonly));
  gtk_label_set_text(GTK_LABEL(m->status),r->notice ? r->notice:!r->source ? _("No visible lists. Create a local list, or enable and show a list in Accounts.") : r->readonly ? _("This list is read-only") : m->records->len ? _("Select an entry to view or edit") : _("No entries. Create an entry or choose another list."));
  gtk_widget_show_all(m->list); m->loading=FALSE; controls(m,FALSE);
  Work *w=g_task_get_task_data(G_TASK(result));
  if(preserve) {m->selected=m->pinned;m->loading=TRUE;}
  if(w->select_uid) {
    GList *rows=gtk_container_get_children(GTK_CONTAINER(m->list));
    for(GList *it=rows;it;it=it->next) { CwcRecord *record=g_object_get_data(G_OBJECT(it->data),"record"); if(!g_strcmp0(record->uid,w->select_uid)) { gtk_list_box_select_row(GTK_LIST_BOX(m->list),it->data); break; } }
    g_list_free(rows);
  }
  if(preserve) {m->loading=FALSE;controls(m,FALSE);if(connection_changed(m) && r->connection) gtk_label_set_text(GTK_LABEL(m->status),_("The list connection changed. Reload the list before saving."));}
  free_result(r);
}
static void watch_type(Manager *m) {
  if(!m->watch || m->type!=m->watch_kind) {
    if(m->watch) g_signal_handlers_disconnect_by_data(m->watch,m);
    g_clear_object(&m->watch);m->watch=cwc_calendar_watch_new_for_kind(m->type);m->watch_kind=m->type;g_signal_connect(m->watch,"changed",G_CALLBACK(live_changed),m);
  }
}
static void start(Manager *m,gboolean save,gboolean remove,gboolean local) {
  if(m->busy || m->destroyed) return;
  watch_type(m);
  Work *w=g_new0(Work,1); w->automatic=m->automatic;m->automatic=FALSE; w->kind=m->type; w->source=g_strdup((save || remove) ? m->source_id:gtk_combo_box_get_active_id(GTK_COMBO_BOX(m->sources))); w->remove=remove; w->local=local; w->select_uid=g_steal_pointer(&m->reload_uid);
  if(m->initial_source && !save && !remove && !local) {g_free(w->source);w->source=g_steal_pointer(&m->initial_source);}
  if(save) { g_autoptr(GError) error=NULL; w->calendar=draft_value(m,&error); if(!w->calendar) { gtk_label_set_text(GTK_LABEL(m->status),error->message); free_work(w); return; } }
  if(save || remove) {w->expected=copy_record(m->selected);w->connection=g_strdup(m->editor_connection);}
  /* Automatic reads keep input available; save and source changes wait. */
  m->background=w->automatic && !save && !remove && !local;
  controls(m,TRUE); gtk_label_set_text(GTK_LABEL(m->status),_("Loading…"));
  GTask *task=g_task_new(m->dialog,m->cancel,done,NULL); g_task_set_task_data(task,w,free_work); g_task_run_in_thread(task,work); g_object_unref(task);
}
static void selected(GtkListBox *list,GtkListBoxRow *row,Manager *m) {
  if(!row || m->loading || m->destroyed) return;
  g_autoptr(GObject) hold=G_OBJECT(g_object_ref(m->dialog));
  CwcRecord *record=g_object_get_data(G_OBJECT(row),"record"); if(record==m->selected) return;
  if(discard(m)) { edit(m,record); return; }
  if(m->destroyed) return;
  GList *rows=gtk_container_get_children(GTK_CONTAINER(list)); m->loading=TRUE; gtk_list_box_unselect_all(list);
  for(GList *it=rows;it;it=it->next) if(g_object_get_data(G_OBJECT(it->data),"record")==m->selected) gtk_list_box_select_row(list,it->data);
  m->loading=FALSE; g_list_free(rows);
}
static void edit(Manager *m,CwcRecord *record) {
  if(record!=m->pinned) g_clear_pointer(&m->pinned,cwc_record_free); m->selected=record;g_free(m->editor_connection);m->editor_connection=g_strdup(m->loaded_connection); g_clear_object(&m->draft); m->draft=record ? cwc_component_clone(record->calendar):cwc_record_new(m->type);
  g_autoptr(ICalComponent) comp=cwc_record_primary(m->draft,m->type);
  gtk_entry_set_text(GTK_ENTRY(m->title),i_cal_component_get_summary(comp) ?: ""); gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(m->description)),i_cal_component_get_description(comp) ?: "",-1);
  gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(m->state));
  ICalPropertyStatus task_states[]={I_CAL_STATUS_NEEDSACTION,I_CAL_STATUS_INPROCESS,I_CAL_STATUS_COMPLETED,I_CAL_STATUS_CANCELLED},journal_states[]={I_CAL_STATUS_DRAFT,I_CAL_STATUS_FINAL,I_CAL_STATUS_CANCELLED};
  const gchar *task_names[]={_("Needs action"),_("In progress"),_("Completed"),_("Cancelled")},*journal_names[]={_("Draft"),_("Final"),_("Cancelled")};
  guint n=m->type==I_CAL_VTODO_COMPONENT ? 4:3; for(guint i=0;i<n;i++) { g_autofree gchar *id=g_strdup_printf("%d",m->type==I_CAL_VTODO_COMPONENT ? task_states[i]:journal_states[i]); gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(m->state),id,m->type==I_CAL_VTODO_COMPONENT ? task_names[i]:journal_names[i]); }
  g_autofree gchar *state=g_strdup_printf("%d",i_cal_component_get_status(comp)); if(!gtk_combo_box_set_active_id(GTK_COMBO_BOX(m->state),state)) { gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(m->state),state,_("Unspecified")); gtk_combo_box_set_active_id(GTK_COMBO_BOX(m->state),state); } gtk_spin_button_set_value(GTK_SPIN_BUTTON(m->percent),percent(comp)); gtk_widget_set_visible(m->percent,m->type==I_CAL_VTODO_COMPONENT);
  GtkWidget *date_entries[]={m->start,m->due}; ICalPropertyKind properties[]={I_CAL_DTSTART_PROPERTY,I_CAL_DUE_PROPERTY};
  for(guint i=0;i<2;i++) { g_autofree gchar *value=time_text(comp,properties[i]); gtk_entry_set_text(GTK_ENTRY(date_entries[i]),value); g_autoptr(ICalProperty) p=i_cal_component_get_first_property(comp,properties[i]); g_autoptr(ICalParameter) zone=p ? i_cal_property_get_first_parameter(p,I_CAL_TZID_PARAMETER):NULL; gtk_widget_set_tooltip_text(date_entries[i],zone ? i_cal_parameter_get_tzid(zone):_("Dates use YYYY-MM-DD. Times use ISO 8601; Z or an offset selects an absolute time.")); }
  gtk_widget_set_visible(m->dates,m->type==I_CAL_VTODO_COMPONENT); 
  cwc_attachment_editor_set_component(CWC_ATTACHMENT_EDITOR(m->attachments),comp); cwc_attachment_editor_set_source(CWC_ATTACHMENT_EDITOR(m->attachments),m->source_id);
  g_autofree gchar *text=cwc_component_serialize(m->draft); GtkTextBuffer *raw=gtk_text_view_get_buffer(GTK_TEXT_VIEW(m->raw)); gtk_text_buffer_set_text(raw,text,-1); gtk_text_buffer_set_modified(raw,FALSE); controls(m,FALSE);
}
static void new_clicked(GtkButton *button G_GNUC_UNUSED,Manager *m) { g_autoptr(GObject) hold=G_OBJECT(g_object_ref(m->dialog)); if(discard(m)) { gtk_list_box_unselect_all(GTK_LIST_BOX(m->list)); edit(m,NULL); } }
static void save_clicked(GtkButton *button G_GNUC_UNUSED,Manager *m) { start(m,TRUE,FALSE,FALSE); }
static void review_closed(GtkWidget *child,GtkWidget *dialog) {
  Manager *m=g_object_get_data(G_OBJECT(dialog),"records");if(!m || m->destroyed) return;controls(m,FALSE);
  if(cwc_record_review_changed(child)) {g_free(m->reload_uid);m->reload_uid=m->selected ? g_strdup(m->selected->uid):NULL;start(m,FALSE,FALSE,FALSE);}
}
static void review_clicked(GtkButton *button G_GNUC_UNUSED,Manager *m) {
  if(m->busy || !m->selected || !m->selected->pending_id) return;
  if(draft_changed(m)) {gtk_label_set_text(GTK_LABEL(m->status),_("Save the task or journal draft before reviewing its pending operation."));return;}
  GtkWidget *child=cwc_record_review_open(GTK_WINDOW(m->dialog),m->selected->pending_id,m->selected->pending_generation);controls(m,TRUE);g_signal_connect_object(child,"destroy",G_CALLBACK(review_closed),m->dialog,0);
}
static void discard_pending_clicked(GtkButton *button G_GNUC_UNUSED,Manager *m) {
  if(m->busy || !m->selected || !m->selected->pending_id) return;
  g_autoptr(GObject) hold=G_OBJECT(g_object_ref(m->dialog));
  GtkWidget *confirm=gtk_message_dialog_new(GTK_WINDOW(m->dialog),GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,GTK_MESSAGE_QUESTION,GTK_BUTTONS_OK_CANCEL,"%s",_("Discard this local pending operation? Calendar data on the server is preserved."));
  m->modal=TRUE;gint answer=gtk_dialog_run(GTK_DIALOG(confirm));m->modal=FALSE;gtk_widget_destroy(confirm);if(answer!=GTK_RESPONSE_OK || m->destroyed) return;
  Work *w=g_new0(Work,1);w->kind=m->type;w->source=g_strdup(m->source_id);w->expected=copy_record(m->selected);w->discard_pending=TRUE;
  controls(m,TRUE);GTask *task=g_task_new(m->dialog,m->cancel,done,NULL);g_task_set_task_data(task,w,free_work);g_task_run_in_thread(task,work);g_object_unref(task);
}
static void remove_clicked(GtkButton *button G_GNUC_UNUSED,Manager *m) {
  if(!m->selected) return;
  g_autoptr(GObject) hold=G_OBJECT(g_object_ref(m->dialog));
  GtkWidget *confirm=gtk_message_dialog_new(GTK_WINDOW(m->dialog),GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,GTK_MESSAGE_QUESTION,GTK_BUTTONS_OK_CANCEL,"%s",_("Delete the complete task or journal series?")); m->modal=TRUE;gint response=gtk_dialog_run(GTK_DIALOG(confirm));m->modal=FALSE; gtk_widget_destroy(confirm); if(!m->destroyed && response==GTK_RESPONSE_OK) start(m,FALSE,TRUE,FALSE);
}
static gboolean draft_changed(Manager *m) {
  if(!m->draft) return FALSE;
  g_autoptr(ICalComponent) comp=cwc_record_primary(m->draft,m->type);
  g_autofree gchar *description=buffer_text(m->description),*state=g_strdup_printf("%d",i_cal_component_get_status(comp));
  gboolean changed=gtk_text_buffer_get_modified(gtk_text_view_get_buffer(GTK_TEXT_VIEW(m->raw))) ||
    g_strcmp0(gtk_entry_get_text(GTK_ENTRY(m->title)),i_cal_component_get_summary(comp) ?: "") || g_strcmp0(description,i_cal_component_get_description(comp) ?: "") ||
    g_strcmp0(gtk_combo_box_get_active_id(GTK_COMBO_BOX(m->state)),state) ||
    (m->type==I_CAL_VTODO_COMPONENT && gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(m->percent))!=percent(comp));
  g_autofree gchar *start=time_text(comp,I_CAL_DTSTART_PROPERTY),*due=time_text(comp,I_CAL_DUE_PROPERTY);
  changed|=g_strcmp0(start,gtk_entry_get_text(GTK_ENTRY(m->start))) || (m->type==I_CAL_VTODO_COMPONENT && g_strcmp0(due,gtk_entry_get_text(GTK_ENTRY(m->due))));
  g_autoptr(ICalComponent) attachments=cwc_component_clone(comp); g_autoptr(GError) attachment_error=NULL;
  if(!cwc_attachment_editor_apply(CWC_ATTACHMENT_EDITOR(m->attachments),attachments,&attachment_error)) changed=TRUE;
  else changed|=!cwc_component_content_equal(comp,attachments);
  return changed;
}
static gboolean discard(Manager *m) {
  if(!draft_changed(m)) return TRUE;
  g_autoptr(GObject) hold=G_OBJECT(g_object_ref(m->dialog));
  GtkWidget *confirm=gtk_message_dialog_new(GTK_WINDOW(m->dialog),GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,GTK_MESSAGE_QUESTION,GTK_BUTTONS_OK_CANCEL,"%s",_("Discard the open task or journal draft?")); m->modal=TRUE;gint response=gtk_dialog_run(GTK_DIALOG(confirm));m->modal=FALSE; gtk_widget_destroy(confirm); return !m->destroyed && response==GTK_RESPONSE_OK;
}
static void managed_closed(GtkWidget *child,GtkWidget *dialog) {
  Manager *m=g_object_get_data(G_OBJECT(dialog),"records");
  if(!m || m->destroyed || gtk_widget_in_destruction(dialog)) return;
  controls(m,FALSE);
  if(cwc_managed_editor_changed(child)) { g_free(m->reload_uid); m->reload_uid=m->selected ? g_strdup(m->selected->uid):NULL; start(m,FALSE,FALSE,FALSE); }
}
static void managed_clicked(GtkButton *button G_GNUC_UNUSED,Manager *m) {
  if(m->busy || m->destroyed || !m->selected) return;
  if(draft_changed(m)) { gtk_label_set_text(GTK_LABEL(m->status),_("Save the task or journal draft before managing server attachments.")); return; }
  GtkWidget *child=cwc_managed_editor_open_for_kind(GTK_WINDOW(m->dialog),m->source_id,m->selected->uid,m->type);
  controls(m,TRUE); g_signal_connect_object(child,"destroy",G_CALLBACK(managed_closed),m->dialog,0);
}
static void refresh_clicked(GtkButton *button G_GNUC_UNUSED,Manager *m) { g_autoptr(GObject) hold=G_OBJECT(g_object_ref(m->dialog)); if(discard(m)) start(m,FALSE,FALSE,FALSE); }
static void local_clicked(GtkButton *button G_GNUC_UNUSED,Manager *m) { g_autoptr(GObject) hold=G_OBJECT(g_object_ref(m->dialog)); if(discard(m)) start(m,FALSE,FALSE,TRUE); }
static void source_changed(GtkComboBox *combo,Manager *m) {
  if(m->loading || m->busy || m->destroyed) return;
  g_autoptr(GObject) hold=G_OBJECT(g_object_ref(m->dialog));
  if(discard(m)) start(m,FALSE,FALSE,FALSE);
  else if(!m->destroyed) { m->loading=TRUE; gtk_combo_box_set_active_id(combo,m->source_id); m->loading=FALSE; }
}
static void kind_changed(GtkComboBox *combo,Manager *m) { if(m->loading || m->busy || m->destroyed) return; g_autoptr(GObject) hold=G_OBJECT(g_object_ref(m->dialog)); if(!discard(m)) { if(!m->destroyed) { m->loading=TRUE; gtk_combo_box_set_active(combo,m->type==I_CAL_VJOURNAL_COMPONENT ? 1:0); m->loading=FALSE; } return; } m->type=gtk_combo_box_get_active(combo)==0 ? I_CAL_VTODO_COMPONENT:I_CAL_VJOURNAL_COMPONENT; m->loading=TRUE; gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(m->sources)); m->loading=FALSE; start(m,FALSE,FALSE,FALSE); }
static void response(GtkDialog *dialog,gint id G_GNUC_UNUSED,Manager *m) { g_autoptr(GObject) hold=G_OBJECT(g_object_ref(dialog)); if(discard(m)) gtk_widget_destroy(GTK_WIDGET(dialog)); }
static gboolean delete_event(GtkWidget *dialog,GdkEvent *event G_GNUC_UNUSED,Manager *m) { response(GTK_DIALOG(dialog),GTK_RESPONSE_CLOSE,m); return TRUE; }
static gboolean refresh_live(gpointer data) {
  Manager *m=data;if(m->destroyed) {m->refresh_timer=0;return G_SOURCE_REMOVE;}
  if(m->busy || m->modal) return G_SOURCE_CONTINUE;
  m->refresh_timer=0;if(m->refresh_needed) {m->refresh_needed=FALSE;m->automatic=TRUE;g_free(m->reload_uid);m->reload_uid=m->selected ? g_strdup(m->selected->uid):NULL;start(m,FALSE,FALSE,FALSE);}return G_SOURCE_REMOVE;
}
static void live_changed(GObject *watch G_GNUC_UNUSED,Manager *m) {if(m->destroyed) return;m->refresh_needed=TRUE;if(!m->refresh_timer) m->refresh_timer=g_timeout_add(300,refresh_live,m);}
static void destroyed(GtkWidget *dialog G_GNUC_UNUSED,Manager *m) { m->destroyed=TRUE; g_cancellable_cancel(m->cancel);if(m->refresh_timer) {g_source_remove(m->refresh_timer);m->refresh_timer=0;}if(m->watch) g_signal_handlers_disconnect_by_data(m->watch,m);if(m->pending_watch) g_signal_handlers_disconnect_by_data(m->pending_watch,m);g_clear_object(&m->watch);g_clear_object(&m->pending_watch); }
static GtkWidget *button(GtkWidget *box,const gchar *label,const gchar *name,GCallback callback,Manager *m) { GtkWidget *b=gtk_button_new_with_label(label); gtk_widget_set_name(b,name); gtk_box_pack_start(GTK_BOX(box),b,FALSE,FALSE,0); g_signal_connect(b,"clicked",callback,m); return b; }
static GtkWidget *text_view(void) { GtkWidget *v=gtk_text_view_new(); gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(v),GTK_WRAP_WORD_CHAR); return v; }
static GtkWidget *scrolled(GtkWidget *child) { GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL); gtk_container_add(GTK_CONTAINER(scroll),child); gtk_widget_set_vexpand(scroll,TRUE); return scroll; }
static GtkWidget *records_open(GtkWindow *parent,ICalComponentKind kind,const gchar *source,const gchar *uid) {
  Manager *m=g_new0(Manager,1); m->type=m->loaded_type=kind;m->initial_source=g_strdup(source);m->reload_uid=g_strdup(uid); m->cancel=g_cancellable_new(); m->dialog=gtk_dialog_new_with_buttons(_("Tasks and journal"),parent,GTK_DIALOG_DESTROY_WITH_PARENT,_("Close"),GTK_RESPONSE_CLOSE,NULL); gtk_widget_set_name(m->dialog,"records-window"); gtk_window_set_default_size(GTK_WINDOW(m->dialog),860,620); g_object_set_data_full(G_OBJECT(m->dialog),"records",m,free_manager); g_signal_connect(m->dialog,"response",G_CALLBACK(response),m); g_signal_connect(m->dialog,"delete-event",G_CALLBACK(delete_event),m); g_signal_connect(m->dialog,"destroy",G_CALLBACK(destroyed),m);
  GtkWidget *root=gtk_dialog_get_content_area(GTK_DIALOG(m->dialog)),*bar=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,6); gtk_container_set_border_width(GTK_CONTAINER(root),8); gtk_box_pack_start(GTK_BOX(root),bar,FALSE,FALSE,0);
  m->kind=gtk_combo_box_text_new(); gtk_widget_set_name(m->kind,"records-kind"); gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(m->kind),_("Tasks")); gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(m->kind),_("Journal")); gtk_combo_box_set_active(GTK_COMBO_BOX(m->kind),kind==I_CAL_VJOURNAL_COMPONENT ? 1:0); gtk_box_pack_start(GTK_BOX(bar),m->kind,FALSE,FALSE,0); g_signal_connect(m->kind,"changed",G_CALLBACK(kind_changed),m);
  m->sources=gtk_combo_box_text_new(); gtk_widget_set_name(m->sources,"records-source"); gtk_box_pack_start(GTK_BOX(bar),m->sources,TRUE,TRUE,0); g_signal_connect(m->sources,"changed",G_CALLBACK(source_changed),m);
  m->refresh=button(bar,_("Refresh"),"records-refresh",G_CALLBACK(refresh_clicked),m); m->local=button(bar,_("Create local list"),"records-local",G_CALLBACK(local_clicked),m);
  m->search=gtk_search_entry_new(); gtk_widget_set_name(m->search,"records-search"); gtk_box_pack_start(GTK_BOX(root),m->search,FALSE,FALSE,6); g_signal_connect(m->search,"search-changed",G_CALLBACK(search_changed),m);
  GtkWidget *paned=gtk_paned_new(GTK_ORIENTATION_HORIZONTAL); gtk_paned_set_position(GTK_PANED(paned),220); gtk_box_pack_start(GTK_BOX(root),paned,TRUE,TRUE,0); m->list=gtk_list_box_new(); gtk_widget_set_name(m->list,"records-list"); gtk_list_box_set_filter_func(GTK_LIST_BOX(m->list),filter,m,NULL); g_signal_connect(m->list,"row-selected",G_CALLBACK(selected),m); gtk_paned_pack1(GTK_PANED(paned),scrolled(m->list),FALSE,FALSE);
  GtkWidget *right=gtk_box_new(GTK_ORIENTATION_VERTICAL,6); gtk_paned_pack2(GTK_PANED(paned),right,TRUE,FALSE); GtkWidget *actions=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,6); gtk_box_pack_start(GTK_BOX(right),actions,FALSE,FALSE,0); m->fresh=button(actions,_("New entry"),"records-new",G_CALLBACK(new_clicked),m); m->save=button(actions,_("Save"),"records-save",G_CALLBACK(save_clicked),m); m->remove=button(actions,_("Delete"),"records-delete",G_CALLBACK(remove_clicked),m);m->review=button(actions,_("Review pending change…"),"records-review",G_CALLBACK(review_clicked),m);m->discard_pending=button(actions,_("Discard pending change"),"records-discard-pending",G_CALLBACK(discard_pending_clicked),m);
  m->form=gtk_box_new(GTK_ORIENTATION_VERTICAL,6); gtk_box_pack_start(GTK_BOX(right),m->form,TRUE,TRUE,0); m->title=gtk_entry_new(); gtk_widget_set_name(m->title,"records-title"); gtk_entry_set_placeholder_text(GTK_ENTRY(m->title),_("Title")); gtk_box_pack_start(GTK_BOX(m->form),m->title,FALSE,FALSE,0);
  GtkWidget *statebar=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,6); gtk_box_pack_start(GTK_BOX(m->form),statebar,FALSE,FALSE,0); m->state=gtk_combo_box_text_new(); gtk_widget_set_name(m->state,"records-state"); gtk_box_pack_start(GTK_BOX(statebar),m->state,TRUE,TRUE,0); m->percent=gtk_spin_button_new_with_range(0,100,1); gtk_widget_set_name(m->percent,"records-percent"); gtk_widget_set_tooltip_text(m->percent,_("Percent complete")); gtk_box_pack_start(GTK_BOX(statebar),m->percent,FALSE,FALSE,0);
  GtkWidget *dates=gtk_grid_new(); gtk_grid_set_column_spacing(GTK_GRID(dates),6); gtk_grid_set_row_spacing(GTK_GRID(dates),6); gtk_box_pack_start(GTK_BOX(m->form),dates,FALSE,FALSE,0);
  m->start=gtk_entry_new(); gtk_widget_set_name(m->start,"records-start"); gtk_entry_set_placeholder_text(GTK_ENTRY(m->start),_("Optional date or time")); gtk_grid_attach(GTK_GRID(dates),gtk_label_new(_("Start")),0,0,1,1); gtk_grid_attach(GTK_GRID(dates),m->start,1,0,1,1); gtk_widget_set_hexpand(m->start,TRUE);
  m->dates=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,6); m->due=gtk_entry_new(); gtk_widget_set_name(m->due,"records-due"); gtk_entry_set_placeholder_text(GTK_ENTRY(m->due),_("Optional date or time")); gtk_box_pack_start(GTK_BOX(m->dates),gtk_label_new(_("Due")),FALSE,FALSE,0); gtk_box_pack_start(GTK_BOX(m->dates),m->due,TRUE,TRUE,0); gtk_grid_attach(GTK_GRID(dates),m->dates,0,1,2,1);
  m->attachments=cwc_attachment_editor_new(); GtkWidget *attachments=gtk_expander_new(_("Attachments")); gtk_widget_set_name(attachments,"records-attachments"); gtk_container_add(GTK_CONTAINER(attachments),m->attachments); gtk_box_pack_start(GTK_BOX(m->form),attachments,FALSE,FALSE,0);
  m->managed=button(m->form,_("Manage server attachments…"),"record-managed-attachments",G_CALLBACK(managed_clicked),m);
  GtkWidget *book=gtk_notebook_new(); gtk_widget_set_name(book,"records-pages"); gtk_box_pack_start(GTK_BOX(m->form),book,TRUE,TRUE,0); m->description=text_view(); gtk_widget_set_name(m->description,"records-description"); gtk_notebook_append_page(GTK_NOTEBOOK(book),scrolled(m->description),gtk_label_new(_("Description"))); m->raw=text_view(); gtk_widget_set_name(m->raw,"records-ical"); gtk_text_view_set_monospace(GTK_TEXT_VIEW(m->raw),TRUE); GtkWidget *rawbox=gtk_box_new(GTK_ORIENTATION_VERTICAL,6),*help=gtk_label_new(_("Edited iCalendar data takes priority over the form. The complete UID resource is saved.")); gtk_label_set_line_wrap(GTK_LABEL(help),TRUE); gtk_box_pack_start(GTK_BOX(rawbox),help,FALSE,FALSE,0); gtk_box_pack_start(GTK_BOX(rawbox),scrolled(m->raw),TRUE,TRUE,0); gtk_notebook_append_page(GTK_NOTEBOOK(book),rawbox,gtk_label_new(_("iCalendar"))); g_signal_connect(book,"switch-page",G_CALLBACK(page_changed),m); g_signal_connect(gtk_text_view_get_buffer(GTK_TEXT_VIEW(m->raw)),"modified-changed",G_CALLBACK(raw_modified),m);
  m->status=gtk_label_new(""); gtk_widget_set_name(m->status,"records-status"); gtk_label_set_line_wrap(GTK_LABEL(m->status),TRUE); gtk_label_set_xalign(GTK_LABEL(m->status),0); gtk_box_pack_start(GTK_BOX(root),m->status,FALSE,FALSE,6); m->pending_watch=cwc_pending_watch_new();g_signal_connect(m->pending_watch,"changed",G_CALLBACK(live_changed),m);gtk_widget_show_all(m->dialog); start(m,FALSE,FALSE,FALSE); return m->dialog;
}
GtkWidget *cwc_records_open(GtkWindow *parent) {return records_open(parent,I_CAL_VTODO_COMPONENT,NULL,NULL);}
GtkWidget *cwc_records_open_pending(GtkWindow *parent,const CwcPending *pending) {
  g_return_val_if_fail(pending && cwc_record_extension(pending->record_kind),NULL);
  return records_open(parent,pending->record_kind,pending->calendar_uid,i_cal_component_get_uid(pending->draft));
}
