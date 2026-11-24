/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "backends/records.h"
#include "backends/source-settings.h"
#include "sync-fixture.h"
#include "service/collection-monitor.h"
#include <libxml/uri.h>
#include <string.h>
#include <signal.h>
#include <sys/wait.h>
#include <sys/file.h>
#include <fcntl.h>
#include <errno.h>
#include <unistd.h>
static gchar *program;
static const ICalComponentKind kinds[]={I_CAL_VEVENT_COMPONENT,I_CAL_VTODO_COMPONENT,I_CAL_VJOURNAL_COMPONENT};
static const gchar *uids[]={"mixed-event","mixed-task","mixed-journal"};
static const gchar *names[]={"VEVENT","VTODO","VJOURNAL"};
static ECalClient *connect_kind(ESource *source,ICalComponentKind kind) {
  g_autoptr(GError) error=NULL;ECalClient *client=kind==I_CAL_VEVENT_COMPONENT ? cwc_calendar_connect(source,NULL,&error):cwc_records_connect(source,kind,NULL,&error);g_assert_no_error(error);g_assert_nonnull(client);return client;
}
static gchar *resource(guint index,const gchar *uid,const gchar *title,gboolean exception,gboolean undated) {
  g_autoptr(ICalComponent) root=i_cal_component_new_vcalendar();g_autoptr(ICalProperty) version=i_cal_property_new_version("2.0"),prodid=i_cal_property_new_prodid("-//CWC//Mixed Sync Test//EN");i_cal_component_add_property(root,version);i_cal_component_add_property(root,prodid);
  if(index<2 && !undated) {
    const gchar *zones[]={"America/New_York","Europe/Paris"};
    for(guint i=0;i<G_N_ELEMENTS(zones);i++) {ICalTimezone *zone=i_cal_timezone_get_builtin_timezone(zones[i]);g_assert_nonnull(zone);g_autoptr(ICalComponent) original=i_cal_timezone_get_component(zone),copy=cwc_component_clone(original);g_autoptr(ICalProperty) id=i_cal_component_get_first_property(copy,I_CAL_TZID_PROPERTY);i_cal_property_set_tzid(id,zones[i]);i_cal_component_add_component(root,copy);}
  }
  g_autofree gchar *primary=g_strdup_printf("BEGIN:%s\r\nUID:%s\r\nDTSTAMP:20260101T000000Z\r\n%sSUMMARY:%s\r\nX-CWC-MIXED:retained\r\nEND:%s\r\n",names[index],uid,undated ? "":index==2 ? "DTSTART;VALUE=DATE:20260307\r\nRRULE:FREQ=DAILY;COUNT=3\r\n":index==0 ? "DTSTART;TZID=America/New_York:20260307T090000\r\nDTEND;TZID=America/New_York:20260307T100000\r\nRRULE:FREQ=DAILY;COUNT=3\r\n":"DTSTART;TZID=America/New_York:20260307T090000\r\nDUE;TZID=America/New_York:20260307T100000\r\nRRULE:FREQ=DAILY;COUNT=3\r\n",title,names[index]);
  g_autoptr(ICalComponent) master=i_cal_component_new_from_string(primary);g_assert_nonnull(master);i_cal_component_add_component(root,master);
  if(exception && !undated) {
    g_autofree gchar *text=g_strdup_printf("BEGIN:%s\r\nUID:%s\r\nDTSTAMP:20260101T000000Z\r\n%sSUMMARY:%s exception\r\nEND:%s\r\n",names[index],uid,index==2 ? "RECURRENCE-ID;VALUE=DATE:20260308\r\nDTSTART;VALUE=DATE:20260309\r\n":index==0 ? "RECURRENCE-ID;TZID=America/New_York:20260308T090000\r\nDTSTART;TZID=Europe/Paris:20260308T160000\r\nDTEND;TZID=Europe/Paris:20260308T170000\r\n":"RECURRENCE-ID;TZID=America/New_York:20260308T090000\r\nDTSTART;TZID=Europe/Paris:20260308T160000\r\nDUE;TZID=Europe/Paris:20260308T170000\r\n",title,names[index]);g_autoptr(ICalComponent) detached=i_cal_component_new_from_string(text);g_assert_nonnull(detached);i_cal_component_add_component(root,detached);
  }
  return cwc_component_serialize(root);
}
static gint64 property_utc(ECalClient *client,ICalComponent *c,ICalPropertyKind kind) {
  g_autoptr(ICalProperty) prop=i_cal_component_get_first_property(c,kind);g_assert_nonnull(prop);
  g_autoptr(ICalTime) time=kind==I_CAL_DTSTART_PROPERTY ? i_cal_property_get_dtstart(prop):kind==I_CAL_RECURRENCEID_PROPERTY ? i_cal_property_get_recurrenceid(prop):kind==I_CAL_DUE_PROPERTY ? i_cal_property_get_due(prop):i_cal_property_get_dtend(prop);
  g_autoptr(ICalParameter) parameter=i_cal_property_get_first_parameter(prop,I_CAL_TZID_PARAMETER);ICalTimezone *zone=i_cal_timezone_get_utc_timezone();
  if(parameter) {g_autoptr(GError) error=NULL;g_assert_true(e_cal_client_get_timezone_sync(client,i_cal_parameter_get_tzid(parameter),&zone,NULL,&error));g_assert_no_error(error);g_assert_nonnull(zone);}
  return i_cal_time_as_timet_with_zone(time,zone);
}
static gint64 utc(gint day,gint hour) {g_autoptr(GDateTime) date=g_date_time_new_utc(2026,3,day,hour,0,0);return g_date_time_to_unix(date);}
static void check_instances(ECalClient *client) {
  g_autoptr(GError) error=NULL;g_autoptr(GPtrArray) events=cwc_calendar_query(client,utc(7,0),utc(10,0),NULL,&error);g_assert_no_error(error);g_assert_nonnull(events);g_assert_cmpuint(events->len,==,3);gboolean first=FALSE,moved=FALSE,last=FALSE;
  for(guint i=0;i<events->len;i++) {CwcEvent *event=events->pdata[i];if(event->start==utc(7,14)) first=TRUE;else if(event->start==utc(8,15)) moved=TRUE;else if(event->start==utc(9,13)) last=TRUE;else g_error("Unexpected mixed-collection recurrence start");g_assert_cmpint(event->end-event->start,==,3600);}
  g_assert_true(first);g_assert_true(moved);g_assert_true(last);
}
static void check_cache(ECalClient *client,guint index,const gchar *uid,const gchar *title,guint expected,gboolean undated) {
  g_autoptr(GError) error=NULL;GSList *list=NULL;g_assert_true(e_cal_client_get_object_list_sync(client,"#t",&list,NULL,&error));g_assert_no_error(error);g_assert_cmpuint(g_slist_length(list),==,expected);gboolean master=FALSE;
  for(GSList *it=list;it;it=it->next) {ICalComponent *c=it->data;g_assert_cmpint(i_cal_component_isa(c),==,kinds[index]);const gchar *actual=i_cal_component_get_uid(c);g_assert_true(!g_strcmp0(actual,uid) || (undated && !g_strcmp0(actual,"mixed-undated")));g_autofree gchar *rid=cwc_component_rid(c);
    if(!g_strcmp0(actual,"mixed-undated")) {g_autoptr(ICalTime) start=i_cal_component_get_dtstart(c);g_assert_true(!start || i_cal_time_is_null_time(start));}
    else if(index<2) {g_assert_cmpint(property_utc(client,c,I_CAL_DTSTART_PROPERTY),==,rid ? utc(8,15):utc(7,14));g_assert_cmpint(property_utc(client,c,index ? I_CAL_DUE_PROPERTY:I_CAL_DTEND_PROPERTY),==,rid ? utc(8,16):utc(7,15));if(rid) g_assert_cmpint(property_utc(client,c,I_CAL_RECURRENCEID_PROPERTY),==,utc(8,13));}
    else {g_autoptr(ICalTime) start=i_cal_component_get_dtstart(c);g_assert_true(i_cal_time_is_date(start));g_autofree gchar *day=i_cal_time_as_ical_string(start);g_assert_cmpstr(day,==,rid ? "20260309":"20260307");}
if(!g_strcmp0(actual,uid) && !rid) {g_assert_cmpstr(i_cal_component_get_summary(c),==,title);master=TRUE;}}
  g_assert_true(!expected || master);g_slist_free_full(list,g_object_unref);
}
static gchar *new_collection(ESourceRegistry *registry,ESource *base,const gchar *name,guint32 flags) {
  g_autoptr(GError) error=NULL;g_autoptr(CwcDavCatalog) catalog=cwc_dav_catalog_load(registry,base,NULL,&error);g_assert_no_error(error);g_assert_nonnull(catalog);g_assert_cmpuint(catalog->homes->len,>,0);gchar *url=cwc_dav_collection_create(registry,base,catalog->homes->pdata[0],name,"","#3584e4",flags,NULL,&error);g_assert_no_error(error);g_assert_nonnull(url);return url;
}
static ESource *source_for(ESourceRegistry *registry,const gchar *url,guint index) {
  g_autoptr(GError) error=NULL;const gchar *user=g_getenv("CWC_TEST_DAV_USER"),*password=g_getenv("CWC_TEST_DAV_PASSWORD");ESource *source=index ? cwc_records_create_dav(registry,names[index],url,user,password,kinds[index],NULL,&error):cwc_calendar_create_dav(registry,names[index],url,user,password,NULL,&error);g_assert_no_error(error);g_assert_nonnull(source);return source;
}
static void inspect_state(ESourceRegistry *registry,ESource *source,guint resources) {
  g_autoptr(GError) error=NULL;g_autoptr(CwcDavSyncContext) c=cwc_dav_sync_context_new(registry,source,&error);g_assert_no_error(error);g_autoptr(CwcDavSyncState) state=cwc_dav_sync_state_open(c->source,c->binding,c->collection,NULL,&error);g_assert_no_error(error);g_assert_nonnull(state);const CwcDavDelta *d=cwc_dav_sync_state_snapshot(state);g_assert_nonnull(d->token);g_assert_cmpuint(g_hash_table_size(d->changes),==,resources);g_assert_cmpuint((d->identities ? g_hash_table_size(d->identities):0),==,resources);
}
static void sync_all(ESourceRegistry *registry,GPtrArray *sources,guint resources,guint downloaded) {
  for(guint i=0;i<sources->len;i++) {g_autofree CwcDavSyncResult *result=source_sync(registry,sources->pdata[i]);g_assert_false(result->fallback);g_assert_cmpuint(result->resources,==,resources);g_assert_cmpuint(result->downloaded,==,downloaded);inspect_state(registry,sources->pdata[i],resources);}
}
static void automatic_off(ESourceRegistry *registry,ESource *source) {
  g_autoptr(ESource) registered=e_source_registry_ref_source(registry,e_source_get_uid(source));g_assert_nonnull(registered);ESourceRefresh *refresh=e_source_get_extension(registered,E_SOURCE_EXTENSION_REFRESH);e_source_refresh_set_enabled(refresh,FALSE);g_autoptr(GError) error=NULL;g_assert_true(e_source_write_sync(registered,NULL,&error));g_assert_no_error(error);
  gint64 deadline=g_get_monotonic_time()+5*G_USEC_PER_SEC,stable=0;
  while(g_get_monotonic_time()<deadline) {pump();g_autoptr(ESource) current=e_source_registry_ref_source(registry,e_source_get_uid(source));if(current && !e_source_refresh_get_enabled(e_source_get_extension(current,E_SOURCE_EXTENSION_REFRESH))) {if(!stable) stable=g_get_monotonic_time();if(g_get_monotonic_time()-stable>=100000) return;}else stable=0;g_usleep(1000);}
  g_error("Automatic refresh setting did not settle");
}
static void monitor_updated(CwcCollectionMonitor *monitor G_GNUC_UNUSED,const gchar *uid,gboolean changed G_GNUC_UNUSED,GHashTable *seen) {g_hash_table_add(seen,g_strdup(uid));}
static void mixed(void) {
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) base=source_for(registry,g_getenv("CWC_TEST_DAV_URL"),0);
  g_autofree gchar *url=new_collection(registry,base,"Mixed sync",E_WEBDAV_RESOURCE_SUPPORTS_EVENTS|E_WEBDAV_RESOURCE_SUPPORTS_TASKS|E_WEBDAV_RESOURCE_SUPPORTS_MEMOS);g_autoptr(GPtrArray) sources=g_ptr_array_new_with_free_func(g_object_unref),clients=g_ptr_array_new_with_free_func(g_object_unref),etags=g_ptr_array_new_with_free_func(g_free),urls=g_ptr_array_new_with_free_func(g_free);
  for(guint i=0;i<3;i++) {g_autofree gchar *href=g_strdup_printf("%sitem-%u.ics",url,i),*wire=resource(i,uids[i],"Initial mixed",TRUE,FALSE);g_ptr_array_add(etags,http("PUT",href,wire,NULL,201));g_ptr_array_add(urls,g_strdup(href));g_ptr_array_add(sources,source_for(registry,url,i));g_ptr_array_add(clients,connect_kind(sources->pdata[i],kinds[i]));}
  sync_all(registry,sources,3,3);for(guint i=0;i<3;i++) check_cache(clients->pdata[i],i,uids[i],"Initial mixed",2,FALSE);sync_all(registry,sources,3,0);check_instances(clients->pdata[0]);
  g_autofree gchar *updated=resource(1,uids[1],"Task changed",FALSE,FALSE),*tag=http("PUT",urls->pdata[1],updated,etags->pdata[1],204);g_free(etags->pdata[1]);etags->pdata[1]=g_strdup(tag);sync_all(registry,sources,3,1);check_cache(clients->pdata[0],0,uids[0],"Initial mixed",2,FALSE);check_cache(clients->pdata[1],1,uids[1],"Task changed",1,FALSE);check_cache(clients->pdata[2],2,uids[2],"Initial mixed",2,FALSE);
  g_autofree gchar *deleted=http("DELETE",urls->pdata[2],NULL,etags->pdata[2],204);sync_all(registry,sources,2,0);check_cache(clients->pdata[2],2,uids[2],"",0,FALSE);
  g_autofree gchar *replacement=resource(2,"mixed-journal-replacement","Journal recreated",TRUE,FALSE),*replacement_tag=http("PUT",urls->pdata[2],replacement,NULL,201);g_assert_nonnull(replacement_tag);sync_all(registry,sources,3,1);check_cache(clients->pdata[2],2,"mixed-journal-replacement","Journal recreated",2,FALSE);
  g_autofree gchar *undated_url=g_strconcat(url,"undated.ics",NULL),*undated=resource(1,"mixed-undated","Undated task",FALSE,TRUE),*undated_tag=http("PUT",undated_url,undated,NULL,201);g_assert_nonnull(undated_tag);sync_all(registry,sources,4,1);check_cache(clients->pdata[1],1,uids[1],"Task changed",2,TRUE);
  automatic_off(registry,base);for(guint i=0;i<sources->len;i++) automatic_off(registry,sources->pdata[i]);
  g_autofree gchar *concurrent=resource(1,uids[1],"Concurrent task",FALSE,FALSE),*concurrent_tag=http("PUT",urls->pdata[1],concurrent,etags->pdata[1],204);g_assert_nonnull(concurrent_tag);
  g_autoptr(GHashTable) seen=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);g_autoptr(CwcCollectionMonitor) monitor=cwc_collection_monitor_new(registry);g_signal_connect(monitor,"updated",G_CALLBACK(monitor_updated),seen);cwc_collection_monitor_refresh(monitor);gint64 deadline=g_get_monotonic_time()+20*G_USEC_PER_SEC;
  while(g_hash_table_size(seen)<4 && g_get_monotonic_time()<deadline) {pump();g_usleep(1000);}g_assert_cmpuint(g_hash_table_size(seen),==,4);
  for(guint i=0;i<4;i++) {ESource *source=i ? sources->pdata[i-1]:base;g_assert_true(g_hash_table_contains(seen,e_source_get_uid(source)));g_autoptr(GError) failure=cwc_collection_monitor_dup_error(monitor,e_source_get_uid(source));g_assert_no_error(failure);g_assert_cmpint(cwc_collection_monitor_updated(monitor,e_source_get_uid(source)),>,0);inspect_state(registry,source,i ? 4:0);}
  check_cache(clients->pdata[1],1,uids[1],"Concurrent task",2,TRUE);cwc_collection_monitor_stop(monitor);g_clear_object(&monitor);
  control("stop");
  for(guint i=0;i<3;i++) {
    const gchar *title=i==1 ? "Concurrent task":i==2 ? "Journal recreated":"Initial mixed";g_autofree gchar *index=g_strdup_printf("%u",i);gchar *args[]={program,"--read-cache",(gchar *)e_source_get_uid(sources->pdata[i]),index,(gchar *)(i==2 ? "mixed-journal-replacement":uids[i]),(gchar *)title,NULL};gint status;
    g_assert_true(g_spawn_sync(NULL,args,NULL,0,NULL,NULL,NULL,NULL,&status,&error));g_assert_no_error(error);g_assert_true(g_spawn_check_wait_status(status,&error));g_assert_no_error(error);
  }
  control("start");sync_all(registry,sources,4,0);
  g_test_message("VEVENT/VTODO/VJOURNAL in one collection, DST exceptions, deletion/recreation, undated task four-source background refresh and independent offline caches verified");
}
static void change_url(ESourceRegistry *registry,ESource *source,const gchar *url) {
  g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,source);g_free(settings->url);settings->url=g_strdup(url);settings->timeout=5;settings->refresh_enabled=FALSE;g_autoptr(GError) error=NULL;
  g_assert_true(cwc_source_settings_save(registry,source,settings,NULL,&error));g_assert_no_error(error);
  gint64 deadline=g_get_monotonic_time()+5*G_USEC_PER_SEC,stable=0;
  while(g_get_monotonic_time()<deadline) {pump();g_autoptr(ESource) current=e_source_registry_ref_source(registry,e_source_get_uid(source));g_autoptr(CwcSourceSettings) actual=cwc_source_settings_read(registry,current);if(!g_strcmp0(actual->url,url)) {if(!stable) stable=g_get_monotonic_time();if(g_get_monotonic_time()-stable>=100000) return;}else stable=0;g_usleep(1000);}
  g_error("Connection settings did not settle at the requested URL");
}
static void binding_collision(void) {
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) base=source_for(registry,g_getenv("CWC_TEST_DAV_URL"),0);
  g_autofree gchar *a=new_collection(registry,base,"Binding A",E_WEBDAV_RESOURCE_SUPPORTS_EVENTS),*b=new_collection(registry,base,"Binding B",E_WEBDAV_RESOURCE_SUPPORTS_EVENTS),*a_url=g_strconcat(a,"same.ics",NULL),*b_url=g_strconcat(b,"same.ics",NULL),*wire_a=resource(0,"same-uid","Collection A",FALSE,FALSE),*wire_b=resource(0,"same-uid","Collection B",FALSE,FALSE);
  g_autofree gchar *tag_a=http("PUT",a_url,wire_a,NULL,201),*tag_b=http("PUT",b_url,wire_b,NULL,201);g_assert_nonnull(tag_a);g_assert_nonnull(tag_b);g_assert_cmpstr(tag_a,==,"\"same-resource-version\"");g_assert_cmpstr(tag_a,==,tag_b);
  g_autoptr(ESource) created=source_for(registry,a,0);g_autoptr(ESource) source=e_source_registry_ref_source(registry,e_source_get_uid(created));g_assert_nonnull(source);change_url(registry,source,a);g_autofree CwcDavSyncResult *initial=source_sync(registry,source);g_assert_cmpuint(initial->resources,==,1);
  g_autoptr(ECalClient) client=connect_kind(source,I_CAL_VEVENT_COMPONENT);check_cache(client,0,"same-uid","Collection A",1,FALSE);g_autoptr(CwcDavSyncContext) old=cwc_dav_sync_context_new(registry,source,&error);g_assert_no_error(error);
  g_assert_true(g_file_set_contents(g_getenv("CWC_TEST_SYNC_BLOCK"),b,-1,&error));g_assert_no_error(error);g_assert_true(g_file_set_contents(g_getenv("CWC_TEST_SYNC_MODE"),"block-events",-1,&error));g_assert_no_error(error);change_url(registry,source,b);
  g_autoptr(CwcDavSyncContext) current=cwc_dav_sync_context_new(registry,source,&error);g_assert_no_error(error);g_assert_cmpstr(current->binding,!=,old->binding);
  SyncWork w={.registry=registry,.source=source};GThread *thread=g_thread_new("binding-check",source_worker,&w);while(!g_atomic_int_get(&w.done)) {pump();g_usleep(1000);}g_thread_join(thread);
  GSList *objects=NULL;g_assert_true(e_cal_client_get_object_list_sync(client,"#t",&objects,NULL,&error));g_assert_no_error(error);g_test_message("Blocked new-collection query: result=%s, cached title=%s, error=%s",w.result ? "success":"failure",objects ? i_cal_component_get_summary(objects->data):"empty",w.error ? w.error->message:"none");g_slist_free_full(objects,g_object_unref);g_assert_true(g_file_test(g_getenv("CWC_TEST_SYNC_BLOCK_HIT"),G_FILE_TEST_EXISTS));
  g_assert_null(w.result);g_assert_nonnull(w.error);g_clear_error(&w.error);
  g_autoptr(CwcDavSyncState) state=cwc_dav_sync_state_open(current->source,current->binding,current->collection,NULL,&error);g_assert_no_error(error);g_assert_null(cwc_dav_sync_state_snapshot(state)->token);g_clear_pointer(&state,cwc_dav_sync_state_free);
  g_assert_true(g_file_set_contents(g_getenv("CWC_TEST_SYNC_MODE"),"normal",-1,&error));g_assert_no_error(error);g_autofree CwcDavSyncResult *next=source_sync(registry,source);g_assert_cmpuint(next->resources,==,1);check_cache(client,0,"same-uid","Collection B",1,FALSE);inspect_state(registry,source,1);
}
static void crash_recovery(void) {
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) created=source_for(registry,g_getenv("CWC_TEST_DAV_URL"),0);g_autoptr(ESource) source=e_source_registry_ref_source(registry,e_source_get_uid(created));change_url(registry,source,g_getenv("CWC_TEST_DAV_URL"));
  g_autofree gchar *url=g_strconcat(g_getenv("CWC_TEST_DAV_URL"),"crash.ics",NULL),*wire=resource(0,"crash-uid","Before kill",FALSE,FALSE),*tag=http("PUT",url,wire,NULL,201);g_assert_nonnull(tag);
  g_autofree CwcDavSyncResult *initial=source_sync(registry,source);g_assert_cmpuint(initial->resources,==,1);g_autoptr(ECalClient) client=connect_kind(source,I_CAL_VEVENT_COMPONENT);
  const gchar *modes[]={"hold","hold-multiget","hold-cache"};
  for(guint i=0;i<G_N_ELEMENTS(modes);i++) {
    g_autoptr(CwcDavSyncContext) context=cwc_dav_sync_context_new(registry,source,&error);g_assert_no_error(error);g_autoptr(CwcDavSyncState) state=cwc_dav_sync_state_open(context->source,context->binding,context->collection,NULL,&error);g_assert_no_error(error);
    const CwcDavDelta *snapshot=cwc_dav_sync_state_snapshot(state);g_autofree gchar *token=g_strdup(snapshot->token);g_autofree gchar *old_tag=g_strdup(g_hash_table_lookup(snapshot->changes,url));g_assert_nonnull(token);g_assert_nonnull(old_tag);g_clear_pointer(&state,cwc_dav_sync_state_free);
    g_autofree gchar *title=g_strdup_printf("After kill %u",i),*updated=resource(0,"crash-uid",title,FALSE,FALSE),*next_tag=http("PUT",url,updated,tag,204);g_free(tag);tag=g_strdup(next_tag);
    g_assert_true(g_file_set_contents(g_getenv("CWC_TEST_SYNC_MODE"),modes[i],-1,&error));g_assert_no_error(error);
    /* Read before the held request: EDS can serialize cache reads behind refresh. */
    if(!strcmp(modes[i],"hold-cache")) {g_autofree gchar *old_title=g_strdup_printf("After kill %u",i-1);check_cache(client,0,"crash-uid",old_title,1,FALSE);}
    gchar *args[]={program,"--sync-child",(gchar *)e_source_get_uid(source),NULL};GPid pid;g_assert_true(g_spawn_async(NULL,args,NULL,G_SPAWN_DO_NOT_REAP_CHILD,NULL,NULL,&pid,&error));g_assert_no_error(error);
    gint64 deadline=g_get_monotonic_time()+15*G_USEC_PER_SEC;while(!g_file_test(g_getenv("CWC_TEST_SYNC_HOLD"),G_FILE_TEST_EXISTS) && g_get_monotonic_time()<deadline) {pump();g_usleep(1000);}g_assert_true(g_file_test(g_getenv("CWC_TEST_SYNC_HOLD"),G_FILE_TEST_EXISTS));
    if(!strcmp(modes[i],"hold-cache")) {
      deadline=g_get_monotonic_time()+3*G_USEC_PER_SEC;while(!g_file_test(g_getenv("CWC_TEST_SYNC_IDENTIFIED"),G_FILE_TEST_EXISTS) && g_get_monotonic_time()<deadline) {pump();g_usleep(1000);}g_assert_true(g_file_test(g_getenv("CWC_TEST_SYNC_IDENTIFIED"),G_FILE_TEST_EXISTS));
    }
    g_autofree gchar *key=g_compute_checksum_for_string(G_CHECKSUM_SHA256,e_source_get_uid(source),-1),*lock_name=g_strconcat(key,".lock",NULL),*lock_path=g_build_filename(g_get_user_cache_dir(),"clock-with-caldav","dav-sync-v1",lock_name,NULL);gint fd=open(lock_path,O_RDWR|O_CLOEXEC);g_assert_cmpint(fd,>=,0);g_assert_cmpint(flock(fd,LOCK_EX|LOCK_NB),==,-1);g_assert_true(errno==EWOULDBLOCK || errno==EAGAIN);close(fd);gint live;g_assert_cmpint(waitpid(pid,&live,WNOHANG),==,0);
    g_assert_cmpint(kill(pid,SIGKILL),==,0);gint status;g_assert_cmpint(waitpid(pid,&status,0),==,pid);g_assert_true(WIFSIGNALED(status));g_assert_cmpint(WTERMSIG(status),==,SIGKILL);g_spawn_close_pid(pid);
    state=cwc_dav_sync_state_open(context->source,context->binding,context->collection,NULL,&error);g_assert_no_error(error);snapshot=cwc_dav_sync_state_snapshot(state);g_assert_cmpstr(snapshot->token,==,token);g_assert_cmpstr(g_hash_table_lookup(snapshot->changes,url),==,old_tag);g_clear_pointer(&state,cwc_dav_sync_state_free);
    g_assert_true(g_file_set_contents(g_getenv("CWC_TEST_SYNC_MODE"),"normal",-1,&error));g_assert_no_error(error);deadline=g_get_monotonic_time()+5*G_USEC_PER_SEC;while(g_file_test(g_getenv("CWC_TEST_SYNC_HOLD"),G_FILE_TEST_EXISTS) && g_get_monotonic_time()<deadline) {pump();g_usleep(1000);}g_assert_false(g_file_test(g_getenv("CWC_TEST_SYNC_HOLD"),G_FILE_TEST_EXISTS));
    g_autofree CwcDavSyncResult *recovered=source_sync(registry,source);g_assert_cmpuint(recovered->resources,==,1);g_assert_cmpuint(recovered->downloaded,==,1);check_cache(client,0,"crash-uid",title,1,FALSE);inspect_state(registry,source,1);
    g_test_message("SIGKILL during %s: lease released, committed token/inventory retained, changed resource recovered",modes[i]);
  }
}
static guint held_leases(GPtrArray *sources) {
  guint held=0;
  for(guint i=0;i<sources->len;i++) {
    g_autofree gchar *key=g_compute_checksum_for_string(G_CHECKSUM_SHA256,e_source_get_uid(sources->pdata[i]),-1),*name=g_strconcat(key,".lock",NULL),*path=g_build_filename(g_get_user_cache_dir(),"clock-with-caldav","dav-sync-v1",name,NULL);gint fd=open(path,O_RDWR|O_CLOEXEC);
    if(fd<0) {g_assert_cmpint(errno,==,ENOENT);continue;}
    if(flock(fd,LOCK_EX|LOCK_NB)) {g_assert_true(errno==EWOULDBLOCK || errno==EAGAIN);held++;}close(fd);
  }
  return held;
}
static void scale_queue(void) {
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  g_autofree gchar *url=g_strconcat(g_getenv("CWC_TEST_DAV_URL"),"scale.ics",NULL),*wire=resource(0,"scale-uid","Queue initial",FALSE,FALSE),*tag=http("PUT",url,wire,NULL,201);g_assert_nonnull(tag);
  g_autoptr(GPtrArray) sources=g_ptr_array_new_with_free_func(g_object_unref),clients=g_ptr_array_new_with_free_func(g_object_unref);
  for(guint i=0;i<20;i++) {ESource *source=source_for(registry,g_getenv("CWC_TEST_DAV_URL"),0);automatic_off(registry,source);g_ptr_array_add(sources,source);g_ptr_array_add(clients,connect_kind(source,I_CAL_VEVENT_COMPONENT));}
  g_assert_true(g_file_set_contents(g_getenv("CWC_TEST_SYNC_MODE"),"hold-wave",-1,&error));g_assert_no_error(error);
  g_autoptr(GHashTable) seen=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);g_autoptr(CwcCollectionMonitor) monitor=cwc_collection_monitor_new(registry);g_signal_connect(monitor,"updated",G_CALLBACK(monitor_updated),seen);cwc_collection_monitor_refresh(monitor);
  gint64 deadline=g_get_monotonic_time()+10*G_USEC_PER_SEC;guint count=0;
  while(g_get_monotonic_time()<deadline) {pump();count=held_leases(sources);g_assert_cmpuint(count,<=,4);if(count==4 && g_file_test(g_getenv("CWC_TEST_SYNC_HOLD"),G_FILE_TEST_EXISTS)) break;g_usleep(1000);}
  g_assert_cmpuint(count,==,4);g_assert_true(g_file_test(g_getenv("CWC_TEST_SYNC_HOLD"),G_FILE_TEST_EXISTS));g_assert_cmpuint(g_hash_table_size(seen),==,0);
  /* Held requests keep leases stable while the concurrency bound is checked. */
  deadline=g_get_monotonic_time()+500000;while(g_get_monotonic_time()<deadline) {pump();g_assert_cmpuint(held_leases(sources),==,4);g_usleep(1000);}
  g_assert_true(g_file_set_contents(g_getenv("CWC_TEST_SYNC_MODE"),"normal",-1,&error));g_assert_no_error(error);
  for(guint round=0;round<2;round++) {
    if(round) {g_hash_table_remove_all(seen);g_autofree gchar *changed=resource(0,"scale-uid","Queue changed",FALSE,FALSE),*changed_tag=http("PUT",url,changed,tag,204);g_assert_nonnull(changed_tag);g_free(tag);tag=g_strdup(changed_tag);cwc_collection_monitor_refresh(monitor);}
    deadline=g_get_monotonic_time()+60*G_USEC_PER_SEC;while(g_hash_table_size(seen)<20 && g_get_monotonic_time()<deadline) {pump();g_usleep(1000);}g_assert_cmpuint(g_hash_table_size(seen),==,20);
    for(guint i=0;i<sources->len;i++) {const gchar *uid=e_source_get_uid(sources->pdata[i]);g_assert_true(g_hash_table_contains(seen,uid));g_autoptr(GError) failure=cwc_collection_monitor_dup_error(monitor,uid);g_assert_no_error(failure);g_assert_cmpint(cwc_collection_monitor_updated(monitor,uid),>,0);inspect_state(registry,sources->pdata[i],1);check_cache(clients->pdata[i],0,"scale-uid",round ? "Queue changed":"Queue initial",1,FALSE);g_autoptr(CwcDavSyncContext) context=cwc_dav_sync_context_new(registry,sources->pdata[i],&error);g_assert_no_error(error);g_autoptr(CwcDavSyncState) state=cwc_dav_sync_state_open(context->source,context->binding,context->collection,NULL,&error);g_assert_no_error(error);g_assert_cmpstr(g_hash_table_lookup(cwc_dav_sync_state_snapshot(state)->changes,url),==,tag);}
  }
  g_assert_cmpuint(held_leases(sources),==,0);cwc_collection_monitor_stop(monitor);
  g_test_message("20 sources: four held leases, sixteen queued, all complete; external change reaches every source on second refresh");
}
static void large_collection(void) {
  const guint count=128;g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) base=source_for(registry,g_getenv("CWC_TEST_DAV_URL"),0);g_autofree gchar *url=new_collection(registry,base,"Large collection",E_WEBDAV_RESOURCE_SUPPORTS_EVENTS);
  for(guint i=0;i<count;i++) {g_autofree gchar *path=g_strdup_printf("%sitem-%03u.ics",url,i),*uid=g_strdup_printf("large-%03u",i),*title=g_strdup_printf("Large item %03u",i),*wire=resource(0,uid,title,FALSE,FALSE),*tag=http("PUT",path,wire,NULL,201);g_assert_nonnull(tag);}
  g_autoptr(ESource) source=source_for(registry,url,0);g_autoptr(ECalClient) client=connect_kind(source,I_CAL_VEVENT_COMPONENT);
  g_autofree CwcDavSyncResult *first=source_sync(registry,source);g_assert_false(first->fallback);g_assert_cmpuint(first->resources,==,count);g_assert_cmpuint(first->downloaded,==,count);inspect_state(registry,source,count);
  GSList *objects=NULL;g_assert_true(e_cal_client_get_object_list_sync(client,"#t",&objects,NULL,&error));g_assert_no_error(error);g_assert_cmpuint(g_slist_length(objects),==,count);g_autoptr(GHashTable) uids_seen=g_hash_table_new(g_str_hash,g_str_equal);
  for(GSList *it=objects;it;it=it->next) {ICalComponent *component=it->data;const gchar *uid=i_cal_component_get_uid(component);g_assert_nonnull(uid);g_assert_true(g_str_has_prefix(uid,"large-"));g_assert_false(g_hash_table_contains(uids_seen,uid));g_hash_table_add(uids_seen,(gpointer)uid);}
  g_assert_cmpuint(g_hash_table_size(uids_seen),==,count);g_slist_free_full(objects,g_object_unref);
  g_autofree CwcDavSyncResult *again=source_sync(registry,source);g_assert_false(again->fallback);g_assert_cmpuint(again->resources,==,count);g_assert_cmpuint(again->downloaded,==,0);
  g_test_message("128-resource collection synchronized, cached, uniquely enumerated and confirmed without repeat downloads");
}
static EWebDAVDiscoveredSource *catalog_item(CwcDavCatalog *catalog,const gchar *url) {
  EWebDAVDiscoveredSource *found=NULL;for(guint i=0;i<catalog->calendars->len;i++) {EWebDAVDiscoveredSource *item=catalog->calendars->pdata[i];if(!g_strcmp0(item->href,url)) {g_assert_null(found);found=item;}}return found;
}
static void collection_fields(CwcDavCatalog *catalog,const gchar *url,const gchar *name,const gchar *description,const gchar *color) {
  EWebDAVDiscoveredSource *item=catalog_item(catalog,url);g_assert_nonnull(item);g_assert_cmpstr(item->display_name,==,name);g_assert_cmpstr(item->description,==,description);g_assert_nonnull(item->color);g_assert_cmpint(g_ascii_strncasecmp(item->color,color,7),==,0);g_assert_true(strlen(item->color)==7 || (strlen(item->color)==9 && !g_ascii_strcasecmp(item->color+7,"ff")));
  guint32 required=E_WEBDAV_RESOURCE_SUPPORTS_EVENTS|E_WEBDAV_RESOURCE_SUPPORTS_TASKS;g_assert_cmpuint(item->supports & required,==,required);const CwcDavAccess *access=cwc_dav_catalog_access(catalog,url);g_assert_nonnull(access);g_assert_true(access->known);g_assert_true(access->write_properties);g_assert_true(access->delete_known);g_assert_true(access->remove);
}
static void provider_collections(void) {
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) base=source_for(registry,g_getenv("CWC_TEST_DAV_URL"),0);
  g_autoptr(CwcDavCatalog) before=cwc_dav_catalog_load(registry,base,NULL,&error);g_assert_no_error(error);g_assert_cmpuint(before->homes->len,>,0);g_assert_nonnull(catalog_item(before,g_getenv("CWC_TEST_DAV_URL")));
  g_autofree gchar *url=cwc_dav_collection_create(registry,base,before->homes->pdata[0],"工作 <&> ✓","Provider metadata\n中文","#3584e4",E_WEBDAV_RESOURCE_SUPPORTS_EVENTS|E_WEBDAV_RESOURCE_SUPPORTS_TASKS,NULL,&error);g_assert_no_error(error);g_assert_nonnull(url);
  g_autoptr(CwcDavCatalog) created=cwc_dav_catalog_load(registry,base,NULL,&error);g_assert_no_error(error);g_assert_cmpuint(created->calendars->len,==,before->calendars->len+1);collection_fields(created,url,"工作 <&> ✓","Provider metadata\n中文","#3584e4");
  g_autoptr(EWebDAVSession) session=cwc_dav_session_open(registry,base,NULL,&error);g_assert_no_error(error);CwcDavComponents components;g_assert_true(cwc_dav_components_read(session,url,&components,NULL,&error));g_assert_no_error(error);g_assert_true(components.calendar);g_assert_true(components.known);g_assert_cmpuint(components.supports & (E_WEBDAV_RESOURCE_SUPPORTS_EVENTS|E_WEBDAV_RESOURCE_SUPPORTS_TASKS),==,E_WEBDAV_RESOURCE_SUPPORTS_EVENTS|E_WEBDAV_RESOURCE_SUPPORTS_TASKS);
  g_assert_true(cwc_dav_collection_update(registry,base,url,"Updated ✓","Changed <&> metadata","#e66100",NULL,&error));g_assert_no_error(error);g_autoptr(CwcDavCatalog) changed=cwc_dav_catalog_load(registry,base,NULL,&error);g_assert_no_error(error);collection_fields(changed,url,"Updated ✓","Changed <&> metadata","#e66100");
  g_autofree gchar *event_url=g_strconcat(url,"provider-event.ics",NULL),*task_url=g_strconcat(url,"provider-task.ics",NULL),*event_wire=resource(0,"provider-event","Provider event",FALSE,FALSE),*task_wire=resource(1,"provider-task","Provider task",FALSE,FALSE),*event_tag=http("PUT",event_url,event_wire,NULL,201),*task_tag=http("PUT",task_url,task_wire,NULL,201);g_assert_nonnull(event_tag);g_assert_nonnull(task_tag);
  g_autoptr(ESource) event_source=source_for(registry,url,0),task_source=source_for(registry,url,1);g_autoptr(ECalClient) events=connect_kind(event_source,I_CAL_VEVENT_COMPONENT),tasks=connect_kind(task_source,I_CAL_VTODO_COMPONENT);g_autofree CwcDavSyncResult *event_sync=source_sync(registry,event_source),*task_sync=source_sync(registry,task_source);g_assert_cmpuint(event_sync->resources,==,2);g_assert_cmpuint(task_sync->resources,==,2);check_cache(events,0,"provider-event","Provider event",1,FALSE);check_cache(tasks,1,"provider-task","Provider task",1,FALSE);inspect_state(registry,event_source,2);inspect_state(registry,task_source,2);
  g_autofree gchar *updated=resource(0,"provider-event","Provider changed",FALSE,FALSE),*updated_tag=http("PUT",event_url,updated,event_tag,204);g_assert_nonnull(updated_tag);g_autofree CwcDavSyncResult *updated_sync=source_sync(registry,event_source);g_assert_cmpuint(updated_sync->downloaded,==,1);check_cache(events,0,"provider-event","Provider changed",1,FALSE);
  g_autofree gchar *task_updated=resource(1,"provider-task","Task changed",FALSE,FALSE),*task_updated_tag=http("PUT",task_url,task_updated,task_tag,204);g_assert_nonnull(task_updated_tag);g_free(task_tag);task_tag=g_strdup(task_updated_tag);g_autofree CwcDavSyncResult *task_updated_sync=source_sync(registry,task_source);g_assert_cmpuint(task_updated_sync->downloaded,==,2);check_cache(tasks,1,"provider-task","Task changed",1,FALSE);
  g_autofree gchar *removed_task=http("DELETE",task_url,NULL,task_tag,204);g_autofree CwcDavSyncResult *deleted_sync=source_sync(registry,task_source);g_assert_cmpuint(deleted_sync->resources,==,1);check_cache(tasks,1,"provider-task","",0,FALSE);g_autofree gchar *missing_task=http("GET",task_url,NULL,NULL,404);
  g_autofree gchar *removed_event=http("DELETE",event_url,NULL,updated_tag,204);g_autofree CwcDavSyncResult *empty_sync=source_sync(registry,event_source);g_assert_cmpuint(empty_sync->resources,==,0);check_cache(events,0,"provider-event","",0,FALSE);inspect_state(registry,event_source,0);
  g_assert_true(cwc_dav_collection_delete(registry,base,url,NULL,&error));g_assert_no_error(error);g_autoptr(CwcDavCatalog) after=cwc_dav_catalog_load(registry,base,NULL,&error);g_assert_no_error(error);g_assert_cmpuint(after->calendars->len,==,before->calendars->len);g_assert_null(catalog_item(after,url));g_autofree gchar *missing_collection=http("GET",event_url,NULL,NULL,404);
  g_test_message("Provider discovery, collection creation/properties/permissions, event and task CRUD/cache synchronization, collection deletion verified");
}
int main(int argc,char **argv) {
  if(g_strcmp0(g_getenv("CWC_TEST_ISOLATED"),"1") || !g_getenv("CWC_TEST_DAV_URL")) return 77;
  program=argv[0];
  if(argc==6 && !strcmp(argv[1],"--read-cache")) {g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) source=e_source_registry_ref_source(registry,argv[2]);g_assert_nonnull(source);guint index=g_ascii_strtoull(argv[3],NULL,10);g_assert_cmpuint(index,<,3);g_autoptr(ECalClient) client=connect_kind(source,kinds[index]);check_cache(client,index,argv[4],argv[5],2,index==1);inspect_state(registry,source,4);return 0;}
  if(argc==2 && !strcmp(argv[1],"--binding-workflow")) {argc=1;g_test_init(&argc,&argv,NULL);g_test_add_func("/sync-components/connection-collision",binding_collision);return g_test_run();}
  if(argc==3 && !strcmp(argv[1],"--sync-child")) {g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) source=e_source_registry_ref_source(registry,argv[2]);g_assert_nonnull(source);g_autofree CwcDavSyncResult *result=source_sync(registry,source);return 0;}
  if(argc==2 && !strcmp(argv[1],"--crash-workflow")) {argc=1;g_test_init(&argc,&argv,NULL);g_test_add_func("/sync-components/process-kill-recovery",crash_recovery);return g_test_run();}
  if(argc==2 && !strcmp(argv[1],"--scale-workflow")) {argc=1;g_test_init(&argc,&argv,NULL);g_test_add_func("/sync-components/twenty-source-queue",scale_queue);return g_test_run();}
  g_test_init(&argc,&argv,NULL);g_test_add_func("/sync-components/mixed-recurring",mixed);g_test_add_func("/sync-components/provider-collections",provider_collections);g_test_add_func("/sync-components/large-collection",large_collection);return g_test_run();
}
