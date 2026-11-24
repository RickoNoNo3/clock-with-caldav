/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/meeting.h"
#include "backends/scheduling.h"
#include "backends/edit.h"
#include "calendar/revision.h"
#include <glib/gi18n-lib.h>
typedef struct { GtkWidget *identity,*action,*status; ICalComponent *opened,*base; gchar *selected, *schedule_tag; CwcMeetingAction initial; ECalObjModType scope; CwcMeetingPrepared callback; GCancellable *cancel; gboolean destroyed; } Meeting;
typedef struct { gchar *calendar, *revision, *schedule_tag; ICalComponent *base; ECalObjModType scope; GWeakRef dialog; } Work;
const gchar *cwc_meeting_action_name(CwcMeetingAction action) {
  const gchar *names[]={N_("No meeting action"),N_("Invite or update attendees"),N_("Accept meeting"),N_("Tentatively accept meeting"),N_("Decline meeting"),N_("Cancel meeting")}; return action>=CWC_MEETING_NONE && action<=CWC_MEETING_CANCEL ? _(names[action]):_(names[0]);
}
static void state_free(gpointer data) { Meeting *m=data; g_clear_object(&m->opened); g_clear_object(&m->base); g_clear_object(&m->cancel); g_free(m->selected); g_free(m->schedule_tag); g_free(m); }
static void work_free(gpointer data) { Work *w=data; g_free(w->calendar); g_free(w->revision); g_free(w->schedule_tag); g_clear_object(&w->base); g_weak_ref_clear(&w->dialog); g_free(w); }
static void worker(GTask *task,gpointer object G_GNUC_UNUSED,gpointer data,GCancellable *cancel) {
  Work *w=data; g_autoptr(GError) error=NULL; g_autoptr(ESourceRegistry) registry=cwc_registry_open(cancel,&error); g_autoptr(ESource) source=registry ? e_source_registry_ref_source(registry,w->calendar):NULL;
  if(registry && !source) g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("Calendar is unavailable"));
  if(source && g_strcmp0(e_source_backend_get_backend_name(e_source_get_extension(source,E_SOURCE_EXTENSION_CALENDAR)),"caldav")) g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("Choose a CalDAV calendar with automatic scheduling for this meeting action"));
  g_autoptr(ECalClient) client=source && !error ? cwc_calendar_connect(source,cancel,&error):NULL; g_autoptr(CwcScheduling) scheduling=client ? cwc_scheduling_discover(client,cancel,&error):NULL;
  if(scheduling && !scheduling->automatic) g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("The calendar server does not advertise automatic meeting scheduling"));
  if(scheduling && !error && !scheduling->addresses->len) g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The server did not advertise a scheduling address"));
  if (!error && w->base && w->revision) {
    g_autoptr(CwcEditVersion) version = cwc_calendar_edit_version(client, w->base,
      w->scope, cancel, &error);
    if (version) {
      if (g_strcmp0(w->revision, version->revision) || !version->component ||
          !cwc_component_content_equal(w->base, version->component))
        g_set_error_literal(&error, E_CLIENT_ERROR, E_CLIENT_ERROR_OUT_OF_SYNC, _("The event changed while it was being edited"));
      else w->schedule_tag = g_strdup(version->schedule_tag);
    }
  }
  if(error) g_task_return_error(task,g_steal_pointer(&error)); else g_task_return_pointer(task,g_steal_pointer(&scheduling),(GDestroyNotify)cwc_scheduling_free);
}
static void suggest(GtkComboBox *combo,Meeting *m) {
  const gchar *actor=gtk_combo_box_get_active_id(combo); if(!actor) return;
  g_autoptr(ICalProperty) organizer=i_cal_component_get_first_property(m->opened,I_CAL_ORGANIZER_PROPERTY); CwcMeetingAction action=!organizer || cwc_meeting_address_equal(actor,i_cal_property_get_organizer(organizer)) ? CWC_MEETING_INVITE:CWC_MEETING_ACCEPT;
  g_autofree gchar *id=g_strdup_printf("%u",action); gtk_combo_box_set_active_id(GTK_COMBO_BOX(m->action),id);
}
static void loaded(GObject *object G_GNUC_UNUSED,GAsyncResult *result,gpointer data G_GNUC_UNUSED) {
  GTask *task=G_TASK(result); Work *w=g_task_get_task_data(task); g_autoptr(GtkWidget) dialog=g_weak_ref_get(&w->dialog); g_autoptr(GError) error=NULL; g_autoptr(CwcScheduling) scheduling=g_task_propagate_pointer(task,&error); if(!dialog) return; Meeting *m=g_object_get_data(G_OBJECT(dialog),"meeting"); if(m->destroyed) return;
  if(!scheduling) { gtk_label_set_text(GTK_LABEL(m->status),error->message); return; }
  m->schedule_tag = g_strdup(w->schedule_tag);
  const gchar *selected=NULL;
  for(guint k=0;k<scheduling->addresses->len;k++) { const gchar *address=scheduling->addresses->pdata[k]; gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(m->identity),address,address); if(m->selected && cwc_meeting_address_equal(m->selected,address)) selected=address; }
  gtk_combo_box_set_active_id(GTK_COMBO_BOX(m->identity),selected ?: scheduling->addresses->pdata[0]);
  if(m->initial) { g_autofree gchar *id=g_strdup_printf("%u",m->initial); gtk_combo_box_set_active_id(GTK_COMBO_BOX(m->action),id); }
  gtk_widget_set_sensitive(m->identity,TRUE); gtk_widget_set_sensitive(m->action,TRUE); gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog),GTK_RESPONSE_ACCEPT,TRUE); gtk_label_set_text(GTK_LABEL(m->status),_("Prepare changes, review the event, then Save to request server delivery."));
}
static void response(GtkDialog *dialog,gint id,Meeting *m) {
  if(id!=GTK_RESPONSE_ACCEPT) { gtk_widget_destroy(GTK_WIDGET(dialog)); return; }
  const gchar *actor=gtk_combo_box_get_active_id(GTK_COMBO_BOX(m->identity)),*action=gtk_combo_box_get_active_id(GTK_COMBO_BOX(m->action)); if(!actor || !action) return;
  g_autoptr(GError) error=NULL; CwcMeetingAction choice=g_ascii_strtoull(action,NULL,10); g_autoptr(ICalComponent) proposal=cwc_meeting_prepare(m->opened,m->base,actor,choice,&error);
  if(proposal && !cwc_meeting_validate_scope(proposal,m->base,actor,choice,m->scope,&error)) g_clear_object(&proposal);
  if(!proposal) { gtk_label_set_text(GTK_LABEL(m->status),error->message); return; }
  GtkWidget *parent=GTK_WIDGET(gtk_window_get_transient_for(GTK_WINDOW(dialog)));
  if(!parent || !m->callback(GTK_WIDGET(dialog),proposal,actor,choice,parent)) { gtk_label_set_text(GTK_LABEL(m->status),_("The event changed. Reopen meeting actions to review the current draft.")); return; }
  gtk_widget_destroy(GTK_WIDGET(dialog));
}
static void destroyed(GtkWidget *dialog G_GNUC_UNUSED,Meeting *m) { m->destroyed=TRUE; g_cancellable_cancel(m->cancel); }
ICalComponent *cwc_meeting_opened(GtkWidget *dialog) { Meeting *m=g_object_get_data(G_OBJECT(dialog),"meeting"); return m ? m->opened:NULL; }
const gchar *cwc_meeting_schedule_tag(GtkWidget *dialog) { Meeting *m=g_object_get_data(G_OBJECT(dialog),"meeting"); return m ? m->schedule_tag : NULL; }
GtkWidget *cwc_meeting_open(GtkWindow *parent,const gchar *calendar,ICalComponent *opened,ICalComponent *base,const gchar *revision,const gchar *identity,CwcMeetingAction initial,ECalObjModType scope,CwcMeetingPrepared callback) {
  GtkWidget *dialog=gtk_dialog_new_with_buttons(_("Meeting actions"),parent,GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,_("Cancel"),GTK_RESPONSE_CANCEL,_("Prepare changes"),GTK_RESPONSE_ACCEPT,NULL); gtk_widget_set_name(dialog,"meeting-dialog"); gtk_window_set_default_size(GTK_WINDOW(dialog),600,300);
  Meeting *m=g_new0(Meeting,1); m->opened=cwc_component_clone(opened); m->base=base ? cwc_component_clone(base):NULL; m->selected=g_strdup(identity); m->initial=initial; m->scope=scope; m->callback=callback; m->cancel=g_cancellable_new(); g_object_set_data_full(G_OBJECT(dialog),"meeting",m,state_free);
  GtkWidget *box=gtk_dialog_get_content_area(GTK_DIALOG(dialog)); gtk_container_set_border_width(GTK_CONTAINER(box),12); gtk_box_set_spacing(GTK_BOX(box),10); GtkWidget *hint=gtk_label_new(_("Choose your calendar identity and meeting action. Review the prepared event before saving.")); gtk_label_set_line_wrap(GTK_LABEL(hint),TRUE); gtk_label_set_max_width_chars(GTK_LABEL(hint),70); gtk_label_set_xalign(GTK_LABEL(hint),0); gtk_box_pack_start(GTK_BOX(box),hint,FALSE,FALSE,0);
  m->identity=gtk_combo_box_text_new(); gtk_widget_set_name(m->identity,"meeting-identity"); atk_object_set_name(gtk_widget_get_accessible(m->identity),_("Your scheduling address")); gtk_box_pack_start(GTK_BOX(box),m->identity,FALSE,FALSE,0);
  m->action=gtk_combo_box_text_new(); gtk_widget_set_name(m->action,"meeting-action"); atk_object_set_name(gtk_widget_get_accessible(m->action),_("Meeting action")); for(guint k=CWC_MEETING_INVITE;k<=CWC_MEETING_CANCEL;k++) { g_autofree gchar *id=g_strdup_printf("%u",k); gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(m->action),id,cwc_meeting_action_name(k)); } gtk_box_pack_start(GTK_BOX(box),m->action,FALSE,FALSE,0);
  m->status=gtk_label_new(_("Loading calendar identities…")); gtk_widget_set_name(m->status,"meeting-status"); gtk_label_set_line_wrap(GTK_LABEL(m->status),TRUE); gtk_label_set_line_wrap_mode(GTK_LABEL(m->status),PANGO_WRAP_WORD_CHAR); gtk_label_set_max_width_chars(GTK_LABEL(m->status),70); gtk_label_set_xalign(GTK_LABEL(m->status),0); gtk_box_pack_start(GTK_BOX(box),m->status,FALSE,FALSE,0);
  gtk_widget_set_sensitive(m->identity,FALSE); gtk_widget_set_sensitive(m->action,FALSE); gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog),GTK_RESPONSE_ACCEPT,FALSE); g_signal_connect(m->identity,"changed",G_CALLBACK(suggest),m); g_signal_connect(dialog,"response",G_CALLBACK(response),m); g_signal_connect(dialog,"destroy",G_CALLBACK(destroyed),m);
  Work *w=g_new0(Work,1); w->scope=scope; w->calendar=g_strdup(calendar); w->revision=g_strdup(revision); w->base=base ? cwc_component_clone(base) : NULL; g_weak_ref_init(&w->dialog,dialog); g_autoptr(GTask) task=g_task_new(NULL,m->cancel,loaded,NULL); g_task_set_task_data(task,w,work_free); g_task_run_in_thread(task,worker); gtk_widget_show_all(dialog); return dialog;
}
