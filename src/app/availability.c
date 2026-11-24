/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/availability.h"
#include "app/availability-details.h"
#include "app/availability-review.h"
#include "backends/availability-pending.h"
#include "backends/availability-cache.h"
#include "backends/dav-collections.h"
#include "backends/free-busy.h"
#include "backends/source-settings.h"
#include "backends/replay.h"
#include "calendar/pending-watch.h"
#include <glib/gi18n-lib.h>
#include <string.h>

typedef struct {
  gint refs;
  ESourceRegistry *registry;
  ESource *source;
  CwcAvailabilityRemote *remote;
  GPtrArray *resources;
  gchar *notice;
  gboolean saved_copy;
  gint64 saved_at;
} Model;
typedef enum {LOAD, SAVE, REMOVE, PREVIEW, DISCOVER} Action;
typedef struct {
  Action action;
  gchar *uid,*url,*text,*date,*event_uid,*event_key,*event_name,*identity;
  gchar **users;
  gboolean include_events;
  GPtrArray *inputs;
  Model *model;
  CwcAvailabilityResource *expected;
  gboolean property,restore,remember;
  guint64 generation;
} Work;
typedef struct {
  Model *model;
  gchar *queued,*message,*preview,*uid,*href;
  GPtrArray *targets;
  gboolean saved,denied;
  guint64 generation;
} Result;
typedef struct {
  GtkWidget *dialog,*url,*load,*targets,*discover,*details,*choices,*editor,*status,*capabilities,*save,*remove,*queued_button,*template_box;
  GtkWidget *zone,*date,*from,*to,*overnight,*days[7],*summary,*template_button,*preview_date,*preview_button,*preview_cancel,*combined,*preview;
  gchar *uid,*queued,*preview_people,*preview_identity,*preview_calendar;
  gboolean previewing,preview_events,preview_participants;
  GtkTextBuffer *buffer;
  Model *model,*access;
  CwcAvailabilityResource *expected;
  GCancellable *cancel;
  gboolean initial,property,busy,destroyed,filling,dirty,stale,checking,modal,check_needed,denied,queue_checking;
  CwcPendingWatch *pending_watch;
  ESourceRegistry *watch_registry;
  GNetworkMonitor *network;
  GCancellable *check_cancel;
  guint poll_timer,queue_timer;
  guint64 generation;
  gint selected;
} Manager;
static void controls(Manager *);
static void start(Manager *,Action);
static void source_changed(ESourceRegistry *,ESource *,Manager *);
static gboolean check_later(gpointer);
static void check_pending(Manager *);
static Model *model_ref(Model *m) {if(m) g_atomic_int_inc(&m->refs);return m;}
static void model_free(Model *m) {
  if(!m || !g_atomic_int_dec_and_test(&m->refs)) return;
  g_clear_object(&m->registry);g_clear_object(&m->source);cwc_availability_remote_free(m->remote);g_clear_pointer(&m->resources,g_ptr_array_unref);g_free(m->notice);g_free(m);
}
static void work_free(gpointer data) {Work *w=data;g_free(w->uid);g_free(w->url);g_free(w->text);g_free(w->date);g_free(w->event_uid);g_free(w->event_key);g_free(w->event_name);g_free(w->identity);g_strfreev(w->users);g_clear_pointer(&w->inputs,g_ptr_array_unref);model_free(w->model);g_free(w);}
static void result_free(gpointer data) {Result *r=data;g_clear_pointer(&r->targets,g_ptr_array_unref);model_free(r->model);g_free(r->queued);g_free(r->message);g_free(r->preview);g_free(r->uid);g_free(r->href);g_free(r);}
static void manager_free(gpointer data) {Manager *m=data;if(m->buffer) g_signal_handlers_disconnect_by_data(m->buffer,m);g_clear_object(&m->buffer);g_free(m->uid);g_free(m->queued);g_free(m->preview_people);g_free(m->preview_identity);g_free(m->preview_calendar);model_free(m->model);model_free(m->access);g_clear_object(&m->cancel);g_clear_object(&m->check_cancel);g_clear_object(&m->pending_watch);g_clear_object(&m->watch_registry);g_clear_object(&m->network);g_free(m);}
static void attach_registry(Manager *m,Model *model) {
  if(m->watch_registry) return;
  m->watch_registry=g_object_ref(model->registry);g_signal_connect(m->watch_registry,"source-changed",G_CALLBACK(source_changed),m);g_signal_connect(m->watch_registry,"source-removed",G_CALLBACK(source_changed),m);g_signal_connect(m->watch_registry,"source-added",G_CALLBACK(source_changed),m);g_signal_connect(m->watch_registry,"source-enabled",G_CALLBACK(source_changed),m);g_signal_connect(m->watch_registry,"source-disabled",G_CALLBACK(source_changed),m);
}
static Model *model_checked(Model *m,GError **error) {
  if(!cwc_availability_connection_check(m->registry,m->source,m->remote,error)) {model_free(m);return NULL;}return m;
}
static gboolean fallback(Model *m,const gchar *url,const GError *network,GCancellable *cancel,GError **error) {
  if(!cwc_pending_retryable(network) || g_error_matches(network,G_IO_ERROR,G_IO_ERROR_CANCELLED)) return FALSE;
  g_autoptr(GError) problem=NULL;g_autoptr(CwcAvailabilityCopy) copy=cwc_availability_cache_read(m->registry,m->source,url,cancel,&problem);
  if(!copy) {if(g_error_matches(problem,G_IO_ERROR,G_IO_ERROR_INVALID_DATA)) g_set_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,"%s — %s",network->message,problem->message);return FALSE;}
  cwc_availability_remote_free(m->remote);g_clear_pointer(&m->resources,g_ptr_array_unref);m->remote=copy->remote;copy->remote=NULL;m->resources=copy->resources;copy->resources=NULL;m->saved_copy=TRUE;m->saved_at=copy->saved_at;
  g_autoptr(GDateTime) date=g_date_time_new_from_unix_local(copy->saved_at);g_autofree gchar *when=g_date_time_format(date,"%Y-%m-%d %H:%M:%S");g_free(m->notice);m->notice=g_strdup_printf(_("Saved availability copy from %s. %s"),when,network->message);return TRUE;
}
static Model *load_model(const gchar *uid,const gchar *url,gboolean restore,GCancellable *cancel,GError **error) {
  Model *m=g_new0(Model,1);m->refs=1;m->registry=cwc_registry_open(cancel,error);
  if(m->registry) m->source=e_source_registry_ref_source(m->registry,uid);
  if(!m->source) {if(!error || !*error) g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("This account or calendar has been removed"));model_free(m);return NULL;}
  g_autofree gchar *remembered=NULL;
  if(restore) {
    g_autoptr(CwcAvailabilityRemote) base=cwc_availability_connection_context(m->registry,m->source,NULL,NULL);
    if(base && (!url || !*url || !g_strcmp0(url,base->collection))) remembered=cwc_availability_target_read(m->registry,m->source,cancel,NULL);
  }
  if(remembered) url=remembered;
  g_autoptr(CwcAvailabilityRemote) context=cwc_availability_connection_context(m->registry,m->source,url,error);if(!context) {model_free(m);return NULL;}
  gint64 started=g_get_monotonic_time();g_autoptr(GError) problem=NULL;m->remote=cwc_availability_remote_load(m->registry,m->source,context->collection,cancel,&problem);
  if(!m->remote) {
    if(fallback(m,context->collection,problem,cancel,error)) return model_checked(m,error);
    if(!error || !*error) g_propagate_error(error,g_steal_pointer(&problem));
    model_free(m);return NULL;
  }
  if(m->remote->resource_storage) {
    m->resources=cwc_availability_resources(m->registry,m->source,m->remote,cancel,&problem);
    if(problem) {
      if(fallback(m,context->collection,problem,cancel,error)) return model_checked(m,error);
      if(error && *error) {model_free(m);return NULL;}
      m->notice=g_strdup(problem->message);return model_checked(m,error);
    }
  }
  if(!m->remote->inbox || m->remote->property_known) {
    if(!cwc_availability_cache_store(m->registry,m->source,m->remote,m->resources,started,cancel,&problem)) m->notice=g_strdup_printf(_("Availability was read; saving its offline copy failed: %s"),problem->message);
  }
  return model_checked(m,error);
}
static gchar *calendar_uid(ICalComponent *calendar) {
  g_autoptr(ICalComponent) top=calendar ? i_cal_component_get_first_component(calendar,I_CAL_VAVAILABILITY_COMPONENT):NULL;
  return top ? g_strdup(i_cal_component_get_uid(top)):NULL;
}
static ICalComponent *parse(Work *w,GError **error) {
  ICalComponent *calendar=i_cal_component_new_from_string(w->text ?: "");
  if(!calendar || !cwc_availability_validate(calendar,CWC_AVAILABILITY_SINGLE | (w->model->remote->timezone_references ? CWC_AVAILABILITY_ZONE_REFERENCES:0),error)) {
    if(!error || !*error) g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("Enter a complete availability calendar"));
    g_clear_object(&calendar);return NULL;
  }
  return calendar;
}
static gchar *event_key(ESourceRegistry *registry,const gchar *uid) {
  g_autoptr(ESource) source=e_source_registry_ref_source(registry,uid);
  if(!source || !e_source_has_extension(source,E_SOURCE_EXTENSION_CALENDAR) || !e_source_registry_check_enabled(registry,source)) return NULL;
  const gchar *backend=e_source_backend_get_backend_name(e_source_get_extension(source,E_SOURCE_EXTENSION_CALENDAR));
  if(!g_strcmp0(backend,"caldav")) {g_autoptr(CwcAvailabilityRemote) context=cwc_availability_connection_context(registry,source,NULL,NULL);return context ? g_strdup(context->binding):NULL;}
  if(g_strcmp0(backend,"local")) return NULL;
  return g_strdup_printf("local:%s:%s",uid,e_source_get_parent(source) ?: "");
}
static gchar *preview_calendar_changed(GError **error) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_WRONG_ETAG,_("The preview calendar changed. Select it again."));return NULL;}
static gchar *preview(Work *w,ICalComponent *calendar,GCancellable *cancel,GError **error) {
  g_autofree gchar *iso=g_strconcat(w->date ?: "","T00:00:00Z",NULL);
  g_autoptr(GDateTime) from=g_date_time_new_from_iso8601(iso,NULL),to=from ? g_date_time_add_days(from,7):NULL;
  if(!from || strlen(w->date)!=10) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Enter a preview date as YYYY-MM-DD"));return NULL;}
  if(!to) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Choose a seven-day preview within supported calendar dates"));return NULL;}
  g_autoptr(GArray) periods=w->inputs ? cwc_availability_periods_many(w->inputs,g_date_time_to_unix(from),g_date_time_to_unix(to),cancel,error):cwc_availability_periods(calendar,g_date_time_to_unix(from),g_date_time_to_unix(to),cancel,error);if(!periods) return NULL;
  g_autofree gchar *calendar_notice=NULL;g_autoptr(GString) participant_notice=g_string_new(NULL);
  if(w->event_uid) {
    g_autofree gchar *before=event_key(w->model->registry,w->event_uid);
    if(!before || g_strcmp0(before,w->event_key)) return preview_calendar_changed(error);
    g_autoptr(ESource) source=e_source_registry_ref_source(w->model->registry,w->event_uid);if(!source) return preview_calendar_changed(error);g_autoptr(ECalClient) client=cwc_calendar_connect(source,cancel,error);if(!client) return NULL;
    if(w->include_events) {
      g_autoptr(CwcFreeBusy) scheduled=cwc_calendar_scheduled_busy(client,g_date_time_to_unix(from),g_date_time_to_unix(to),cancel,error);if(!scheduled) return NULL;
      GArray *combined=cwc_availability_overlay(periods,scheduled,g_date_time_to_unix(from),g_date_time_to_unix(to),cancel,error);if(!combined) return NULL;g_array_unref(periods);periods=combined;calendar_notice=g_strdup(scheduled->message);
    }
    if(w->users) {
      g_autoptr(GPtrArray) people=cwc_participants_free_busy_as(client,w->identity,(const gchar *const *)w->users,g_date_time_to_unix(from),g_date_time_to_unix(to),cancel,error);if(!people) return NULL;
      gboolean complete=people->len==g_strv_length(w->users);
      for(guint i=0;i<people->len;i++) {CwcFreeBusy *person=people->pdata[i];g_string_append_printf(participant_notice,"%s — %s\n",person->address ?: _("Participants"),person->complete ? _("Complete availability"):_("Availability unknown or incomplete"));if(person->message) g_string_append_printf(participant_notice,"%s\n",person->message);complete&=person->complete;}
      if(!complete) {g_set_error(error,G_IO_ERROR,G_IO_ERROR_PARTIAL_INPUT,"%s\n%s",_("Complete participant availability is required for the combined preview"),participant_notice->str);return NULL;}
      for(guint i=0;i<people->len;i++) {GArray *combined=cwc_availability_overlay(periods,people->pdata[i],g_date_time_to_unix(from),g_date_time_to_unix(to),cancel,error);if(!combined) return NULL;g_array_unref(periods);periods=combined;}
    }
    g_autofree gchar *after=event_key(w->model->registry,w->event_uid);if(g_strcmp0(after,w->event_key)) return preview_calendar_changed(error);
  }
  GString *result=g_string_new(_("Seven-day preview (UTC)"));g_string_append_c(result,'\n');
  if(w->inputs) g_string_append_printf(result,_("Selected availability configurations: %u\n"),w->inputs->len);
  if(w->include_events) g_string_append_printf(result,_("Calendar busy periods: %s\n"),w->event_name);
  if(w->users) {g_string_append_printf(result,_("Participant availability via: %s\n"),w->event_name);if(w->identity && *w->identity) g_string_append_printf(result,_("Scheduling address: %s\n"),w->identity);g_string_append(result,participant_notice->str);}
  if(w->model->saved_copy && w->model->notice) g_string_append_printf(result,"%s\n",w->model->notice);
  if(calendar_notice) g_string_append_printf(result,"%s\n",calendar_notice);
  for(guint i=0;i<periods->len;i++) {
    CwcBusyPeriod p=g_array_index(periods,CwcBusyPeriod,i);
    g_autoptr(GDateTime) a=g_date_time_new_from_unix_utc(p.start),b=g_date_time_new_from_unix_utc(p.end);
    g_autofree gchar *left=g_date_time_format(a,"%Y-%m-%d %H:%M"),*right=g_date_time_format(b,"%Y-%m-%d %H:%M");
    const gchar *kind=p.kind==CWC_BUSY_FREE ? _("Free"):p.kind==CWC_BUSY_TENTATIVE ? _("Tentative"):p.kind==CWC_BUSY_UNAVAILABLE ? _("Unavailable"):p.kind==CWC_BUSY_OTHER ? _("Busy (server extension)"):_("Busy");
    g_string_append_printf(result,"%s — %s  %s\n",left,right,kind);
  }
  return g_string_free(result,FALSE);
}
static void work(GTask *task,gpointer unused G_GNUC_UNUSED,gpointer data,GCancellable *cancel) {
  Work *w=data;Result *r=g_new0(Result,1);r->generation=w->generation;g_autoptr(GError) error=NULL;
  if(w->action==LOAD) {r->model=load_model(w->uid,w->url,w->restore,cancel,&error);r->uid=w->expected ? g_strdup(w->expected->uid):NULL;r->href=w->expected ? g_strdup(w->expected->href):NULL;}
  else if(w->action==DISCOVER) {
    g_autoptr(ESourceRegistry) registry=cwc_registry_open(cancel,&error);
    g_autoptr(ESource) source=registry ? e_source_registry_ref_source(registry,w->uid):NULL;
    if(registry && !source) g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("This account or calendar has been removed"));
    g_autoptr(CwcDavCatalog) catalog=source ? cwc_dav_catalog_load(registry,source,cancel,&error):NULL;
    if(catalog) {
      r->targets=g_ptr_array_new_with_free_func(g_free);
      for(guint i=0;i<catalog->calendars->len;i++) {
        EWebDAVDiscoveredSource *item=catalog->calendars->pdata[i];
        g_autoptr(CwcAvailabilityRemote) context=cwc_availability_connection_context(registry,source,item->href,NULL);
        if(context) g_ptr_array_add(r->targets,g_strdup(item->href));
      }
      if(!r->targets->len) r->message=g_strdup(_("No calendars were discovered at this address"));
      else if(catalog->warnings->len) r->message=g_strdup(catalog->warnings->str);
    }
  }
  else if(w->action==PREVIEW) {g_autoptr(ICalComponent) calendar=w->inputs ? NULL:parse(w,&error);if(w->inputs || calendar) r->preview=preview(w,calendar,cancel,&error);}
  else {
    g_autoptr(ICalComponent) calendar=w->action==SAVE ? parse(w,&error):NULL;
    if(!error) {
      r->uid=calendar_uid(calendar);r->href=w->expected ? g_strdup(w->expected->href):NULL;
      r->saved=cwc_availability_submit(w->model->registry,w->model->source,w->model->remote,w->expected,w->property,calendar,&r->queued,cancel,&error);
      if(r->saved && !r->queued) r->model=load_model(w->uid,w->model->remote->collection,FALSE,cancel,&error);
    }
  }
  if(w->remember && r->model && !r->model->saved_copy) {
    g_autoptr(GError) persistence=NULL;
    if(!cwc_availability_target_store(r->model->registry,r->model->source,r->model->remote,cancel,&persistence)) {
      g_free(r->model->notice);r->model->notice=g_strdup_printf(_("Saving the availability target failed: %s"),persistence->message);
    }
  }
  r->denied=g_error_matches(error,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED);if(error) {g_free(r->message);r->message=g_strdup(error->message);}g_task_return_pointer(task,r,result_free);
}
static gchar *text(GtkWidget *view) {
  GtkTextBuffer *buffer=gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));GtkTextIter a,b;gtk_text_buffer_get_bounds(buffer,&a,&b);return gtk_text_buffer_get_text(buffer,&a,&b,FALSE);
}
static void set_text(GtkWidget *view,const gchar *value) {g_autofree gchar *valid=g_utf8_make_valid(value ?: "",-1);gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)),valid,-1);}
static gboolean ask(Manager *m,const gchar *message) {
  m->modal=TRUE;GtkWidget *dialog=gtk_message_dialog_new(GTK_WINDOW(m->dialog),GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,GTK_MESSAGE_QUESTION,GTK_BUTTONS_OK_CANCEL,"%s",message);g_object_ref_sink(dialog);
  gint answer=gtk_dialog_run(GTK_DIALOG(dialog));gtk_widget_destroy(dialog);g_object_unref(dialog);m->modal=FALSE;check_pending(m);return !m->destroyed && answer==GTK_RESPONSE_OK;
}
static gboolean discard(Manager *m) {
  if(!m->dirty) return TRUE;
  return ask(m,_("Discard the unsaved availability draft?"));
}
static void choose(Manager *m,gint index) {
  m->selected=index;m->expected=NULL;m->property=index==0;m->filling=TRUE;
  const gchar *value="";const gchar *problem=NULL;
  if(m->model) {
    if(m->property) {value=m->model->remote->text;problem=m->model->remote->property_error ? m->model->remote->property_error->message:NULL;}
    else if(index>=2 && m->model->resources && (guint)(index-2)<m->model->resources->len) {
      m->expected=m->model->resources->pdata[index-2];value=m->expected->text;problem=m->expected->error ? m->expected->error->message:NULL;
    }
  }
  set_text(m->editor,value);set_text(m->preview,"");m->dirty=FALSE;m->filling=FALSE;
  gtk_label_set_text(GTK_LABEL(m->status),problem ?: (m->model && m->model->notice ? m->model->notice:_("Ready")));controls(m);
}
static void selected(GtkComboBox *combo,Manager *m) {
  g_autoptr(GObject) hold=G_OBJECT(g_object_ref(m->dialog));
  if(m->filling || m->busy) return;
  gint index=gtk_combo_box_get_active(combo);
  if(!discard(m)) {if(!m->destroyed) {m->filling=TRUE;gtk_combo_box_set_active(combo,m->selected);m->filling=FALSE;}return;}
  choose(m,index);
}
static void changed(GtkTextBuffer *buffer G_GNUC_UNUSED,Manager *m) {if(!m->destroyed && !gtk_widget_in_destruction(m->dialog) && !m->filling) {m->dirty=TRUE;set_text(m->preview,"");controls(m);}}
static void populate(Manager *m,const gchar *uid,const gchar *href) {
  m->filling=TRUE;gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(m->choices));
  gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(m->choices),_("Scheduling inbox availability"));
  gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(m->choices),_("New availability resource"));gint chosen=m->property ? 0:1;
  for(guint i=0;m->model->resources && i<m->model->resources->len;i++) {
    CwcAvailabilityResource *row=m->model->resources->pdata[i];
    g_autoptr(ICalComponent) top=row->calendar ? i_cal_component_get_first_component(row->calendar,I_CAL_VAVAILABILITY_COMPONENT):NULL;
    const gchar *summary=top ? i_cal_component_get_summary(top):NULL;
    g_autofree gchar *label=g_strdup_printf("%s · %s",summary && *summary ? summary:_("Availability"),row->href);
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(m->choices),label);
    if(!m->property && ((href && !g_strcmp0(href,row->href)) || (!href && uid && !g_strcmp0(uid,row->uid)))) chosen=i+2;
  }
  gtk_combo_box_set_active(GTK_COMBO_BOX(m->choices),chosen);gtk_entry_set_text(GTK_ENTRY(m->url),m->model->remote->collection);m->filling=FALSE;choose(m,chosen);
}
static void loaded(GObject *dialog,GAsyncResult *result,gpointer data G_GNUC_UNUSED) {
  Manager *m=g_object_get_data(dialog,"availability-manager");g_autoptr(GError) error=NULL;Result *r=g_task_propagate_pointer(G_TASK(result),&error);
  if(m->destroyed) {if(r) result_free(r);return;}
  m->busy=FALSE;
  if(r) {
    if(r->targets) {
      m->filling=TRUE;gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(m->targets));
      for(guint i=0;i<r->targets->len;i++) gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(m->targets),r->targets->pdata[i]);
      gtk_combo_box_set_active(GTK_COMBO_BOX(m->targets),-1);m->filling=FALSE;
      gtk_label_set_text(GTK_LABEL(m->status),_("Choose a collection to load"));
    }
    if(r->saved || r->queued) {m->dirty=FALSE;m->stale=TRUE;}
    if(r->queued) {g_free(m->queued);m->queued=g_strdup(r->queued);}
    if(r->model) {attach_registry(m,r->model);if(!r->model->saved_copy) m->denied=FALSE;model_free(m->access);m->access=NULL;model_free(m->model);m->model=r->model;r->model=NULL;m->expected=NULL;m->stale=FALSE;g_clear_pointer(&m->queued,g_free);populate(m,r->uid,r->href);}
    if(r->preview) {set_text(m->preview,r->preview);gtk_label_set_text(GTK_LABEL(m->status),_("Preview ready"));}
    if(r->message) gtk_label_set_text(GTK_LABEL(m->status),r->message);
    else if(m->queued) gtk_label_set_text(GTK_LABEL(m->status),_("Saved locally; open the pending change to review synchronization."));
    else if(r->saved) gtk_label_set_text(GTK_LABEL(m->status),m->model && m->model->saved_copy ? m->model->notice:_("Changes synchronized"));
    result_free(r);
  } else if(error) gtk_label_set_text(GTK_LABEL(m->status),error->message);
  if(m->model) {g_autoptr(GError) binding=NULL;if(!cwc_availability_connection_check(m->model->registry,m->model->source,m->model->remote,&binding)) m->stale=TRUE;}
  controls(m);check_pending(m);
}
static void controls(Manager *m) {
  if(m->destroyed || gtk_widget_in_destruction(m->dialog)) return;
  CwcAvailabilityRemote *r=m->model ? m->model->remote:NULL;
  CwcAvailabilityRemote *access=m->access ? m->access->remote:r;
  gboolean property=m->property && r && r->inbox && r->property_known && access->property_known && !g_strcmp0(r->inbox,access->inbox);
  gboolean resource=!m->property && r && access->resource_storage && (m->expected || m->selected==1);
  gboolean same_url=r && !g_strcmp0(gtk_entry_get_text(GTK_ENTRY(m->url)),r->collection);
  gboolean ready=same_url && !m->busy && !m->stale && !m->denied && !m->queued && (property || resource);
  gboolean writable=property ? !access->inbox_privileges_known || access->inbox_write_properties:resource && (m->expected || !access->privileges_known || access->bind);
  gtk_widget_set_sensitive(m->targets,!m->busy && !m->queued);gtk_widget_set_sensitive(m->discover,!m->busy);
  gtk_widget_set_sensitive(m->url,!m->busy);gtk_widget_set_sensitive(m->load,!m->busy);gtk_widget_set_sensitive(m->choices,!m->busy && !m->queued && !m->stale);
  gtk_widget_set_sensitive(m->details,ready && writable && m->buffer && gtk_text_buffer_get_char_count(m->buffer)>0);
  gtk_text_view_set_editable(GTK_TEXT_VIEW(m->editor),ready && writable);gtk_widget_set_sensitive(m->template_box,ready && writable);
  gtk_widget_set_sensitive(m->save,ready && writable && m->dirty);
  gtk_widget_set_sensitive(m->remove,ready && (property ? writable && r->present:resource && m->expected && (!access->privileges_known || access->unbind)));
  gtk_widget_set_sensitive(m->preview_cancel,m->busy && m->previewing);gtk_widget_set_sensitive(m->combined,!m->busy && r!=NULL);gtk_widget_set_sensitive(m->preview_date,!m->busy);
  gtk_widget_set_sensitive(m->preview_button,!m->busy && r!=NULL);gtk_widget_set_sensitive(m->queued_button,!m->busy && m->queued!=NULL);
  if(r) {
    g_autofree gchar *cap=g_strdup_printf(_("Resource storage: %s · Inbox property: %s · Exclusive lock advertised: %s"),access->resource_storage ? _("Yes"):_("No"),r->inbox ? _("Yes"):_("No"),access->locking ? _("Yes"):_("No"));
    gtk_label_set_text(GTK_LABEL(m->capabilities),cap);
  }
}
static void launch(Manager *m,Work *w) {
  g_clear_object(&m->cancel);m->cancel=g_cancellable_new();m->previewing=w->action==PREVIEW;m->busy=TRUE;controls(m);if(w->action==PREVIEW) set_text(m->preview,"");gtk_label_set_text(GTK_LABEL(m->status),_("Working…"));
  GTask *task=g_task_new(m->dialog,m->cancel,loaded,NULL);g_task_set_task_data(task,w,work_free);g_task_run_in_thread(task,work);g_object_unref(task);
}
static void start(Manager *m,Action action) {
  if(m->busy || m->destroyed) return;
  Work *w=g_new0(Work,1);w->action=action;w->generation=++m->generation;w->uid=g_strdup(m->uid);w->url=g_strdup(gtk_entry_get_text(GTK_ENTRY(m->url)));w->model=model_ref(m->model);w->expected=m->expected;w->property=m->property;w->restore=m->initial && action==LOAD;w->remember=action==LOAD;if(action==LOAD) m->initial=FALSE;
  w->text=text(m->editor);w->date=g_strdup(gtk_entry_get_text(GTK_ENTRY(m->preview_date)));launch(m,w);
}
static void url_changed(GtkEntry *entry G_GNUC_UNUSED,Manager *m) {if(!m->filling) controls(m);}
static void reload(GtkButton *button G_GNUC_UNUSED,Manager *m) {g_autoptr(GObject) hold=G_OBJECT(g_object_ref(m->dialog));if(discard(m)) start(m,LOAD);}
static void discover_clicked(GtkButton *button G_GNUC_UNUSED,Manager *m) {start(m,DISCOVER);}
static void target_selected(GtkComboBoxText *combo,Manager *m) {
  if(m->filling || m->busy || m->queued) return;
  g_autofree gchar *url=gtk_combo_box_text_get_active_text(combo);if(!url) return;
  g_autoptr(GObject) hold=G_OBJECT(g_object_ref(m->dialog));
  if(!discard(m)) {if(!m->destroyed) {m->filling=TRUE;gtk_combo_box_set_active(GTK_COMBO_BOX(combo),-1);m->filling=FALSE;}return;}
  gtk_entry_set_text(GTK_ENTRY(m->url),url);start(m,LOAD);
}
static void details_clicked(GtkButton *button G_GNUC_UNUSED,Manager *m) {
  if(m->busy || m->destroyed || !m->model) return;
  g_autoptr(GObject) hold=G_OBJECT(g_object_ref(m->dialog));g_autofree gchar *wire=text(m->editor);g_autoptr(GError) error=NULL;m->modal=TRUE;
  g_autofree gchar *updated=cwc_availability_details_edit(GTK_WINDOW(m->dialog),wire,m->model->remote->timezone_references ? CWC_AVAILABILITY_ZONE_REFERENCES:0,&error);m->modal=FALSE;
  if(!m->destroyed) {if(updated) set_text(m->editor,updated);if(error) gtk_label_set_text(GTK_LABEL(m->status),error->message);check_pending(m);}
}
static gboolean minutes(GtkWidget *entry,guint *value) {
  const gchar *s=gtk_entry_get_text(GTK_ENTRY(entry));
  if(strlen(s)!=5 || s[2]!=':' || !g_ascii_isdigit(s[0]) || !g_ascii_isdigit(s[1]) || !g_ascii_isdigit(s[3]) || !g_ascii_isdigit(s[4])) return FALSE;
  guint h=(s[0]-'0')*10+s[1]-'0',n=(s[3]-'0')*10+s[4]-'0';if(h>23 || n>59) return FALSE;*value=h*60+n;return TRUE;
}
static void weekly(GtkButton *button G_GNUC_UNUSED,Manager *m) {
  g_autoptr(GObject) hold=G_OBJECT(g_object_ref(m->dialog));
  if(m->busy || !m->model) return;
  guint days=0,from=0,to=0;for(guint i=0;i<7;i++) if(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(m->days[i]))) days|=1u<<i;
  if(!minutes(m->from,&from) || !minutes(m->to,&to)) {gtk_label_set_text(GTK_LABEL(m->status),_("Enter template times as HH:MM"));return;}
  if(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(m->overnight))) to+=1440;
  g_autoptr(GError) error=NULL;g_autoptr(ICalComponent) calendar=cwc_availability_weekly(gtk_entry_get_text(GTK_ENTRY(m->zone)),gtk_entry_get_text(GTK_ENTRY(m->date)),days,from,to,&error);
  if(!calendar) {gtk_label_set_text(GTK_LABEL(m->status),error->message);return;}
  g_autoptr(ICalComponent) top=i_cal_component_get_first_component(calendar,I_CAL_VAVAILABILITY_COMPONENT);i_cal_component_set_summary(top,gtk_entry_get_text(GTK_ENTRY(m->summary)));
  if(m->expected) {
    g_autoptr(ICalComponent) original=g_utf8_validate(m->expected->text ?: "",-1,NULL) ? i_cal_component_new_from_string(m->expected->text ?: ""):NULL;
    g_autofree gchar *saved_uid=m->expected->uid ? g_strdup(m->expected->uid):calendar_uid(original);
    if(saved_uid && *saved_uid) i_cal_component_set_uid(top,saved_uid);
  }
  g_autofree gchar *before=text(m->editor);
  if(*before) {
    if(!ask(m,_("Replace the complete draft with this weekly template? Review the generated calendar before saving."))) return;
  }
  g_autofree gchar *wire=cwc_component_serialize(calendar);set_text(m->editor,wire);gtk_label_set_text(GTK_LABEL(m->status),_("Weekly template prepared. Review or preview it before saving."));
}
static GtkWidget *preview_row(GtkBox *box,const gchar *label,ICalComponent *calendar,const GError *error,gboolean active) {
  GtkWidget *check=gtk_check_button_new_with_label(label);GtkWidget *title=gtk_bin_get_child(GTK_BIN(check));if(GTK_IS_LABEL(title)) {gtk_label_set_ellipsize(GTK_LABEL(title),PANGO_ELLIPSIZE_MIDDLE);gtk_label_set_max_width_chars(GTK_LABEL(title),70);}gtk_widget_set_tooltip_text(check,label);gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(check),active);gtk_box_pack_start(box,check,FALSE,FALSE,0);
  if(calendar) g_object_set_data_full(G_OBJECT(check),"calendar",g_object_ref(calendar),g_object_unref);
  if(error) g_object_set_data_full(G_OBJECT(check),"problem",g_error_copy(error),(GDestroyNotify)g_error_free);
  return check;
}
static void event_toggled(GtkToggleButton *check,GtkWidget *combo) {gtk_widget_set_sensitive(combo,gtk_toggle_button_get_active(check));}
static void calendar_toggled(GtkToggleButton *check G_GNUC_UNUSED,GtkWidget *combo) {
  GtkToggleButton *events=g_object_get_data(G_OBJECT(combo),"include-events"),*people=g_object_get_data(G_OBJECT(combo),"include-people");gtk_widget_set_sensitive(combo,gtk_toggle_button_get_active(events) || gtk_toggle_button_get_active(people));
}
static gchar **preview_people(GtkWidget *view,GError **error) {
  g_autofree gchar *wire=text(view);g_auto(GStrv) lines=g_strsplit(wire,"\n",-1);g_autoptr(GPtrArray) users=g_ptr_array_new_with_free_func(g_free);
  for(guint i=0;lines[i];i++) {gchar *line=g_strstrip(lines[i]);if(!*line) continue;g_autofree gchar *email=cwc_free_busy_email(line,error);if(!email) return NULL;gboolean duplicate=FALSE;for(guint j=0;j<users->len;j++) if(!g_ascii_strcasecmp(users->pdata[j],email)) duplicate=TRUE;if(!duplicate) g_ptr_array_add(users,g_steal_pointer(&email));if(users->len>64) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NO_SPACE,_("Query at most 64 participants at a time"));return NULL;}}
  if(!users->len) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Add at least one participant to query"));return NULL;}g_ptr_array_add(users,NULL);return (gchar **)g_ptr_array_free(g_steal_pointer(&users),FALSE);
}
static void combined_clicked(GtkButton *button G_GNUC_UNUSED,Manager *m) {
  if(m->busy || m->destroyed || !m->model) return;
  g_autoptr(GObject) hold=G_OBJECT(g_object_ref(m->dialog));Model *model=model_ref(m->model);m->modal=TRUE;
  GtkWidget *dialog=gtk_dialog_new_with_buttons(_("Choose configurations to preview"),GTK_WINDOW(m->dialog),GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,_("Cancel"),GTK_RESPONSE_CANCEL,_("Preview seven days"),GTK_RESPONSE_APPLY,NULL);g_object_ref_sink(dialog);gtk_widget_set_name(dialog,"availability-preview-selection");gtk_window_set_default_size(GTK_WINDOW(dialog),720,640);
  GtkWidget *content=gtk_dialog_get_content_area(GTK_DIALOG(dialog));gtk_container_set_border_width(GTK_CONTAINER(content),12);gtk_box_set_spacing(GTK_BOX(content),8);
  GtkWidget *hint=gtk_label_new(_("Select loaded configurations to combine. The current draft replaces its loaded version."));gtk_label_set_line_wrap(GTK_LABEL(hint),TRUE);gtk_box_pack_start(GTK_BOX(content),hint,FALSE,FALSE,0);
  GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL),*rows=gtk_box_new(GTK_ORIENTATION_VERTICAL,6);gtk_widget_set_name(rows,"availability-preview-sources");gtk_container_add(GTK_CONTAINER(scroll),rows);gtk_box_pack_start(GTK_BOX(content),scroll,TRUE,TRUE,0);
  g_autofree gchar *draft=text(m->editor);g_autoptr(GError) draft_error=NULL;g_autoptr(ICalComponent) draft_calendar=*draft ? i_cal_component_new_from_string(draft):NULL;
  if(draft_calendar && !cwc_availability_validate(draft_calendar,CWC_AVAILABILITY_SINGLE | (model->remote->timezone_references ? CWC_AVAILABILITY_ZONE_REFERENCES:0),&draft_error)) g_clear_object(&draft_calendar);
  if(*draft && !draft_calendar && !draft_error) g_set_error_literal(&draft_error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("Enter a complete availability calendar"));
  preview_row(GTK_BOX(rows),_("Current draft"),draft_calendar,draft_error,*draft!=0);
  if(!m->property && model->remote->present) preview_row(GTK_BOX(rows),_("Scheduling inbox availability"),model->remote->calendar,model->remote->property_error,TRUE);
  for(guint i=0;model->resources && i<model->resources->len;i++) {CwcAvailabilityResource *resource=model->resources->pdata[i];if(m->expected && !g_strcmp0(resource->href,m->expected->href)) continue;preview_row(GTK_BOX(rows),resource->href,resource->calendar,resource->error,TRUE);}
  if(model->remote->resource_storage && !model->resources) {g_autoptr(GError) missing=g_error_new_literal(G_IO_ERROR,G_IO_ERROR_PARTIAL_INPUT,_("Reload the collection to obtain its availability resources"));preview_row(GTK_BOX(rows),_("Availability resource list is incomplete"),NULL,missing,TRUE);}
  GtkWidget *include=gtk_check_button_new_with_label(_("Include calendar busy periods")),*calendars=gtk_combo_box_text_new();gtk_widget_set_name(include,"availability-preview-include-events");gtk_widget_set_name(calendars,"availability-preview-calendar");atk_object_set_name(gtk_widget_get_accessible(calendars),_("Calendar for busy periods"));
  GtkWidget *include_people=gtk_check_button_new_with_label(_("Include participant availability"));gtk_widget_set_name(include_people,"availability-preview-include-people");GtkWidget *people_box=gtk_box_new(GTK_ORIENTATION_VERTICAL,6),*identity=gtk_entry_new(),*people=gtk_text_view_new();gtk_widget_set_name(identity,"availability-preview-identity");gtk_widget_set_name(people,"availability-preview-people");gtk_entry_set_placeholder_text(GTK_ENTRY(identity),_("Automatic for accounts with one address"));atk_object_set_name(gtk_widget_get_accessible(identity),_("Your scheduling address"));atk_object_set_name(gtk_widget_get_accessible(people),_("Participant email addresses"));gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(people),GTK_WRAP_WORD_CHAR);GtkWidget *people_scroll=gtk_scrolled_window_new(NULL,NULL);gtk_widget_set_size_request(people_scroll,-1,70);gtk_container_add(GTK_CONTAINER(people_scroll),people);gtk_box_pack_start(GTK_BOX(people_box),gtk_label_new(_("Your scheduling address")),FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(people_box),identity,FALSE,FALSE,0);GtkWidget *people_hint=gtk_label_new(_("Participant email addresses, one per line. Queries use the selected calendar account."));gtk_label_set_line_wrap(GTK_LABEL(people_hint),TRUE);gtk_box_pack_start(GTK_BOX(people_box),people_hint,FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(people_box),people_scroll,FALSE,FALSE,0);
  g_object_set_data(G_OBJECT(calendars),"include-events",include);g_object_set_data(G_OBJECT(calendars),"include-people",include_people);g_signal_connect(include,"toggled",G_CALLBACK(calendar_toggled),calendars);g_signal_connect(include_people,"toggled",G_CALLBACK(calendar_toggled),calendars);g_signal_connect(include_people,"toggled",G_CALLBACK(event_toggled),people_box);
  GList *sources=e_source_registry_list_sources(model->registry,E_SOURCE_EXTENSION_CALENDAR);
  for(GList *it=sources;it;it=it->next) {ESource *source=it->data;g_autofree gchar *key=event_key(model->registry,e_source_get_uid(source));if(key) {g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(model->registry,source);g_autofree gchar *label=g_strdup_printf("%s · %s",e_source_get_display_name(source),settings->url ?: _("Local calendar"));gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(calendars),e_source_get_uid(source),label);}}
  g_list_free_full(sources,g_object_unref);GList *renderers=gtk_cell_layout_get_cells(GTK_CELL_LAYOUT(calendars));for(GList *it=renderers;it;it=it->next) if(GTK_IS_CELL_RENDERER_TEXT(it->data)) g_object_set(it->data,"ellipsize",PANGO_ELLIPSIZE_END,"max-width-chars",60,NULL);g_list_free(renderers);gtk_combo_box_set_active(GTK_COMBO_BOX(calendars),0);if(!gtk_combo_box_set_active_id(GTK_COMBO_BOX(calendars),m->uid)) gtk_combo_box_set_active(GTK_COMBO_BOX(calendars),0);gtk_widget_set_sensitive(calendars,FALSE);gtk_box_pack_start(GTK_BOX(content),include,FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(content),include_people,FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(content),gtk_label_new(_("Calendar account for busy queries")),FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(content),calendars,FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(content),people_box,FALSE,FALSE,0);gtk_widget_set_sensitive(people_box,FALSE);if(m->preview_calendar) gtk_combo_box_set_active_id(GTK_COMBO_BOX(calendars),m->preview_calendar);gtk_entry_set_text(GTK_ENTRY(identity),m->preview_identity ?: "");set_text(people,m->preview_people ?: "");gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(include),m->preview_events);gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(include_people),m->preview_participants);
  GtkWidget *status=gtk_label_new(NULL);gtk_widget_set_name(status,"availability-preview-selection-status");gtk_label_set_line_wrap(GTK_LABEL(status),TRUE);gtk_box_pack_start(GTK_BOX(content),status,FALSE,FALSE,0);gtk_widget_show_all(dialog);Work *chosen=NULL;
  while(gtk_dialog_run(GTK_DIALOG(dialog))==GTK_RESPONSE_APPLY && !m->destroyed) {
    g_autoptr(GError) error=NULL;GPtrArray *inputs=g_ptr_array_new_with_free_func(g_object_unref);GList *checks=gtk_container_get_children(GTK_CONTAINER(rows));
    for(GList *it=checks;it && !error;it=it->next) if(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(it->data))) {const GError *problem=g_object_get_data(G_OBJECT(it->data),"problem");ICalComponent *calendar=g_object_get_data(G_OBJECT(it->data),"calendar");if(problem) error=g_error_copy(problem);else if(calendar) g_ptr_array_add(inputs,cwc_component_clone(calendar));else g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_PARTIAL_INPUT,_("Select a complete availability configuration"));}
    g_list_free(checks);if((!inputs->len || inputs->len>256) && !error) g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Select between 1 and 256 availability configurations"));
    g_autoptr(GHashTable) uids=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
    for(guint i=0;i<inputs->len && !error;i++) {g_autoptr(ICalComponent) profile=i_cal_component_get_first_component(inputs->pdata[i],I_CAL_VAVAILABILITY_COMPONENT);const gchar *uid=profile ? i_cal_component_get_uid(profile):NULL;if(!uid || g_hash_table_contains(uids,uid)) g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("Select one availability configuration for each UID"));else g_hash_table_add(uids,g_strdup(uid));}
    gboolean query_events=gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(include)),query_people=gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(include_people));g_auto(GStrv) users=query_people && !error ? preview_people(people,&error):NULL;g_autofree gchar *person_identity=NULL;if(query_people && !error && *gtk_entry_get_text(GTK_ENTRY(identity))) person_identity=cwc_free_busy_email(gtk_entry_get_text(GTK_ENTRY(identity)),&error);
    const gchar *event_uid=(query_events || query_people) ? gtk_combo_box_get_active_id(GTK_COMBO_BOX(calendars)):NULL;g_autofree gchar *key=event_uid ? event_key(model->registry,event_uid):NULL;
    if((query_events || query_people) && !key && !error) g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("Select an enabled local or CalDAV calendar"));
    if(error) {g_ptr_array_unref(inputs);gtk_label_set_text(GTK_LABEL(status),error->message);continue;}
    chosen=g_new0(Work,1);chosen->action=PREVIEW;chosen->generation=++m->generation;chosen->uid=g_strdup(m->uid);chosen->date=g_strdup(gtk_entry_get_text(GTK_ENTRY(m->preview_date)));chosen->model=model_ref(model);chosen->inputs=inputs;chosen->include_events=query_events;chosen->users=g_steal_pointer(&users);chosen->identity=g_steal_pointer(&person_identity);chosen->event_uid=g_strdup(event_uid);chosen->event_key=g_steal_pointer(&key);chosen->event_name=gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(calendars));m->preview_events=query_events;m->preview_participants=query_people;g_free(m->preview_people);m->preview_people=text(people);g_free(m->preview_identity);m->preview_identity=g_strdup(gtk_entry_get_text(GTK_ENTRY(identity)));g_free(m->preview_calendar);m->preview_calendar=g_strdup(gtk_combo_box_get_active_id(GTK_COMBO_BOX(calendars)));break;
  }
  gtk_widget_destroy(dialog);g_object_unref(dialog);model_free(model);m->modal=FALSE;if(chosen) launch(m,chosen);if(!m->destroyed) check_pending(m);
}
static void preview_date_changed(GtkEntry *entry G_GNUC_UNUSED,Manager *m) {if(!m->destroyed) set_text(m->preview,"");}
static void preview_cancelled(GtkButton *button G_GNUC_UNUSED,Manager *m) {if(m->busy && m->previewing) g_cancellable_cancel(m->cancel);}
static void preview_clicked(GtkButton *button G_GNUC_UNUSED,Manager *m) {if(m->model) start(m,PREVIEW);}
static void response(GtkDialog *dialog,gint id,Manager *m) {
  g_autoptr(GObject) hold=G_OBJECT(g_object_ref(m->dialog));
  if(id==GTK_RESPONSE_CLOSE || id==GTK_RESPONSE_DELETE_EVENT) {if(discard(m)) gtk_widget_destroy(GTK_WIDGET(dialog));return;}
  if(m->busy || m->destroyed) return;
  if(id==GTK_RESPONSE_APPLY && gtk_widget_get_sensitive(m->save)) start(m,SAVE);
  else if(id==1002 && gtk_widget_get_sensitive(m->remove)) {
    if(ask(m,_("Delete this complete availability configuration?"))) start(m,REMOVE);
  } else if(id==1003 && m->queued) cwc_availability_review_open(GTK_WINDOW(dialog),m->queued,0);
}
static gboolean equal_model(Model *a,Model *b) {
  if(!a || !b) return FALSE;
  CwcAvailabilityRemote *x=a->remote,*y=b->remote;
  if(g_strcmp0(x->binding,y->binding) || g_strcmp0(x->inbox,y->inbox) || g_strcmp0(x->text,y->text) || x->present!=y->present || x->resource_storage!=y->resource_storage || x->property_known!=y->property_known || x->timezone_references!=y->timezone_references || x->privileges_known!=y->privileges_known || x->bind!=y->bind || x->unbind!=y->unbind || x->inbox_privileges_known!=y->inbox_privileges_known || x->inbox_write_properties!=y->inbox_write_properties || x->inbox_write_content!=y->inbox_write_content || x->locking!=y->locking || (a->resources ? a->resources->len:0)!=(b->resources ? b->resources->len:0)) return FALSE;
  g_autoptr(GHashTable) current=g_hash_table_new(g_str_hash,g_str_equal);
  for(guint i=0;b->resources && i<b->resources->len;i++) {CwcAvailabilityResource *row=b->resources->pdata[i];g_hash_table_insert(current,row->href,row);}
  for(guint i=0;a->resources && i<a->resources->len;i++) {
    CwcAvailabilityResource *before=a->resources->pdata[i],*after=g_hash_table_lookup(current,before->href);
    if(!after || g_strcmp0(before->text,after->text) || g_strcmp0(before->etag,after->etag)) return FALSE;
  }
  return TRUE;
}
static gboolean check_later(gpointer dialog) {cwc_availability_check(dialog);return G_SOURCE_REMOVE;}
static void observed(GObject *dialog,GAsyncResult *result,gpointer unused G_GNUC_UNUSED) {
  Manager *m=g_object_get_data(dialog,"availability-manager");g_autoptr(GError) error=NULL;Result *r=g_task_propagate_pointer(G_TASK(result),&error);m->checking=FALSE;
  if(m->destroyed || (r && r->generation!=m->generation)) {if(r) result_free(r);check_pending(m);return;}
  if(r && r->model) {g_autoptr(GError) binding=NULL;if(!cwc_availability_connection_check(r->model->registry,r->model->source,r->model->remote,&binding)) {model_free(r->model);r->model=NULL;g_free(r->message);r->message=g_strdup(binding->message);}}
  if(!m->busy && !m->modal && r && r->model && !g_strcmp0(gtk_entry_get_text(GTK_ENTRY(m->url)),r->model->remote->collection)) {
    gboolean same_binding=!m->model || !g_strcmp0(m->model->remote->binding,r->model->remote->binding);
    if(!same_binding) {m->stale=TRUE;gtk_label_set_text(GTK_LABEL(m->status),_("The availability connection changed. Reload and review your draft."));}
    else {
      gboolean require_refresh=m->stale,finished=FALSE;m->stale=FALSE;
      if(!r->model->saved_copy) m->denied=FALSE;
      if(!r->model->saved_copy || !m->access || m->access->saved_copy) {model_free(m->access);m->access=model_ref(r->model);}
      if(m->queued) {
        g_autoptr(GError) lookup=NULL;g_autoptr(CwcPending) pending=cwc_outbox_read(NULL,m->queued,&lookup);
        if(!pending && g_error_matches(lookup,G_FILE_ERROR,G_FILE_ERROR_NOENT)) {g_clear_pointer(&m->queued,g_free);finished=TRUE;}
      }
      if(finished) {
        m->stale=TRUE;gtk_label_set_text(GTK_LABEL(m->status),_("Pending availability change finished. Reloading the current server state…"));g_idle_add_full(G_PRIORITY_DEFAULT_IDLE,check_later,g_object_ref(dialog),g_object_unref);
      } else if(!m->dirty && !m->queued) {
        g_autofree gchar *uid=m->expected ? g_strdup(m->expected->uid):NULL,*href=m->expected ? g_strdup(m->expected->href):NULL;
        gboolean changed=!equal_model(m->model,r->model),copy_changed=!m->model || m->model->saved_copy!=r->model->saved_copy;
        if(changed || copy_changed || require_refresh || r->model->notice) {
          attach_registry(m,r->model);model_free(m->access);m->access=NULL;model_free(m->model);m->model=r->model;r->model=NULL;m->expected=NULL;populate(m,uid,href);
        }
      } else if(!equal_model(m->model,r->model)) gtk_label_set_text(GTK_LABEL(m->status),_("Server availability changed. Your draft and original version are preserved."));
      else if(require_refresh && m->dirty) gtk_label_set_text(GTK_LABEL(m->status),r->model->notice ?: _("Ready"));
    }
  } else if(!m->busy && !m->modal && r && r->message) {
    gtk_label_set_text(GTK_LABEL(m->status),r->message);if(r->denied) m->denied=TRUE;
    if(!r->model && m->model) {g_autoptr(GError) check=NULL;if(!cwc_availability_connection_check(m->model->registry,m->model->source,m->model->remote,&check)) m->stale=TRUE;}
  }
  if(r) result_free(r);
  controls(m);check_pending(m);
}
void cwc_availability_check(GtkWidget *dialog) {
  Manager *m=g_object_get_data(G_OBJECT(dialog),"availability-manager");if(!m || m->destroyed) return;
  if(m->busy || m->checking || m->modal) {m->check_needed=TRUE;return;}
  if(m->model && g_strcmp0(gtk_entry_get_text(GTK_ENTRY(m->url)),m->model->remote->collection)) return;
  Work *w=g_new0(Work,1);w->action=LOAD;w->generation=m->generation;w->uid=g_strdup(m->uid);w->url=g_strdup(gtk_entry_get_text(GTK_ENTRY(m->url)));m->checking=TRUE;
  GTask *task=g_task_new(dialog,m->check_cancel,observed,NULL);g_task_set_task_data(task,w,work_free);g_task_run_in_thread(task,work);g_object_unref(task);
}
static void check_pending(Manager *m) {
  if(!m->destroyed && m->check_needed && !m->busy && !m->checking && !m->modal) {m->check_needed=FALSE;g_idle_add_full(G_PRIORITY_DEFAULT_IDLE,check_later,g_object_ref(m->dialog),g_object_unref);}
}
static void queue_checked(GObject *file,GAsyncResult *result,gpointer data) {
  g_autoptr(GObject) hold=data;Manager *m=g_object_get_data(hold,"availability-manager");g_autoptr(GError) error=NULL;g_autoptr(GFileInfo) info=g_file_query_info_finish(G_FILE(file),result,&error);m->queue_checking=FALSE;
  if(!m->destroyed && !info && g_error_matches(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND)) cwc_availability_check(m->dialog);
}
static gboolean queue_poll(gpointer data) {
  Manager *m=data;if(m->destroyed) {m->queue_timer=0;return G_SOURCE_REMOVE;}
  if(m->queued && !m->queue_checking) {
    g_autofree gchar *name=g_strconcat(m->queued,".ini",NULL),*path=g_build_filename(g_get_user_data_dir(),"clock-with-caldav","outbox",name,NULL);g_autoptr(GFile) file=g_file_new_for_path(path);m->queue_checking=TRUE;
    g_file_query_info_async(file,G_FILE_ATTRIBUTE_STANDARD_TYPE,G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS,G_PRIORITY_DEFAULT,m->check_cancel,queue_checked,g_object_ref(m->dialog));
  }
  return G_SOURCE_CONTINUE;
}
static gboolean poll(gpointer data) {Manager *m=data;if(m->destroyed) {m->poll_timer=0;return G_SOURCE_REMOVE;}cwc_availability_check(m->dialog);return G_SOURCE_CONTINUE;}
static void pending_changed(GObject *watch G_GNUC_UNUSED,Manager *m) {cwc_availability_check(m->dialog);}
static void network_changed(GNetworkMonitor *network G_GNUC_UNUSED,gboolean available G_GNUC_UNUSED,Manager *m) {cwc_availability_check(m->dialog);}
static void source_changed(ESourceRegistry *registry G_GNUC_UNUSED,ESource *source G_GNUC_UNUSED,Manager *m) {cwc_availability_check(m->dialog);}
static void destroyed(GtkWidget *widget G_GNUC_UNUSED,Manager *m) {
  m->destroyed=TRUE;if(m->buffer) g_signal_handlers_disconnect_by_data(m->buffer,m);g_cancellable_cancel(m->cancel);g_cancellable_cancel(m->check_cancel);if(m->poll_timer) {g_source_remove(m->poll_timer);m->poll_timer=0;}
  if(m->queue_timer) {g_source_remove(m->queue_timer);m->queue_timer=0;}
  if(m->pending_watch) g_signal_handlers_disconnect_by_data(m->pending_watch,m);
  if(m->network) g_signal_handlers_disconnect_by_data(m->network,m);
  if(m->watch_registry) g_signal_handlers_disconnect_by_data(m->watch_registry,m);
  g_clear_object(&m->pending_watch);g_clear_object(&m->watch_registry);g_clear_object(&m->network);
}
static GtkWidget *entry(GtkGrid *grid,gint row,const gchar *label,const gchar *name,const gchar *value) {
  GtkWidget *title=gtk_label_new(label),*input=gtk_entry_new();gtk_label_set_xalign(GTK_LABEL(title),0);gtk_widget_set_name(input,name);gtk_entry_set_text(GTK_ENTRY(input),value ?: "");gtk_widget_set_hexpand(input,TRUE);gtk_grid_attach(grid,title,0,row,1,1);gtk_grid_attach(grid,input,1,row,1,1);return input;
}
static GtkWidget *text_page(GtkNotebook *book,const gchar *label,GtkWidget **view,const gchar *name,gboolean editable) {
  GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL);*view=gtk_text_view_new();gtk_widget_set_name(*view,name);gtk_text_view_set_monospace(GTK_TEXT_VIEW(*view),TRUE);gtk_text_view_set_editable(GTK_TEXT_VIEW(*view),editable);gtk_container_add(GTK_CONTAINER(scroll),*view);gtk_notebook_append_page(book,scroll,gtk_label_new(label));return scroll;
}
GtkWidget *cwc_availability_open(GtkWindow *parent,const gchar *uid,const gchar *url) {
  Manager *m=g_new0(Manager,1);m->uid=g_strdup(uid);m->cancel=g_cancellable_new();m->check_cancel=g_cancellable_new();m->property=TRUE;m->selected=0;m->initial=TRUE;
  m->dialog=gtk_dialog_new_with_buttons(_("Availability settings"),parent,GTK_DIALOG_DESTROY_WITH_PARENT,_("Close"),GTK_RESPONSE_CLOSE,_("Open pending change"),1003,_("Delete"),1002,_("Save"),GTK_RESPONSE_APPLY,NULL);gtk_widget_set_name(m->dialog,"availability-manager");gtk_window_set_default_size(GTK_WINDOW(m->dialog),980,740);
  g_object_set_data_full(G_OBJECT(m->dialog),"availability-manager",m,manager_free);g_signal_connect(m->dialog,"response",G_CALLBACK(response),m);g_signal_connect(m->dialog,"destroy",G_CALLBACK(destroyed),m);
  GtkWidget *content=gtk_dialog_get_content_area(GTK_DIALOG(m->dialog));gtk_container_set_border_width(GTK_CONTAINER(content),12);gtk_box_set_spacing(GTK_BOX(content),8);
  GtkWidget *address=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,6);gtk_box_pack_start(GTK_BOX(address),gtk_label_new(_("Availability collection")),FALSE,FALSE,0);m->url=gtk_entry_new();gtk_widget_set_name(m->url,"availability-collection");gtk_entry_set_text(GTK_ENTRY(m->url),url ?: "");gtk_box_pack_start(GTK_BOX(address),m->url,TRUE,TRUE,0);m->load=gtk_button_new_with_label(_("Load / refresh"));gtk_widget_set_name(m->load,"availability-load");g_signal_connect(m->load,"clicked",G_CALLBACK(reload),m);gtk_box_pack_start(GTK_BOX(address),m->load,FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(content),address,FALSE,FALSE,0);
  GtkWidget *target_bar=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,6);m->targets=gtk_combo_box_text_new();gtk_widget_set_name(m->targets,"availability-targets");gtk_widget_set_hexpand(m->targets,TRUE);gtk_box_pack_start(GTK_BOX(target_bar),m->targets,TRUE,TRUE,0);g_signal_connect(m->targets,"changed",G_CALLBACK(target_selected),m);m->discover=gtk_button_new_with_label(_("Find collections"));gtk_widget_set_name(m->discover,"availability-discover");g_signal_connect(m->discover,"clicked",G_CALLBACK(discover_clicked),m);gtk_box_pack_start(GTK_BOX(target_bar),m->discover,FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(content),target_bar,FALSE,FALSE,0);
  m->choices=gtk_combo_box_text_new();gtk_widget_set_name(m->choices,"availability-choice");gtk_box_pack_start(GTK_BOX(content),m->choices,FALSE,FALSE,0);g_signal_connect(m->choices,"changed",G_CALLBACK(selected),m);
  m->details=gtk_button_new_with_label(_("Edit details…"));gtk_widget_set_name(m->details,"availability-details-open");g_signal_connect(m->details,"clicked",G_CALLBACK(details_clicked),m);gtk_box_pack_start(GTK_BOX(content),m->details,FALSE,FALSE,0);
  GtkWidget *book=gtk_notebook_new();gtk_box_pack_start(GTK_BOX(content),book,TRUE,TRUE,0);text_page(GTK_NOTEBOOK(book),_("Complete calendar"),&m->editor,"availability-editor",TRUE);m->buffer=g_object_ref(gtk_text_view_get_buffer(GTK_TEXT_VIEW(m->editor)));g_signal_connect(m->buffer,"changed",G_CALLBACK(changed),m);
  m->template_box=gtk_grid_new();GtkGrid *grid=GTK_GRID(m->template_box);gtk_grid_set_row_spacing(grid,8);gtk_grid_set_column_spacing(grid,12);gtk_container_set_border_width(GTK_CONTAINER(grid),12);gtk_notebook_append_page(GTK_NOTEBOOK(book),m->template_box,gtk_label_new(_("Weekly template")));
  g_autoptr(GDateTime) now=g_date_time_new_now_utc();g_autofree gchar *today=g_date_time_format(now,"%Y-%m-%d");
  m->summary=entry(grid,0,_("Title"),"availability-summary",_("Working hours"));m->zone=entry(grid,1,_("Timezone"),"availability-zone","UTC");m->date=entry(grid,2,_("Start date"),"availability-date",today);m->from=entry(grid,3,_("Start time"),"availability-from","09:00");m->to=entry(grid,4,_("End time"),"availability-to","17:00");
  m->overnight=gtk_check_button_new_with_label(_("End on the following day"));gtk_widget_set_name(m->overnight,"availability-overnight");gtk_grid_attach(grid,m->overnight,1,5,1,1);GtkWidget *days=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,4);
  const gchar *names[]={_("Monday"),_("Tuesday"),_("Wednesday"),_("Thursday"),_("Friday"),_("Saturday"),_("Sunday")};
  for(guint i=0;i<7;i++) {m->days[i]=gtk_check_button_new_with_label(names[i]);g_autofree gchar *name=g_strdup_printf("availability-day-%u",i);gtk_widget_set_name(m->days[i],name);gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(m->days[i]),i<5);gtk_box_pack_start(GTK_BOX(days),m->days[i],FALSE,FALSE,0);}gtk_grid_attach(grid,days,0,6,2,1);
  m->template_button=gtk_button_new_with_label(_("Prepare weekly template"));gtk_widget_set_name(m->template_button,"availability-template");g_signal_connect(m->template_button,"clicked",G_CALLBACK(weekly),m);gtk_grid_attach(grid,m->template_button,1,7,1,1);
  GtkWidget *preview_box=gtk_box_new(GTK_ORIENTATION_VERTICAL,6),*bar=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,6);gtk_notebook_append_page(GTK_NOTEBOOK(book),preview_box,gtk_label_new(_("Preview")));gtk_box_pack_start(GTK_BOX(bar),gtk_label_new(_("Preview from (UTC)")),FALSE,FALSE,0);m->preview_date=gtk_entry_new();gtk_widget_set_name(m->preview_date,"availability-preview-date");gtk_entry_set_text(GTK_ENTRY(m->preview_date),today);gtk_box_pack_start(GTK_BOX(bar),m->preview_date,TRUE,TRUE,0);m->preview_button=gtk_button_new_with_label(_("Preview seven days"));gtk_widget_set_name(m->preview_button,"availability-preview-button");g_signal_connect(m->preview_button,"clicked",G_CALLBACK(preview_clicked),m);gtk_box_pack_start(GTK_BOX(bar),m->preview_button,FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(preview_box),bar,FALSE,FALSE,0);
  m->combined=gtk_button_new_with_label(_("Combine configurations and busy queries…"));gtk_widget_set_name(m->combined,"availability-preview-combined");g_signal_connect(m->combined,"clicked",G_CALLBACK(combined_clicked),m);gtk_box_pack_start(GTK_BOX(preview_box),m->combined,FALSE,FALSE,0);
  m->preview_cancel=gtk_button_new_with_label(_("Cancel query"));gtk_widget_set_name(m->preview_cancel,"availability-preview-cancel");g_signal_connect(m->preview_cancel,"clicked",G_CALLBACK(preview_cancelled),m);gtk_box_pack_start(GTK_BOX(preview_box),m->preview_cancel,FALSE,FALSE,0);
  GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL);m->preview=gtk_text_view_new();gtk_widget_set_name(m->preview,"availability-preview");gtk_text_view_set_editable(GTK_TEXT_VIEW(m->preview),FALSE);gtk_text_view_set_monospace(GTK_TEXT_VIEW(m->preview),TRUE);gtk_container_add(GTK_CONTAINER(scroll),m->preview);gtk_box_pack_start(GTK_BOX(preview_box),scroll,TRUE,TRUE,0);
  m->capabilities=gtk_label_new(NULL);gtk_label_set_line_wrap(GTK_LABEL(m->capabilities),TRUE);gtk_label_set_xalign(GTK_LABEL(m->capabilities),0);gtk_box_pack_start(GTK_BOX(content),m->capabilities,FALSE,FALSE,0);m->status=gtk_label_new(NULL);gtk_widget_set_name(m->status,"availability-status");gtk_label_set_line_wrap(GTK_LABEL(m->status),TRUE);gtk_label_set_xalign(GTK_LABEL(m->status),0);gtk_box_pack_start(GTK_BOX(content),m->status,FALSE,FALSE,0);
  g_signal_connect(m->url,"changed",G_CALLBACK(url_changed),m);g_signal_connect(m->preview_date,"changed",G_CALLBACK(preview_date_changed),m);
  m->save=gtk_dialog_get_widget_for_response(GTK_DIALOG(m->dialog),GTK_RESPONSE_APPLY);m->remove=gtk_dialog_get_widget_for_response(GTK_DIALOG(m->dialog),1002);m->queued_button=gtk_dialog_get_widget_for_response(GTK_DIALOG(m->dialog),1003);m->pending_watch=cwc_pending_watch_new();g_signal_connect(m->pending_watch,"changed",G_CALLBACK(pending_changed),m);m->network=g_object_ref(g_network_monitor_get_default());g_signal_connect(m->network,"network-changed",G_CALLBACK(network_changed),m);m->poll_timer=g_timeout_add_seconds(30,poll,m);m->queue_timer=g_timeout_add_seconds(2,queue_poll,m);
  gtk_widget_show_all(m->dialog);start(m,LOAD);return m->dialog;
}
