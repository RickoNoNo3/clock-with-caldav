/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "calendar/bundle.h"
#include "calendar/import.h"
#include "import-fixture.h"
#include <string.h>
static gchar *replace(const gchar *text,const gchar *before,const gchar *after) {
  g_auto(GStrv) pieces=g_strsplit(text,before,-1); return g_strjoinv(after,pieces);
}
static ICalComponent *resource(const gchar *uid,const gchar *offset) {
  g_autoptr(GError) error=NULL;
  g_autofree gchar *text=replace(import_fixture,"+0530",offset);
  g_autoptr(GPtrArray) parsed=cwc_ical_import_parse(text,strlen(text),&error);
  g_assert_no_error(error); ICalComponent *copy=cwc_component_clone(parsed->pdata[0]); cwc_ical_resource_set_uid(copy,uid); return copy;
}
static gchar *event_zone(ICalComponent *event) {
  g_autoptr(ICalProperty) property=i_cal_component_get_first_property(event,I_CAL_DTSTART_PROPERTY);
  g_autoptr(ICalParameter) parameter=i_cal_property_get_first_parameter(property,I_CAL_TZID_PARAMETER);
  return g_strdup(i_cal_parameter_get_tzid(parameter));
}
static void assert_instant(ICalComponent *calendar,const gchar *uid,gint hours,gint minutes) {
  guint count=0;
  ICalComponent *event=i_cal_component_get_first_component(calendar,I_CAL_VEVENT_COMPONENT);
  while(event) {
    if(!g_strcmp0(i_cal_component_get_uid(event),uid)) {
      g_autofree gchar *id=event_zone(event);
      ICalTimezone *zone=i_cal_component_get_timezone(calendar,id); g_assert_nonnull(zone);
      g_autoptr(ICalTime) start=i_cal_component_get_dtstart(event);
      g_autofree gchar *rid=cwc_component_rid(event);
      g_autoptr(GDateTime) expected=g_date_time_new_utc(2026,3,rid ? 2 : 1,hours+(rid ? 5 : 0),minutes,0);
      g_assert_cmpint(i_cal_time_as_timet_with_zone(start,zone),==,g_date_time_to_unix(expected));
      const ICalPropertyKind kinds[]={I_CAL_DTEND_PROPERTY,I_CAL_RECURRENCEID_PROPERTY,I_CAL_RDATE_PROPERTY,I_CAL_EXDATE_PROPERTY};
      for(guint k=0;k<G_N_ELEMENTS(kinds);k++) {
        ICalProperty *property=i_cal_component_get_first_property(event,kinds[k]);
        while(property) { g_autoptr(ICalParameter) parameter=i_cal_property_get_first_parameter(property,I_CAL_TZID_PARAMETER); g_assert_nonnull(parameter); g_assert_cmpstr(i_cal_parameter_get_tzid(parameter),==,id); g_object_unref(property); property=i_cal_component_get_next_property(event,kinds[k]); }
      }
      count++;
    }
    g_object_unref(event); event=i_cal_component_get_next_component(calendar,I_CAL_VEVENT_COMPONENT);
  }
  g_assert_cmpuint(count,==,2);
}
static void zones(void) {
  g_autoptr(GError) error=NULL; g_autoptr(GPtrArray) input=g_ptr_array_new_with_free_func(g_object_unref);
  g_ptr_array_add(input,resource("a","+0530")); g_ptr_array_add(input,resource("b","+0600")); g_ptr_array_add(input,resource("c","+0600"));
  g_autofree gchar *original=cwc_component_serialize(input->pdata[1]);
  g_autoptr(ICalComponent) output=cwc_ical_bundle(input,&error); g_assert_no_error(error); g_assert_nonnull(output);
  g_assert_cmpint(i_cal_component_count_components(output,I_CAL_VTIMEZONE_COMPONENT),==,2);
  g_assert_cmpint(i_cal_component_count_components(output,I_CAL_VEVENT_COMPONENT),==,6);
  assert_instant(output,"a",3,30); assert_instant(output,"b",3,0); assert_instant(output,"c",3,0);
  g_autofree gchar *unchanged=cwc_component_serialize(input->pdata[1]); g_assert_cmpstr(original,==,unchanged);
  g_autofree gchar *text=cwc_component_serialize(output);
  g_autoptr(GPtrArray) parsed=cwc_ical_import_parse(text,strlen(text),&error); g_assert_no_error(error); g_assert_cmpuint(parsed->len,==,3);
  for(guint k=0;k<parsed->len;k++) g_assert_cmpint(i_cal_component_count_components(parsed->pdata[k],I_CAL_VTIMEZONE_COMPONENT),==,1);
  gpointer first=input->pdata[0]; input->pdata[0]=input->pdata[2]; input->pdata[2]=first;
  g_autoptr(ICalComponent) reversed=cwc_ical_bundle(input,&error); g_assert_no_error(error);
  g_autofree gchar *reversed_text=cwc_component_serialize(reversed); g_assert_cmpstr(text,==,reversed_text);
}
static void reserved(void) {
  g_autoptr(GError) error=NULL; g_autoptr(GPtrArray) input=g_ptr_array_new_with_free_func(g_object_unref);
  g_ptr_array_add(input,resource("a","+0530")); g_ptr_array_add(input,resource("b","+0600"));
  g_autoptr(ICalComponent) output=cwc_ical_bundle(input,&error); g_assert_no_error(error);
  g_autoptr(ICalComponent) zone=i_cal_component_get_first_component(output,I_CAL_VTIMEZONE_COMPONENT);
  g_object_unref(g_steal_pointer(&zone)); zone=i_cal_component_get_next_component(output,I_CAL_VTIMEZONE_COMPONENT);
  g_autoptr(ICalProperty) property=i_cal_component_get_first_property(zone,I_CAL_TZID_PROPERTY);
  g_autofree gchar *reserved_id=g_strdup(i_cal_property_get_tzid(property));
  g_autoptr(ICalComponent) third=resource("c","+0700");
  g_autofree gchar *text=cwc_component_serialize(third),*changed=replace(text,"Custom/Import",reserved_id);
  g_ptr_array_add(input,i_cal_component_new_from_string(changed));
  g_clear_object(&output); output=cwc_ical_bundle(input,&error); g_assert_no_error(error);
  g_assert_cmpint(i_cal_component_count_components(output,I_CAL_VTIMEZONE_COMPONENT),==,3);
  assert_instant(output,"a",3,30); assert_instant(output,"b",3,0); assert_instant(output,"c",2,0);
}
static void expect_invalid(GPtrArray *input) {
  g_autoptr(GError) error=NULL; g_autoptr(ICalComponent) output=cwc_ical_bundle(input,&error); g_assert_null(output); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA);
}
static void invalid(void) {
  g_autoptr(GPtrArray) input=g_ptr_array_new_with_free_func(g_object_unref);
  g_ptr_array_add(input,resource("same","+0530")); g_ptr_array_add(input,resource("same","+0600")); expect_invalid(input); g_ptr_array_remove_index(input,1);
  g_autoptr(ICalProperty) version=i_cal_component_get_first_property(input->pdata[0],I_CAL_VERSION_PROPERTY); i_cal_property_set_version(version,"3.0"); expect_invalid(input); i_cal_property_set_version(version,"2.0");
  g_autoptr(ICalComponent) zone=i_cal_component_get_first_component(input->pdata[0],I_CAL_VTIMEZONE_COMPONENT); i_cal_component_remove_component(input->pdata[0],zone); expect_invalid(input);
  g_ptr_array_set_size(input,0); g_ptr_array_add(input,resource("a","+0530")); g_ptr_array_add(input,resource("b","+0600"));
  g_autoptr(ICalProperty) gregorian=i_cal_property_new_calscale("GREGORIAN"),other=i_cal_property_new_calscale("OTHER");
  i_cal_component_add_property(input->pdata[0],gregorian); i_cal_component_add_property(input->pdata[1],other); expect_invalid(input);
}
static void builtin(void) {
  g_autoptr(GError) error=NULL; g_autoptr(GPtrArray) input=g_ptr_array_new_with_free_func(g_object_unref);
  g_autoptr(ICalComponent) output=cwc_ical_bundle(input,&error); g_assert_no_error(error); g_assert_cmpint(i_cal_component_count_components(output,I_CAL_VEVENT_COMPONENT),==,0); g_clear_object(&output);
  g_autoptr(ICalComponent) source=resource("builtin","+0530"); g_autoptr(ICalComponent) zone=i_cal_component_get_first_component(source,I_CAL_VTIMEZONE_COMPONENT); i_cal_component_remove_component(source,zone);
  g_autofree gchar *text=cwc_component_serialize(source),*changed=replace(text,"Custom/Import","Asia/Singapore"); g_ptr_array_add(input,i_cal_component_new_from_string(changed));
  output=cwc_ical_bundle(input,&error); g_assert_no_error(error); g_assert_cmpint(i_cal_component_count_components(output,I_CAL_VTIMEZONE_COMPONENT),==,1); assert_instant(output,"builtin",1,0);
}
int main(int argc,char **argv) { g_test_init(&argc,&argv,NULL); g_test_add_func("/bundle/zones",zones); g_test_add_func("/bundle/reserved",reserved); g_test_add_func("/bundle/invalid",invalid); g_test_add_func("/bundle/builtin-empty",builtin); return g_test_run(); }
