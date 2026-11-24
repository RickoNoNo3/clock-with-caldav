/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/inbox.h"
#include "app/editor.h"
#include "backends/inbox.h"
#include "backends/inbox-cache.h"
#include "backends/inbox-actions.h"
#include "backends/source-settings.h"
#include "backends/edit.h"
#include "calendar/people.h"
#include <glib/gi18n-lib.h>
typedef struct {
  GtkWidget *dialog,*calendars,*list,*status,*details,*ack,*open,*refresh,*cancel_ack; GtkTextBuffer *raw;
  CwcSnapshot *snapshot; GPtrArray *messages; GCancellable *cancel; guint generation,timer,pending_count; gchar *display_calendar,*load_warning; gint64 saved_at; gboolean cached;
  gboolean busy,destroyed; GCallback changed; gpointer data;
} Inbox;
typedef enum { LOAD,ACK,OPEN,CANCEL_ACK } Action;
typedef struct { GWeakRef dialog; gchar *calendar; CwcInboxMessage *message; guint generation; Action action; GPtrArray *messages,*acks; CwcInboxAck *ack; CwcInboxSearch *search; gboolean cached; gint64 saved_at; gchar *warning; } Work;
static void begin(Inbox *,Action,CwcInboxMessage *);
static CwcInboxAck *selected_ack(Inbox *s) { GtkListBoxRow *row=gtk_list_box_get_selected_row(GTK_LIST_BOX(s->list)); return row ? g_object_get_data(G_OBJECT(row),"inbox-acknowledgement"):NULL; }
static CwcInboxMessage *selected(Inbox *s) { GtkListBoxRow *row=gtk_list_box_get_selected_row(GTK_LIST_BOX(s->list)); return row ? g_object_get_data(G_OBJECT(row),"inbox-message"):NULL; }
static void state_free(gpointer data) { Inbox *s=data; g_free(s->display_calendar); g_free(s->load_warning); g_clear_pointer(&s->snapshot,cwc_snapshot_free); g_clear_pointer(&s->messages,g_ptr_array_unref); g_clear_object(&s->cancel); g_free(s); }
static void work_free(gpointer data) { Work *w=data; g_weak_ref_clear(&w->dialog); g_free(w->calendar); g_free(w->warning); cwc_inbox_message_unref(w->message); g_clear_pointer(&w->messages,g_ptr_array_unref); g_clear_pointer(&w->acks,g_ptr_array_unref); cwc_inbox_ack_unref(w->ack); g_clear_pointer(&w->search,cwc_inbox_search_free); g_free(w); }
static void message_count(Inbox *s) {
  guint count=s->messages ? s->messages->len:0,failed=0;
  for(guint i=0;i<count;i++) if(((CwcInboxMessage *)s->messages->pdata[i])->error) failed++;
  g_autofree gchar *summary=g_strdup_printf(g_dngettext(GETTEXT_PACKAGE,"%u inbox message","%u inbox messages",count),count);
  g_autofree gchar *status=failed ? g_strdup_printf(_("%s · %u messages need review"),summary,failed):g_strdup(summary);
  g_autoptr(GString) result=g_string_new(status);
  if(s->pending_count) { g_autofree gchar *pending=g_strdup_printf(g_dngettext(GETTEXT_PACKAGE,"%u pending acknowledgement","%u pending acknowledgements",s->pending_count),s->pending_count); g_string_append_printf(result,"\n%s",pending); }
  if(s->cached && s->saved_at) {
    g_autoptr(GDateTime) date=g_date_time_new_from_unix_local(s->saved_at);
    g_autofree gchar *time=date ? g_date_time_format(date,"%x %X"):g_strdup("");
    g_autofree gchar *saved=g_strdup_printf(_("Saved inbox from %s"),time); g_string_append_printf(result,"\n%s",saved);
  }
  if(s->load_warning) g_string_append_printf(result,"\n%s",s->load_warning);
  gtk_label_set_text(GTK_LABEL(s->status),result->str);
}
static const gchar *method_name(const gchar *method) {
  if(!g_strcmp0(method,"REQUEST")) return _("Invitation or update");
  if(!g_strcmp0(method,"CANCEL")) return _("Meeting cancelled");
  if(!g_strcmp0(method,"REPLY")) return _("Participant reply");
  if(!g_strcmp0(method,"ADD")) return _("Additional occurrences");
  if(!g_strcmp0(method,"COUNTER")) return _("Proposed change");
  if(!g_strcmp0(method,"DECLINECOUNTER")) return _("Proposal declined");
  if(!g_strcmp0(method,"REFRESH")) return _("Refresh request");
  return _("Scheduling message");
}
static void controls(Inbox *s) {
  CwcInboxMessage *m=selected(s); CwcInboxAck *ack=selected_ack(s);
  gtk_button_set_label(GTK_BUTTON(s->ack),ack ? _("Retry acknowledgement"):_("Acknowledge"));
  gtk_widget_set_sensitive(s->cancel_ack,!s->busy && ack);
  gtk_widget_set_sensitive(s->calendars,!s->busy); gtk_widget_set_sensitive(s->refresh,!s->busy);
  gtk_widget_set_sensitive(s->ack,!s->busy && m && m->principal && m->etag && m->text);
  gtk_widget_set_sensitive(s->open,!s->busy && m && !m->error && m->identity && i_cal_component_isa(m->identity)==I_CAL_VEVENT_COMPONENT);
}
static void selection(GtkListBox *list G_GNUC_UNUSED,GtkListBoxRow *row G_GNUC_UNUSED,Inbox *s) {
  CwcInboxMessage *m=selected(s); g_autoptr(GString) details=g_string_new(NULL);
  if(m) {
    g_string_append_printf(details,"%s — %s",method_name(m->method),m->summary ?: _("Untitled message"));
    if(m->identity) {
      g_autoptr(ICalProperty) org=i_cal_component_get_first_property(m->identity,I_CAL_ORGANIZER_PROPERTY);
      if(org) {
        g_autofree gchar *name=cwc_person_value(org,CWC_PERSON_NAME);
        g_string_append_printf(details,"\n%s: %s%s%s",_("Organizer"),name && *name ? name:"",name && *name ? " — ":"",i_cal_property_get_organizer(org));
      }
      g_autoptr(ICalTime) start=i_cal_component_get_dtstart(m->identity);
      if(start && !i_cal_time_is_null_time(start) && i_cal_time_is_valid_time(start) &&
        i_cal_time_get_year(start)>=1 && i_cal_time_get_year(start)<=9999 &&
        g_date_valid_dmy(i_cal_time_get_day(start),i_cal_time_get_month(start),i_cal_time_get_year(start)) &&
        i_cal_time_get_hour(start)>=0 && i_cal_time_get_hour(start)<=23 && i_cal_time_get_minute(start)>=0 && i_cal_time_get_minute(start)<=59) {
        g_autoptr(GDateTime) date=g_date_time_new_utc(i_cal_time_get_year(start),i_cal_time_get_month(start),i_cal_time_get_day(start),i_cal_time_get_hour(start),i_cal_time_get_minute(start),0);
        g_autofree gchar *formatted=date ? g_date_time_format(date,i_cal_time_is_date(start) ? "%x":"%x %H:%M"):NULL;
        g_autoptr(ICalProperty) property=i_cal_component_get_first_property(m->identity,I_CAL_DTSTART_PROPERTY);
        g_autoptr(ICalParameter) zone=property ? i_cal_property_get_first_parameter(property,I_CAL_TZID_PARAMETER):NULL;
        if(formatted) g_string_append_printf(details,"\n%s: %s %s",_("Start"),formatted,i_cal_time_is_date(start) ? "":zone ? i_cal_parameter_get_tzid(zone):i_cal_time_is_utc(start) ? "UTC":_("Floating time"));
      }
      const gchar *location=i_cal_component_get_location(m->identity),*description=i_cal_component_get_description(m->identity);
      if(location && *location) g_string_append_printf(details,"\n%s: %s",_("Location"),location);
      if(description && *description) g_string_append_printf(details,"\n\n%s\n%s",_("Description"),description);
      ICalProperty *person=i_cal_component_get_first_property(m->identity,I_CAL_ATTENDEE_PROPERTY); if(person) g_string_append_printf(details,"\n\n%s",_("Participants"));
      while(person) {
        g_autofree gchar *name=cwc_person_value(person,CWC_PERSON_NAME),*status=cwc_person_value(person,CWC_PERSON_STATUS);
        const gchar *label=!g_strcmp0(status,"ACCEPTED") ? _("Accepted"):!g_strcmp0(status,"DECLINED") ? _("Declined"):!g_strcmp0(status,"TENTATIVE") ? _("Tentative"):!g_strcmp0(status,"NEEDS-ACTION") ? _("Needs action"):!g_strcmp0(status,"DELEGATED") ? _("Delegated"):_("Not specified");
        g_string_append_printf(details,"\n%s%s%s · %s",name && *name ? name:"",name && *name ? " — ":"",i_cal_property_get_attendee(person),label);
        g_object_unref(person); person=i_cal_component_get_next_property(m->identity,I_CAL_ATTENDEE_PROPERTY);
      }
    }
    if(m->error) g_string_append_printf(details,"\n%s",m->error->message);
    CwcInboxAck *ack=selected_ack(s); if(ack) { g_string_append_printf(details,"\n\n%s",ack->blocked ? _("Review acknowledgement"):_("Acknowledgement pending")); if(ack->last_error && *ack->last_error) g_string_append_printf(details,"\n%s",ack->last_error); }
  }
  gtk_label_set_text(GTK_LABEL(s->details),details->str);
  g_autofree gchar *valid=g_utf8_make_valid(m && m->text ? m->text:"",-1); gtk_text_buffer_set_text(s->raw,valid,-1); controls(s);
}
static void worker(GTask *task,gpointer object G_GNUC_UNUSED,gpointer data,GCancellable *cancel) {
  Work *w=data; gint64 started=g_get_monotonic_time(); g_autoptr(GError) error=NULL;
  if(w->action==CANCEL_ACK) { if(cwc_inbox_ack_cancel(w->ack,&error)) g_task_return_boolean(task,TRUE); else g_task_return_error(task,g_steal_pointer(&error)); return; }
  g_autoptr(ESourceRegistry) registry=cwc_registry_open(cancel,&error);
  g_autoptr(ESource) source=registry ? e_source_registry_ref_source(registry,w->calendar):NULL;
  if(registry && !source) g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("Calendar is unavailable"));
  if(source && !e_source_registry_check_enabled(registry,source)) g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED,_("Enable the calendar account before saving changes"));
  g_autoptr(CwcSourceSettings) settings=source && !error ? cwc_source_settings_read(registry,source):NULL;
  if(w->action==ACK) {
    gboolean ok=source && !error && cwc_inbox_ack_submit(registry,source,w->message,w->ack ? w->ack->fingerprint:NULL,cancel,&error);
    if(ok) g_task_return_boolean(task,TRUE); else g_task_return_error(task,g_steal_pointer(&error)); return;
  }
  g_autoptr(ECalClient) client=source && !error ? cwc_calendar_connect(source,cancel,&error):NULL;
  if(client) {
    if(w->action==LOAD) w->messages=cwc_inbox_read(client,cancel,&error);
    else {
      w->search=cwc_inbox_find_events(client,w->message,cancel,&error);
    }
  }
  if(w->action==LOAD && settings && settings->remote && settings->calendar && settings->url && !g_strcmp0(e_source_backend_get_backend_name(e_source_get_extension(source,E_SOURCE_EXTENSION_CALENDAR)),"caldav") && !g_cancellable_is_cancelled(cancel)) {
    g_autoptr(GError) cache_error=NULL;
    if(w->messages) {
      if(!cwc_inbox_cache_store_started(w->calendar,settings->url,settings->user,w->messages,started,cancel,&cache_error)) w->warning=g_strdup_printf(_("Saving the inbox copy failed: %s"),cache_error->message);
    } else if(error && !g_error_matches(error,G_IO_ERROR,G_IO_ERROR_CANCELLED)) {
      g_autoptr(CwcInboxCopy) copy=cwc_inbox_cache_read(w->calendar,settings->url,settings->user,cancel,&cache_error);
      if(copy) { w->messages=g_steal_pointer(&copy->messages); w->cached=TRUE; w->saved_at=copy->saved_at; w->warning=g_strdup(error->message); g_clear_error(&error); }
      else if(cache_error && !g_error_matches(cache_error,G_FILE_ERROR,G_FILE_ERROR_NOENT) && !g_error_matches(cache_error,G_IO_ERROR,G_IO_ERROR_CANCELLED)) g_prefix_error(&error,"%s\n",cache_error->message);
    }
  }
  if(w->action==LOAD) {
    g_autoptr(GError) pending_error=NULL; w->acks=cwc_inbox_acks_list(w->calendar,&pending_error);
    if(w->acks && w->acks->len && !w->messages) { w->messages=g_ptr_array_new_with_free_func((GDestroyNotify)cwc_inbox_message_unref); w->cached=TRUE; if(error) { w->warning=g_strdup(error->message); g_clear_error(&error); } }
    if(pending_error) { if(error) g_prefix_error(&error,"%s\n",pending_error->message); else { g_autofree gchar *warning=g_strdup_printf("%s%s%s",w->warning ?: "",w->warning ? "\n":"",pending_error->message); g_free(w->warning); w->warning=g_steal_pointer(&warning); } }
    for(guint i=0;w->acks && i<w->acks->len;i++) {
      CwcInboxAck *ack=w->acks->pdata[i]; gboolean found=FALSE;
      for(guint j=0;w->messages && j<w->messages->len;j++) { CwcInboxMessage *m=w->messages->pdata[j]; if(!g_strcmp0(m->principal,ack->message->principal) && !g_strcmp0(m->inbox,ack->message->inbox) && !g_strcmp0(m->href,ack->message->href) && !g_strcmp0(m->etag,ack->message->etag) && !g_strcmp0(m->text,ack->message->text)) { found=TRUE; break; } }
      if(!found) g_ptr_array_add(w->messages,cwc_inbox_message_ref(ack->message));
    }
  }
  if(error) g_task_return_error(task,g_steal_pointer(&error)); else g_task_return_boolean(task,TRUE);
}
static void event_saved(gpointer data) { Inbox *s=data; if(!s->destroyed && s->changed) ((void(*)(gpointer))s->changed)(s->data); }
static void open_match(Inbox *s,CwcInboxEvent *match) {
  CwcCalendar *calendar=cwc_snapshot_calendar(s->snapshot,match->calendar_uid);
  if(!calendar) { calendar=g_new0(CwcCalendar,1); calendar->uid=g_strdup(match->calendar_uid); g_ptr_array_add(s->snapshot->calendars,calendar); }
  g_free(calendar->name); g_free(calendar->color); calendar->name=g_strdup(match->name); calendar->color=g_strdup(match->color); calendar->writable=match->writable;
  CwcEvent event={.calendar_uid=match->calendar_uid,.component=match->version->component,.revision=match->version->revision,.start_zone=match->start_zone,.end_zone=match->end_zone};
  cwc_editor_open(GTK_WINDOW(s->dialog),s->snapshot,&event,NULL,G_CALLBACK(event_saved),s); controls(s); gtk_label_set_text(GTK_LABEL(s->status),_("The current calendar event is open in the editor"));
}
typedef struct { GWeakRef parent; CwcInboxSearch *search; CwcInboxMessage *message; guint generation; GtkWidget *choices; } Choice;
static void choice_free(gpointer data) { Choice *c=data; g_weak_ref_clear(&c->parent); cwc_inbox_search_free(c->search); cwc_inbox_message_unref(c->message); g_free(c); }
static void chosen(GtkDialog *dialog,gint id,Choice *c) {
  g_autoptr(GtkWidget) parent=g_weak_ref_get(&c->parent);
  if(parent) {
    Inbox *s=g_object_get_data(G_OBJECT(parent),"inbox"); gint index=gtk_combo_box_get_active(GTK_COMBO_BOX(c->choices));
    if(!s->destroyed && !s->busy && s->generation==c->generation) {
      if(id==GTK_RESPONSE_ACCEPT && selected(s)==c->message && index>=0 && (guint)index<c->search->events->len) open_match(s,c->search->events->pdata[index]);
      else message_count(s);
    }
  }
  gtk_widget_destroy(GTK_WIDGET(dialog));
}
static void candidate_changed(GtkComboBox *combo,Choice *c) {
  gint index=gtk_combo_box_get_active(combo); if(index<0 || (guint)index>=c->search->events->len) return;
  CwcInboxEvent *match=c->search->events->pdata[index]; g_autofree gchar *text=g_strdup_printf("%s\n%s\n%s",match->name,i_cal_component_get_summary(match->version->component) ?: match->name,match->url); gtk_widget_set_tooltip_text(GTK_WIDGET(combo),text);
}
static void choose_match(Inbox *s,Work *w) {
  GtkWidget *dialog=gtk_dialog_new_with_buttons(_("Choose the current event"),GTK_WINDOW(s->dialog),GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,_("Cancel"),GTK_RESPONSE_CANCEL,_("Open current event"),GTK_RESPONSE_ACCEPT,NULL); gtk_widget_set_name(dialog,"inbox-event-choice"); gtk_window_set_default_size(GTK_WINDOW(dialog),640,260);
  Choice *c=g_new0(Choice,1); c->search=g_steal_pointer(&w->search); c->message=cwc_inbox_message_ref(w->message); c->generation=s->generation; g_weak_ref_init(&c->parent,s->dialog); g_object_set_data_full(G_OBJECT(dialog),"choice",c,choice_free);
  GtkWidget *box=gtk_dialog_get_content_area(GTK_DIALOG(dialog)); gtk_container_set_border_width(GTK_CONTAINER(box),12); gtk_box_set_spacing(GTK_BOX(box),8);
  GtkWidget *hint=gtk_label_new(c->search->errors->len ? _("Some calendars could not be searched. Review these results before opening an event."):_("This meeting appears in multiple calendars. Choose which event to open.")); gtk_label_set_line_wrap(GTK_LABEL(hint),TRUE); gtk_label_set_max_width_chars(GTK_LABEL(hint),70); gtk_label_set_xalign(GTK_LABEL(hint),0); gtk_box_pack_start(GTK_BOX(box),hint,FALSE,FALSE,0);
  c->choices=gtk_combo_box_text_new(); gtk_widget_set_name(c->choices,"inbox-event-candidates");
  for(guint i=0;i<c->search->events->len;i++) { CwcInboxEvent *m=c->search->events->pdata[i]; g_autofree gchar *title=g_strdup(i_cal_component_get_summary(m->version->component) ?: m->name); g_strdelimit(title,"\r\n",' '); g_autofree gchar *label=g_strdup_printf("%s — %s\n%s",m->name,title,m->url); gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(c->choices),m->calendar_uid,label); }
  GList *cells=gtk_cell_layout_get_cells(GTK_CELL_LAYOUT(c->choices)); for(GList *it=cells;it;it=it->next) if(GTK_IS_CELL_RENDERER_TEXT(it->data)) g_object_set(it->data,"ellipsize",PANGO_ELLIPSIZE_MIDDLE,"max-width-chars",65,NULL); g_list_free(cells);
  atk_object_set_name(gtk_widget_get_accessible(c->choices),_("Calendars")); g_signal_connect(c->choices,"changed",G_CALLBACK(candidate_changed),c);
  gtk_combo_box_set_active(GTK_COMBO_BOX(c->choices),0); gtk_box_pack_start(GTK_BOX(box),c->choices,FALSE,FALSE,0);
  if(c->search->errors->len) { GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL),*errors=gtk_label_new(c->search->errors->str); gtk_widget_set_name(errors,"inbox-search-errors"); gtk_label_set_line_wrap(GTK_LABEL(errors),TRUE); gtk_label_set_line_wrap_mode(GTK_LABEL(errors),PANGO_WRAP_WORD_CHAR); gtk_label_set_max_width_chars(GTK_LABEL(errors),70); gtk_label_set_selectable(GTK_LABEL(errors),TRUE); gtk_widget_set_size_request(scroll,-1,100); gtk_container_add(GTK_CONTAINER(scroll),errors); gtk_box_pack_start(GTK_BOX(box),scroll,TRUE,TRUE,0); }
  g_signal_connect(dialog,"response",G_CALLBACK(chosen),c); gtk_widget_show_all(dialog);
}
static void clear_messages(Inbox *s) {
  GList *rows=gtk_container_get_children(GTK_CONTAINER(s->list));
  for(GList *it=rows;it;it=it->next) gtk_widget_destroy(it->data);
  g_list_free(rows); g_clear_pointer(&s->messages,g_ptr_array_unref); selection(NULL,NULL,s);
}
static CwcInboxAck *pending_for(GPtrArray *acks,CwcInboxMessage *m) {
  for(guint i=0;acks && i<acks->len;i++) { CwcInboxAck *ack=acks->pdata[i]; if(!g_strcmp0(m->principal,ack->message->principal) && !g_strcmp0(m->inbox,ack->message->inbox) && !g_strcmp0(m->href,ack->message->href) && !g_strcmp0(m->etag,ack->message->etag) && !g_strcmp0(m->text,ack->message->text)) return ack; }
  return NULL;
}
static gchar *message_label(CwcInboxMessage *m,CwcInboxAck *pending) {
  return g_strdup_printf("%s%s%s\n%s",pending ? (pending->blocked ? _("Review acknowledgement"):_("Acknowledgement pending")):"",pending ? " · ":"",method_name(m->method),m->summary ?: _("Untitled message"));
}
static void pending_state(Inbox *s,GPtrArray *acks) {
  if(!acks) return;
  s->pending_count=acks->len; GList *rows=gtk_container_get_children(GTK_CONTAINER(s->list));
  for(GList *it=rows;it;it=it->next) {
    CwcInboxMessage *m=g_object_get_data(G_OBJECT(it->data),"inbox-message"); CwcInboxAck *ack=pending_for(acks,m);
    g_object_set_data_full(G_OBJECT(it->data),"inbox-acknowledgement",ack ? cwc_inbox_ack_ref(ack):NULL,(GDestroyNotify)cwc_inbox_ack_unref);
    g_autofree gchar *label=message_label(m,ack); gtk_label_set_text(GTK_LABEL(gtk_bin_get_child(GTK_BIN(it->data))),label);
  }
  g_list_free(rows); selection(NULL,NULL,s);
}
static void finished(GObject *object G_GNUC_UNUSED,GAsyncResult *result,gpointer data G_GNUC_UNUSED) {
  Work *w=g_task_get_task_data(G_TASK(result)); g_autoptr(GtkWidget) dialog=g_weak_ref_get(&w->dialog); g_autoptr(GError) error=NULL;
  gboolean ok=g_task_propagate_boolean(G_TASK(result),&error); if(!dialog) return; Inbox *s=g_object_get_data(G_OBJECT(dialog),"inbox");
  if(s->destroyed || w->generation!=s->generation) return;
  s->busy=FALSE;
  if(!ok) { if(w->action==LOAD) pending_state(s,w->acks); gtk_label_set_text(GTK_LABEL(s->status),error->message); controls(s); return; }
  if(w->action==ACK || w->action==CANCEL_ACK) { begin(s,LOAD,NULL); return; }
  if(w->action==OPEN) {
    controls(s);
    if(w->search->events->len==1 && !w->search->errors->len) open_match(s,w->search->events->pdata[0]);
    else if(w->search->events->len) { gtk_label_set_text(GTK_LABEL(s->status),_("Choose the current event")); choose_match(s,w); }
    else { g_autofree gchar *status=w->search->errors->len ? g_strdup_printf("%s\n%s",_("Some calendars could not be searched"),w->search->errors->str):g_strdup(_("No matching event was found in this account")); gtk_label_set_text(GTK_LABEL(s->status),status); }
    return;
  }
  CwcInboxMessage *current=selected(s); g_autofree gchar *selection_href=current ? g_strdup(current->href):NULL,*selection_principal=current ? g_strdup(current->principal):NULL,*selection_etag=current ? g_strdup(current->etag):NULL,*selection_text=current ? g_strdup(current->text):NULL;
  clear_messages(s); s->messages=g_steal_pointer(&w->messages);
  s->pending_count=w->acks ? w->acks->len:0; s->cached=w->cached; s->saved_at=w->saved_at; g_free(s->load_warning); s->load_warning=g_strdup(w->warning);
  GtkListBoxRow *preferred=NULL,*exact=NULL;
  for(guint i=0;i<s->messages->len;i++) {
    CwcInboxMessage *m=s->messages->pdata[i];
    GtkWidget *row=gtk_list_box_row_new(); if(!g_strcmp0(m->href,selection_href)) { if(!preferred) preferred=GTK_LIST_BOX_ROW(row); if(!g_strcmp0(m->principal,selection_principal) && !g_strcmp0(m->etag,selection_etag) && !g_strcmp0(m->text,selection_text)) exact=GTK_LIST_BOX_ROW(row); } g_object_set_data_full(G_OBJECT(row),"inbox-message",cwc_inbox_message_ref(m),(GDestroyNotify)cwc_inbox_message_unref);
    CwcInboxAck *pending=pending_for(w->acks,m);
    if(pending) g_object_set_data_full(G_OBJECT(row),"inbox-acknowledgement",cwc_inbox_ack_ref(pending),(GDestroyNotify)cwc_inbox_ack_unref);
    g_autofree gchar *label=message_label(m,pending);
    GtkWidget *text=gtk_label_new(label); gtk_label_set_xalign(GTK_LABEL(text),0); gtk_label_set_line_wrap(GTK_LABEL(text),TRUE); gtk_label_set_line_wrap_mode(GTK_LABEL(text),PANGO_WRAP_WORD_CHAR); gtk_label_set_max_width_chars(GTK_LABEL(text),44); gtk_container_set_border_width(GTK_CONTAINER(row),8); gtk_container_add(GTK_CONTAINER(row),text); gtk_list_box_insert(GTK_LIST_BOX(s->list),row,-1);
  }
  gtk_widget_show_all(s->list); message_count(s);
  GtkListBoxRow *first=gtk_list_box_get_row_at_index(GTK_LIST_BOX(s->list),0); if(preferred || first) gtk_list_box_select_row(GTK_LIST_BOX(s->list),exact ?: preferred ?: first); controls(s);
}
static void begin(Inbox *s,Action action,CwcInboxMessage *message) {
  const gchar *calendar=gtk_combo_box_get_active_id(GTK_COMBO_BOX(s->calendars)); if(!calendar || s->destroyed) return;
  if(s->cancel) g_cancellable_cancel(s->cancel);
  g_clear_object(&s->cancel); s->cancel=g_cancellable_new(); s->generation++; s->busy=TRUE;
  Work *w=g_new0(Work,1); w->calendar=g_strdup(calendar); w->action=action; if((action==ACK || action==CANCEL_ACK) && selected_ack(s)) w->ack=cwc_inbox_ack_ref(selected_ack(s)); w->generation=s->generation; w->message=message ? cwc_inbox_message_ref(message):NULL; g_weak_ref_init(&w->dialog,s->dialog);
  if(action==LOAD) {
    if(g_strcmp0(s->display_calendar,calendar)) { clear_messages(s); g_free(s->display_calendar); s->display_calendar=g_strdup(calendar); s->cached=FALSE; s->saved_at=0; s->pending_count=0; g_clear_pointer(&s->load_warning,g_free); }
  }
  controls(s); gtk_label_set_text(GTK_LABEL(s->status),action==LOAD ? _("Loading scheduling inbox…"):action==ACK ? _("Acknowledging message…"):_("Loading current event…"));
  g_autoptr(GTask) task=g_task_new(NULL,s->cancel,finished,NULL); g_task_set_task_data(task,w,work_free); g_task_run_in_thread(task,worker);
}
static gboolean automatic_refresh(gpointer data) {
  Inbox *s=data;
  if(s->destroyed) return G_SOURCE_REMOVE;
  if(s->busy || !gtk_widget_get_mapped(s->dialog) || !g_network_monitor_get_network_available(g_network_monitor_get_default())) return G_SOURCE_CONTINUE;
  gboolean child_open=FALSE; GList *windows=gtk_window_list_toplevels();
  for(GList *it=windows;it && !child_open;it=it->next) {
    if(!gtk_widget_get_visible(it->data)) continue;
    for(GtkWindow *parent=gtk_window_get_transient_for(GTK_WINDOW(it->data));parent;parent=gtk_window_get_transient_for(parent))
      if(parent==GTK_WINDOW(s->dialog)) { child_open=TRUE; break; }
  }
  g_list_free(windows);
  if(!child_open) begin(s,LOAD,NULL);
  return G_SOURCE_CONTINUE;
}
static void refresh(GtkWidget *widget G_GNUC_UNUSED,Inbox *s) { begin(s,LOAD,NULL); }
static void open_event(GtkButton *button G_GNUC_UNUSED,Inbox *s) { CwcInboxMessage *m=selected(s); if(!s->busy && m && !m->error) begin(s,OPEN,m); }
typedef struct { GWeakRef dialog; gchar *calendar; CwcInboxMessage *message; CwcInboxAck *ack; Action action; } Confirm;
static void confirm_free(gpointer data) { Confirm *c=data; g_weak_ref_clear(&c->dialog); g_free(c->calendar); cwc_inbox_message_unref(c->message); cwc_inbox_ack_unref(c->ack); g_free(c); }
static void confirmed(GtkDialog *confirmation,gint response,Confirm *c) {
  g_autoptr(GtkWidget) dialog=g_weak_ref_get(&c->dialog);
  if(response==GTK_RESPONSE_ACCEPT && dialog) {
    Inbox *s=g_object_get_data(G_OBJECT(dialog),"inbox");
    if(!s->destroyed && !s->busy && selected(s)==c->message && !g_strcmp0(c->calendar,gtk_combo_box_get_active_id(GTK_COMBO_BOX(s->calendars)))) {
      if(selected_ack(s)==c->ack) begin(s,c->action,c->message);
      else gtk_label_set_text(GTK_LABEL(s->status),_("The pending acknowledgement changed; refresh the inbox"));
    }
  }
  gtk_widget_destroy(GTK_WIDGET(confirmation));
}
static void acknowledge(GtkButton *button G_GNUC_UNUSED,Inbox *s) {
  CwcInboxMessage *m=selected(s); if(s->busy || !m || !m->etag || !m->text) return;
  GtkWidget *dialog=gtk_message_dialog_new(GTK_WINDOW(s->dialog),GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,GTK_MESSAGE_QUESTION,GTK_BUTTONS_NONE,"%s",_("Acknowledge this inbox message?")); gtk_widget_set_name(dialog,"inbox-ack-confirm");
  gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog),"%s\n%s",m->summary ?: _("Untitled message"),_("The acknowledgement is saved locally and submitted when the account is online. The server removes this message; manage the calendar event in its editor.")); gtk_dialog_add_buttons(GTK_DIALOG(dialog),_("Cancel"),GTK_RESPONSE_CANCEL,_("Acknowledge"),GTK_RESPONSE_ACCEPT,NULL);
  Confirm *c=g_new0(Confirm,1); c->action=ACK; c->message=cwc_inbox_message_ref(m); if(selected_ack(s)) c->ack=cwc_inbox_ack_ref(selected_ack(s)); c->calendar=g_strdup(gtk_combo_box_get_active_id(GTK_COMBO_BOX(s->calendars))); g_weak_ref_init(&c->dialog,s->dialog); g_object_set_data_full(G_OBJECT(dialog),"confirmation",c,confirm_free); g_signal_connect(dialog,"response",G_CALLBACK(confirmed),c); gtk_widget_show(dialog);
}
static void cancel_acknowledgement(GtkButton *button G_GNUC_UNUSED,Inbox *s) {
  CwcInboxMessage *m=selected(s); if(s->busy || !m || !selected_ack(s)) return;
  GtkWidget *dialog=gtk_message_dialog_new(GTK_WINDOW(s->dialog),GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,GTK_MESSAGE_QUESTION,GTK_BUTTONS_NONE,"%s",_("Cancel this pending acknowledgement?")); gtk_widget_set_name(dialog,"inbox-cancel-ack-confirm");
  gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog),"%s",_("This cancels the local request. Refresh to check the server inbox.")); gtk_dialog_add_buttons(GTK_DIALOG(dialog),_("Keep"),GTK_RESPONSE_CANCEL,_("Cancel acknowledgement"),GTK_RESPONSE_ACCEPT,NULL);
  Confirm *c=g_new0(Confirm,1); c->action=CANCEL_ACK; c->message=cwc_inbox_message_ref(m); if(selected_ack(s)) c->ack=cwc_inbox_ack_ref(selected_ack(s)); c->calendar=g_strdup(gtk_combo_box_get_active_id(GTK_COMBO_BOX(s->calendars))); g_weak_ref_init(&c->dialog,s->dialog); g_object_set_data_full(G_OBJECT(dialog),"confirmation",c,confirm_free); g_signal_connect(dialog,"response",G_CALLBACK(confirmed),c); gtk_widget_show(dialog);
}
static void destroyed(GtkWidget *widget G_GNUC_UNUSED,Inbox *s) { s->destroyed=TRUE; if(s->timer) { g_source_remove(s->timer); s->timer=0; } if(s->cancel) g_cancellable_cancel(s->cancel); }
static void response(GtkDialog *dialog,gint id G_GNUC_UNUSED,gpointer data G_GNUC_UNUSED) { gtk_widget_destroy(GTK_WIDGET(dialog)); }
GtkWidget *cwc_inbox_open(GtkWindow *parent,const CwcSnapshot *snapshot,GCallback changed,gpointer data) {
  GtkWidget *dialog=gtk_dialog_new_with_buttons(_("Meeting inbox"),parent,GTK_DIALOG_DESTROY_WITH_PARENT,_("Close"),GTK_RESPONSE_CLOSE,NULL); gtk_widget_set_name(dialog,"meeting-inbox"); gtk_window_set_default_size(GTK_WINDOW(dialog),860,620);
  Inbox *s=g_new0(Inbox,1); s->dialog=dialog; s->snapshot=cwc_snapshot_copy_calendars(snapshot); s->changed=changed; s->data=data; g_object_set_data_full(G_OBJECT(dialog),"inbox",s,state_free);
  GtkWidget *box=gtk_dialog_get_content_area(GTK_DIALOG(dialog)); gtk_container_set_border_width(GTK_CONTAINER(box),10); gtk_box_set_spacing(GTK_BOX(box),8);
  s->calendars=gtk_combo_box_text_new(); gtk_widget_set_name(s->calendars,"inbox-calendar"); atk_object_set_name(gtk_widget_get_accessible(s->calendars),_("Calendars"));
  for(guint i=0;snapshot && i<snapshot->calendars->len;i++) { CwcCalendar *c=snapshot->calendars->pdata[i]; gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(s->calendars),c->uid,c->name); }
  gtk_combo_box_set_active(GTK_COMBO_BOX(s->calendars),0); gtk_box_pack_start(GTK_BOX(box),s->calendars,FALSE,FALSE,0);
  GtkWidget *hint=gtk_label_new(_("The server applies automatic scheduling to the calendar before delivering these messages. Review the current event to accept, decline or edit a meeting.")); gtk_label_set_line_wrap(GTK_LABEL(hint),TRUE); gtk_label_set_max_width_chars(GTK_LABEL(hint),92); gtk_label_set_xalign(GTK_LABEL(hint),0); gtk_box_pack_start(GTK_BOX(box),hint,FALSE,FALSE,0);
  GtkWidget *paned=gtk_paned_new(GTK_ORIENTATION_HORIZONTAL),*left=gtk_scrolled_window_new(NULL,NULL),*right=gtk_box_new(GTK_ORIENTATION_VERTICAL,8); gtk_paned_pack1(GTK_PANED(paned),left,FALSE,FALSE); gtk_paned_pack2(GTK_PANED(paned),right,TRUE,FALSE); gtk_paned_set_position(GTK_PANED(paned),280);
  s->list=gtk_list_box_new(); gtk_widget_set_name(s->list,"inbox-messages"); gtk_list_box_set_selection_mode(GTK_LIST_BOX(s->list),GTK_SELECTION_SINGLE); gtk_container_add(GTK_CONTAINER(left),s->list);
  s->details=gtk_label_new(NULL); gtk_widget_set_name(s->details,"inbox-details"); gtk_label_set_xalign(GTK_LABEL(s->details),0); gtk_label_set_yalign(GTK_LABEL(s->details),0); gtk_label_set_selectable(GTK_LABEL(s->details),TRUE); gtk_label_set_line_wrap(GTK_LABEL(s->details),TRUE); gtk_label_set_line_wrap_mode(GTK_LABEL(s->details),PANGO_WRAP_WORD_CHAR); gtk_label_set_max_width_chars(GTK_LABEL(s->details),56); GtkWidget *overview=gtk_scrolled_window_new(NULL,NULL); gtk_container_add(GTK_CONTAINER(overview),s->details); gtk_box_pack_start(GTK_BOX(right),overview,TRUE,TRUE,0);
  GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL),*text=gtk_text_view_new(); gtk_widget_set_name(text,"inbox-icalendar"); gtk_text_view_set_editable(GTK_TEXT_VIEW(text),FALSE); gtk_text_view_set_monospace(GTK_TEXT_VIEW(text),TRUE); gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(text),GTK_WRAP_WORD_CHAR); s->raw=gtk_text_view_get_buffer(GTK_TEXT_VIEW(text)); gtk_container_add(GTK_CONTAINER(scroll),text); GtkWidget *advanced=gtk_expander_new(_("iCalendar")); gtk_widget_set_name(advanced,"inbox-advanced"); gtk_widget_set_size_request(scroll,-1,200); gtk_container_add(GTK_CONTAINER(advanced),scroll); gtk_box_pack_start(GTK_BOX(right),advanced,FALSE,FALSE,0); gtk_box_pack_start(GTK_BOX(box),paned,TRUE,TRUE,0);
  GtkWidget *buttons=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,6); s->refresh=gtk_button_new_with_label(_("Refresh")); s->open=gtk_button_new_with_label(_("Open current event")); s->ack=gtk_button_new_with_label(_("Acknowledge")); gtk_widget_set_name(s->refresh,"inbox-refresh"); gtk_widget_set_name(s->open,"inbox-open-event"); gtk_widget_set_name(s->ack,"inbox-acknowledge"); gtk_box_pack_start(GTK_BOX(buttons),s->refresh,FALSE,FALSE,0); gtk_box_pack_start(GTK_BOX(buttons),s->open,FALSE,FALSE,0); gtk_box_pack_end(GTK_BOX(buttons),s->ack,FALSE,FALSE,0); gtk_box_pack_start(GTK_BOX(box),buttons,FALSE,FALSE,0);
  s->cancel_ack=gtk_button_new_with_label(_("Cancel acknowledgement")); gtk_widget_set_name(s->cancel_ack,"inbox-cancel-ack"); gtk_box_pack_start(GTK_BOX(buttons),s->cancel_ack,FALSE,FALSE,0); g_signal_connect(s->cancel_ack,"clicked",G_CALLBACK(cancel_acknowledgement),s);
  s->status=gtk_label_new(NULL); gtk_widget_set_name(s->status,"inbox-status"); gtk_label_set_line_wrap(GTK_LABEL(s->status),TRUE); gtk_label_set_line_wrap_mode(GTK_LABEL(s->status),PANGO_WRAP_WORD_CHAR); gtk_label_set_max_width_chars(GTK_LABEL(s->status),96); gtk_label_set_selectable(GTK_LABEL(s->status),TRUE); GtkWidget *status_scroll=gtk_scrolled_window_new(NULL,NULL); gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(status_scroll),GTK_POLICY_NEVER,GTK_POLICY_AUTOMATIC); gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(status_scroll),20); gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(status_scroll),100); gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(status_scroll),TRUE); gtk_container_add(GTK_CONTAINER(status_scroll),s->status); gtk_box_pack_start(GTK_BOX(box),status_scroll,FALSE,FALSE,0);
  g_signal_connect(s->list,"row-selected",G_CALLBACK(selection),s); g_signal_connect(s->calendars,"changed",G_CALLBACK(refresh),s); g_signal_connect(s->refresh,"clicked",G_CALLBACK(refresh),s); g_signal_connect(s->open,"clicked",G_CALLBACK(open_event),s); g_signal_connect(s->ack,"clicked",G_CALLBACK(acknowledge),s); g_signal_connect(dialog,"destroy",G_CALLBACK(destroyed),s); g_signal_connect(dialog,"response",G_CALLBACK(response),NULL);
  s->timer=g_timeout_add_seconds(60,automatic_refresh,s); g_source_set_name_by_id(s->timer,"cwc-inbox-refresh");
  gtk_widget_show_all(dialog); controls(s); if(gtk_combo_box_get_active_id(GTK_COMBO_BOX(s->calendars))) begin(s,LOAD,NULL); else gtk_label_set_text(GTK_LABEL(s->status),_("Add a CalDAV account to view its meeting inbox")); return dialog;
}
