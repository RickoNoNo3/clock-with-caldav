/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/inbox-actions.h"
#include "backends/source-settings.h"
#include "calendar/meeting.h"
#include <glib/gi18n-lib.h>
#include <glib/gstdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>
static gchar *root_path(void) { return g_build_filename(g_get_user_data_dir(),"clock-with-caldav","inbox-actions-v1",NULL); }
static gchar *digest(const gchar *value) { return g_compute_checksum_for_string(G_CHECKSUM_SHA256,value,-1); }
static gchar *identifier(const gchar * const *fields) {
  g_autoptr(GChecksum) sum=g_checksum_new(G_CHECKSUM_SHA256);
  for(guint i=0;fields[i];i++) g_checksum_update(sum,(const guchar *)fields[i],strlen(fields[i])+1);
  const gchar *hash=g_checksum_get_string(sum); return g_strdup_printf("%.8s-%.4s-%.4s-%.4s-%.12s",hash,hash+8,hash+12,hash+16,hash+20);
}
static gchar *source_id(const gchar *source) { const gchar *fields[]={"source",source,NULL}; return identifier(fields); }
static gchar *binding(const gchar *url,const gchar *user) { g_autofree gchar *text=g_strdup_printf("%zu:%s%zu:%s",strlen(url),url,strlen(user ?: ""),user ?: ""); return digest(text); }
static gchar *ack_id(CwcInboxMessage *m,const gchar *bound) { const gchar *fields[]={"acknowledge",m->source,bound,m->inbox,m->href,NULL}; return identifier(fields); }
static gchar *path_for(const gchar *root,const gchar *id,const gchar *suffix) { g_autofree gchar *name=g_strconcat(id,suffix,NULL); return g_build_filename(root,name,NULL); }
static gboolean io_error(GError **error) { gint saved=errno; g_set_error_literal(error,G_IO_ERROR,g_io_error_from_errno(saved),g_strerror(saved)); return FALSE; }
static gboolean invalid(GError **error) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The saved inbox acknowledgement is damaged")); return FALSE; }
static gboolean changed(GError **error) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_WRONG_ETAG,_("The pending acknowledgement changed; refresh the inbox")); return FALSE; }
static gboolean sync_root(const gchar *root,GError **error) { gint fd=g_open(root,O_RDONLY|O_DIRECTORY|O_CLOEXEC,0); if(fd<0) return io_error(error); gboolean ok=!fsync(fd) || io_error(error); close(fd); return ok; }
static gboolean atomic_write(const gchar *root,const gchar *path,const gchar *text,GError **error) {
  g_autofree gchar *tmp=g_build_filename(root,".ack-XXXXXX",NULL); gint fd=g_mkstemp_full(tmp,O_RDWR|O_CLOEXEC,0600); if(fd<0) return io_error(error);
  gboolean ok=TRUE; gsize done=0,length=strlen(text);
  while(done<length) { ssize_t n=write(fd,text+done,length-done); if(n<0 && errno==EINTR) continue; if(n<=0) { ok=io_error(error); break; } done+=n; }
  if(ok && fsync(fd)) ok=io_error(error);
  if(close(fd) && ok) ok=io_error(error);
  if(ok && g_rename(tmp,path)) ok=io_error(error);
  if(ok) ok=sync_root(root,error);
  if(!ok) g_unlink(tmp);
  return ok;
}
static CwcOutboxLease *claim(const gchar *root,const gchar *source,GError **error) {
  g_autofree gchar *id=source_id(source); CwcOutboxLease *lease=cwc_outbox_claim(root,id,error); if(!lease) return NULL;
  if(g_chmod(root,0700)) { cwc_outbox_lease_unref(lease); io_error(error); return NULL; }
  return lease;
}
static gboolean active(const gchar *root,const gchar *source,GError **error) {
  g_autofree gchar *id=source_id(source),*marker=path_for(root,id,".removed");
  if(!g_file_test(marker,G_FILE_TEST_EXISTS)) return TRUE;
  g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("Calendar source was removed")); return FALSE;
}
CwcInboxAck *cwc_inbox_ack_ref(CwcInboxAck *ack) { g_atomic_int_inc(&ack->refs); return ack; }
void cwc_inbox_ack_unref(CwcInboxAck *ack) { if(!ack || !g_atomic_int_dec_and_test(&ack->refs)) return; g_free(ack->id); g_free(ack->binding); g_free(ack->fingerprint); g_free(ack->last_error); g_free(ack->error_domain); cwc_inbox_message_unref(ack->message); g_free(ack); }
static gboolean valid(CwcInboxAck *ack) {
  CwcInboxMessage *m=ack->message; if(!m || !m->source || !m->principal || !*m->principal || !m->inbox || !m->href || !m->text || !g_utf8_validate(m->text,-1,NULL) || !cwc_meeting_tag_valid(m->etag) || !ack->binding || !ack->created) return FALSE;
  g_autofree gchar *uri=cwc_inbox_resource_uri(m->inbox,m->href,NULL),*id=ack_id(m,ack->binding);
  return uri && !g_strcmp0(uri,m->href) && !g_strcmp0(id,ack->id);
}
static CwcInboxAck *read_record(const gchar *root,const gchar *id,GError **error) {
  g_autofree gchar *path=path_for(root,id,".ini"),*payload=NULL,*checksum=NULL,*actual=NULL,*source=NULL,*inbox=NULL,*href=NULL,*etag=NULL,*text=NULL,*revision=NULL,*principal=NULL;
  g_autoptr(GKeyFile) envelope=g_key_file_new(),key=g_key_file_new(); g_autoptr(GError) local=NULL; g_autoptr(CwcInboxAck) ack=NULL;
  if(!g_key_file_load_from_file(envelope,path,G_KEY_FILE_NONE,&local)) { if(local->domain==G_KEY_FILE_ERROR) invalid(error); else g_propagate_error(error,g_steal_pointer(&local)); return NULL; }
  payload=g_key_file_get_string(envelope,"Copy","payload",NULL); checksum=g_key_file_get_string(envelope,"Copy","sha256",NULL); actual=payload ? digest(payload):NULL;
  if(!payload || !checksum || g_strcmp0(actual,checksum) || !g_key_file_load_from_data(key,payload,-1,G_KEY_FILE_NONE,NULL)) goto damaged;
  if(g_key_file_get_integer(key,"Acknowledgement","version",NULL)!=1) goto damaged;
  ack=g_new0(CwcInboxAck,1); ack->refs=1; ack->id=g_strdup(id); ack->fingerprint=g_strdup(actual);
#define READ(var,type,name) var=g_key_file_get_##type(key,"Acknowledgement",name,&local); if(local) goto damaged
  READ(revision,string,"revision"); READ(source,string,"source"); READ(principal,string,"principal"); READ(inbox,string,"inbox"); READ(href,string,"href"); READ(etag,string,"etag"); READ(text,string,"text");
  READ(ack->binding,string,"binding"); READ(ack->created,int64,"created"); READ(ack->attempts,integer,"attempts"); READ(ack->retry_at,int64,"retry-at"); READ(ack->blocked,boolean,"blocked"); READ(ack->last_error,string,"error"); READ(ack->error_domain,string,"error-domain"); READ(ack->error_code,integer,"error-code");
#undef READ
  ack->message=cwc_inbox_message_new(source,inbox,href,etag,text); ack->message->principal=g_steal_pointer(&principal);
  if(!g_uuid_string_is_valid(revision) || !valid(ack) || ack->created<=0 || ack->retry_at<0 || ack->attempts>31) goto damaged;
  return g_steal_pointer(&ack);
damaged:
  invalid(error); return NULL;
}
static gboolean write_record(const gchar *root,CwcInboxAck *ack,GError **error) {
  if(!valid(ack)) return invalid(error);
  CwcInboxMessage *m=ack->message; g_autoptr(GKeyFile) key=g_key_file_new(),envelope=g_key_file_new();
  g_key_file_set_integer(key,"Acknowledgement","version",1);
  g_autofree gchar *revision=g_uuid_string_random(); g_key_file_set_string(key,"Acknowledgement","revision",revision);
#define SET(type,name,value) g_key_file_set_##type(key,"Acknowledgement",name,value)
  SET(string,"source",m->source); SET(string,"principal",m->principal); SET(string,"binding",ack->binding); SET(string,"inbox",m->inbox); SET(string,"href",m->href); SET(string,"etag",m->etag); SET(string,"text",m->text);
  SET(int64,"created",ack->created); SET(integer,"attempts",ack->attempts); SET(int64,"retry-at",ack->retry_at); SET(boolean,"blocked",ack->blocked); SET(string,"error",ack->last_error ?: ""); SET(string,"error-domain",ack->error_domain ?: ""); SET(integer,"error-code",ack->error_code);
#undef SET
  g_autofree gchar *payload=g_key_file_to_data(key,NULL,NULL),*checksum=digest(payload),*path=path_for(root,ack->id,".ini");
  g_key_file_set_string(envelope,"Copy","payload",payload); g_key_file_set_string(envelope,"Copy","sha256",checksum); g_autofree gchar *serialized=g_key_file_to_data(envelope,NULL,NULL);
  if(!atomic_write(root,path,serialized,error)) return FALSE;
  g_free(ack->fingerprint); ack->fingerprint=g_steal_pointer(&checksum); return TRUE;
}
static gboolean remove_record(const gchar *root,CwcInboxAck *ack,GError **error) { g_autofree gchar *path=path_for(root,ack->id,".ini"); if(g_unlink(path) && errno!=ENOENT) return io_error(error); return sync_root(root,error); }
GPtrArray *cwc_inbox_acks_list(const gchar *source,GError **error) {
  g_autofree gchar *root=root_path(); g_autoptr(GError) local=NULL; g_autoptr(GDir) dir=g_dir_open(root,0,&local);
  g_autoptr(GPtrArray) list=g_ptr_array_new_with_free_func((GDestroyNotify)cwc_inbox_ack_unref);
  if(!dir) { if(g_error_matches(local,G_FILE_ERROR,G_FILE_ERROR_NOENT)) return g_steal_pointer(&list); g_propagate_error(error,g_steal_pointer(&local)); return NULL; }
  const gchar *name;
  while((name=g_dir_read_name(dir))) {
    if(!g_str_has_suffix(name,".ini")) continue;
    g_autofree gchar *id=g_strndup(name,strlen(name)-4); if(!g_uuid_string_is_valid(id)) { invalid(error); return NULL; }
    g_autoptr(CwcInboxAck) ack=read_record(root,id,&local);
    if(!ack) { if(g_error_matches(local,G_FILE_ERROR,G_FILE_ERROR_NOENT)) { g_clear_error(&local); continue; } g_propagate_error(error,g_steal_pointer(&local)); return NULL; }
    if(!source || !g_strcmp0(source,ack->message->source)) g_ptr_array_add(list,g_steal_pointer(&ack));
  }
  return g_steal_pointer(&list);
}
static void failure(CwcInboxAck *ack,const GError *error) {
  g_free(ack->error_domain); ack->error_domain=g_strdup(g_quark_to_string(error->domain)); ack->error_code=error->code;
  CwcPending state={.attempts=ack->attempts}; cwc_pending_set_failure(&state,error);
  /* A truncated HTTP reply is retryable with the original conditional DELETE. */
  if(g_error_matches(error,G_IO_ERROR,G_IO_ERROR_PARTIAL_INPUT)) state.blocked=FALSE;
  g_free(ack->last_error); ack->last_error=state.last_error; ack->attempts=state.attempts; ack->blocked=state.blocked; ack->retry_at=state.retry_at;
}
/* The source lease spans verification, HTTP and the durable result update. */
static gboolean apply(ESourceRegistry *registry,const gchar *root,CwcInboxAck *ack,GCancellable *cancel,GError **error) {
  g_autoptr(GError) operation=NULL; g_autoptr(ESource) source=e_source_registry_ref_source(registry,ack->message->source);
  if(!source || !e_source_registry_check_enabled(registry,source)) g_set_error_literal(&operation,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED,_("Enable the calendar account before saving changes"));
  g_autoptr(CwcSourceSettings) settings=source && !operation ? cwc_source_settings_read(registry,source):NULL;
  g_autofree gchar *current=settings && settings->url ? binding(settings->url,settings->user):NULL;
  if(settings && (!settings->remote || !settings->calendar || g_strcmp0(current,ack->binding))) g_set_error_literal(&operation,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED,_("The calendar connection changed; review this acknowledgement"));
  g_autoptr(ECalClient) client=settings && !operation ? cwc_calendar_connect(source,cancel,&operation):NULL;
  gboolean done=client && cwc_inbox_acknowledge_if_present(client,ack->message,cancel,&operation);
  if(done) return remove_record(root,ack,error);
  if(!operation) g_set_error_literal(&operation,G_IO_ERROR,G_IO_ERROR_FAILED,_("The inbox acknowledgement could not be submitted"));
  if(g_error_matches(operation,G_IO_ERROR,G_IO_ERROR_CANCELLED)) { g_propagate_error(error,g_steal_pointer(&operation)); return FALSE; }
  if(!active(root,ack->message->source,NULL)) return remove_record(root,ack,error);
  failure(ack,operation); return write_record(root,ack,error);
}
gboolean cwc_inbox_ack_submit(ESourceRegistry *registry,ESource *source,CwcInboxMessage *message,const gchar *expected,GCancellable *cancel,GError **error) {
  if(g_cancellable_set_error_if_cancelled(cancel,error)) return FALSE;
  if(!source || !message || g_strcmp0(e_source_get_uid(source),message->source) || !e_source_registry_check_enabled(registry,source)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED,_("Enable the calendar account before saving changes")); return FALSE; }
  g_autoptr(ESource) registered=e_source_registry_ref_source(registry,message->source);
  if(!registered) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("Calendar is unavailable")); return FALSE; }
  if(!e_source_registry_check_enabled(registry,registered)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED,_("Enable the calendar account before saving changes")); return FALSE; }
  g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,registered);
  if(!settings->remote || !settings->calendar || !settings->url || g_strcmp0(e_source_backend_get_backend_name(e_source_get_extension(registered,E_SOURCE_EXTENSION_CALENDAR)),"caldav")) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("This account does not advertise an automatic scheduling inbox")); return FALSE; }
  if(!message->principal || !message->text || !cwc_meeting_tag_valid(message->etag)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Reload this inbox message before acknowledging it")); return FALSE; }
  g_autofree gchar *root=root_path(),*bound=binding(settings->url,settings->user),*id=ack_id(message,bound);
  g_autoptr(CwcOutboxLease) lease=claim(root,message->source,error); if(!lease || !active(root,message->source,error)) return FALSE;
  g_autoptr(GError) local=NULL; g_autoptr(CwcInboxAck) ack=read_record(root,id,&local);
  if(local && !g_error_matches(local,G_FILE_ERROR,G_FILE_ERROR_NOENT)) { g_propagate_error(error,g_steal_pointer(&local)); return FALSE; }
  if(ack && (g_strcmp0(message->principal,ack->message->principal) || g_strcmp0(message->etag,ack->message->etag) || g_strcmp0(message->text,ack->message->text) || (expected && g_strcmp0(expected,ack->fingerprint)))) return changed(error);
  if(!ack && expected) return changed(error);
  if(!ack) { ack=g_new0(CwcInboxAck,1); ack->refs=1; ack->id=g_strdup(id); ack->binding=g_strdup(bound); ack->message=cwc_inbox_message_ref(message); ack->created=g_get_real_time()/G_USEC_PER_SEC; }
  ack->blocked=FALSE; ack->retry_at=0;
  if(!write_record(root,ack,error)) return FALSE;
  return apply(registry,root,ack,cancel,error);
}
gboolean cwc_inbox_ack_cancel(CwcInboxAck *ack,GError **error) {
  g_autofree gchar *root=root_path(); g_autoptr(CwcOutboxLease) lease=claim(root,ack->message->source,error); if(!lease) return FALSE;
  g_autoptr(GError) local=NULL; g_autoptr(CwcInboxAck) current=read_record(root,ack->id,&local);
  if(!current) { if(g_error_matches(local,G_FILE_ERROR,G_FILE_ERROR_NOENT)) return TRUE; g_propagate_error(error,g_steal_pointer(&local)); return FALSE; }
  if(g_strcmp0(current->fingerprint,ack->fingerprint)) return changed(error);
  return remove_record(root,current,error);
}
CwcReplayResult *cwc_inbox_acks_replay(ESourceRegistry *registry,GCancellable *cancel,GError **error) {
  g_autoptr(GPtrArray) list=cwc_inbox_acks_list(NULL,error); if(!list) return NULL;
  g_autofree gchar *root=root_path(); CwcReplayResult *result=g_new0(CwcReplayResult,1);
  for(guint i=0;i<list->len;i++) {
    if(g_cancellable_set_error_if_cancelled(cancel,error)) { g_free(result); return NULL; }
    CwcInboxAck *item=list->pdata[i]; g_autoptr(GError) local=NULL;
    g_autoptr(CwcInboxAck) ack=NULL; g_autofree gchar *path=NULL; g_autoptr(ESource) source=NULL;
    g_autoptr(CwcOutboxLease) lease=claim(root,item->message->source,&local);
    if(!lease) { if(g_error_matches(local,G_IO_ERROR,G_IO_ERROR_BUSY)) { result->busy++; continue; } goto failed; }
    ack=read_record(root,item->id,&local);
    if(!ack) { if(g_error_matches(local,G_FILE_ERROR,G_FILE_ERROR_NOENT)) continue; goto failed; }
    if(!active(root,ack->message->source,NULL)) { if(!remove_record(root,ack,&local)) goto failed; result->completed++; continue; }
    source=e_source_registry_ref_source(registry,ack->message->source);
    if(!source || !e_source_registry_check_enabled(registry,source)) { result->blocked++; continue; }
    if(ack->blocked || ack->retry_at>g_get_real_time()/G_USEC_PER_SEC) { result->blocked++; continue; }
    if(!apply(registry,root,ack,cancel,&local)) goto failed;
    path=path_for(root,ack->id,".ini"); if(g_file_test(path,G_FILE_TEST_EXISTS)) result->failed++; else result->completed++;
    continue;
failed:
    g_propagate_error(error,g_steal_pointer(&local)); g_free(result); return NULL;
  }
  return result;
}
gboolean cwc_inbox_acks_forget(const gchar *source,GError **error) {
  g_autofree gchar *root=root_path();
  if(g_mkdir_with_parents(root,0700) || g_chmod(root,0700)) return io_error(error);
  g_autofree gchar *id=source_id(source),*path=path_for(root,id,".removed"); if(!atomic_write(root,path,"removed\n",error)) return FALSE;
  g_autoptr(GError) local=NULL; g_autoptr(CwcOutboxLease) lease=claim(root,source,&local);
  if(!lease) { if(g_error_matches(local,G_IO_ERROR,G_IO_ERROR_BUSY)) return TRUE; g_propagate_error(error,g_steal_pointer(&local)); return FALSE; }
  g_autoptr(GPtrArray) list=cwc_inbox_acks_list(source,error); if(!list) return FALSE;
  for(guint i=0;i<list->len;i++) if(!remove_record(root,list->pdata[i],error)) return FALSE;
  return TRUE;
}
