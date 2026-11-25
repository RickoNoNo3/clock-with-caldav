/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/dav-sync-state.h"
#include <glib/gi18n-lib.h>
#include <glib/gstdio.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <dirent.h>
#include <string.h>
#define STATE_LIMIT (64u*1024u*1024u)
struct _CwcDavSyncState {
  gint root,lock,directory;
  gchar *source,*binding,*collection,*key,*filename;
  CwcDavDelta *snapshot;
  gboolean recovered;
};
static gboolean io_error(GError **error) {
  gint saved=errno;g_set_error_literal(error,G_IO_ERROR,g_io_error_from_errno(saved),g_strerror(saved));return FALSE;
}
static gboolean invalid(GError **error) {
  g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The saved collection synchronization state is damaged"));return FALSE;
}
static gboolean interrupted(GCancellable *cancel,GError **error) {return cancel && g_cancellable_set_error_if_cancelled(cancel,error);}
static gboolean private_file(gint fd,gboolean directory,GError **error) {
  struct stat st;
  if(fstat(fd,&st)) return io_error(error);
  if(st.st_uid!=geteuid() || (directory ? !S_ISDIR(st.st_mode):!S_ISREG(st.st_mode) || st.st_nlink!=1)) return invalid(error);
  if(fchmod(fd,directory ? 0700:0600)) return io_error(error);
  return TRUE;
}
static gint subdirectory(gint parent,const gchar *name,GError **error) {
  if(mkdirat(parent,name,0700) && errno!=EEXIST) {io_error(error);return -1;}
  gint fd=openat(parent,name,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
  if(fd<0) {io_error(error);return -1;}
  if(!private_file(fd,TRUE,error)) {close(fd);return -1;}
  /* Persist creation of a directory before a record in it can be committed. */
  if(fsync(parent)) {io_error(error);close(fd);return -1;}
  return fd;
}
static gboolean hash_valid(const gchar *hash) {
  if(!hash || strlen(hash)!=64) return FALSE;
  for(guint i=0;i<64;i++) if(!g_ascii_isdigit(hash[i]) && (hash[i]<'a' || hash[i]>'f')) return FALSE;
  return TRUE;
}
void cwc_dav_sync_state_free(CwcDavSyncState *s) {
  if(!s) return;
  if(s->directory>=0) close(s->directory);
  if(s->lock>=0) close(s->lock);
  if(s->root>=0) close(s->root);
  g_free(s->source);g_free(s->binding);g_free(s->collection);g_free(s->key);g_free(s->filename);cwc_dav_delta_free(s->snapshot);g_free(s);
}
static CwcDavSyncState *lease(const gchar *source,GCancellable *cancel,GError **error) {
  if(!source || !*source || strlen(source)>8192 || !g_utf8_validate(source,-1,NULL)) {invalid(error);return NULL;}
  if(interrupted(cancel,error)) return NULL;
  g_autoptr(CwcDavSyncState) s=g_new0(CwcDavSyncState,1);s->root=s->lock=s->directory=-1;
  s->source=g_strdup(source);s->key=g_compute_checksum_for_string(G_CHECKSUM_SHA256,source,-1);
  if(g_mkdir_with_parents(g_get_user_cache_dir(),0700)) {io_error(error);return NULL;}
  gint cache=open(g_get_user_cache_dir(),O_RDONLY|O_DIRECTORY|O_CLOEXEC);
  if(cache<0) {io_error(error);return NULL;}
  gint project=subdirectory(cache,"clock-with-caldav",error);close(cache);if(project<0) return NULL;
  s->root=subdirectory(project,"dav-sync-v1",error);close(project);if(s->root<0) return NULL;
  g_autofree gchar *name=g_strconcat(s->key,".lock",NULL);
  s->lock=openat(s->root,name,O_CREAT|O_RDWR|O_CLOEXEC|O_NOFOLLOW,0600);
  if(s->lock<0) {io_error(error);return NULL;}
  if(!private_file(s->lock,FALSE,error)) return NULL;
  gint64 deadline=g_get_monotonic_time()+10*G_TIME_SPAN_SECOND;
  while(flock(s->lock,LOCK_EX|LOCK_NB)) {
    if(errno!=EAGAIN && errno!=EWOULDBLOCK && errno!=EINTR) {io_error(error);return NULL;}
    if(interrupted(cancel,error)) return NULL;
    if(g_get_monotonic_time()>=deadline) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_TIMED_OUT,_("Collection synchronization is busy"));return NULL;}
    g_usleep(20000);
  }
  if(interrupted(cancel,error)) return NULL;
  return g_steal_pointer(&s);
}
static gboolean removed(CwcDavSyncState *s,GError **error) {
  g_autofree gchar *name=g_strconcat(s->key,".removed",NULL);struct stat st;
  if(!fstatat(s->root,name,&st,AT_SYMLINK_NOFOLLOW)) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("Calendar source was removed"));return TRUE;}
  if(errno!=ENOENT) {io_error(error);return TRUE;}
  return FALSE;
}
static CwcDavDelta *empty(void) {
  CwcDavDelta *d=g_new0(CwcDavDelta,1);d->reset=TRUE;d->changes=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,g_free);return d;
}
static ICalComponentKind parse_kind(const gchar *name) {
  const ICalComponentKind kinds[]={I_CAL_VEVENT_COMPONENT,I_CAL_VTODO_COMPONENT,I_CAL_VJOURNAL_COMPONENT,I_CAL_VFREEBUSY_COMPONENT,I_CAL_VAVAILABILITY_COMPONENT};
  for(guint i=0;name && i<G_N_ELEMENTS(kinds);i++) if(!strcmp(name,i_cal_component_kind_to_string(kinds[i]))) return kinds[i];
  return I_CAL_NO_COMPONENT;
}
static CwcDavDelta *decode(CwcDavSyncState *s,const gchar *data,gsize size) {
  g_autoptr(GKeyFile) file=g_key_file_new(),envelope=g_key_file_new();
  if(memchr(data,0,size) || !g_utf8_validate(data,size,NULL) || !g_key_file_load_from_data(envelope,data,size,G_KEY_FILE_NONE,NULL)) return NULL;
  g_autofree gchar *payload=g_key_file_get_string(envelope,"Sync","payload",NULL),*checksum=g_key_file_get_string(envelope,"Sync","sha256",NULL),*actual=payload ? g_compute_checksum_for_string(G_CHECKSUM_SHA256,payload,-1):NULL;
  if(!payload || g_strcmp0(checksum,actual) || !g_key_file_load_from_data(file,payload,-1,G_KEY_FILE_NONE,NULL)) return NULL;
  g_autofree gchar *source=g_key_file_get_string(file,"Inventory","source",NULL),*binding=g_key_file_get_string(file,"Inventory","binding",NULL),*collection=g_key_file_get_string(file,"Inventory","collection",NULL);
  g_autoptr(GError) error=NULL;guint64 count=g_key_file_get_uint64(file,"Inventory","count",&error);gsize groups=0;g_auto(GStrv) names=g_key_file_get_groups(file,&groups);
  if(error || count>100000 || groups!=count+1 || (g_key_file_get_integer(file,"Inventory","version",NULL)!=1 && g_key_file_get_integer(file,"Inventory","version",NULL)!=2) || g_strcmp0(source,s->source) || g_strcmp0(binding,s->binding) || g_strcmp0(collection,s->collection)) return NULL;
  g_autoptr(CwcDavDelta) d=empty();d->token=g_key_file_get_string(file,"Inventory","token",NULL);
  for(guint i=0;i<count;i++) {
    g_autofree gchar *group=g_strdup_printf("Resource %u",i),*url=g_key_file_get_string(file,group,"url",NULL),*etag=g_key_file_get_string(file,group,"etag",NULL);
    if(!url || !etag || g_hash_table_contains(d->changes,url)) return NULL;
    if(g_key_file_has_key(file,group,"uid",NULL)) {
      g_autoptr(CwcDavIdentity) identity=g_new0(CwcDavIdentity,1);identity->uid=g_key_file_get_string(file,group,"uid",NULL);
      g_autofree gchar *kind=g_key_file_get_string(file,group,"kind",NULL);identity->kind=parse_kind(kind);
      gsize count=0;g_auto(GStrv) ids=g_key_file_get_string_list(file,group,"instances",&count,NULL);identity->instances=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
      for(gsize n=0;ids && n<count;n++) {if(g_hash_table_contains(identity->instances,ids[n])) return NULL;g_hash_table_add(identity->instances,g_strdup(ids[n]));}
      if(!cwc_dav_identity_valid(identity)) return NULL;
      if(!d->identities) d->identities=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,(GDestroyNotify)cwc_dav_identity_free);
      g_hash_table_insert(d->identities,g_strdup(url),g_steal_pointer(&identity));
    }
    g_hash_table_insert(d->changes,g_steal_pointer(&url),g_steal_pointer(&etag));
  }
  return cwc_dav_delta_is_inventory(s->collection,d,NULL) ? g_steal_pointer(&d):NULL;
}
static gboolean load(CwcDavSyncState *s,GCancellable *cancel,GError **error) {
  gint fd=openat(s->directory,s->filename,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
  if(fd<0) {if(errno==ENOENT) {s->snapshot=empty();return TRUE;}return io_error(error);}
  struct stat st;
  if(fstat(fd,&st)) {io_error(error);close(fd);return FALSE;}
  if(!S_ISREG(st.st_mode) || st.st_uid!=geteuid() || st.st_nlink!=1) {close(fd);return invalid(error);}
  if(fchmod(fd,0600)) {io_error(error);close(fd);return FALSE;}
  if(st.st_size<0 || st.st_size>STATE_LIMIT) {close(fd);s->recovered=TRUE;s->snapshot=empty();return TRUE;}
  gsize length=st.st_size,done=0;g_autofree gchar *data=g_malloc(length+1);gboolean ok=TRUE;
  while(done<length) {
    if(interrupted(cancel,error)) {ok=FALSE;break;}
    ssize_t n=read(fd,data+done,length-done);if(n<0 && errno==EINTR) continue;
    if(n<0) {ok=io_error(error);break;}if(!n) break;done+=n;
  }
  gchar extra;ssize_t n;do {n=read(fd,&extra,1);} while(n<0 && errno==EINTR);
  if(n<0 && ok) ok=io_error(error);
  close(fd);if(!ok) return FALSE;data[done]=0;
  s->snapshot=done==length && !n ? decode(s,data,length):NULL;
  if(!s->snapshot) {s->recovered=TRUE;s->snapshot=empty();}
  return TRUE;
}
static gboolean cleanup_temporary(CwcDavSyncState *s,GError **error) {
  gint duplicate=dup(s->directory);if(duplicate<0) return io_error(error);
  DIR *dir=fdopendir(duplicate);if(!dir) {close(duplicate);return io_error(error);}
  gboolean ok=TRUE;struct dirent *entry;errno=0;
  while((entry=readdir(dir))) {
    if(!g_str_has_prefix(entry->d_name,".state-") || !g_uuid_string_is_valid(entry->d_name+7)) continue;
    if(unlinkat(s->directory,entry->d_name,0) && errno!=ENOENT) {ok=io_error(error);break;}
    errno=0;
  }
  if(!entry && errno && ok) ok=io_error(error);
  closedir(dir);return ok;
}
CwcDavSyncState *cwc_dav_sync_state_open(const gchar *source,const gchar *binding,const gchar *collection,GCancellable *cancel,GError **error) {
  if(!hash_valid(binding) || !collection || !*collection || strlen(collection)>16384) {invalid(error);return NULL;}
  g_autoptr(CwcDavSyncState) s=lease(source,cancel,error);if(!s || removed(s,error)) return NULL;
  s->binding=g_strdup(binding);s->collection=g_strdup(collection);s->filename=g_strconcat(binding,".ini",NULL);
  s->directory=subdirectory(s->root,s->key,error);if(s->directory<0) return NULL;
  if(!cleanup_temporary(s,error) || !load(s,cancel,error)) return NULL;
  return g_steal_pointer(&s);
}
const CwcDavDelta *cwc_dav_sync_state_snapshot(CwcDavSyncState *s) {return s->snapshot;}
gboolean cwc_dav_sync_state_recovered(CwcDavSyncState *s) {return s->recovered;}
static gboolean atomic_write(gint dir,const gchar *target,const gchar *data,gsize size,GCancellable *cancel,GError **error) {
  g_autofree gchar *uuid=g_uuid_string_random(),*name=g_strconcat(".state-",uuid,NULL);
  gint fd=openat(dir,name,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600);if(fd<0) return io_error(error);
  gboolean ok=TRUE;gsize done=0;
  while(done<size) {
    if(interrupted(cancel,error)) {ok=FALSE;break;}
    ssize_t n=write(fd,data+done,size-done);if(n<0 && errno==EINTR) continue;
    if(n<=0) {ok=io_error(error);break;}done+=n;
  }
  if(ok && fsync(fd)) ok=io_error(error);
  if(close(fd) && ok) ok=io_error(error);
  if(ok && interrupted(cancel,error)) ok=FALSE;
  if(ok && renameat(dir,name,dir,target)) ok=io_error(error);
  if(ok && fsync(dir)) ok=io_error(error);
  if(!ok) unlinkat(dir,name,0);
  return ok;
}
static GKeyFile *read_status(const gchar *,const gchar *,const gchar *);
gboolean cwc_dav_sync_state_set_error(CwcDavSyncState *s,const GError *failure,GCancellable *cancel,GError **error) {
  if(interrupted(cancel,error) || removed(s,error)) return FALSE;
  g_autofree gchar *name=g_strconcat(s->key,".status.ini",NULL);
  const gchar *domain=failure ? g_quark_to_string(failure->domain):NULL;
  if(failure && (!domain || strlen(domain)>256 || !failure->message || strlen(failure->message)>16384 || !g_utf8_validate(failure->message,-1,NULL))) return invalid(error);
  g_autoptr(GKeyFile) previous=read_status(s->source,s->binding,s->collection);
  gint64 last_success=failure ? (previous ? g_key_file_get_int64(previous,"Status","last-success",NULL):0):g_get_real_time()/G_USEC_PER_SEC;
  g_autoptr(GKeyFile) file=g_key_file_new();
  g_key_file_set_integer(file,"Status","version",1);
  g_key_file_set_string(file,"Status","source",s->source);g_key_file_set_string(file,"Status","binding",s->binding);
  g_key_file_set_string(file,"Status","collection",s->collection);g_key_file_set_int64(file,"Status","last-success",last_success);
  if(failure) {
    g_key_file_set_string(file,"Status","domain",domain);
    g_key_file_set_integer(file,"Status","code",failure->code);g_key_file_set_string(file,"Status","message",failure->message);
  }
  gsize size;g_autofree gchar *data=g_key_file_to_data(file,&size,NULL);
  return atomic_write(s->root,name,data,size,cancel,error);
}
static GKeyFile *read_status(const gchar *source,const gchar *binding,const gchar *collection) {
  if(!source || !hash_valid(binding) || !collection) return NULL;
  g_autofree gchar *root=g_build_filename(g_get_user_cache_dir(),"clock-with-caldav","dav-sync-v1",NULL);
  gint dir=open(root,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);if(dir<0) return NULL;
  g_autofree gchar *key=g_compute_checksum_for_string(G_CHECKSUM_SHA256,source,-1),*name=g_strconcat(key,".status.ini",NULL),*marker=g_strconcat(key,".removed",NULL);
  struct stat st;
  if(!fstatat(dir,marker,&st,AT_SYMLINK_NOFOLLOW)) {close(dir);return NULL;}
  gint fd=openat(dir,name,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);close(dir);if(fd<0) return NULL;
  if(fstat(fd,&st) || !S_ISREG(st.st_mode) || st.st_uid!=geteuid() || st.st_nlink!=1 || (st.st_mode&0077) || st.st_size<=0 || st.st_size>65536) {close(fd);return NULL;}
  gsize size=st.st_size,done=0;g_autofree gchar *data=g_malloc(size+1);
  while(done<size) {ssize_t n=read(fd,data+done,size-done);if(n<0 && errno==EINTR) continue;if(n<=0) break;done+=n;}
  close(fd);data[done]=0;
  if(done!=size || memchr(data,0,size) || !g_utf8_validate(data,size,NULL)) return NULL;
  g_autoptr(GKeyFile) file=g_key_file_new();if(!g_key_file_load_from_data(file,data,size,G_KEY_FILE_NONE,NULL)) return NULL;
  g_autofree gchar *saved_source=g_key_file_get_string(file,"Status","source",NULL),*saved_binding=g_key_file_get_string(file,"Status","binding",NULL),*saved_collection=g_key_file_get_string(file,"Status","collection",NULL);
  if(g_key_file_get_integer(file,"Status","version",NULL)!=1 || g_strcmp0(source,saved_source) || g_strcmp0(binding,saved_binding) || g_strcmp0(collection,saved_collection)) return NULL;
  return g_steal_pointer(&file);
}
gint64 cwc_dav_sync_state_last_success(const gchar *source,const gchar *binding,const gchar *collection) {
  g_autoptr(GKeyFile) file=read_status(source,binding,collection);
  gint64 value=file ? g_key_file_get_int64(file,"Status","last-success",NULL):0;
  return value>0 && value<=g_get_real_time()/G_USEC_PER_SEC+60 ? value:0;
}
GError *cwc_dav_sync_state_dup_error(const gchar *source,const gchar *binding,const gchar *collection) {
  g_autoptr(GKeyFile) file=read_status(source,binding,collection);if (!file) return NULL;
  g_autofree gchar *domain=g_key_file_get_string(file,"Status","domain",NULL),*message=g_key_file_get_string(file,"Status","message",NULL);
  g_autoptr(GError) parse=NULL;gint code=g_key_file_get_integer(file,"Status","code",&parse);
  if(parse || !domain || !*domain || strlen(domain)>256 || !message || strlen(message)>16384) return NULL;
  return g_error_new_literal(g_quark_from_string(domain),code,message);
}
gboolean cwc_dav_sync_state_commit(CwcDavSyncState *s,const CwcDavDelta *d,GCancellable *cancel,GError **error) {
  if(interrupted(cancel,error) || removed(s,error)) return FALSE;
  if(!cwc_dav_delta_is_inventory(s->collection,d,error)) return FALSE;
  g_autoptr(GKeyFile) file=g_key_file_new(),envelope=g_key_file_new();
  g_key_file_set_integer(file,"Inventory","version",2);g_key_file_set_string(file,"Inventory","source",s->source);
  g_key_file_set_string(file,"Inventory","binding",s->binding);g_key_file_set_string(file,"Inventory","collection",s->collection);g_key_file_set_string(file,"Inventory","token",d->token);
  g_key_file_set_uint64(file,"Inventory","count",g_hash_table_size(d->changes));
  GList *keys=g_hash_table_get_keys(d->changes);keys=g_list_sort(keys,(GCompareFunc)g_strcmp0);guint i=0;
  for(GList *it=keys;it;it=it->next,i++) {
    if(interrupted(cancel,error)) {g_list_free(keys);return FALSE;}
    g_autofree gchar *group=g_strdup_printf("Resource %u",i);g_key_file_set_string(file,group,"url",it->data);g_key_file_set_string(file,group,"etag",g_hash_table_lookup(d->changes,it->data));
    const CwcDavIdentity *identity=d->identities ? g_hash_table_lookup(d->identities,it->data):NULL;
    if(identity) {
      g_key_file_set_string(file,group,"uid",identity->uid);g_key_file_set_string(file,group,"kind",i_cal_component_kind_to_string(identity->kind));
      GList *ids=g_hash_table_get_keys(identity->instances);ids=g_list_sort(ids,(GCompareFunc)g_strcmp0);guint count=g_list_length(ids);g_auto(GStrv) values=g_new0(gchar *,count+1);guint n=0;for(GList *id=ids;id;id=id->next) values[n++]=g_strdup(id->data);g_list_free(ids);
      g_key_file_set_string_list(file,group,"instances",(const gchar *const *)values,count);
    }
  }
  g_list_free(keys);
  g_autofree gchar *payload=g_key_file_to_data(file,NULL,NULL),*sum=g_compute_checksum_for_string(G_CHECKSUM_SHA256,payload,-1);
  g_key_file_set_string(envelope,"Sync","payload",payload);g_key_file_set_string(envelope,"Sync","sha256",sum);
  gsize size;g_autofree gchar *data=g_key_file_to_data(envelope,&size,NULL);
  if(size>STATE_LIMIT) return invalid(error);
  if(!atomic_write(s->directory,s->filename,data,size,cancel,error)) return FALSE;
  CwcDavDelta copy=*d;copy.reset=TRUE;
  CwcDavDelta *saved=cwc_dav_delta_apply(NULL,&copy,error);if(!saved) return FALSE;
  cwc_dav_delta_free(s->snapshot);s->snapshot=saved;s->recovered=FALSE;return TRUE;
}
gboolean cwc_dav_sync_state_forget(const gchar *source,GCancellable *cancel,GError **error) {
  g_autoptr(CwcDavSyncState) s=lease(source,cancel,error);if(!s) return FALSE;
  g_autofree gchar *name=g_strconcat(s->key,".removed",NULL);
  if(!atomic_write(s->root,name,"removed\n",8,cancel,error)) return FALSE;
  g_autofree gchar *status=g_strconcat(s->key,".status.ini",NULL);
  if(unlinkat(s->root,status,0) && errno!=ENOENT) return io_error(error);
  s->directory=openat(s->root,s->key,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
  if(s->directory<0) {if(errno==ENOENT) return TRUE;return io_error(error);}
  gint duplicate=dup(s->directory);if(duplicate<0) return io_error(error);
  DIR *dir=fdopendir(duplicate);if(!dir) {close(duplicate);return io_error(error);}
  gboolean ok=TRUE;struct dirent *entry;errno=0;
  while((entry=readdir(dir))) {
    if(!strcmp(entry->d_name,".") || !strcmp(entry->d_name,"..")) continue;
    if(interrupted(cancel,error)) {ok=FALSE;break;}
    if(unlinkat(s->directory,entry->d_name,0) && errno!=ENOENT) {ok=io_error(error);break;}errno=0;
  }
  if(!entry && errno && ok) ok=io_error(error);
  closedir(dir);
  if(ok && fsync(s->directory)) ok=io_error(error);
  if(ok && unlinkat(s->root,s->key,AT_REMOVEDIR) && errno!=ENOENT) ok=io_error(error);
  if(ok && fsync(s->root)) ok=io_error(error);
  return ok;
}
