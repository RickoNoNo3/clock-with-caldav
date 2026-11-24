/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/managed-attempt.h"
#include <glib/gi18n-lib.h>
#include <glib/gstdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
gchar *cwc_managed_attempt_directory(void) { return g_build_filename(g_get_user_data_dir(),"clock-with-caldav","managed-attachments",NULL); }
static gchar *key(const gchar *source,const gchar *uid) {
  g_autofree gchar *identity=g_strdup_printf("%zu:%s%zu:%s",strlen(source),source,strlen(uid),uid),*sum=g_compute_checksum_for_string(G_CHECKSUM_SHA256,identity,-1);
  return g_strdup_printf("%.8s-%.4s-%.4s-%.4s-%.12s",sum,sum+8,sum+12,sum+16,sum+20);
}
static gchar *path_for(const gchar *source,const gchar *uid) { g_autofree gchar *directory=cwc_managed_attempt_directory(),*id=key(source,uid); return g_strdup_printf("%s/%s.ini",directory,id); }
static gboolean io_error(GError **error) { gint saved=errno; g_set_error_literal(error,G_IO_ERROR,g_io_error_from_errno(saved),g_strerror(saved)); return FALSE; }
void cwc_managed_attempt_free(CwcManagedAttempt *a) {
  if(!a) return;
  g_free(a->id); g_free(a->source); g_free(a->uid); g_free(a->href); g_free(a->etag); g_free(a->revision); g_free(a->managed_id); g_free(a->rid); g_free(a->filename); g_free(a->type); g_free(a->digest); g_clear_object(&a->base); g_free(a);
}
CwcOutboxLease *cwc_managed_attempt_claim(const gchar *source,const gchar *uid,GError **error) { g_autofree gchar *directory=cwc_managed_attempt_directory(),*id=key(source,uid); return cwc_outbox_claim(directory,id,error); }
static CwcManagedAttempt *parse_attempt(GKeyFile *file,const gchar *source,const gchar *uid,GError **error) {
  g_autoptr(CwcManagedAttempt) a=g_new0(CwcManagedAttempt,1); g_autofree gchar *text=NULL; g_autoptr(GError) parse_error=NULL;
  if(g_key_file_get_integer(file,"Attempt","format",NULL)!=1) goto invalid;
#define READ(field) a->field=g_key_file_get_string(file,"Attempt",#field,NULL)
  READ(id); READ(source); READ(uid); READ(href); READ(etag); READ(revision); READ(managed_id); READ(rid); READ(filename); READ(type); READ(digest);
#undef READ
  a->action=g_key_file_get_integer(file,"Attempt","action",&parse_error); if(parse_error) goto invalid;
  a->size=g_key_file_get_uint64(file,"Attempt","size",&parse_error); if(parse_error) goto invalid;
  text=g_key_file_get_string(file,"Attempt","base",NULL); a->base=text ? i_cal_component_new_from_string(text):NULL;
  if(!a->id || !g_uuid_string_is_valid(a->id) || g_strcmp0(a->source,source) || g_strcmp0(a->uid,uid) || !a->href || !a->etag || !a->revision || a->action<CWC_ATTACHMENT_ADD || a->action>CWC_ATTACHMENT_REMOVE || !a->base || i_cal_component_isa(a->base)!=I_CAL_VCALENDAR_COMPONENT || i_cal_component_count_errors(a->base)) goto invalid;
  if(a->action!=CWC_ATTACHMENT_REMOVE && (!a->type || !*a->type || !a->digest || strlen(a->digest)!=64)) goto invalid;
  if(a->digest) for(const gchar *p=a->digest;*p;p++) if(!g_ascii_isxdigit(*p)) goto invalid;
  a->kind=cwc_managed_calendar_kind(a->base); if(a->kind==I_CAL_NO_COMPONENT) goto invalid;
  guint events=0;
  for(ICalComponent *part=i_cal_component_get_first_component(a->base,a->kind);part;) { events++; gboolean valid=!g_strcmp0(i_cal_component_get_uid(part),uid); g_object_unref(part); if(!valid) goto invalid; part=i_cal_component_get_next_component(a->base,a->kind); }
  if(!events) goto invalid;
  return g_steal_pointer(&a);
invalid: g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("Review the saved managed attachment operation before continuing")); return NULL;
}
CwcManagedAttempt *cwc_managed_attempt_read(const gchar *source,const gchar *uid,GError **error) {
  g_autofree gchar *path=path_for(source,uid); g_autoptr(GKeyFile) file=g_key_file_new(); if(!g_key_file_load_from_file(file,path,G_KEY_FILE_NONE,error)) return NULL;
  return parse_attempt(file,source,uid,error);
}
static gboolean sync_directory(GError **error) { g_autofree gchar *directory=cwc_managed_attempt_directory(); gint fd=g_open(directory,O_RDONLY|O_DIRECTORY|O_CLOEXEC,0); if(fd<0) return io_error(error); gboolean ok=fsync(fd)==0; if(!ok) io_error(error); close(fd); return ok; }
static gboolean store(CwcManagedAttempt *a,GError **error) {
  g_autoptr(GKeyFile) file=g_key_file_new(); g_key_file_set_integer(file,"Attempt","format",1);
#define WRITE(field) if(a->field) g_key_file_set_string(file,"Attempt",#field,a->field)
  WRITE(id); WRITE(source); WRITE(uid); WRITE(href); WRITE(etag); WRITE(revision); WRITE(managed_id); WRITE(rid); WRITE(filename); WRITE(type); WRITE(digest);
#undef WRITE
  g_key_file_set_integer(file,"Attempt","action",a->action); g_key_file_set_uint64(file,"Attempt","size",a->size); g_autofree gchar *calendar=cwc_component_serialize(a->base); g_key_file_set_string(file,"Attempt","base",calendar);
  gsize size=0; g_autofree gchar *text=g_key_file_to_data(file,&size,NULL),*directory=cwc_managed_attempt_directory(),*path=path_for(a->source,a->uid),*temporary=g_strdup_printf("%s.%s.tmp",path,a->id);
  if(g_mkdir_with_parents(directory,0700) || g_chmod(directory,0700)) return io_error(error);
  gint fd=g_open(temporary,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600); if(fd<0) return io_error(error);
  gboolean ok=TRUE; for(gsize written=0;written<size;) { ssize_t n=write(fd,text+written,size-written); if(n<0 && errno==EINTR) continue; if(n<=0) { ok=io_error(error); break; } written+=n; }
  if(ok && fsync(fd)) ok=io_error(error);
  if(close(fd) && ok) ok=io_error(error);
  if(ok && g_rename(temporary,path)) ok=io_error(error);
  if(!ok) { g_unlink(temporary); return FALSE; }
  return sync_directory(error);
}
CwcManagedAttempt *cwc_managed_attempt_begin(const gchar *source,const gchar *uid,const CwcFamily *base,CwcAttachmentAction action,const gchar *managed_id,const gchar *rid,GBytes *bytes,const gchar *filename,const gchar *type,GError **error) {
  g_autofree gchar *path=path_for(source,uid); if(g_file_test(path,G_FILE_TEST_EXISTS|G_FILE_TEST_IS_SYMLINK)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_PENDING,_("Review the saved managed attachment operation before continuing")); return NULL; }
  g_autoptr(CwcManagedAttempt) a=g_new0(CwcManagedAttempt,1); a->id=g_uuid_string_random(); a->source=g_strdup(source); a->uid=g_strdup(uid); a->href=g_strdup(base->href); a->etag=g_strdup(base->etag); a->revision=g_strdup(base->revision); a->action=action; a->managed_id=g_strdup(managed_id); a->rid=g_strdup(rid); a->filename=g_strdup(filename); a->type=g_strdup(type); a->base=cwc_component_clone(base->calendar); a->kind=cwc_managed_calendar_kind(a->base);
  if(bytes) { a->size=g_bytes_get_size(bytes); a->digest=g_compute_checksum_for_bytes(G_CHECKSUM_SHA256,bytes); }
  return store(a,error) ? g_steal_pointer(&a):NULL;
}
gboolean cwc_managed_attempt_clear(const CwcManagedAttempt *attempt,GError **error) {
  g_autoptr(CwcManagedAttempt) current=cwc_managed_attempt_read(attempt->source,attempt->uid,error); if(!current) return FALSE;
  if(g_strcmp0(current->id,attempt->id)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_BUSY,_("The saved managed attachment operation changed. Reload it.")); return FALSE; }
  g_autofree gchar *path=path_for(attempt->source,attempt->uid); if(g_unlink(path)) return io_error(error); return sync_directory(error);
}
gboolean cwc_managed_attempt_acknowledge(const gchar *source,const gchar *uid,const gchar *id,GError **error) {
  g_autoptr(CwcOutboxLease) lease=cwc_managed_attempt_claim(source,uid,error); if(!lease) return FALSE;
  CwcManagedAttempt expected={.source=(gchar *)source,.uid=(gchar *)uid,.id=(gchar *)id}; return cwc_managed_attempt_clear(&expected,error);
}

