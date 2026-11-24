/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "backends/transfer.h"
#include "backends/import.h"
#include "backends/replay.h"
#include "backends/edit.h"
#include "calendar/import.h"
#include "import-fixture.h"
#include <string.h>
static const gchar *program;
typedef struct { ESourceRegistry *registry; ESource *origin,*target; ECalClient *from,*to; gchar *uid; } Fixture;
static void clear(Fixture *f) { g_object_unref(f->registry); g_object_unref(f->origin); g_object_unref(f->target); g_object_unref(f->from); g_object_unref(f->to); g_free(f->uid); }
static ESource *remote(ESourceRegistry *r) { g_autoptr(GError) e=NULL; ESource *s=cwc_calendar_create_dav(r,"Transfer DAV",g_getenv("CWC_TEST_DAV_URL"),g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD"),NULL,&e); g_assert_no_error(e); return s; }
static void setup(Fixture *f,gboolean reverse) {
  g_autoptr(GError) e=NULL; f->registry=cwc_registry_open(NULL,&e); g_assert_no_error(e);
  gboolean dav=g_getenv("CWC_TEST_DAV_URL")!=NULL;
  f->origin=dav && reverse ? remote(f->registry) : cwc_calendar_create_local(f->registry,"Transfer source",NULL,&e); g_assert_no_error(e);
  f->target=dav && !reverse ? remote(f->registry) : cwc_calendar_create_local(f->registry,"Transfer target",NULL,&e); g_assert_no_error(e);
  f->from=cwc_calendar_connect(f->origin,NULL,&e); g_assert_no_error(e); f->to=cwc_calendar_connect(f->target,NULL,&e); g_assert_no_error(e);
  f->uid=g_uuid_string_random(); g_autoptr(GPtrArray) resources=cwc_ical_import_parse(import_fixture,strlen(import_fixture),&e); g_assert_no_error(e); cwc_ical_resource_set_uid(resources->pdata[0],f->uid);
  g_autoptr(CwcPending) seed=cwc_import_pending(e_source_get_uid(f->origin),resources->pdata[0],&e); g_assert_no_error(e); g_assert_true(cwc_import_apply(f->from,seed,NULL,&e)); g_assert_no_error(e);
}
static CwcPending *prepare(Fixture *f,gboolean move) { g_autoptr(GError) e=NULL; CwcPending *p=cwc_transfer_prepare(f->from,e_source_get_uid(f->target),f->uid,move,NULL,&e); g_assert_no_error(e); g_assert_nonnull(p); g_assert_true(cwc_outbox_store(NULL,p,&e)); g_assert_no_error(e); return p; }
static void check(ECalClient *client,const gchar *uid,guint count) { g_autoptr(GError) e=NULL; g_autoptr(CwcFamily) family=cwc_calendar_family_read(client,uid,NULL,&e); g_assert_no_error(e); g_assert_cmpuint(family->family->len,==,count); }
static void batch(Fixture *f,guint completed,guint failed) { g_autoptr(GError) e=NULL; CwcReplayResult *result=cwc_replay_batch(f->registry,NULL,NULL,&e); g_assert_no_error(e); g_assert_cmpuint(result->completed,==,completed); g_assert_cmpuint(result->failed,==,failed); g_free(result); }
static void discard(CwcPending *p) { g_autoptr(GError) e=NULL; g_autoptr(CwcPending) current=cwc_outbox_read(NULL,p->id,&e); g_assert_no_error(e); g_assert_true(cwc_outbox_remove(NULL,current->id,current->generation,&e)); g_assert_no_error(e); }
static void copy(void) { Fixture f={0}; setup(&f,FALSE); g_autoptr(CwcPending) p=prepare(&f,FALSE); g_assert_null(p->move_calendar); g_assert_true(p->copy); g_assert_cmpstr(i_cal_component_get_uid(p->draft),!=,f.uid); batch(&f,1,0); check(f.from,f.uid,2); check(f.to,i_cal_component_get_uid(p->draft),2); clear(&f); }
static void move(void) { for(guint reverse=0;reverse<2;reverse++) { Fixture f={0}; setup(&f,reverse); g_autoptr(CwcPending) p=prepare(&f,TRUE); batch(&f,1,0); check(f.from,f.uid,0); check(f.to,f.uid,2); clear(&f); } }
static void resume(void) {
  Fixture f={0}; setup(&f,FALSE); g_autoptr(CwcPending) p=prepare(&f,TRUE); g_autoptr(GError) e=NULL;
  g_assert_true(cwc_import_apply(f.to,p,NULL,&e)); g_assert_no_error(e); p->move_stage=1; g_assert_true(cwc_outbox_store(NULL,p,&e)); g_assert_no_error(e);
  g_autofree gchar *record_name=g_strconcat(p->id,".ini",NULL),*record_path=g_build_filename(g_get_user_data_dir(),"clock-with-caldav","outbox",record_name,NULL);
  g_autoptr(GKeyFile) record=g_key_file_new(); g_assert_true(g_key_file_load_from_file(record,record_path,G_KEY_FILE_NONE,&e)); g_assert_no_error(e); g_assert_cmpint(g_key_file_get_integer(record,"Operation","format",NULL),==,3);
  g_key_file_set_integer(record,"Operation","format",2); g_assert_true(g_key_file_save_to_file(record,record_path,&e)); g_assert_no_error(e);
  g_autoptr(CwcPending) damaged=cwc_outbox_read(NULL,p->id,&e); g_assert_null(damaged); g_assert_error(e,G_IO_ERROR,G_IO_ERROR_INVALID_DATA); g_clear_error(&e);
  g_key_file_set_integer(record,"Operation","format",3); g_assert_true(g_key_file_save_to_file(record,record_path,&e)); g_assert_no_error(e);
  g_autoptr(CwcPending) read=cwc_outbox_read(NULL,p->id,&e); g_assert_no_error(e); g_assert_cmpstr(read->move_revision,==,p->move_revision); g_assert_cmpuint(read->move_stage,==,1);
  g_autoptr(GSubprocess) process=g_subprocess_new(G_SUBPROCESS_FLAGS_NONE,&e,program,"--resume",p->id,NULL); g_assert_no_error(e); g_assert_true(g_subprocess_wait_check(process,NULL,&e)); g_assert_no_error(e); check(f.from,f.uid,0); check(f.to,f.uid,2);
  /* Recover after deletion reached the source but before acknowledgement. */
  g_assert_true(cwc_transfer_confirm(f.registry,f.to,read,NULL,&e)); g_assert_no_error(e); clear(&f);
}
static void source_changed(void) {
  Fixture f={0}; setup(&f,FALSE); g_autoptr(CwcPending) p=prepare(&f,TRUE); g_autoptr(GError) e=NULL;
  g_assert_true(cwc_import_apply(f.to,p,NULL,&e)); g_assert_no_error(e); p->move_stage=1; g_assert_true(cwc_outbox_store(NULL,p,&e)); g_assert_no_error(e);
  g_autoptr(CwcFamily) source=cwc_calendar_family_read(f.from,f.uid,NULL,&e); g_assert_no_error(e); g_autoptr(ICalComponent) identity=cwc_ical_resource_identity(source->calendar); i_cal_component_set_summary(identity,"Changed source");
  g_assert_true(cwc_calendar_family_write(f.from,f.uid,source->calendar,source->revision,NULL,&e)); g_assert_no_error(e); batch(&f,0,1); check(f.from,f.uid,2); check(f.to,f.uid,2); discard(p); clear(&f);
}
static void target_conflict(void) {
  for(guint stage=0;stage<2;stage++) {
    Fixture f={0}; setup(&f,FALSE); g_autoptr(CwcPending) p=prepare(&f,TRUE); g_autoptr(GError) e=NULL;
    if(stage) { g_assert_true(cwc_import_apply(f.to,p,NULL,&e)); g_assert_no_error(e); p->move_stage=1; g_assert_true(cwc_outbox_store(NULL,p,&e)); g_assert_no_error(e); g_autoptr(CwcFamily) target=cwc_calendar_family_read(f.to,f.uid,NULL,&e); g_assert_no_error(e); g_autoptr(ICalComponent) identity=cwc_ical_resource_identity(target->calendar); i_cal_component_set_summary(identity,"Changed target"); g_assert_true(cwc_calendar_family_write(f.to,f.uid,target->calendar,target->revision,NULL,&e)); g_assert_no_error(e); }
    else { g_autoptr(CwcPending) unrelated=cwc_import_pending(p->calendar_uid,p->resource,&e); g_assert_no_error(e); g_assert_true(cwc_import_apply(f.to,unrelated,NULL,&e)); g_assert_no_error(e); }
    batch(&f,0,1); check(f.from,f.uid,2); check(f.to,f.uid,2); discard(p); clear(&f);
  }
}
static void missing_source(void) {
  for(guint stage=0;stage<3;stage++) {
    Fixture f={0}; setup(&f,FALSE); g_autoptr(CwcPending) p=prepare(&f,TRUE); g_autoptr(GError) e=NULL;
    if(stage) { g_assert_true(cwc_import_apply(f.to,p,NULL,&e)); g_assert_no_error(e); p->move_stage=1; g_assert_true(cwc_outbox_store(NULL,p,&e)); g_assert_no_error(e); }
    g_assert_true(cwc_calendar_remove_revision(f.from,p->draft,E_CAL_OBJ_MOD_ALL,p->move_revision,NULL,&e)); g_assert_no_error(e);
    if(stage==2) { g_autoptr(CwcFamily) target=cwc_calendar_family_read(f.to,f.uid,NULL,&e); g_assert_no_error(e); g_assert_true(cwc_calendar_remove_revision(f.to,p->draft,E_CAL_OBJ_MOD_ALL,target->revision,NULL,&e)); g_assert_no_error(e); }
    batch(&f,stage?1:0,stage?0:1); check(f.to,f.uid,stage?2:0); if(!stage) discard(p); clear(&f);
  }
}
static void ordinary(void) {
  Fixture f={0}; setup(&f,FALSE); g_autoptr(GError) e=NULL;
  g_autoptr(GPtrArray) resources=cwc_ical_import_parse(import_fixture,strlen(import_fixture),&e); g_assert_no_error(e); g_free(f.uid); f.uid=g_uuid_string_random(); cwc_ical_resource_set_uid(resources->pdata[1],f.uid);
  g_autoptr(CwcPending) seed=cwc_import_pending(e_source_get_uid(f.origin),resources->pdata[1],&e); g_assert_no_error(e); g_assert_true(cwc_import_apply(f.from,seed,NULL,&e)); g_assert_no_error(e);
  g_autoptr(CwcPending) copy=cwc_transfer_prepare(f.from,e_source_get_uid(f.origin),f.uid,FALSE,NULL,&e); g_assert_no_error(e); g_assert_true(cwc_outbox_store(NULL,copy,&e)); g_assert_no_error(e); batch(&f,1,0); check(f.from,f.uid,1); check(f.from,i_cal_component_get_uid(copy->draft),1);
  g_autoptr(CwcPending) move=prepare(&f,TRUE); batch(&f,1,0); check(f.from,f.uid,0); check(f.to,f.uid,1);
  g_autoptr(CwcFamily) target=cwc_calendar_family_read(f.to,f.uid,NULL,&e); g_assert_no_error(e); g_autoptr(ICalTime) start=i_cal_component_get_dtstart(target->family->pdata[0]),end=i_cal_component_get_dtend(target->family->pdata[0]); g_assert_true(i_cal_time_is_date(start)); g_assert_true(i_cal_time_is_date(end)); g_assert_cmpint(i_cal_time_get_day(start),==,4); g_assert_cmpint(i_cal_time_get_day(end),==,6); clear(&f);
}
static void readonly_source(void) {
  if(!g_getenv("CWC_TEST_DAV_URL")) { g_test_skip("Requires CalDAV permissions"); return; }
  Fixture f={0}; setup(&f,TRUE); g_autoptr(GError) e=NULL;
  g_autoptr(ESource) readonly=cwc_calendar_create_dav(f.registry,"Readonly source",g_getenv("CWC_TEST_DAV_URL"),"readonly","calendar-test-password",NULL,&e); g_assert_no_error(e);
  g_autoptr(ECalClient) client=cwc_calendar_connect(readonly,NULL,&e); g_assert_no_error(e);
  g_autoptr(CwcPending) copy=cwc_transfer_prepare(client,e_source_get_uid(f.target),f.uid,FALSE,NULL,&e); g_assert_no_error(e); g_assert_true(cwc_outbox_store(NULL,copy,&e)); g_assert_no_error(e); batch(&f,1,0); check(f.from,f.uid,2); check(f.to,i_cal_component_get_uid(copy->draft),2);
  g_autoptr(CwcPending) pending=cwc_transfer_prepare(client,e_source_get_uid(f.target),f.uid,TRUE,NULL,&e); g_assert_no_error(e); g_assert_true(cwc_outbox_store(NULL,pending,&e)); g_assert_no_error(e);
  batch(&f,0,1); g_autoptr(CwcPending) saved=cwc_outbox_read(NULL,pending->id,&e); g_assert_no_error(e); g_assert_cmpuint(saved->move_stage,==,1); g_assert_true(saved->blocked); check(f.from,f.uid,2); check(f.to,f.uid,2); discard(pending); clear(&f);
}
int main(int argc,char **argv) {
  program=argv[0];
  if(argc==3 && !g_strcmp0(argv[1],"--resume")) { g_autoptr(GError) e=NULL; g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&e); g_assert_no_error(e); CwcReplayResult *result=cwc_replay_batch(registry,NULL,NULL,&e); g_assert_no_error(e); g_assert_cmpuint(result->completed,==,1); g_free(result); return 0; }
  g_test_init(&argc,&argv,NULL); g_test_add_func("/transfer/copy",copy); g_test_add_func("/transfer/move",move); g_test_add_func("/transfer/independent-resume",resume); g_test_add_func("/transfer/source-changed",source_changed); g_test_add_func("/transfer/target-conflict",target_conflict); g_test_add_func("/transfer/missing-source",missing_source); g_test_add_func("/transfer/readonly-source",readonly_source); g_test_add_func("/transfer/ordinary",ordinary); return g_test_run();
}
