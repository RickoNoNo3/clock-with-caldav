/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/records-pending.h"
#include "backends/source-settings.h"
#include "backends/replay.h"
#include "calendar/revision.h"
#include <glib/gi18n-lib.h>
static gboolean invalid(GError **error) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("Invalid pending task or journal operation"));return FALSE;}
static gchar *binding(ECalClient *client,ICalComponentKind kind,gchar **connection,GError **error) {
  g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,error);if(!registry) return NULL;
  ESource *source=e_client_get_source(E_CLIENT(client));g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,source);
  if(!cwc_record_extension(kind) || g_strcmp0(settings->extension,cwc_record_extension(kind))) {invalid(error);return NULL;}
  if(connection) *connection=settings->remote ? g_strdup_printf("%s\n%s",settings->url ?: "",settings->user ?: ""):e_source_dup_display_name(source);
  g_autofree gchar *identity=g_strdup_printf("%d:%zu:%s%zu:%s%zu:%s",kind,strlen(e_source_get_uid(source)),e_source_get_uid(source),strlen(settings->url ?: ""),settings->url ?: "",strlen(settings->user ?: ""),settings->user ?: "");
  return g_compute_checksum_for_string(G_CHECKSUM_SHA256,identity,-1);
}
static void normalize(ICalComponent *calendar) {
  ICalProperty *property=i_cal_component_get_first_property(calendar,I_CAL_ANY_PROPERTY);
  while(property) {i_cal_property_remove_parameter_by_name(property,E_CAL_EVOLUTION_ENDDATE_PARAMETER);cwc_meeting_strip_delivery_status(property);g_object_unref(property);property=i_cal_component_get_next_property(calendar,I_CAL_ANY_PROPERTY);}
  const ICalPropertyKind kinds[]={I_CAL_CREATED_PROPERTY,I_CAL_LASTMODIFIED_PROPERTY,I_CAL_DTSTAMP_PROPERTY,I_CAL_SEQUENCE_PROPERTY};
  for(guint i=0;i<G_N_ELEMENTS(kinds);i++) cwc_component_remove_properties(calendar,kinds[i]);
  e_cal_util_component_remove_x_property(calendar,"X-EVOLUTION-CALDAV-ETAG");e_cal_util_component_remove_x_property(calendar,"X-CWC-OPERATION-ID");
  if(i_cal_component_isa(calendar)==I_CAL_VCALENDAR_COMPONENT) cwc_component_remove_properties(calendar,I_CAL_PRODID_PROPERTY);
  if(i_cal_component_isa(calendar)==I_CAL_VALARM_COMPONENT) e_cal_util_component_remove_x_property(calendar,"X-EVOLUTION-ALARM-UID");
  ICalComponent *child=i_cal_component_get_first_component(calendar,I_CAL_ANY_COMPONENT);
  while(child) {normalize(child);g_object_unref(child);child=i_cal_component_get_next_component(calendar,I_CAL_ANY_COMPONENT);}
}
gboolean cwc_records_resource_equal(ICalComponent *a,ICalComponent *b) {
  if(!a || !b) return a==b;
  g_autoptr(ICalComponent) left=cwc_component_clone(a),right=cwc_component_clone(b);normalize(left);normalize(right);
  return cwc_component_content_equal(left,right);
}
gboolean cwc_records_pending_validate(CwcPending *p,GError **error) {
  g_autoptr(ICalComponent) primary=NULL;
  if(!cwc_record_extension(p->record_kind) || !p->calendar_uid || !*p->calendar_uid || !p->record_connection || !p->record_binding || strlen(p->record_binding)!=64 ||
     p->scope!=E_CAL_OBJ_MOD_ALL || (p->create && p->remove) || p->copy || p->move_calendar || p->move_revision || p->move_stage || p->meeting_action || p->meeting_identity || p->schedule_tag ||
     (p->split_plan && *p->split_plan) || p->attempts>31 || p->retry_at<0 || !cwc_record_validate(p->resource,p->record_kind,error)) goto bad;
  for(const gchar *c=p->record_binding;*c;c++) if(!g_ascii_isxdigit(*c)) goto bad;
  if(!p->draft || i_cal_component_isa(p->draft)!=p->record_kind) goto bad;
  primary=cwc_record_primary(p->resource,p->record_kind);
  if(!primary || !cwc_component_content_equal(primary,p->draft)) goto bad;
  if(p->create) {if(p->base || p->record_base || (p->revision && *p->revision) || (p->record_href && *p->record_href)) goto bad;}
  else {
    if(!p->revision || !*p->revision || (g_str_has_prefix(p->revision,"unconfirmed:") && !g_uuid_string_is_valid(p->revision+12)) || !p->base || !cwc_record_validate(p->record_base,p->record_kind,error)) goto bad;
    g_autoptr(ICalComponent) baseline=cwc_record_primary(p->record_base,p->record_kind);
    if(!baseline || !cwc_component_content_equal(baseline,p->base) || g_strcmp0(i_cal_component_get_uid(baseline),i_cal_component_get_uid(p->draft))) goto bad;
  }
  return TRUE;
bad:
  if(!error || !*error) invalid(error);
  return FALSE;
}
CwcPending *cwc_records_pending_new(ECalClient *client,ICalComponentKind kind,ICalComponent *calendar,const CwcRecord *expected,GError **error) {
  if((calendar && !cwc_record_validate(calendar,kind,error)) || (!calendar && !expected)) {if(!error || !*error) invalid(error);return NULL;}
  g_autoptr(CwcPending) p=g_new0(CwcPending,1);p->id=g_uuid_string_random();p->calendar_uid=e_source_dup_uid(e_client_get_source(E_CLIENT(client)));
  p->record_kind=kind;p->scope=E_CAL_OBJ_MOD_ALL;p->create=!expected;p->remove=!calendar;p->record_binding=binding(client,kind,&p->record_connection,error);if(!p->record_binding) return NULL;
  p->resource=cwc_component_clone(calendar ?: expected->calendar);p->draft=cwc_record_primary(p->resource,kind);
  if(expected) {p->record_base=cwc_component_clone(expected->calendar);p->base=cwc_record_primary(p->record_base,kind);p->revision=expected->version && *expected->version ? g_strdup(expected->version):expected->pending_id ? g_strconcat("unconfirmed:",expected->pending_id,NULL):NULL;p->record_href=g_strdup(expected->href);}
  if(!cwc_records_pending_validate(p,error)) return NULL;
  return g_steal_pointer(&p);
}
static CwcRecord *find(GPtrArray *rows,const gchar *uid) {for(guint i=0;i<rows->len;i++) {CwcRecord *row=rows->pdata[i];if(!g_strcmp0(row->uid,uid)) return row;}return NULL;}
static gboolean conflict(GError **error) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_WRONG_ETAG,_("This task or journal resource changed. Review the pending draft before retrying."));return FALSE;}
static gboolean check_binding(ECalClient *client,CwcPending *p,GError **error) {
  if(!cwc_records_pending_validate(p,error)) return FALSE;
  g_autofree gchar *current=binding(client,p->record_kind,NULL,error);if(!current) return FALSE;
  if(g_strcmp0(current,p->record_binding)) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_WRONG_ETAG,_("The task or journal connection changed. Review its pending operation."));return FALSE;}return TRUE;
}
gboolean cwc_records_pending_confirm(ECalClient *client,CwcPending *p,GCancellable *cancel,GError **error) {
  if(!check_binding(client,p,error)) return FALSE;
  g_autoptr(GPtrArray) rows=cwc_records_load(client,p->record_kind,cancel,error);if(!rows) return FALSE;
  CwcRecord *row=find(rows,i_cal_component_get_uid(p->draft));
  return (p->remove ? !row:row && cwc_records_resource_equal(p->resource,row->calendar)) || conflict(error);
}
gboolean cwc_records_pending_apply(ECalClient *client,CwcPending *p,GCancellable *cancel,GError **error) {
  if(!check_binding(client,p,error)) return FALSE;
  g_autoptr(GPtrArray) rows=cwc_records_load(client,p->record_kind,cancel,error);if(!rows) return FALSE;
  CwcRecord *row=find(rows,i_cal_component_get_uid(p->draft));
  if(p->remove ? !row:row && cwc_records_resource_equal(p->resource,row->calendar)) return TRUE;
  if(p->create ? row!=NULL:!row || !cwc_records_resource_equal(p->record_base,row->calendar) || (!g_str_has_prefix(p->revision,"unconfirmed:") && g_strcmp0(row->version,p->revision))) return conflict(error);
  CwcRecord expected={.calendar=row ? row->calendar:p->record_base,.uid=(gchar *)i_cal_component_get_uid(p->draft),.href=row ? row->href:p->record_href,.version=row ? row->version:p->revision};
  return cwc_records_write_with_retry(client,p->record_kind,p->remove ? NULL:p->resource,p->create ? NULL:&expected,&p->retry_at,cancel,error) && cwc_records_pending_confirm(client,p,cancel,error);
}

