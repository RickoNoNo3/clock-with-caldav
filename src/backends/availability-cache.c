/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/availability-cache.h"
#include "backends/attachment.h"
#include <glib/gi18n-lib.h>
#include <glib/gstdio.h>
#include <sys/file.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>
#define LIMIT (16*1024*1024)
#define SNAPSHOT_LIMIT (64*1024*1024)
typedef struct { gint fd; gchar *root,*key,*binding,*directory,*path; } Store;
static gchar *digest(const gchar *text) { return g_compute_checksum_for_string(G_CHECKSUM_SHA256,text,-1); }
static gboolean io_error(GError **error) { gint saved=errno; g_set_error_literal(error,G_IO_ERROR,g_io_error_from_errno(saved),g_strerror(saved)); return FALSE; }
static gboolean invalid(GError **error) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The saved availability copy is damaged")); return FALSE; }
static gboolean directory(const gchar *path,GError **error) { return (!g_mkdir_with_parents(path,0700) && !g_chmod(path,0700)) || io_error(error); }
static void store_clear(Store *s) { if(s->fd>=0) close(s->fd); g_free(s->root); g_free(s->key); g_free(s->binding); g_free(s->directory); g_free(s->path); }
G_DEFINE_AUTO_CLEANUP_CLEAR_FUNC(Store,store_clear)
static gboolean open_store(Store *s,const gchar *uid,const gchar *url,const gchar *binding,GCancellable *cancel,GError **error) {
  s->fd=-1; s->root=g_build_filename(g_get_user_cache_dir(),"clock-with-caldav","availability-v1",NULL); s->key=digest(uid);
  if(!directory(s->root,error)) return FALSE;
  g_autofree gchar *lockname=g_strconcat(s->key,".lock",NULL),*lockpath=g_build_filename(s->root,lockname,NULL);
  s->fd=g_open(lockpath,O_CREAT|O_RDWR|O_CLOEXEC|O_NOFOLLOW,0600);
  if(s->fd<0 || fchmod(s->fd,0600)) return io_error(error);
  gint64 deadline=g_get_monotonic_time()+10*G_TIME_SPAN_SECOND;
  while(flock(s->fd,LOCK_EX|LOCK_NB)) {
    if(errno!=EAGAIN && errno!=EINTR) return io_error(error);
    if(g_cancellable_set_error_if_cancelled(cancel,error)) return FALSE;
    if(g_get_monotonic_time()>=deadline) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_TIMED_OUT,_("The saved availability copy is busy")); return FALSE; }
    g_usleep(20000);
  }
  if(g_cancellable_set_error_if_cancelled(cancel,error)) return FALSE;
  s->directory=g_build_filename(s->root,s->key,NULL);
  if(url) {
    s->binding=g_strdup(binding);
    g_autofree gchar *name=g_strconcat(s->binding,".ini",NULL); s->path=g_build_filename(s->directory,name,NULL);
    g_autofree gchar *removed_name=g_strconcat(s->key,".removed",NULL),*removed=g_build_filename(s->root,removed_name,NULL);
    if(g_file_test(removed,G_FILE_TEST_EXISTS)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("Calendar source was removed")); return FALSE; }
  }
  return TRUE;
}
static gboolean atomic_write(const gchar *folder,const gchar *path,const gchar *text,GError **error) {
  g_autofree gchar *temporary=g_build_filename(folder,".availability-XXXXXX",NULL); gint fd=g_mkstemp_full(temporary,O_RDWR|O_CLOEXEC,0600);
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
static const gchar *boot_id(void) {
  static gsize value=0;
  if(g_once_init_enter(&value)) {
    gchar *id=NULL;
    if(!g_file_get_contents("/proc/sys/kernel/random/boot_id",&id,NULL,NULL) || !g_uuid_string_is_valid(g_strstrip(id))) {g_free(id);id=g_uuid_string_random();}
    g_once_init_leave(&value,(gsize)id);
  }
  return (const gchar *)value;
}

void cwc_availability_copy_free(CwcAvailabilityCopy *copy) {if(copy) {cwc_availability_remote_free(copy->remote);g_clear_pointer(&copy->resources,g_ptr_array_unref);g_free(copy->boot_id);g_free(copy);}}
static void bytes_set(GKeyFile *file,const gchar *group,const gchar *key,const gchar *text) {
  g_autofree gchar *encoded=g_base64_encode((const guchar *)(text ?: ""),strlen(text ?: ""));g_key_file_set_string(file,group,key,encoded);
}
static gchar *bytes_get(GKeyFile *file,const gchar *group,const gchar *key,GError **error) {
  g_autofree gchar *encoded=g_key_file_get_string(file,group,key,error);if(!encoded || strlen(encoded)>4*((LIMIT+2)/3)) {if(encoded) invalid(error);return NULL;}
  gsize size=0;g_autofree guchar *bytes=g_base64_decode(encoded,&size);g_autofree gchar *canonical=g_base64_encode(bytes,size);
  if(size>LIMIT || strcmp(encoded,canonical) || (size && memchr(bytes,0,size))) {invalid(error);return NULL;}
  return g_strndup(size ? (const gchar *)bytes:"",size);
}
static gboolean full(const CwcAvailabilityRemote *r,GPtrArray *rows) {
  return r && r->source && r->collection && r->binding && (r->resource_storage ? rows!=NULL:!rows || !rows->len) && (!r->inbox || r->property_known) && (!r->present || (r->inbox && r->text));
}
static const gchar *flags[]={"resource-storage","timezone-references","privileges-known","bind","unbind","inbox-privileges-known","inbox-write-properties","inbox-write-content","locking","property-known","present"};
static void flags_write(GKeyFile *file,const CwcAvailabilityRemote *r) {
  gboolean values[]={r->resource_storage,r->timezone_references,r->privileges_known,r->bind,r->unbind,r->inbox_privileges_known,r->inbox_write_properties,r->inbox_write_content,r->locking,r->property_known,r->present};
  for(guint i=0;i<G_N_ELEMENTS(flags);i++) g_key_file_set_boolean(file,"Availability",flags[i],values[i]);
}
static gboolean flags_read(GKeyFile *file,CwcAvailabilityRemote *r,GError **error) {
  gboolean *values[]={&r->resource_storage,&r->timezone_references,&r->privileges_known,&r->bind,&r->unbind,&r->inbox_privileges_known,&r->inbox_write_properties,&r->inbox_write_content,&r->locking,&r->property_known,&r->present};
  for(guint i=0;i<G_N_ELEMENTS(flags);i++) {*values[i]=g_key_file_get_boolean(file,"Availability",flags[i],error);if(error && *error) return FALSE;}return TRUE;
}
static CwcAvailabilityCopy *read_locked(Store *store,const CwcAvailabilityRemote *context,GCancellable *cancel,GError **error) {
  GStatBuf st;if(g_lstat(store->path,&st)) {io_error(error);return NULL;}
  if(!S_ISREG(st.st_mode) || st.st_size>SNAPSHOT_LIMIT || st.st_size<0) {invalid(error);return NULL;}
  g_autoptr(GKeyFile) envelope=g_key_file_new(),file=g_key_file_new();g_autofree gchar *data=NULL;gsize length=0;
  if(!g_file_get_contents(store->path,&data,&length,error)) return NULL;
  if(length>SNAPSHOT_LIMIT || !g_utf8_validate(data,length,NULL) || memchr(data,0,length) || !g_key_file_load_from_data(envelope,data,length,G_KEY_FILE_NONE,NULL)) {invalid(error);return NULL;}
  g_autofree gchar *payload=g_key_file_get_string(envelope,"Copy","payload",NULL),*checksum=g_key_file_get_string(envelope,"Copy","sha256",NULL),*actual=payload ? digest(payload):NULL;
  if(!payload || g_strcmp0(checksum,actual) || !g_key_file_load_from_data(file,payload,-1,G_KEY_FILE_NONE,NULL)) {invalid(error);return NULL;}
  g_autofree gchar *source=g_key_file_get_string(file,"Availability","source",NULL),*collection=g_key_file_get_string(file,"Availability","collection",NULL),*binding=g_key_file_get_string(file,"Availability","binding",NULL);
  if(g_key_file_get_integer(file,"Availability","version",NULL)!=1 || g_strcmp0(source,context->source) || g_strcmp0(collection,context->collection) || g_strcmp0(binding,context->binding)) {invalid(error);return NULL;}
  g_autoptr(CwcAvailabilityCopy) copy=g_new0(CwcAvailabilityCopy,1);copy->remote=g_new0(CwcAvailabilityRemote,1);CwcAvailabilityRemote *r=copy->remote;
  r->source=g_steal_pointer(&source);r->collection=g_steal_pointer(&collection);r->binding=g_steal_pointer(&binding);
  g_autoptr(GError) problem=NULL;g_auto(GStrv) names=NULL;g_autoptr(GHashTable) seen=NULL;copy->saved_at=g_key_file_get_int64(file,"Availability","saved-at",&problem);if(problem || copy->saved_at<=0) goto damaged;
  copy->requested_at=g_key_file_get_int64(file,"Availability","requested-at",&problem);if(problem || copy->requested_at<0) goto damaged;
  copy->boot_id=g_key_file_get_string(file,"Availability","boot-id",NULL);if(!copy->boot_id || !g_uuid_string_is_valid(copy->boot_id)) goto damaged;
  guint64 count=g_key_file_get_uint64(file,"Availability","count",&problem);gsize groups=0;names=g_key_file_get_groups(file,&groups);
  if(problem || count>2000 || groups!=count+1 || !flags_read(file,r,&problem)) goto damaged;
  r->inbox=g_key_file_get_string(file,"Availability","inbox",&problem);if(problem) goto damaged;if(!*r->inbox) g_clear_pointer(&r->inbox,g_free);
  if(r->inbox && !cwc_attachment_same_origin(r->collection,r->inbox)) goto damaged;
  r->text=bytes_get(file,"Availability","original",&problem);if(problem || !r->text || strlen(r->text)>LIMIT || (!r->present && *r->text)) goto damaged;
  if(r->present) {
    if(g_utf8_validate(r->text,-1,NULL)) r->calendar=i_cal_component_new_from_string(r->text);
    if(!r->calendar) g_set_error_literal(&r->property_error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The server's availability property contains invalid calendar data"));
    else if(!cwc_availability_validate(r->calendar,CWC_AVAILABILITY_SINGLE | (r->timezone_references ? CWC_AVAILABILITY_ZONE_REFERENCES:0),&r->property_error)) g_clear_object(&r->calendar);
  } else g_clear_pointer(&r->text,g_free);
  copy->resources=g_ptr_array_new_with_free_func((GDestroyNotify)cwc_availability_resource_free);seen=g_hash_table_new(g_str_hash,g_str_equal);
  for(guint i=0;i<count;i++) {
    if(g_cancellable_set_error_if_cancelled(cancel,error)) return NULL;
    g_autofree gchar *group=g_strdup_printf("Resource %u",i),*href=g_key_file_get_string(file,group,"href",NULL),*text=bytes_get(file,group,"original",&problem),*etag=problem ? NULL:bytes_get(file,group,"etag",&problem);
    if(problem || !href || !text || !etag || g_hash_table_contains(seen,href)) goto damaged;
    CwcAvailabilityResource *row=cwc_availability_resource_restore(r,href,etag,text,&problem);if(!row) goto damaged;
    g_ptr_array_add(copy->resources,row);g_hash_table_add(seen,row->href);
  }
  if(!full(r,copy->resources)) goto damaged;
  return g_steal_pointer(&copy);
damaged:
  invalid(error);return NULL;
}
gboolean cwc_availability_cache_store(ESourceRegistry *registry,ESource *source,const CwcAvailabilityRemote *r,GPtrArray *rows,gint64 started,GCancellable *cancel,GError **error) {
  if(!cwc_availability_connection_check(registry,source,r,error)) return FALSE;
  if(!full(r,rows) || started<0 || (rows && rows->len>2000) || (r->text && strlen(r->text)>LIMIT)) return invalid(error);
  g_auto(Store) store={.fd=-1};if(!open_store(&store,r->source,r->collection,r->binding,cancel,error)) return FALSE;
  g_autoptr(CwcAvailabilityCopy) previous=read_locked(&store,r,cancel,NULL);
  if(previous && !g_strcmp0(previous->boot_id,boot_id()) && previous->requested_at>started) return TRUE;
  g_autoptr(GKeyFile) file=g_key_file_new();g_key_file_set_integer(file,"Availability","version",1);
  g_key_file_set_string(file,"Availability","source",r->source);g_key_file_set_string(file,"Availability","collection",r->collection);g_key_file_set_string(file,"Availability","binding",r->binding);g_key_file_set_string(file,"Availability","boot-id",boot_id());
  g_key_file_set_int64(file,"Availability","saved-at",g_get_real_time()/G_USEC_PER_SEC);g_key_file_set_int64(file,"Availability","requested-at",started);g_key_file_set_uint64(file,"Availability","count",rows ? rows->len:0);
  g_key_file_set_string(file,"Availability","inbox",r->inbox ?: "");flags_write(file,r);bytes_set(file,"Availability","original",r->text);
  g_autoptr(GHashTable) seen=g_hash_table_new(g_str_hash,g_str_equal);
  for(guint i=0;rows && i<rows->len;i++) {
    CwcAvailabilityResource *row=rows->pdata[i];if(g_cancellable_set_error_if_cancelled(cancel,error)) return FALSE;
    g_autoptr(CwcAvailabilityResource) checked=row && !g_strcmp0(row->binding,r->binding) ? cwc_availability_resource_restore(r,row->href,row->etag,row->text,error):NULL;
    if(!checked || g_hash_table_contains(seen,row->href)) return (!error || !*error) ? invalid(error):FALSE;
    g_hash_table_add(seen,row->href);g_autofree gchar *group=g_strdup_printf("Resource %u",i);g_key_file_set_string(file,group,"href",row->href);bytes_set(file,group,"etag",row->etag);bytes_set(file,group,"original",row->text);
  }
  g_autofree gchar *payload=g_key_file_to_data(file,NULL,NULL),*checksum=digest(payload);g_autoptr(GKeyFile) envelope=g_key_file_new();g_key_file_set_string(envelope,"Copy","payload",payload);g_key_file_set_string(envelope,"Copy","sha256",checksum);g_autofree gchar *text=g_key_file_to_data(envelope,NULL,NULL);
  if(strlen(text)>SNAPSHOT_LIMIT || !directory(store.directory,error) || g_cancellable_set_error_if_cancelled(cancel,error)) return (!error || !*error) ? invalid(error):FALSE;
  if(!cwc_availability_connection_check(registry,source,r,error)) return FALSE;
  return atomic_write(store.directory,store.path,text,error);
}
CwcAvailabilityCopy *cwc_availability_cache_read(ESourceRegistry *registry,ESource *source,const gchar *url,GCancellable *cancel,GError **error) {
  g_autoptr(CwcAvailabilityRemote) context=cwc_availability_connection_context(registry,source,url,error);if(!context) return NULL;
  g_auto(Store) store={.fd=-1};if(!open_store(&store,context->source,context->collection,context->binding,cancel,error)) return NULL;
  CwcAvailabilityCopy *copy=read_locked(&store,context,cancel,error);
  if(copy && !cwc_availability_connection_check(registry,source,copy->remote,error)) g_clear_pointer(&copy,cwc_availability_copy_free);
  return copy;
}
gboolean cwc_availability_cache_forget(const gchar *uid,GCancellable *cancel,GError **error) {
  g_auto(Store) store={.fd=-1};if(!open_store(&store,uid,NULL,NULL,cancel,error)) return FALSE;
  g_autofree gchar *name=g_strconcat(store.key,".removed",NULL),*path=g_build_filename(store.root,name,NULL);if(!atomic_write(store.root,path,"removed\n",error)) return FALSE;
  if(!g_file_test(store.directory,G_FILE_TEST_EXISTS)) return TRUE;
  if(g_file_test(store.directory,G_FILE_TEST_IS_SYMLINK)) return !g_unlink(store.directory) || io_error(error);
  g_autoptr(GDir) dir=g_dir_open(store.directory,0,error);if(!dir) return FALSE;const gchar *child;
  while((child=g_dir_read_name(dir))) {g_autofree gchar *file=g_build_filename(store.directory,child,NULL);if(g_unlink(file) && errno!=ENOENT) return io_error(error);}
  return !g_rmdir(store.directory) || io_error(error);
}

gboolean cwc_availability_target_store(ESourceRegistry *registry,ESource *source,const CwcAvailabilityRemote *remote,GCancellable *cancel,GError **error) {
  if(!cwc_availability_connection_check(registry,source,remote,error)) return FALSE;
  g_autoptr(CwcAvailabilityRemote) base=cwc_availability_connection_context(registry,source,NULL,error);if(!base) return FALSE;
  g_auto(Store) store={.fd=-1};if(!open_store(&store,base->source,base->collection,base->binding,cancel,error) || !directory(store.directory,error)) return FALSE;
  g_autofree gchar *path=g_strconcat(store.path,".target",NULL);
  g_autoptr(GKeyFile) file=g_key_file_new();g_key_file_set_integer(file,"Target","version",1);g_key_file_set_string(file,"Target","binding",base->binding);g_key_file_set_string(file,"Target","url",remote->collection);g_key_file_set_string(file,"Target","target-binding",remote->binding);
  g_autofree gchar *data=g_key_file_to_data(file,NULL,NULL);
  return cwc_availability_connection_check(registry,source,base,error) && cwc_availability_connection_check(registry,source,remote,error) && atomic_write(store.directory,path,data,error);
}
gchar *cwc_availability_target_read(ESourceRegistry *registry,ESource *source,GCancellable *cancel,GError **error) {
  g_autoptr(CwcAvailabilityRemote) base=cwc_availability_connection_context(registry,source,NULL,error);if(!base) return NULL;
  g_auto(Store) store={.fd=-1};if(!open_store(&store,base->source,base->collection,base->binding,cancel,error)) return NULL;
  g_autofree gchar *path=g_strconcat(store.path,".target",NULL);GStatBuf st;
  if(g_lstat(path,&st)) {io_error(error);return NULL;}
  if(!S_ISREG(st.st_mode) || st.st_size<0 || st.st_size>65536) {invalid(error);return NULL;}
  g_autoptr(GKeyFile) file=g_key_file_new();if(!g_key_file_load_from_file(file,path,G_KEY_FILE_NONE,error)) return NULL;
  g_autofree gchar *binding=g_key_file_get_string(file,"Target","binding",NULL),*url=g_key_file_get_string(file,"Target","url",NULL),*saved=g_key_file_get_string(file,"Target","target-binding",NULL);
  if(g_key_file_get_integer(file,"Target","version",NULL)!=1 || g_strcmp0(binding,base->binding) || !url || !saved) {invalid(error);return NULL;}
  g_autoptr(CwcAvailabilityRemote) target=cwc_availability_connection_context(registry,source,url,error);if(!target) return NULL;
  if(g_strcmp0(saved,target->binding)) {invalid(error);return NULL;}
  return cwc_availability_connection_check(registry,source,base,error) ? g_steal_pointer(&url):NULL;
}