void cwc_managed_entry_free(CwcManagedEntry *entry) {
  if(!entry) return;
  g_free(entry->key); g_free(entry->fingerprint); g_free(entry->source); g_free(entry->uid); g_free(entry->id); g_free(entry->title); g_free(entry->filename); g_free(entry->href); g_clear_error(&entry->problem); g_free(entry);
}
static gint entry_order(gconstpointer a,gconstpointer b) { return g_strcmp0((*(CwcManagedEntry * const *)a)->key,(*(CwcManagedEntry * const *)b)->key); }
GPtrArray *cwc_managed_attempt_list(GCancellable *cancel,GError **error) {
  if(cancel && g_cancellable_set_error_if_cancelled(cancel,error)) return NULL;
  g_autofree gchar *directory=cwc_managed_attempt_directory(); g_autoptr(GError) local=NULL; g_autoptr(GDir) dir=g_dir_open(directory,0,&local); g_autoptr(GPtrArray) result=g_ptr_array_new_with_free_func((GDestroyNotify)cwc_managed_entry_free);
  if(!dir) { if(g_error_matches(local,G_FILE_ERROR,G_FILE_ERROR_NOENT)) return g_steal_pointer(&result); g_propagate_error(error,g_steal_pointer(&local)); return NULL; }
  const gchar *name;
  while((name=g_dir_read_name(dir))) {
    if(cancel && g_cancellable_set_error_if_cancelled(cancel,error)) return NULL;
    if(!g_str_has_suffix(name,".ini")) continue;
    CwcManagedEntry *entry=g_new0(CwcManagedEntry,1); entry->key=g_strndup(name,strlen(name)-4); g_ptr_array_add(result,entry);
    if(!g_uuid_string_is_valid(entry->key)) { g_set_error_literal(&entry->problem,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("Invalid saved attachment record name")); continue; }
    g_autofree gchar *path=g_build_filename(directory,name,NULL),*raw=NULL; gsize size=0;
    if(!g_file_get_contents(path,&raw,&size,&entry->problem)) { if(g_error_matches(entry->problem,G_FILE_ERROR,G_FILE_ERROR_NOENT)) g_ptr_array_remove_index(result,result->len-1); continue; }
    entry->fingerprint=g_compute_checksum_for_data(G_CHECKSUM_SHA256,(const guchar *)raw,size);
    g_autoptr(GKeyFile) file=g_key_file_new(); if(!g_key_file_load_from_data(file,raw,size,G_KEY_FILE_NONE,&entry->problem)) continue;
    g_autofree gchar *source=g_key_file_get_string(file,"Attempt","source",NULL),*uid=g_key_file_get_string(file,"Attempt","uid",NULL),*expected=source && *source && uid && *uid ? key(source,uid):NULL;
    if(!expected || g_strcmp0(expected,entry->key)) { g_set_error_literal(&entry->problem,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The saved attachment record does not match its resource")); continue; }
    g_autoptr(CwcManagedAttempt) attempt=parse_attempt(file,source,uid,&entry->problem); if(!attempt) continue;
    entry->source=g_strdup(source); entry->uid=g_strdup(uid); entry->id=g_strdup(attempt->id); entry->filename=g_strdup(attempt->filename); entry->href=g_strdup(attempt->href); entry->action=attempt->action; entry->kind=attempt->kind;
    g_autoptr(ICalComponent) part=i_cal_component_get_first_component(attempt->base,attempt->kind);
    for(ICalComponent *candidate=i_cal_component_get_first_component(attempt->base,attempt->kind);candidate;) { if(!e_cal_util_component_is_instance(candidate)) { g_set_object(&part,candidate); g_object_unref(candidate); break; } g_object_unref(candidate); candidate=i_cal_component_get_next_component(attempt->base,attempt->kind); }
    entry->title=g_strdup(part ? i_cal_component_get_summary(part):NULL);
  }
  g_ptr_array_sort(result,entry_order); return g_steal_pointer(&result);
}
GBytes *cwc_managed_attempt_bytes(const gchar *id,const gchar *fingerprint,GError **error) {
  if(!id || !g_uuid_string_is_valid(id) || !fingerprint || !*fingerprint) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Select a saved attachment record")); return NULL; }
  g_autofree gchar *directory=cwc_managed_attempt_directory(),*path=g_strdup_printf("%s/%s.ini",directory,id),*contents=NULL; gsize size=0; if(!g_file_get_contents(path,&contents,&size,error)) return NULL;
  g_autofree gchar *current=g_compute_checksum_for_data(G_CHECKSUM_SHA256,(const guchar *)contents,size);
  if(g_strcmp0(current,fingerprint)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_BUSY,_("The saved managed attachment operation changed. Reload it.")); return NULL; }
  return g_bytes_new_take(g_steal_pointer(&contents),size);
}
gboolean cwc_managed_attempt_forget(const gchar *id,const gchar *fingerprint,GError **error) {
  if(!id || !g_uuid_string_is_valid(id)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Select a saved attachment record")); return FALSE; }
  g_autofree gchar *directory=cwc_managed_attempt_directory(); g_autoptr(CwcOutboxLease) lease=cwc_outbox_claim(directory,id,error); if(!lease) return FALSE;
  g_autoptr(GBytes) bytes=cwc_managed_attempt_bytes(id,fingerprint,error); if(!bytes) return FALSE;
  g_autofree gchar *path=g_strdup_printf("%s/%s.ini",directory,id); if(g_unlink(path)) return io_error(error); return sync_directory(error);
}