void cwc_records_submit_info_clear(CwcRecordsSubmitInfo *info) {if(info) {g_free(info->message);memset(info,0,sizeof *info);}}
gboolean cwc_records_submit(ECalClient *client,ICalComponentKind kind,ICalComponent *calendar,const CwcRecord *expected,CwcRecordsSubmitInfo *info,GCancellable *cancel,GError **error) {
  g_return_val_if_fail(info,FALSE);memset(info,0,sizeof *info);
  if(cancel && g_cancellable_set_error_if_cancelled(cancel,error)) return FALSE;
  if(calendar && !cwc_record_validate(calendar,kind,error)) return FALSE;
  if(expected && expected->pending_id && (!expected->pending_binding || !expected->pending_connection)) return invalid(error);
  g_autoptr(CwcPending) p=NULL;g_autoptr(CwcOutboxLease) lease=NULL;
  if(expected && expected->pending_id) {
    lease=cwc_outbox_claim(NULL,expected->pending_id,error);if(!lease) return FALSE;
    g_autoptr(GError) lookup_error=NULL;p=cwc_outbox_read(NULL,expected->pending_id,&lookup_error);
    if(!p && g_error_matches(lookup_error,G_FILE_ERROR,G_FILE_ERROR_NOENT)) {
      g_clear_error(&lookup_error);g_clear_pointer(&lease,cwc_outbox_lease_unref);
      p=cwc_records_pending_new(client,kind,calendar,expected,error);if(!p) return FALSE;
      g_free(p->revision);p->revision=g_strconcat("unconfirmed:",expected->pending_id,NULL);
      if(expected->pending_binding && expected->pending_connection) {g_free(p->record_binding);p->record_binding=g_strdup(expected->pending_binding);g_free(p->record_connection);p->record_connection=g_strdup(expected->pending_connection);}
      lease=cwc_outbox_claim(NULL,p->id,error);if(!lease) return FALSE;
      goto persist;
    }
    if(!p) {g_propagate_error(error,g_steal_pointer(&lookup_error));return FALSE;}
    if(p->generation!=expected->pending_generation || p->record_kind!=kind || g_strcmp0(p->calendar_uid,e_source_get_uid(e_client_get_source(E_CLIENT(client)))) || g_strcmp0(i_cal_component_get_uid(p->draft),expected->uid)) {
      g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_BUSY,_("Pending operation changed; reload it before editing"));return FALSE;
    }
    if(!calendar && p->create) {
      if(!cwc_outbox_remove(NULL,p->id,p->generation,error)) return FALSE;
      info->message=g_strdup(_("Local pending entry discarded"));return TRUE;
    }
    if(calendar) {g_autoptr(ICalComponent) primary=cwc_record_primary(calendar,kind);if(g_strcmp0(i_cal_component_get_uid(primary),expected->uid)) return invalid(error);}
    g_clear_object(&p->resource);p->resource=cwc_component_clone(calendar ?: expected->calendar);g_clear_object(&p->draft);p->draft=cwc_record_primary(p->resource,kind);p->remove=!calendar;
    p->blocked=FALSE;p->retry_at=0;p->attempts=0;g_clear_pointer(&p->last_error,g_free);
  } else {
    p=cwc_records_pending_new(client,kind,calendar,expected,error);if(!p) return FALSE;
    lease=cwc_outbox_claim(NULL,p->id,error);if(!lease) return FALSE;
  }
