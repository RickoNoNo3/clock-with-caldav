/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/availability-pending.h"
#include "backends/records-pending.h"
#include "backends/dav-lock.h"
#include "backends/inbox.h"
#include "backends/attachment.h"
#include "backends/replay.h"
#include "calendar/revision.h"
#include <glib/gi18n-lib.h>
#include <string.h>
#define LIMIT (16*1024*1024)
void cwc_availability_change_free(CwcAvailabilityChange *a) {
  if(!a) return;
  g_free(a->collection);g_free(a->inbox);g_free(a->target);g_free(a->binding);g_free(a->original);g_free(a);
}
static gboolean invalid(GError **error) {if(!error || !*error) g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("Invalid pending availability operation"));return FALSE;}
static gboolean strong(const gchar *tag) {
  gsize length=tag ? strlen(tag):0;if(length<2 || tag[0]!='"' || tag[length-1]!='"') return FALSE;
  for(gsize i=1;i+1<length;i++) if((guchar)tag[i]<0x21 || tag[i]=='"' || tag[i]==127) return FALSE;
  return TRUE;
}
static gchar *uid(ICalComponent *calendar) {
  if(!calendar || i_cal_component_isa(calendar)!=I_CAL_VCALENDAR_COMPONENT) return NULL;
  g_autoptr(ICalComponent) top=i_cal_component_get_first_component(calendar,I_CAL_VAVAILABILITY_COMPONENT);return top ? g_strdup(i_cal_component_get_uid(top)):NULL;
}
gboolean cwc_availability_pending_validate(CwcPending *p,GError **error) {
  CwcAvailabilityChange *a=p ? p->availability:NULL;
  if(!a || (a->kind!=CWC_AVAILABILITY_RESOURCE && a->kind!=CWC_AVAILABILITY_PROPERTY) || !p->calendar_uid || !*p->calendar_uid || !a->collection || !a->target || !a->inbox || !a->original || strlen(a->original)>LIMIT || !a->binding || strlen(a->binding)!=64 || p->scope!=E_CAL_OBJ_MOD_ALL || p->base || p->draft || p->record_kind || p->record_base || p->record_binding || p->record_href || p->record_connection || p->meeting_action || p->meeting_identity || p->schedule_tag || p->copy || p->move_calendar || p->move_revision || p->move_stage || (p->split_plan && *p->split_plan) || p->attempts>31 || p->retry_at<0 || p->remove!=(p->resource==NULL) || p->create!=(!a->present && !p->remove) || !p->revision) return invalid(error);
  for(const gchar *c=a->binding;*c;c++) if(!g_ascii_isxdigit(*c)) return invalid(error);
  g_autoptr(ESource) collection=cwc_dav_source("",a->collection,NULL,error);if(!collection) return FALSE;
  if(!a->present && *a->original) return invalid(error);
  if(a->kind==CWC_AVAILABILITY_RESOURCE) {
    g_autofree gchar *url=cwc_inbox_resource_uri(a->collection,a->target,error);if(!url || strcmp(url,a->target) || (a->present ? !strong(p->revision):*p->revision || p->remove)) return invalid(error);
  } else {
    g_autoptr(ESource) inbox=cwc_dav_source("",a->inbox,NULL,error);if(!inbox || !cwc_attachment_same_origin(a->collection,a->inbox) || strcmp(a->target,a->inbox) || *p->revision) return invalid(error);
    /* The backend verifies the advertised inbox again before property writes. */
  }
  if(p->resource) {
    if(!cwc_availability_validate(p->resource,CWC_AVAILABILITY_SINGLE | (a->zones ? CWC_AVAILABILITY_ZONE_REFERENCES:0),error)) return FALSE;
    g_autofree gchar *text=cwc_component_serialize(p->resource);if(strlen(text)>LIMIT || !g_utf8_validate(text,-1,NULL)) return invalid(error);
    if(a->kind==CWC_AVAILABILITY_RESOURCE && a->present) {
      g_autoptr(ICalComponent) original=g_utf8_validate(a->original,-1,NULL) ? i_cal_component_new_from_string(a->original):NULL;g_autofree gchar *before=uid(original),*after=uid(p->resource);
      if(before && g_strcmp0(before,after)) return invalid(error);
    }
  }
  return TRUE;
}
gboolean cwc_availability_pending_decode(GKeyFile *file,CwcPending *p,GError **error) {
  const gchar *known[]={"availability-kind","availability-collection","availability-inbox","availability-target","availability-binding","availability-present","availability-zones","availability-attempted","availability-original","availability-revision"};
  gsize count=0;g_auto(GStrv) keys=g_key_file_get_keys(file,"Operation",&count,NULL);
  for(gsize i=0;i<count;i++) if(g_str_has_prefix(keys[i],"availability-")) {gboolean found=FALSE;for(guint j=0;j<G_N_ELEMENTS(known);j++) if(!strcmp(keys[i],known[j])) found=TRUE;if(!found) return invalid(error);}
  p->availability=g_new0(CwcAvailabilityChange,1);CwcAvailabilityChange *a=p->availability;
#define AV(field,getter,key) do {a->field=g_key_file_get_##getter(file,"Operation","availability-" key,error);if(error && *error) return FALSE;} while(0)
  AV(kind,integer,"kind");AV(collection,string,"collection");AV(inbox,string,"inbox");AV(target,string,"target");AV(binding,string,"binding");AV(present,boolean,"present");AV(zones,boolean,"zones");AV(attempted,boolean,"attempted");
#undef AV
  g_autofree gchar *encoded=g_key_file_get_string(file,"Operation","availability-original",error);if(!encoded || strlen(encoded)>4*((LIMIT+2)/3)) return invalid(error);
  gsize size=0;g_autofree guchar *bytes=g_base64_decode(encoded,&size);g_autofree gchar *canonical=g_base64_encode(bytes,size);
  if(size>LIMIT || strcmp(encoded,canonical) || (size && memchr(bytes,0,size))) return invalid(error);
  a->original=g_strndup(size ? (const gchar *)bytes:"",size);
  g_clear_pointer(&encoded,g_free);encoded=g_key_file_get_string(file,"Operation","availability-revision",error);if(!encoded || strlen(encoded)>4*((LIMIT+2)/3)) return invalid(error);
  g_clear_pointer(&bytes,g_free);bytes=g_base64_decode(encoded,&size);g_clear_pointer(&canonical,g_free);canonical=g_base64_encode(bytes,size);
  if(size>LIMIT || strcmp(encoded,canonical) || (size && memchr(bytes,0,size))) return invalid(error);
  g_free(p->revision);p->revision=g_strndup(size ? (const gchar *)bytes:"",size);return TRUE;
}
void cwc_availability_pending_encode(GKeyFile *file,const CwcPending *p) {
  const CwcAvailabilityChange *a=p->availability;
  g_key_file_set_integer(file,"Operation","availability-kind",a->kind);
#define AV(field) g_key_file_set_string(file,"Operation","availability-" #field,a->field)
  AV(collection);AV(inbox);AV(target);AV(binding);
#undef AV
  g_key_file_set_boolean(file,"Operation","availability-present",a->present);g_key_file_set_boolean(file,"Operation","availability-zones",a->zones);g_key_file_set_boolean(file,"Operation","availability-attempted",a->attempted);
  g_autofree gchar *revision=g_base64_encode((const guchar *)p->revision,strlen(p->revision));g_key_file_set_string(file,"Operation","availability-revision",revision);
  g_autofree gchar *original=g_base64_encode((const guchar *)a->original,strlen(a->original));g_key_file_set_string(file,"Operation","availability-original",original);
}
static CwcAvailabilityRemote *context(const CwcPending *p) {
  CwcAvailabilityChange *a=p->availability;CwcAvailabilityRemote *r=g_new0(CwcAvailabilityRemote,1);
  r->source=g_strdup(p->calendar_uid);r->collection=g_strdup(a->collection);r->inbox=*a->inbox ? g_strdup(a->inbox):NULL;r->binding=g_strdup(a->binding);r->timezone_references=a->zones;r->property_known=TRUE;r->present=a->present;r->text=a->present ? g_strdup(a->original):NULL;
  r->calendar=a->present && g_utf8_validate(a->original,-1,NULL) ? i_cal_component_new_from_string(a->original):NULL;return r;
}
CwcPending *cwc_availability_pending_new(ESourceRegistry *registry,ESource *source,const CwcAvailabilityRemote *remote,const CwcAvailabilityResource *expected,gboolean property,ICalComponent *calendar,GError **error) {
  if(!cwc_availability_connection_check(registry,source,remote,error)) return NULL;
  if(property ? !remote->inbox || !remote->property_known:!remote->resource_storage || (!calendar && !expected)) {invalid(error);return NULL;}
  if(!property && expected && g_strcmp0(expected->binding,remote->binding)) {invalid(error);return NULL;}
  g_autoptr(CwcPending) p=g_new0(CwcPending,1);p->id=g_uuid_string_random();p->calendar_uid=e_source_dup_uid(source);p->scope=E_CAL_OBJ_MOD_ALL;p->remove=calendar==NULL;p->resource=calendar ? cwc_component_clone(calendar):NULL;
  p->availability=g_new0(CwcAvailabilityChange,1);CwcAvailabilityChange *a=p->availability;a->kind=property ? CWC_AVAILABILITY_PROPERTY:CWC_AVAILABILITY_RESOURCE;a->collection=g_strdup(remote->collection);a->inbox=g_strdup(remote->inbox ?: "");a->binding=g_strdup(remote->binding);a->zones=remote->timezone_references;
  a->present=property ? remote->present:expected!=NULL;a->original=g_strdup(property ? (remote->text ?: ""):(expected ? expected->text:"") ?: "");
  a->target=property ? g_strdup(remote->inbox):expected ? g_strdup(expected->href):cwc_availability_resource_target(remote,error);p->revision=g_strdup(!property && expected ? expected->etag:"");p->create=!a->present && !p->remove;
  if(!a->target || !cwc_availability_pending_validate(p,error)) return NULL;
  return g_steal_pointer(&p);
}
static gboolean conflict(GError **error) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_WRONG_ETAG,_("Availability changed. Review the original, pending and server versions."));return FALSE;}
static gboolean same_original(const gchar *text,ICalComponent *calendar,const gchar *original) {
  g_autoptr(ICalComponent) before=g_utf8_validate(original,-1,NULL) ? i_cal_component_new_from_string(original):NULL;
  return before && calendar ? cwc_component_content_equal(before,calendar):!g_strcmp0(text,original);
}
static CwcOutboxLease *target_lease(const gchar *directory,const gchar *target,GError **error) {
  g_autofree gchar *root=directory ? g_build_filename(directory,"availability-leases",NULL):g_build_filename(g_get_user_data_dir(),"clock-with-caldav","availability-leases",NULL),*hash=g_compute_checksum_for_string(G_CHECKSUM_SHA256,target,-1),*id=g_strdup_printf("%.8s-%.4s-%.4s-%.4s-%.12s",hash,hash+8,hash+12,hash+16,hash+20);
  return cwc_outbox_claim(root,id,error);
}
gboolean cwc_availability_pending_apply(ESourceRegistry *registry,const gchar *directory,CwcPending *p,GCancellable *cancel,GError **error) {
  if(!cwc_availability_pending_validate(p,error) || (cancel && g_cancellable_set_error_if_cancelled(cancel,error))) return FALSE;
  g_autoptr(ESource) source=e_source_registry_ref_source(registry,p->calendar_uid);if(!source) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("Restore the availability account before retrying this operation"));return FALSE;}
  g_autoptr(CwcAvailabilityRemote) base=context(p);if(!cwc_availability_connection_check(registry,source,base,error)) return FALSE;
  CwcAvailabilityChange *a=p->availability;g_autoptr(CwcOutboxLease) lease=target_lease(directory,a->target,error);if(!lease) return FALSE;
  g_autoptr(GPtrArray) waiting=cwc_outbox_list(directory,error);if(!waiting) return FALSE;
  for(guint i=0;i<waiting->len;i++) {
    CwcPending *older=waiting->pdata[i];if(!g_strcmp0(older->id,p->id)) break;
    if(older->availability && !g_strcmp0(older->availability->target,a->target)) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_WOULD_BLOCK,_("Resolve the earlier pending availability change before this operation"));return FALSE;}
  }
  if(a->kind==CWC_AVAILABILITY_PROPERTY && cwc_dav_lock_saved(a->inbox) && !cwc_availability_property_unlock(registry,source,base,cancel,error)) return FALSE;
  g_autoptr(CwcAvailabilityRemote) current=cwc_availability_remote_load(registry,source,a->collection,cancel,error);if(!current) return FALSE;
  if(g_strcmp0(current->binding,a->binding) || (a->kind==CWC_AVAILABILITY_PROPERTY && g_strcmp0(current->inbox,a->inbox))) return conflict(error);
  if(a->kind==CWC_AVAILABILITY_PROPERTY) {
    /* Retain the saved complete baseline while using negotiated capabilities. */
    base->timezone_references=current->timezone_references;
    a->attempted=TRUE;if(!cwc_outbox_store(directory,p,error)) return FALSE;
    g_autoptr(CwcAvailabilityPropertyWrite) result=cwc_availability_property_write(registry,source,base,p->resource,cancel,error);if(!result) return FALSE;
    if(result->verified && !result->unlock_problem) return TRUE;
    GError *failure=result->unlock_problem ?: result->problem;
    if(failure) g_propagate_error(error,g_error_copy(failure));else conflict(error);return FALSE;
  }
  g_autoptr(GError) lookup=NULL;g_autoptr(CwcAvailabilityResource) row=cwc_availability_resource_read(registry,source,current,a->target,cancel,&lookup);
  if(lookup && !g_error_matches(lookup,G_IO_ERROR,G_IO_ERROR_NOT_FOUND)) {g_propagate_error(error,g_steal_pointer(&lookup));return FALSE;}
  if(p->remove ? !row:row && row->calendar && cwc_records_resource_equal(row->calendar,p->resource)) return TRUE;
  if(!a->present ? row!=NULL:!row || g_strcmp0(row->etag,p->revision) || !same_original(row->text,row->calendar,a->original)) return conflict(error);
  a->attempted=TRUE;if(!cwc_outbox_store(directory,p,error)) return FALSE;
  g_autoptr(CwcAvailabilityWrite) result=cwc_availability_resource_write(registry,source,current,a->target,a->present ? row:NULL,p->resource,cancel,error);if(!result) return FALSE;
  if(result->verified) return TRUE;
  if(result->problem) g_propagate_error(error,g_error_copy(result->problem));else conflict(error);return FALSE;
}
gboolean cwc_availability_pending_before_discard(ESourceRegistry *registry,CwcPending *p,GCancellable *cancel,GError **error) {
  if(!cwc_availability_pending_validate(p,error)) return FALSE;
  if(p->availability->kind!=CWC_AVAILABILITY_PROPERTY || !cwc_dav_lock_saved(p->availability->inbox)) return TRUE;
  g_autoptr(ESource) source=e_source_registry_ref_source(registry,p->calendar_uid);if(!source) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("Restore the availability account to release its saved server lock"));return FALSE;}
  g_autoptr(CwcAvailabilityRemote) base=context(p);return cwc_availability_property_unlock(registry,source,base,cancel,error);
}
gchar *cwc_availability_pending_summary(const CwcPending *p) {
  g_autoptr(ICalComponent) base=NULL;
  if(p->availability && p->availability->present && g_utf8_validate(p->availability->original,-1,NULL)) base=i_cal_component_new_from_string(p->availability->original);
  ICalComponent *calendar=p->resource ?: base;
  g_autoptr(ICalComponent) top=calendar ? i_cal_component_get_first_component(calendar,I_CAL_VAVAILABILITY_COMPONENT):NULL;
  return g_strdup(top ? i_cal_component_get_summary(top) ?: _("Availability") : _("Availability"));
}
gboolean cwc_availability_submit(ESourceRegistry *registry,ESource *source,const CwcAvailabilityRemote *remote,const CwcAvailabilityResource *expected,gboolean property,ICalComponent *calendar,gchar **queued,GCancellable *cancel,GError **error) {
  if(queued) *queued=NULL;
  g_autoptr(CwcPending) p=cwc_availability_pending_new(registry,source,remote,expected,property,calendar,error);if(!p) return FALSE;
  g_autoptr(CwcOutboxLease) lease=cwc_outbox_claim(NULL,p->id,error);if(!lease || !cwc_outbox_store(NULL,p,error)) return FALSE;
  if(queued) *queued=g_strdup(p->id);
  g_autoptr(GError) failure=NULL;
  if(cwc_availability_pending_apply(registry,NULL,p,cancel,&failure)) {
    if(!cwc_outbox_remove(NULL,p->id,p->generation,error)) return FALSE;
    if(queued) g_clear_pointer(queued,g_free);
    return TRUE;
  }
  if(!failure) conflict(&failure);
  cwc_pending_set_failure(p,failure);if(!cwc_outbox_store(NULL,p,error)) return FALSE;
  return TRUE;
}
CwcAvailabilityRemote *cwc_availability_pending_current(ESourceRegistry *registry,CwcPending *p,CwcAvailabilityResource **resource,GCancellable *cancel,GError **error) {
  if(resource) *resource=NULL;
  if(!cwc_availability_pending_validate(p,error)) return NULL;
  g_autoptr(ESource) source=e_source_registry_ref_source(registry,p->calendar_uid);if(!source) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("Restore the availability account before retrying this operation"));return NULL;}
  g_autoptr(CwcAvailabilityRemote) base=context(p);if(!cwc_availability_connection_check(registry,source,base,error)) return NULL;
  g_autoptr(CwcAvailabilityRemote) current=cwc_availability_remote_load(registry,source,p->availability->collection,cancel,error);if(!current) return NULL;
  if(g_strcmp0(current->binding,p->availability->binding) || (p->availability->kind==CWC_AVAILABILITY_PROPERTY && g_strcmp0(current->inbox,p->availability->inbox))) {conflict(error);return NULL;}
  if(p->availability->kind==CWC_AVAILABILITY_RESOURCE) {
    g_autoptr(GError) lookup=NULL;CwcAvailabilityResource *row=cwc_availability_resource_read(registry,source,current,p->availability->target,cancel,&lookup);
    if(lookup && !g_error_matches(lookup,G_IO_ERROR,G_IO_ERROR_NOT_FOUND)) {g_propagate_error(error,g_steal_pointer(&lookup));return NULL;}
    if(resource) *resource=row;else cwc_availability_resource_free(row);
  } else if(!current->property_known) {
    if(current->property_error) g_propagate_error(error,g_error_copy(current->property_error));else invalid(error);return NULL;
  }
  return g_steal_pointer(&current);
}
gboolean cwc_availability_pending_rebase(CwcPending *p,const CwcAvailabilityRemote *current,const CwcAvailabilityResource *row,GError **error) {
  if(!cwc_availability_pending_validate(p,error) || !current || g_strcmp0(p->calendar_uid,current->source) || g_strcmp0(p->availability->binding,current->binding) || g_strcmp0(p->availability->collection,current->collection)) return invalid(error);
  CwcAvailabilityChange *a=p->availability;
  if(a->kind==CWC_AVAILABILITY_PROPERTY && (!current->property_known || g_strcmp0(a->inbox,current->inbox))) return invalid(error);
  if(a->kind==CWC_AVAILABILITY_RESOURCE && row && (g_strcmp0(row->href,a->target) || g_strcmp0(row->binding,a->binding) || !strong(row->etag))) return invalid(error);
  if(a->kind==CWC_AVAILABILITY_RESOURCE && p->remove && !row) return TRUE;
  gboolean present=a->kind==CWC_AVAILABILITY_PROPERTY ? current->present:row!=NULL;
  g_autofree gchar *original=g_strdup(a->kind==CWC_AVAILABILITY_PROPERTY ? current->text ?: "":row ? row->text ?: "":""),*revision=g_strdup(a->kind==CWC_AVAILABILITY_RESOURCE && row ? row->etag:"");
  gchar *old_original=a->original,*old_revision=p->revision;gboolean old_present=a->present,old_create=p->create,old_zones=a->zones;
  a->original=g_steal_pointer(&original);p->revision=g_steal_pointer(&revision);a->present=present;a->zones=current->timezone_references;p->create=!present && !p->remove;
  if(!cwc_availability_pending_validate(p,error)) {g_free(a->original);g_free(p->revision);a->original=old_original;p->revision=old_revision;a->present=old_present;a->zones=old_zones;p->create=old_create;return FALSE;}
  g_free(old_original);g_free(old_revision);a->attempted=FALSE;p->blocked=FALSE;p->attempts=0;p->retry_at=0;g_clear_pointer(&p->last_error,g_free);return TRUE;
}
