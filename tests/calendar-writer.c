/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "backends/eds.h"
#include <string.h>
#include <stdlib.h>
int main(int argc,char **argv) {
  g_assert_cmpstr(g_getenv("CWC_TEST_ISOLATED"),==,"1"); g_assert_cmpint(argc,>=,4); g_autoptr(GError) error=NULL;
  g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error); g_autoptr(ESource) source=e_source_registry_ref_source(registry,argv[1]); g_assert_nonnull(source); if(!strcmp(argv[2],"selected")) {g_assert_cmpint(e_source_selectable_get_selected(e_source_get_extension(source,E_SOURCE_EXTENSION_CALENDAR)),==,atoi(argv[3]));return 0;}
  g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error); g_assert_no_error(error);
  if(!strcmp(argv[2],"delete")) { g_assert_true(e_cal_client_remove_object_sync(client,argv[3],NULL,E_CAL_OBJ_MOD_ALL,E_CAL_OPERATION_FLAG_NONE,NULL,&error)); g_assert_no_error(error); return 0; }
  g_assert_cmpint(argc,==,5); g_autoptr(ICalComponent) component=NULL;
  if(!strcmp(argv[2],"create")) {
    g_autoptr(GDateTime) start=g_date_time_new_local(2026,3,1,9,0,0),end=g_date_time_add_hours(start,1); component=cwc_event_build(argv[4],start,end,FALSE,&error); g_assert_no_error(error); i_cal_component_set_uid(component,argv[3]); g_autofree gchar *uid=NULL; g_assert_true(e_cal_client_create_object_sync(client,component,E_CAL_OPERATION_FLAG_NONE,&uid,NULL,&error)); g_assert_no_error(error); g_assert_cmpstr(uid,==,argv[3]);
  } else {
    g_assert_cmpstr(argv[2],==,"modify"); g_assert_true(e_cal_client_get_object_sync(client,argv[3],NULL,&component,NULL,&error)); g_assert_no_error(error); i_cal_component_set_summary(component,argv[4]); g_assert_true(e_cal_client_modify_object_sync(client,component,E_CAL_OBJ_MOD_ALL,E_CAL_OPERATION_FLAG_NONE,NULL,&error)); g_assert_no_error(error);
  }
  return 0;
}
