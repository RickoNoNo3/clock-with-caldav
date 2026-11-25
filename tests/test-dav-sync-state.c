/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "backends/dav-sync-state.h"
#include <glib/gstdio.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <signal.h>
#include <unistd.h>
#include <string.h>
#define COLLECTION "https://example.test/cal/"
static gchar *program;
static gchar *binding(const gchar *identity) {return g_compute_checksum_for_string(G_CHECKSUM_SHA256,identity,-1);}
static CwcDavDelta *inventory(const gchar *token) {
  CwcDavDelta *d=g_new0(CwcDavDelta,1);d->reset=TRUE;d->token=g_strdup(token);d->changes=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,g_free);
  g_hash_table_insert(d->changes,g_strdup(COLLECTION "a.ics"),g_strdup("\"a\""));return d;
}
static CwcDavSyncState *open_state(const gchar *source,const gchar *identity) {
  g_autofree gchar *hash=binding(identity);g_autoptr(GError) error=NULL;CwcDavSyncState *s=cwc_dav_sync_state_open(source,hash,COLLECTION,NULL,&error);g_assert_no_error(error);g_assert_nonnull(s);return s;
}
static gchar *source_path(const gchar *source) {g_autofree gchar *hash=binding(source);return g_build_filename(g_get_user_cache_dir(),"clock-with-caldav","dav-sync-v1",hash,NULL);}
static gchar *state_path(const gchar *source,const gchar *identity) {g_autofree gchar *folder=source_path(source),*hash=binding(identity),*name=g_strconcat(hash,".ini",NULL);return g_build_filename(folder,name,NULL);}
static void commit(CwcDavSyncState *s,CwcDavDelta *d) {g_autoptr(GError) error=NULL;g_assert_true(cwc_dav_sync_state_commit(s,d,NULL,&error));g_assert_no_error(error);}
static void spawn_mode(const gchar *mode,const gchar *source,const gchar *identity) {
  gchar *argv[]={program,(gchar *)mode,(gchar *)source,(gchar *)identity,NULL};g_autoptr(GError) error=NULL;gint status;
  g_assert_true(g_spawn_sync(NULL,argv,NULL,0,NULL,NULL,NULL,NULL,&status,&error));g_assert_no_error(error);g_assert_true(g_spawn_check_wait_status(status,&error));g_assert_no_error(error);
}
static void status_records(void) {
  g_autofree gchar *source=g_uuid_string_random(),*hash=binding("user"),*other=binding("other"),*source_hash=binding(source);
  g_autoptr(CwcDavSyncState) state=open_state(source,"user");g_autoptr(GError) error=NULL;
  g_autoptr(GError) failure=g_error_new_literal(G_IO_ERROR,G_IO_ERROR_CONNECTION_REFUSED,"Private server unreachable ✓");
  g_assert_true(cwc_dav_sync_state_set_error(state,failure,NULL,&error));g_assert_no_error(error);
  /* Reading notices never waits for the source's held synchronization lease. */
  g_autoptr(GError) copy=cwc_dav_sync_state_dup_error(source,hash,COLLECTION);
  g_assert_error(copy,G_IO_ERROR,G_IO_ERROR_CONNECTION_REFUSED);g_assert_cmpstr(copy->message,==,failure->message);
  g_assert_null(cwc_dav_sync_state_dup_error(source,other,COLLECTION));g_assert_null(cwc_dav_sync_state_dup_error(source,hash,"https://example.test/other/"));
  g_autofree gchar *name=g_strconcat(source_hash,".status.ini",NULL),*path=g_build_filename(g_get_user_cache_dir(),"clock-with-caldav","dav-sync-v1",name,NULL);
  struct stat st;g_assert_cmpint(g_stat(path,&st),==,0);g_assert_cmpuint(st.st_mode&0777,==,0600);
  g_autoptr(GCancellable) cancel=g_cancellable_new();g_cancellable_cancel(cancel);
  g_assert_false(cwc_dav_sync_state_set_error(state,NULL,cancel,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_CANCELLED);g_clear_error(&error);
  g_clear_error(&copy);copy=cwc_dav_sync_state_dup_error(source,hash,COLLECTION);g_assert_error(copy,G_IO_ERROR,G_IO_ERROR_CONNECTION_REFUSED);
  g_assert_true(cwc_dav_sync_state_set_error(state,NULL,NULL,&error));g_assert_no_error(error);g_assert_null(cwc_dav_sync_state_dup_error(source,hash,COLLECTION));
  gint64 last=cwc_dav_sync_state_last_success(source,hash,COLLECTION);g_assert_cmpint(last,>,0);
  g_assert_cmpint(cwc_dav_sync_state_last_success(source,other,COLLECTION),==,0);
  g_assert_true(cwc_dav_sync_state_set_error(state,failure,NULL,&error));g_assert_no_error(error);
  g_assert_cmpint(cwc_dav_sync_state_last_success(source,hash,COLLECTION),==,last);
  g_assert_true(g_file_set_contents(path,"[Status]\nversion=1\n",-1,&error));g_assert_no_error(error);g_assert_null(cwc_dav_sync_state_dup_error(source,hash,COLLECTION));
  g_assert_true(cwc_dav_sync_state_set_error(state,failure,NULL,&error));g_assert_no_error(error);
  g_clear_pointer(&state,cwc_dav_sync_state_free);g_assert_true(cwc_dav_sync_state_forget(source,NULL,&error));g_assert_no_error(error);
  g_assert_false(g_file_test(path,G_FILE_TEST_EXISTS));g_assert_null(cwc_dav_sync_state_dup_error(source,hash,COLLECTION));
}
static void roundtrip(void) {
  g_autofree gchar *source=g_uuid_string_random();g_autoptr(CwcDavSyncState) state=open_state(source,"user");g_assert_null(cwc_dav_sync_state_snapshot(state)->token);g_assert_false(cwc_dav_sync_state_recovered(state));
  g_autoptr(CwcDavDelta) initial=inventory("urn:sync:1");commit(state,initial);
  CwcDavDelta delta={.token="urn:sync:2",.changes=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,g_free)};
  g_hash_table_insert(delta.changes,g_strdup(COLLECTION "a.ics"),NULL);g_hash_table_insert(delta.changes,g_strdup(COLLECTION "b.ics"),g_strdup("W/\"b\""));
  g_autoptr(GError) error=NULL;g_autoptr(CwcDavDelta) next=cwc_dav_delta_apply(cwc_dav_sync_state_snapshot(state),&delta,&error);g_assert_no_error(error);g_hash_table_unref(delta.changes);
  g_assert_cmpuint(g_hash_table_size(next->changes),==,1);g_assert_false(g_hash_table_contains(next->changes,COLLECTION "a.ics"));commit(state,next);
  g_assert_cmpstr(cwc_dav_sync_state_snapshot(state)->token,==,"urn:sync:2");
  g_autofree gchar *folder=source_path(source),*file=state_path(source,"user");struct stat st;g_assert_cmpint(g_stat(folder,&st),==,0);g_assert_cmpuint(st.st_mode&0777,==,0700);g_assert_cmpint(g_stat(file,&st),==,0);g_assert_cmpuint(st.st_mode&0777,==,0600);
  g_clear_pointer(&state,cwc_dav_sync_state_free);spawn_mode("--read",source,"user");
  state=open_state(source,"other-user");g_assert_null(cwc_dav_sync_state_snapshot(state)->token);g_clear_pointer(&state,cwc_dav_sync_state_free);
  state=open_state(source,"user");g_assert_cmpstr(cwc_dav_sync_state_snapshot(state)->token,==,"urn:sync:2");
  g_autofree gchar *hash=binding("user");g_clear_pointer(&state,cwc_dav_sync_state_free);
  state=cwc_dav_sync_state_open(source,hash,"https://example.test/other/",NULL,&error);g_assert_no_error(error);g_assert_nonnull(state);g_assert_true(cwc_dav_sync_state_recovered(state));g_assert_null(cwc_dav_sync_state_snapshot(state)->token);
}
static void damaged(void) {
  g_autofree gchar *source=g_uuid_string_random(),*file=state_path(source,"user"),*folder=source_path(source);
  g_autoptr(CwcDavSyncState) state=open_state(source,"user");g_autoptr(CwcDavDelta) initial=inventory("urn:sync:1");commit(state,initial);g_clear_pointer(&state,cwc_dav_sync_state_free);
  g_autoptr(GError) error=NULL;g_assert_true(g_file_set_contents(file,"partial write",-1,&error));g_assert_no_error(error);
  g_autofree gchar *uuid=g_uuid_string_random(),*name=g_strconcat(".state-",uuid,NULL),*temporary=g_build_filename(folder,name,NULL);g_assert_true(g_file_set_contents(temporary,"uncommitted",-1,&error));g_assert_no_error(error);
  state=open_state(source,"user");g_assert_true(cwc_dav_sync_state_recovered(state));g_assert_null(cwc_dav_sync_state_snapshot(state)->token);g_assert_false(g_file_test(temporary,G_FILE_TEST_EXISTS));
  g_autofree gchar *untouched=NULL;g_assert_true(g_file_get_contents(file,&untouched,NULL,&error));g_assert_no_error(error);g_assert_cmpstr(untouched,==,"partial write");commit(state,initial);g_assert_false(cwc_dav_sync_state_recovered(state));g_clear_pointer(&state,cwc_dav_sync_state_free);
  state=open_state(source,"user");g_assert_cmpstr(cwc_dav_sync_state_snapshot(state)->token,==,"urn:sync:1");g_clear_pointer(&state,cwc_dav_sync_state_free);
  /* A checksum-valid envelope for another source must still be rejected. */
  g_autofree gchar *other=g_uuid_string_random(),*otherfile=state_path(other,"user");state=open_state(other,"user");commit(state,initial);g_clear_pointer(&state,cwc_dav_sync_state_free);
  g_autofree gchar *text=NULL;g_assert_true(g_file_get_contents(otherfile,&text,NULL,&error));g_assert_no_error(error);g_assert_true(g_file_set_contents(file,text,-1,&error));g_assert_no_error(error);state=open_state(source,"user");g_assert_true(cwc_dav_sync_state_recovered(state));g_assert_null(cwc_dav_sync_state_snapshot(state)->token);
}
static void rejected_commit(void) {
  g_autofree gchar *source=g_uuid_string_random();g_autoptr(CwcDavSyncState) state=open_state(source,"user");g_autoptr(CwcDavDelta) initial=inventory("urn:sync:1");commit(state,initial);
  g_autoptr(GError) error=NULL;g_autoptr(CwcDavDelta) bad=inventory("invalid token");g_assert_false(cwc_dav_sync_state_commit(state,bad,NULL,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA);g_clear_error(&error);
  g_free(bad->token);bad->token=g_strdup("urn:sync:2");g_hash_table_replace(bad->changes,g_strdup(COLLECTION "a.ics"),NULL);g_assert_false(cwc_dav_sync_state_commit(state,bad,NULL,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA);g_clear_error(&error);
  g_hash_table_replace(bad->changes,g_strdup(COLLECTION "a.ics"),g_strdup("\"a\""));g_hash_table_insert(bad->changes,g_strdup("https://evil.test/a.ics"),g_strdup("\"a\""));g_assert_false(cwc_dav_sync_state_commit(state,bad,NULL,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA);g_clear_error(&error);
  g_autoptr(GCancellable) cancel=g_cancellable_new();g_cancellable_cancel(cancel);g_assert_false(cwc_dav_sync_state_commit(state,initial,cancel,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_CANCELLED);g_clear_error(&error);g_clear_pointer(&state,cwc_dav_sync_state_free);
  state=open_state(source,"user");g_assert_cmpstr(cwc_dav_sync_state_snapshot(state)->token,==,"urn:sync:1");
}
static void short_write(void) {
  g_autofree gchar *source=g_uuid_string_random();g_autoptr(CwcDavSyncState) state=open_state(source,"user");g_autoptr(CwcDavDelta) initial=inventory("urn:sync:1");commit(state,initial);g_clear_pointer(&state,cwc_dav_sync_state_free);
  spawn_mode("--short-write",source,"user");state=open_state(source,"user");g_assert_false(cwc_dav_sync_state_recovered(state));g_assert_cmpstr(cwc_dav_sync_state_snapshot(state)->token,==,"urn:sync:1");
}
typedef struct {const gchar *source,*hash;GCancellable *cancel;gboolean finished;GError *error;} Waiting;
static gpointer wait_lease(gpointer data) {Waiting *w=data;g_autoptr(CwcDavSyncState) state=cwc_dav_sync_state_open(w->source,w->hash,COLLECTION,w->cancel,&w->error);w->finished=TRUE;return NULL;}
static void cancelled_wait(void) {
  g_autofree gchar *source=g_uuid_string_random(),*hash=binding("user");g_autoptr(CwcDavSyncState) state=open_state(source,"user");
  g_autoptr(GCancellable) cancel=g_cancellable_new();Waiting w={.source=source,.hash=hash,.cancel=cancel};GThread *thread=g_thread_new("wait-lease",wait_lease,&w);
  g_usleep(100000);g_cancellable_cancel(cancel);g_thread_join(thread);g_assert_true(w.finished);g_assert_error(w.error,G_IO_ERROR,G_IO_ERROR_CANCELLED);g_clear_error(&w.error);
}
typedef struct {const gchar *source,*resource;} Writer;
static gpointer writer(gpointer data) {
  Writer *w=data;g_autoptr(CwcDavSyncState) state=open_state(w->source,"user");g_autoptr(CwcDavDelta) delta=inventory("urn:sync:writer");delta->reset=FALSE;g_hash_table_remove_all(delta->changes);g_hash_table_insert(delta->changes,g_strdup(w->resource),g_strdup("\"new\""));
  g_autoptr(GError) error=NULL;g_autoptr(CwcDavDelta) next=cwc_dav_delta_apply(cwc_dav_sync_state_snapshot(state),delta,&error);g_assert_no_error(error);commit(state,next);return NULL;
}
static void competing_writers(void) {
  g_autofree gchar *source=g_uuid_string_random();g_autoptr(CwcDavSyncState) state=open_state(source,"user");g_autoptr(CwcDavDelta) initial=inventory("urn:sync:1");commit(state,initial);g_clear_pointer(&state,cwc_dav_sync_state_free);
  Writer a={source,COLLECTION "b.ics"},b={source,COLLECTION "c.ics"};GThread *first=g_thread_new("writer-a",writer,&a),*second=g_thread_new("writer-b",writer,&b);g_thread_join(first);g_thread_join(second);
  state=open_state(source,"user");const CwcDavDelta *saved=cwc_dav_sync_state_snapshot(state);g_assert_cmpuint(g_hash_table_size(saved->changes),==,3);g_assert_nonnull(g_hash_table_lookup(saved->changes,a.resource));g_assert_nonnull(g_hash_table_lookup(saved->changes,b.resource));
}
static void killed_owner(void) {
  g_autofree gchar *source=g_uuid_string_random();g_autoptr(GError) error=NULL;gint input,output;GPid pid;gchar *argv[]={program,"--hold",source,"user",NULL};
  g_assert_true(g_spawn_async_with_pipes(NULL,argv,NULL,G_SPAWN_DO_NOT_REAP_CHILD,NULL,NULL,&pid,&input,&output,NULL,&error));g_assert_no_error(error);close(input);gchar ready;g_assert_cmpint(read(output,&ready,1),==,1);g_assert_cmpint(ready,==,'R');close(output);
  g_assert_cmpint(kill(pid,SIGKILL),==,0);gint status;g_assert_cmpint(waitpid(pid,&status,0),==,pid);g_assert_true(WIFSIGNALED(status));g_spawn_close_pid(pid);
  g_autoptr(CwcDavSyncState) state=open_state(source,"user");g_assert_cmpstr(cwc_dav_sync_state_snapshot(state)->token,==,"urn:sync:1");
}
static void links(void) {
  g_autofree gchar *source=g_uuid_string_random(),*file=state_path(source,"user"),*folder=source_path(source),*hash=binding("user");g_autoptr(CwcDavSyncState) state=open_state(source,"user");g_clear_pointer(&state,cwc_dav_sync_state_free);
  g_autofree gchar *target=g_build_filename(g_get_user_cache_dir(),"protected",NULL);g_autoptr(GError) error=NULL;g_assert_true(g_file_set_contents(target,"protected",-1,&error));g_assert_no_error(error);
  g_assert_cmpint(symlink(target,file),==,0);state=cwc_dav_sync_state_open(source,hash,COLLECTION,NULL,&error);g_assert_null(state);g_assert_nonnull(error);g_clear_error(&error);g_assert_cmpint(g_unlink(file),==,0);
  g_assert_cmpint(link(target,file),==,0);state=cwc_dav_sync_state_open(source,hash,COLLECTION,NULL,&error);g_assert_null(state);g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA);g_clear_error(&error);g_assert_cmpint(g_unlink(file),==,0);
  g_assert_cmpint(mkfifo(file,0600),==,0);state=cwc_dav_sync_state_open(source,hash,COLLECTION,NULL,&error);g_assert_null(state);g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA);g_clear_error(&error);g_assert_cmpint(g_unlink(file),==,0);
  g_assert_cmpint(g_rmdir(folder),==,0);g_assert_cmpint(symlink(g_get_user_cache_dir(),folder),==,0);state=cwc_dav_sync_state_open(source,hash,COLLECTION,NULL,&error);g_assert_null(state);g_assert_nonnull(error);g_clear_error(&error);g_assert_cmpint(g_unlink(folder),==,0);
  g_autofree gchar *text=NULL;g_assert_true(g_file_get_contents(target,&text,NULL,&error));g_assert_no_error(error);g_assert_cmpstr(text,==,"protected");
}
static void forget(void) {
  g_autofree gchar *source=g_uuid_string_random();g_autoptr(CwcDavDelta) initial=inventory("urn:sync:1");g_autoptr(CwcDavSyncState) state=open_state(source,"user");commit(state,initial);g_clear_pointer(&state,cwc_dav_sync_state_free);state=open_state(source,"other");commit(state,initial);g_clear_pointer(&state,cwc_dav_sync_state_free);
  g_autoptr(GError) error=NULL;g_assert_true(cwc_dav_sync_state_forget(source,NULL,&error));g_assert_no_error(error);g_autofree gchar *folder=source_path(source),*hash=binding("user");g_assert_false(g_file_test(folder,G_FILE_TEST_EXISTS));state=cwc_dav_sync_state_open(source,hash,COLLECTION,NULL,&error);g_assert_null(state);g_assert_error(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND);g_clear_error(&error);
  g_assert_true(cwc_dav_sync_state_forget(source,NULL,&error));g_assert_no_error(error);
}
int main(int argc,char **argv) {
  program=g_canonicalize_filename(argv[0],NULL);
  if(argc==4 && g_str_has_prefix(argv[1],"--")) {
    g_autoptr(CwcDavSyncState) state=open_state(argv[2],argv[3]);
    if(!strcmp(argv[1],"--read")) {const CwcDavDelta *d=cwc_dav_sync_state_snapshot(state);g_assert_cmpstr(d->token,==,"urn:sync:2");g_assert_cmpuint(g_hash_table_size(d->changes),==,1);g_assert_cmpstr(g_hash_table_lookup(d->changes,COLLECTION "b.ics"),==,"W/\"b\"");}
    else if(!strcmp(argv[1],"--short-write")) {struct rlimit limit={256,256};signal(SIGXFSZ,SIG_IGN);g_assert_cmpint(setrlimit(RLIMIT_FSIZE,&limit),==,0);g_autoptr(CwcDavDelta) next=inventory("urn:sync:2");g_autoptr(GError) error=NULL;g_assert_false(cwc_dav_sync_state_commit(state,next,NULL,&error));g_assert_nonnull(error);}
    else if(!strcmp(argv[1],"--hold")) {g_autoptr(CwcDavDelta) initial=inventory("urn:sync:1");commit(state,initial);g_assert_cmpint(write(STDOUT_FILENO,"R",1),==,1);for(;;) pause();}
    else g_assert_not_reached();
    g_free(program);return 0;
  }
  g_test_init(&argc,&argv,NULL);g_test_add_func("/dav-sync-state/status-records",status_records);g_test_add_func("/dav-sync-state/roundtrip",roundtrip);g_test_add_func("/dav-sync-state/damaged",damaged);g_test_add_func("/dav-sync-state/rejected-commit",rejected_commit);g_test_add_func("/dav-sync-state/short-write",short_write);g_test_add_func("/dav-sync-state/cancelled-wait",cancelled_wait);g_test_add_func("/dav-sync-state/killed-owner",killed_owner);g_test_add_func("/dav-sync-state/competing-writers",competing_writers);g_test_add_func("/dav-sync-state/links",links);g_test_add_func("/dav-sync-state/forget",forget);gint result=g_test_run();g_free(program);return result;
}
