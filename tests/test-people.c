/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "calendar/people.h"
#include <string.h>
static void fields(void) {
  g_autoptr(GError) error=NULL;
  g_autoptr(ICalProperty) source=i_cal_property_new_from_string("ATTENDEE;CN=Before;ROLE=REQ-PARTICIPANT;PARTSTAT=NEEDS-ACTION;RSVP=TRUE;CUTYPE=INDIVIDUAL;DELEGATED-TO=\"mailto:delegate@example.test\";MEMBER=\"mailto:group@example.test\";SCHEDULE-AGENT=CLIENT;X-PERSON=keep:mailto:before@example.test");
  g_autofree gchar *role=cwc_person_value(source,CWC_PERSON_ROLE); g_assert_cmpstr(role,==,"REQ-PARTICIPANT");
  const gchar *values[CWC_PERSON_FIELDS]={0};
  g_autoptr(ICalProperty) same=cwc_person_build(source,FALSE,values,&error); g_assert_no_error(error);
  g_autofree gchar *before=i_cal_property_as_ical_string(source),*unchanged=i_cal_property_as_ical_string(same); g_assert_cmpstr(before,==,unchanged);
  values[CWC_PERSON_ADDRESS]="after@example.test"; values[CWC_PERSON_NAME]="研究; A, \"B\" ^ team"; values[CWC_PERSON_ROLE]="CHAIR"; values[CWC_PERSON_STATUS]="ACCEPTED"; values[CWC_PERSON_TYPE]="RESOURCE"; values[CWC_PERSON_RSVP]="FALSE"; values[CWC_PERSON_SENT_BY]="agent@example.test"; values[CWC_PERSON_DIRECTORY]="https://example.test/people/2"; values[CWC_PERSON_LANGUAGE]="zh-Hans";
  g_autoptr(ICalProperty) edited=cwc_person_build(source,FALSE,values,&error); g_assert_no_error(error); g_assert_nonnull(edited);
  g_autofree gchar *text=i_cal_property_as_ical_string(edited); g_assert_nonnull(strstr(text,"DELEGATED-TO=")); g_assert_nonnull(strstr(text,"MEMBER=")); g_assert_nonnull(strstr(text,"SCHEDULE-AGENT=CLIENT")); g_assert_nonnull(strstr(text,"X-PERSON=keep"));
  g_autoptr(ICalProperty) round=i_cal_property_new_from_string(text); g_assert_nonnull(round);
  for(guint field=1;field<CWC_PERSON_FIELDS;field++) { g_autofree gchar *value=cwc_person_value(round,field); const gchar *expected=field==CWC_PERSON_SENT_BY ? "mailto:agent@example.test" : values[field]; g_assert_cmpstr(value,==,expected); }
  g_assert_cmpstr(i_cal_property_get_attendee(round),==,"mailto:after@example.test");
  g_autofree gchar *still=i_cal_property_as_ical_string(source); g_assert_cmpstr(still,==,before);
  const gchar *mailbox="person#part+tag?x%25@example.test"; values[CWC_PERSON_ADDRESS]=mailbox; g_clear_object(&same); same=cwc_person_build(edited,FALSE,values,&error); g_assert_no_error(error);
  const gchar *uri=i_cal_property_get_attendee(same); g_assert_null(strchr(uri,'#')); g_assert_null(strchr(uri,'?')); g_autofree gchar *decoded=g_uri_unescape_string(uri+7,NULL); g_assert_cmpstr(decoded,==,mailbox);
  values[CWC_PERSON_ROLE]=""; values[CWC_PERSON_NAME]=""; g_clear_object(&same); same=cwc_person_build(edited,FALSE,values,&error); g_assert_no_error(error); g_assert_null(i_cal_property_get_first_parameter(same,I_CAL_ROLE_PARAMETER)); g_assert_null(i_cal_property_get_first_parameter(same,I_CAL_CN_PARAMETER));
}
static void invalid(void) {
  const gchar *addresses[]={"","plain-name","two addresses@example.test","mailto:","https://[bad","mailto:%ZZ","mailto:one@example.test\r\nATTENDEE:mailto:injected@example.test",NULL};
  for(guint k=0;addresses[k];k++) { g_autoptr(GError) error=NULL; const gchar *values[CWC_PERSON_FIELDS]={0}; values[CWC_PERSON_ADDRESS]=addresses[k]; g_autoptr(ICalProperty) person=cwc_person_build(NULL,FALSE,values,&error); g_assert_null(person); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT); }
  const gchar *values[CWC_PERSON_FIELDS]={"mailto:person@example.test"};
  values[CWC_PERSON_STATUS]="COMPLETED"; g_autoptr(GError) error=NULL; g_autoptr(ICalProperty) person=cwc_person_build(NULL,FALSE,values,&error); g_assert_null(person); g_clear_error(&error);
  values[CWC_PERSON_STATUS]=NULL; values[CWC_PERSON_NAME]="bad\nname"; person=cwc_person_build(NULL,FALSE,values,&error); g_assert_null(person); g_clear_error(&error);
  values[CWC_PERSON_NAME]="good"; values[CWC_PERSON_ROLE]="CHAIR"; person=cwc_person_build(NULL,TRUE,values,&error); g_assert_null(person); g_clear_error(&error);
  values[CWC_PERSON_ROLE]=NULL; values[CWC_PERSON_LANGUAGE]="en--US"; person=cwc_person_build(NULL,FALSE,values,&error); g_assert_null(person); g_clear_error(&error);
}
static void extension(void) {
  g_autoptr(ICalProperty) source=i_cal_property_new_from_string("ATTENDEE;CN=First;CN=Second;ROLE=X-OBSERVER;PARTSTAT=X-REVIEW;X-EXTRA=keep:urn:uuid:person");
  g_assert_null(cwc_person_value(source,CWC_PERSON_NAME)); g_autofree gchar *role=cwc_person_value(source,CWC_PERSON_ROLE); g_assert_cmpstr(role,==,"X-OBSERVER");
  const gchar *values[CWC_PERSON_FIELDS]={0}; g_autoptr(GError) error=NULL; g_autoptr(ICalProperty) copy=cwc_person_build(source,FALSE,values,&error); g_assert_no_error(error);
  g_autofree gchar *before=i_cal_property_as_ical_string(source),*after=i_cal_property_as_ical_string(copy); g_assert_cmpstr(before,==,after);
  values[CWC_PERSON_NAME]="One name"; g_clear_object(&copy); copy=cwc_person_build(source,FALSE,values,&error); g_assert_no_error(error); g_autofree gchar *name=cwc_person_value(copy,CWC_PERSON_NAME); g_assert_cmpstr(name,==,"One name");
  values[CWC_PERSON_ADDRESS]="用户@example.test"; g_clear_object(&copy); copy=cwc_person_build(source,FALSE,values,&error); g_assert_no_error(error); g_assert_true(g_str_has_prefix(i_cal_property_get_attendee(copy),"mailto:%"));
  g_autoptr(GString) long_name=g_string_new(NULL); for(guint k=0;k<40;k++) g_string_append(long_name,"研究😀; \"A\" ^ "); values[CWC_PERSON_NAME]=long_name->str;
  g_clear_object(&copy); copy=cwc_person_build(source,FALSE,values,&error); g_assert_no_error(error); g_autofree gchar *wire=i_cal_property_as_ical_string(copy);
  g_auto(GStrv) lines=g_strsplit(wire,"\r\n",-1); for(guint k=0;lines[k];k++) { g_assert_true(g_utf8_validate(lines[k],-1,NULL)); g_assert_cmpuint(strlen(lines[k]),<=,75); }
  g_autoptr(ICalProperty) parsed=cwc_person_parse(wire); g_autofree gchar *restored=cwc_person_value(parsed,CWC_PERSON_NAME); g_assert_cmpstr(restored,==,long_name->str);
  g_autofree gchar *calendar_text=g_strconcat("BEGIN:VEVENT\r\nUID:cn-text\r\n",wire,"BEGIN:VALARM\r\nACTION:EMAIL\r\nTRIGGER:-PT5M\r\nATTENDEE;CN=Alarm:mailto:alarm@example.test\r\nEND:VALARM\r\nEND:VEVENT\r\n",NULL);
  g_autoptr(ICalComponent) event=i_cal_component_new_from_string(calendar_text); cwc_people_restore_text(event,calendar_text); g_autoptr(ICalProperty) event_person=i_cal_component_get_first_property(event,I_CAL_ATTENDEE_PROPERTY); g_autofree gchar *event_name=cwc_person_value(event_person,CWC_PERSON_NAME); g_assert_cmpstr(event_name,==,long_name->str);
  g_autoptr(ICalComponent) alarm=i_cal_component_get_first_component(event,I_CAL_VALARM_COMPONENT); g_autoptr(ICalProperty) alarm_person=i_cal_component_get_first_property(alarm,I_CAL_ATTENDEE_PROPERTY); g_autofree gchar *alarm_name=cwc_person_value(alarm_person,CWC_PERSON_NAME); g_assert_cmpstr(alarm_name,==,"Alarm");

}
static void replacement(void) {
  g_autoptr(ICalComponent) component=i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:people\r\nDTSTART:20260301T090000Z\r\nDTEND:20260301T100000Z\r\nORGANIZER:mailto:old@example.test\r\nATTENDEE:mailto:old-person@example.test\r\nX-KEEP:yes\r\nEND:VEVENT\r\n");
  g_autoptr(GPtrArray) people=g_ptr_array_new_with_free_func(g_object_unref); g_autoptr(GError) error=NULL; const gchar *values[CWC_PERSON_FIELDS]={"organizer@example.test","Organizer"};
  g_ptr_array_add(people,cwc_person_build(NULL,TRUE,values,&error)); g_assert_no_error(error); values[0]="person@example.test"; g_ptr_array_add(people,cwc_person_build(NULL,FALSE,values,&error)); g_assert_no_error(error);
  g_assert_true(cwc_people_replace(component,people,&error)); g_assert_no_error(error); g_autofree gchar *before=cwc_component_serialize(component); g_assert_nonnull(strstr(before,"X-KEEP:yes"));
  g_ptr_array_add(people,i_cal_property_new_organizer("mailto:another@example.test")); g_assert_false(cwc_people_replace(component,people,&error)); g_assert_nonnull(error); g_clear_error(&error);
  g_autofree gchar *after=cwc_component_serialize(component); g_assert_cmpstr(before,==,after); g_ptr_array_set_size(people,0); g_assert_true(cwc_people_replace(component,people,&error)); g_assert_no_error(error); g_assert_cmpint(i_cal_component_count_properties(component,I_CAL_ATTENDEE_PROPERTY),==,0); g_assert_cmpint(i_cal_component_count_properties(component,I_CAL_ORGANIZER_PROPERTY),==,0);
}
static void resource_identity(void) {
  g_autoptr(ICalComponent) calendar=i_cal_component_new_vcalendar(); g_autoptr(GString) long_name=g_string_new("Prefix "); for(guint k=0;k<30;k++) g_string_append(long_name,"研究; ^ ");
  for(guint k=0;k<3;k++) {
    g_autoptr(ICalComponent) event=i_cal_component_new_vevent(); i_cal_component_set_uid(event,k==2 ? "other" : "same");
    if(k==1) { g_autoptr(ICalTime) rid=i_cal_time_new_from_string("20260302T090000Z"); i_cal_component_set_recurrenceid(event,rid); }
    g_autoptr(ICalProperty) person=i_cal_property_new_attendee("mailto:person@example.test"); g_autofree gchar *name=g_strdup_printf("%u %s",k,long_name->str); g_autoptr(ICalParameter) cn=i_cal_parameter_new_cn(name); i_cal_property_add_parameter(person,cn); i_cal_component_add_property(event,person); i_cal_component_add_component(calendar,event);
  }
  g_autofree gchar *wire=cwc_component_serialize(calendar); g_autoptr(ICalComponent) parsed=i_cal_component_new_from_string(wire);
  g_autoptr(ICalComponent) first=i_cal_component_get_first_component(parsed,I_CAL_VEVENT_COMPONENT); i_cal_component_remove_component(parsed,first); i_cal_component_add_component(parsed,first);
  cwc_people_restore_resource(parsed,wire); ICalComponent *event=i_cal_component_get_first_component(parsed,I_CAL_VEVENT_COMPONENT);
  while(event) { g_autofree gchar *rid=cwc_component_rid(event); guint k=!g_strcmp0(i_cal_component_get_uid(event),"other") ? 2 : rid ? 1 : 0; g_autoptr(ICalProperty) person=i_cal_component_get_first_property(event,I_CAL_ATTENDEE_PROPERTY); g_autofree gchar *actual=cwc_person_value(person,CWC_PERSON_NAME),*expected=g_strdup_printf("%u %s",k,long_name->str); g_assert_cmpstr(actual,==,expected); g_object_unref(event); event=i_cal_component_get_next_component(parsed,I_CAL_VEVENT_COMPONENT); }
  g_clear_object(&parsed); parsed=i_cal_component_new_from_string(wire); g_clear_object(&first); first=i_cal_component_get_first_component(parsed,I_CAL_VEVENT_COMPONENT); g_autoptr(ICalComponent) duplicate=cwc_component_clone(first); i_cal_component_add_component(parsed,duplicate);
  g_autoptr(ICalProperty) person=i_cal_component_get_first_property(first,I_CAL_ATTENDEE_PROPERTY); g_autofree gchar *original_ambiguous=cwc_person_value(person,CWC_PERSON_NAME); cwc_people_restore_resource(parsed,wire); g_autofree gchar *ambiguous=cwc_person_value(person,CWC_PERSON_NAME); g_assert_cmpstr(ambiguous,==,original_ambiguous);
}
static void local_transport(void) {
  const gchar *names[]={"Short ","Quoted; name ","Only padding                                   ","   ",NULL};
  for(guint k=0;names[k];k++) {
    g_autoptr(ICalComponent) component=i_cal_component_new_vevent(); g_autoptr(ICalProperty) person=i_cal_property_new_attendee("mailto:person@example.test"); g_autoptr(ICalParameter) cn=i_cal_parameter_new_cn(names[k]); i_cal_property_add_parameter(person,cn); i_cal_component_add_property(component,person);
    cwc_people_prepare_local(component); cwc_people_prepare_local(component); g_autofree gchar *wire=cwc_component_serialize(component); g_autoptr(ICalComponent) stored=i_cal_component_new_from_string(wire); cwc_people_restore_local(stored); cwc_people_restore_local(stored); g_assert_cmpint(i_cal_component_count_errors(stored),==,0);
    g_autoptr(ICalProperty) restored=i_cal_component_get_first_property(stored,I_CAL_ATTENDEE_PROPERTY); g_autofree gchar *name=cwc_person_value(restored,CWC_PERSON_NAME); g_assert_cmpstr(name,==,names[k]); g_autofree gchar *clean=cwc_component_serialize(stored); g_assert_null(strstr(clean,"X-CWC-CN-TAIL-1"));
  }
  g_autoptr(ICalComponent) component=i_cal_component_new_vevent(); g_autoptr(ICalProperty) person=i_cal_property_new_attendee("mailto:person@example.test"); g_autoptr(ICalParameter) cn=i_cal_parameter_new_cn("Person "); i_cal_property_add_parameter(person,cn); i_cal_component_add_property(component,person); cwc_people_prepare_local(component);
  g_autofree gchar *wire=cwc_component_serialize(component); g_autoptr(ICalComponent) changed=i_cal_component_new_from_string(wire); g_autoptr(ICalProperty) current=i_cal_component_get_first_property(changed,I_CAL_ATTENDEE_PROPERTY); g_autoptr(ICalParameter) current_cn=i_cal_property_get_first_parameter(current,I_CAL_CN_PARAMETER); i_cal_parameter_set_cn(current_cn,"External change"); cwc_people_restore_local(changed); g_autofree gchar *new_name=cwc_person_value(current,CWC_PERSON_NAME); g_assert_cmpstr(new_name,==,"External change");
  g_clear_object(&changed); changed=i_cal_component_new_from_string(wire); g_clear_object(&current); current=i_cal_component_get_first_property(changed,I_CAL_ATTENDEE_PROPERTY); i_cal_property_set_attendee(current,"mailto:other@example.test"); g_autofree gchar *native_other_name=cwc_person_value(current,CWC_PERSON_NAME); cwc_people_restore_local(changed); g_autofree gchar *other_name=cwc_person_value(current,CWC_PERSON_NAME); g_assert_cmpstr(other_name,==,native_other_name);
  g_clear_object(&changed); changed=i_cal_component_new_from_string(wire); g_clear_object(&current); current=i_cal_component_get_first_property(changed,I_CAL_ATTENDEE_PROPERTY); g_clear_object(&current_cn); current_cn=i_cal_property_get_first_parameter(current,I_CAL_CN_PARAMETER); i_cal_parameter_set_cn(current_cn,"Person "); cwc_people_restore_local(changed); g_autofree gchar *complete=cwc_person_value(current,CWC_PERSON_NAME); g_assert_cmpstr(complete,==,"Person ");
}
static void local_transport_validation(void) {
  /* A format fixture remains readable when the installed parser already
   * preserves trailing blanks and therefore needs no new auxiliary values. */
  g_autoptr(ICalComponent) event=i_cal_component_new_from_string("BEGIN:VEVENT\r\nATTENDEE;CN=Person;X-OTHER=preserved;X-CWC-CN-TAIL-1=f3c3aa419c7fb9debb97c77398986a8fc6991c91899b0211b544208772cb4006.IA==:mailto:person@example.test\r\nEND:VEVENT\r\n"); g_autofree gchar *wire=cwc_component_serialize(event);
  for(guint k=0;k<4;k++) {
    g_autoptr(ICalComponent) stored=i_cal_component_new_from_string(wire); g_autoptr(ICalProperty) current=i_cal_component_get_first_property(stored,I_CAL_ATTENDEE_PROPERTY); ICalParameter *parameter=i_cal_property_get_first_parameter(current,I_CAL_X_PARAMETER),*marker=NULL;
    while(parameter) { if(!g_strcmp0(i_cal_parameter_get_xname(parameter),"X-CWC-CN-TAIL-1")) marker=parameter; else g_object_unref(parameter); parameter=i_cal_property_get_next_parameter(current,I_CAL_X_PARAMETER); }
    g_assert_nonnull(marker); g_autofree gchar *payload=g_strdup(i_cal_parameter_get_x(marker));
    if(k==0) { g_autofree gchar *hash=g_strndup(payload,65),*bad=g_strconcat(hash,"bGV0dGVycw==",NULL); i_cal_parameter_set_x(marker,bad); }
    else if(k==1) { payload[0]=payload[0]=='0'?'1':'0'; i_cal_parameter_set_x(marker,payload); }
    else if(k==2) i_cal_parameter_set_x(marker,"invalid");
    else { g_autoptr(ICalParameter) duplicate=i_cal_parameter_new_x(payload); i_cal_parameter_set_xname(duplicate,"X-CWC-CN-TAIL-1"); i_cal_property_add_parameter(current,duplicate); }
    g_object_unref(marker); cwc_people_restore_local(stored); g_autofree gchar *name=cwc_person_value(current,CWC_PERSON_NAME),*clean=cwc_component_serialize(stored); g_assert_cmpstr(name,==,"Person"); g_assert_nonnull(strstr(clean,"X-OTHER=preserved")); g_assert_null(strstr(clean,"X-CWC-CN-TAIL-1"));
  }
  g_autoptr(ICalComponent) alarm=i_cal_component_new_from_string("BEGIN:VALARM\r\nACTION:EMAIL\r\nTRIGGER:-PT5M\r\nDESCRIPTION:Reminder\r\nSUMMARY:Reminder\r\nATTENDEE;CN=Nested:mailto:nested@example.test\r\nEND:VALARM\r\n"); g_autoptr(ICalProperty) recipient=i_cal_component_get_first_property(alarm,I_CAL_ATTENDEE_PROPERTY); g_autoptr(ICalParameter) recipient_cn=i_cal_property_get_first_parameter(recipient,I_CAL_CN_PARAMETER); i_cal_parameter_set_cn(recipient_cn,"Nested "); i_cal_component_add_component(event,alarm); cwc_people_prepare_local(event); g_autofree gchar *nested_wire=cwc_component_serialize(event); g_autoptr(ICalComponent) nested=i_cal_component_new_from_string(nested_wire); cwc_people_restore_local(nested);
  g_autoptr(ICalComponent) restored_alarm=i_cal_component_get_first_component(nested,I_CAL_VALARM_COMPONENT); g_autoptr(ICalProperty) restored_person=i_cal_component_get_first_property(restored_alarm,I_CAL_ATTENDEE_PROPERTY); g_autofree gchar *nested_name=cwc_person_value(restored_person,CWC_PERSON_NAME); g_assert_cmpstr(nested_name,==,"Nested ");
}
int main(int argc,char **argv) { g_test_init(&argc,&argv,NULL); g_test_add_func("/people/fields-and-wire",fields); g_test_add_func("/people/invalid",invalid); g_test_add_func("/people/extension-and-unicode",extension); g_test_add_func("/people/atomic-replacement",replacement); g_test_add_func("/people/resource-identity",resource_identity); g_test_add_func("/people/local-transport",local_transport); g_test_add_func("/people/local-transport-validation",local_transport_validation); return g_test_run(); }
