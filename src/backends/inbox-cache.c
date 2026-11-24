/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/inbox-cache.h"
#include <glib/gi18n-lib.h>
#include <glib/gstdio.h>
#include <sys/file.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>
typedef struct { gint fd; gchar *root,*key,*binding,*directory,*path; } Store;
static gchar *digest(const gchar *text) { return g_compute_checksum_for_string(G_CHECKSUM_SHA256,text,-1); }
static gboolean io_error(GError **error) { gint saved=errno; g_set_error_literal(error,G_IO_ERROR,g_io_error_from_errno(saved),g_strerror(saved)); return FALSE; }
static gboolean invalid(GError **error) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The saved inbox copy is damaged")); return FALSE; }
static gboolean directory(const gchar *path,GError **error) { return (!g_mkdir_with_parents(path,0700) && !g_chmod(path,0700)) || io_error(error); }
static void store_clear(Store *s) { if(s->fd>=0) close(s->fd); g_free(s->root); g_free(s->key); g_free(s->binding); g_free(s->directory); g_free(s->path); }
G_DEFINE_AUTO_CLEANUP_CLEAR_FUNC(Store,store_clear)
static gboolean open_store(Store *s,const gchar *uid,const gchar *url,const gchar *user,GCancellable *cancel,GError **error) {
  s->fd=-1; s->root=g_build_filename(g_get_user_cache_dir(),"clock-with-caldav","inbox-v1",NULL); s->key=digest(uid);
  if(!directory(s->root,error)) return FALSE;
  g_autofree gchar *lockname=g_strconcat(s->key,".lock",NULL),*lockpath=g_build_filename(s->root,lockname,NULL);
  s->fd=g_open(lockpath,O_CREAT|O_RDWR|O_CLOEXEC|O_NOFOLLOW,0600);
  if(s->fd<0 || fchmod(s->fd,0600)) return io_error(error);
  gint64 deadline=g_get_monotonic_time()+10*G_TIME_SPAN_SECOND;
  while(flock(s->fd,LOCK_EX|LOCK_NB)) {
    if(errno!=EAGAIN && errno!=EINTR) return io_error(error);
    if(g_cancellable_set_error_if_cancelled(cancel,error)) return FALSE;
    if(g_get_monotonic_time()>=deadline) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_TIMED_OUT,_("The saved inbox copy is busy")); return FALSE; }
    g_usleep(20000);
  }
  if(g_cancellable_set_error_if_cancelled(cancel,error)) return FALSE;
  s->directory=g_build_filename(s->root,s->key,NULL);
  if(url) {
    g_autofree gchar *identity=g_strdup_printf("%zu:%s%zu:%s",strlen(url),url,strlen(user ?: ""),user ?: ""); s->binding=digest(identity);
    g_autofree gchar *name=g_strconcat(s->binding,".ini",NULL); s->path=g_build_filename(s->directory,name,NULL);
    g_autofree gchar *removed_name=g_strconcat(s->key,".removed",NULL),*removed=g_build_filename(s->root,removed_name,NULL);
    if(g_file_test(removed,G_FILE_TEST_EXISTS)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("Calendar source was removed")); return FALSE; }
  }
  return TRUE;
}
static gboolean atomic_write(const gchar *folder,const gchar *path,const gchar *text,GError **error) {
  g_autofree gchar *temporary=g_build_filename(folder,".inbox-XXXXXX",NULL); gint fd=g_mkstemp_full(temporary,O_RDWR|O_CLOEXEC,0600);
  if(fd<0) return io_error(error);
  gboolean ok=TRUE; gsize length=strlen(text),done=0;
  while(done<length) { ssize_t written=write(fd,text+done,length-done); if(written<0 && errno==EINTR) continue; if(written<=0) { ok=io_error(error); break; } done+=written; }
  if(ok && fsync(fd)) ok=io_error(error);
  if(close(fd) && ok) ok=io_error(error);
  if(ok && g_rename(temporary,path)) ok=io_error(error);
  if(ok) { gint directory_fd=g_open(folder,O_RDONLY|O_DIRECTORY|O_CLOEXEC,0); if(directory_fd<0) ok=io_error(error); else { if(fsync(directory_fd)) ok=io_error(error); close(directory_fd); } }
  if(!ok) g_unlink(temporary);
  return ok;
}
void cwc_inbox_copy_free(CwcInboxCopy *copy) { if(copy) { g_clear_pointer(&copy->messages,g_ptr_array_unref); g_free(copy->boot_id); g_free(copy); } }
static gboolean valid_message(const gchar *uid,CwcInboxMessage *message) {
  if(!message || g_strcmp0(uid,message->source) || !message->inbox || !message->href || (!message->error && (!message->text || !message->etag))) return FALSE;
  g_autofree gchar *resolved=cwc_inbox_resource_uri(message->inbox,message->href,NULL);
  return resolved && !g_strcmp0(resolved,message->href);
}
static CwcInboxCopy *read_locked(Store *,const gchar *,GCancellable *,GError **);
static const gchar *boot_id(void) {
  static gsize value=0;
  if(g_once_init_enter(&value)) {
    gchar *id=NULL;
    if(!g_file_get_contents("/proc/sys/kernel/random/boot_id",&id,NULL,NULL) || !g_uuid_string_is_valid(g_strstrip(id))) { g_free(id); id=g_uuid_string_random(); }
    g_once_init_leave(&value,(gsize)id);
  }
  return (const gchar *)value;
}
gboolean cwc_inbox_cache_store(const gchar *uid,const gchar *url,const gchar *user,GPtrArray *messages,GCancellable *cancel,GError **error) {
  return cwc_inbox_cache_store_started(uid,url,user,messages,g_get_monotonic_time(),cancel,error);
}
gboolean cwc_inbox_cache_store_started(const gchar *uid,const gchar *url,const gchar *user,GPtrArray *messages,gint64 started,GCancellable *cancel,GError **error) {
  g_return_val_if_fail(uid && url && messages,FALSE);
  g_auto(Store) store={.fd=-1}; if(!open_store(&store,uid,url,user,cancel,error)) return FALSE;
  g_autoptr(CwcInboxCopy) previous=read_locked(&store,uid,cancel,NULL);
  if(previous && !g_strcmp0(previous->boot_id,boot_id()) && previous->requested_at>started) return TRUE;
  g_autoptr(GKeyFile) key=g_key_file_new(); g_key_file_set_integer(key,"Inbox","version",1); g_key_file_set_string(key,"Inbox","source",uid); g_key_file_set_string(key,"Inbox","binding",store.binding);
  g_key_file_set_string(key,"Inbox","boot-id",boot_id()); g_key_file_set_int64(key,"Inbox","requested-at",MAX((gint64)0,started));
  g_key_file_set_int64(key,"Inbox","saved-at",g_get_real_time()/G_USEC_PER_SEC); g_key_file_set_uint64(key,"Inbox","count",messages->len);
  g_autoptr(GHashTable) seen=g_hash_table_new(g_str_hash,g_str_equal);
  for(guint i=0;i<messages->len;i++) {
    CwcInboxMessage *m=messages->pdata[i];
    if(!valid_message(uid,m) || g_hash_table_contains(seen,m->href)) return invalid(error);
    g_hash_table_add(seen,m->href);
    g_autofree gchar *group=g_strdup_printf("Message %u",i); g_key_file_set_string(key,group,"inbox",m->inbox); g_key_file_set_string(key,group,"href",m->href);
    if(m->principal) g_key_file_set_string(key,group,"principal",m->principal);
    if(m->etag) g_key_file_set_string(key,group,"etag",m->etag);
    if(m->text) g_key_file_set_string(key,group,"text",m->text);
    if(m->error) g_key_file_set_string(key,group,"error",m->error->message);
  }
  g_autofree gchar *payload=g_key_file_to_data(key,NULL,NULL),*checksum=digest(payload);
  g_autoptr(GKeyFile) envelope=g_key_file_new(); g_key_file_set_string(envelope,"Copy","payload",payload); g_key_file_set_string(envelope,"Copy","sha256",checksum);
  g_autofree gchar *text=g_key_file_to_data(envelope,NULL,NULL);
  if(!directory(store.directory,error) || g_cancellable_set_error_if_cancelled(cancel,error)) return FALSE;
  return atomic_write(store.directory,store.path,text,error);
}
CwcInboxCopy *cwc_inbox_cache_read(const gchar *uid,const gchar *url,const gchar *user,GCancellable *cancel,GError **error) {
  g_return_val_if_fail(uid && url,NULL);
  g_auto(Store) store={.fd=-1}; if(!open_store(&store,uid,url,user,cancel,error)) return NULL;
  return read_locked(&store,uid,cancel,error);
}
static CwcInboxCopy *read_locked(Store *store,const gchar *uid,GCancellable *cancel,GError **error) {
  g_autoptr(GKeyFile) envelope=g_key_file_new(),key=g_key_file_new();
  g_autofree gchar *source=NULL,*binding=NULL; g_auto(GStrv) names=NULL;
  g_autoptr(CwcInboxCopy) copy=NULL; g_autoptr(GHashTable) seen=NULL; g_autoptr(GError) metadata_error=NULL;
  g_autoptr(GError) file_error=NULL;
  if(!g_key_file_load_from_file(envelope,store->path,G_KEY_FILE_NONE,&file_error)) {
    if(file_error->domain==G_KEY_FILE_ERROR) invalid(error); else g_propagate_error(error,g_steal_pointer(&file_error));
    return NULL;
  }
  g_autofree gchar *payload=g_key_file_get_string(envelope,"Copy","payload",NULL),*checksum=g_key_file_get_string(envelope,"Copy","sha256",NULL),*actual=payload ? digest(payload):NULL;
  if(!payload || !checksum || g_strcmp0(checksum,actual) || !g_key_file_load_from_data(key,payload,-1,G_KEY_FILE_NONE,NULL)) goto damaged;
  source=g_key_file_get_string(key,"Inbox","source",NULL); binding=g_key_file_get_string(key,"Inbox","binding",NULL);
  guint64 count=g_key_file_get_uint64(key,"Inbox","count",&metadata_error); gsize groups=0; names=g_key_file_get_groups(key,&groups);
  if(metadata_error || g_key_file_get_integer(key,"Inbox","version",NULL)!=1 || g_strcmp0(source,uid) || g_strcmp0(binding,store->binding) || count+1!=groups || count>G_MAXUINT) goto damaged;
  copy=g_new0(CwcInboxCopy,1); copy->saved_at=g_key_file_get_int64(key,"Inbox","saved-at",&metadata_error);
  if(metadata_error || copy->saved_at<=0) goto damaged;
  if(g_key_file_has_key(key,"Inbox","requested-at",NULL)) { copy->requested_at=g_key_file_get_int64(key,"Inbox","requested-at",&metadata_error); copy->boot_id=g_key_file_get_string(key,"Inbox","boot-id",NULL); if(metadata_error || copy->requested_at<0 || !copy->boot_id || !g_uuid_string_is_valid(copy->boot_id)) goto damaged; }
  copy->messages=g_ptr_array_new_with_free_func((GDestroyNotify)cwc_inbox_message_unref);
  seen=g_hash_table_new(g_str_hash,g_str_equal);
  for(guint i=0;i<count;i++) {
    g_autofree gchar *group=g_strdup_printf("Message %u",i),*inbox=g_key_file_get_string(key,group,"inbox",NULL),*href=g_key_file_get_string(key,group,"href",NULL),*etag=g_key_file_get_string(key,group,"etag",NULL),*text=g_key_file_get_string(key,group,"text",NULL),*failure=g_key_file_get_string(key,group,"error",NULL);
    g_autoptr(CwcInboxMessage) message=cwc_inbox_message_new(uid,inbox,href,etag,text); message->principal=g_key_file_get_string(key,group,"principal",NULL);
    if(failure) { g_clear_error(&message->error); g_set_error_literal(&message->error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,failure); }
    if((!failure && message->error) || !valid_message(uid,message) || g_hash_table_contains(seen,message->href)) goto damaged;
    g_hash_table_add(seen,message->href); g_ptr_array_add(copy->messages,g_steal_pointer(&message));
  }
  if(g_cancellable_set_error_if_cancelled(cancel,error)) return NULL;
  return g_steal_pointer(&copy);
damaged:
  invalid(error); return NULL;
}
gboolean cwc_inbox_cache_forget(const gchar *uid,GCancellable *cancel,GError **error) {
  g_return_val_if_fail(uid,FALSE); g_auto(Store) store={.fd=-1}; if(!open_store(&store,uid,NULL,NULL,cancel,error)) return FALSE;
  g_autofree gchar *name=g_strconcat(store.key,".removed",NULL),*path=g_build_filename(store.root,name,NULL);
  if(!atomic_write(store.root,path,"removed\n",error)) return FALSE;
  if(!g_file_test(store.directory,G_FILE_TEST_EXISTS)) return TRUE;
  if(g_file_test(store.directory,G_FILE_TEST_IS_SYMLINK)) return !g_unlink(store.directory) || io_error(error);
  g_autoptr(GDir) dir=g_dir_open(store.directory,0,error); if(!dir) return FALSE;
  const gchar *child; while((child=g_dir_read_name(dir))) { g_autofree gchar *file=g_build_filename(store.directory,child,NULL); if(g_unlink(file) && errno!=ENOENT) return io_error(error); }
  return !g_rmdir(store.directory) || io_error(error);
}