persist:
  if(!cwc_outbox_store(NULL,p,error)) return FALSE;
  g_autoptr(GError) failure=NULL;
  if(cwc_records_pending_apply(client,p,cancel,&failure)) return cwc_outbox_remove(NULL,p->id,p->generation,error);
  cwc_pending_set_failure(p,failure);if(!cwc_outbox_store(NULL,p,error)) return FALSE;
  info->queued=TRUE;info->message=p->blocked ? g_strdup_printf(_("Saved locally; review is required: %s"),failure->message):g_strdup(_("Saved locally; synchronization is pending."));
  return TRUE;
}
gboolean cwc_records_overlay(const gchar *source,ICalComponentKind kind,GPtrArray *rows,GError **error) {
  g_autoptr(GPtrArray) operations=cwc_outbox_list(NULL,error);if(!operations) return FALSE;
  for(guint i=0;i<operations->len;i++) {
    CwcPending *p=operations->pdata[i];if(p->record_kind!=kind || g_strcmp0(source,p->calendar_uid)) continue;
    const gchar *uid=i_cal_component_get_uid(p->draft);
    for(guint j=rows->len;j>0;j--) if(!g_strcmp0(((CwcRecord *)rows->pdata[j-1])->uid,uid)) g_ptr_array_remove_index(rows,j-1);
    CwcRecord *record=g_new0(CwcRecord,1);record->calendar=cwc_component_clone(p->resource);record->uid=g_strdup(uid);record->version=g_strdup(p->revision);record->href=g_strdup(p->record_href);
    record->pending_id=g_strdup(p->id);record->pending_binding=g_strdup(p->record_binding);record->pending_connection=g_strdup(p->record_connection);record->pending_generation=p->generation;record->pending_remove=p->remove;record->pending_blocked=p->blocked;g_ptr_array_add(rows,record);
  }
  return TRUE;
}
gboolean cwc_records_pending_discard(const gchar *id,guint64 generation,GError **error) {
  g_autoptr(CwcOutboxLease) lease=cwc_outbox_claim(NULL,id,error);return lease && cwc_outbox_remove(NULL,id,generation,error);
}
