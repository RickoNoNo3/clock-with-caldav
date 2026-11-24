/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/meeting.h"
#if !HAVE_AUTOPTR_ICALRECURRENCE
G_DEFINE_AUTOPTR_CLEANUP_FUNC(ICalRecurrence,g_object_unref)
#endif
#include "backends/replay.h"
#include "backends/edit.h"
#include <gio/gunixsocketaddress.h>
#include <glib/gstdio.h>
#include <string.h>
static const gchar *program;
static void control(const gchar *command) {
  g_autoptr(GError) error=NULL; g_autoptr(GSocketClient) client=g_socket_client_new(); g_socket_client_set_timeout(client,15); g_autoptr(GSocketAddress) address=g_unix_socket_address_new(g_getenv("CWC_TEST_DAV_CONTROL")); g_autoptr(GSocketConnection) connection=g_socket_client_connect(client,G_SOCKET_CONNECTABLE(address),NULL,&error); g_assert_no_error(error); g_autofree gchar *request=g_strconcat(command,"\n",NULL); gsize size; g_assert_true(g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(connection)),request,strlen(request),&size,NULL,&error)); g_assert_no_error(error); g_autoptr(GDataInputStream) input=g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(connection))); g_autofree gchar *response=g_data_input_stream_read_line(input,NULL,NULL,&error); g_assert_no_error(error); g_assert_cmpstr(response,==,"OK");
}
static guint writes(void) { g_autofree gchar *text=NULL; g_assert_true(g_file_get_contents(g_getenv("CWC_TEST_MEETING_LOG"),&text,NULL,NULL)); guint count=0; for(gchar *p=text;*p;p++) if(*p=='\n') count++; return count; }
static void fault(const gchar *json) { g_assert_true(g_file_set_contents(g_getenv("CWC_TEST_MEETING_FAULT"),json,-1,NULL)); }
static CwcPending *prepare_scope(ECalClient *client,ICalComponent *event,gboolean create,ECalObjModType scope,CwcMeetingAction action) {
  g_autoptr(GError) error=NULL; g_autoptr(CwcEditVersion) current=create ? NULL:cwc_calendar_edit_version(client,event,scope,NULL,&error); g_assert_no_error(error); CwcPending *pending=g_new0(CwcPending,1); pending->id=g_uuid_string_random(); pending->calendar_uid=g_strdup(e_source_get_uid(e_client_get_source(E_CLIENT(client)))); pending->base=current ? cwc_component_clone(current->component):NULL; pending->revision=current ? g_strdup(current->revision):NULL; pending->schedule_tag=current ? g_strdup(current->schedule_tag):NULL; pending->create=create; pending->scope=scope; pending->meeting_identity=g_strdup("owner@example.test"); pending->meeting_action=action; pending->draft=cwc_meeting_prepare(event,pending->base,pending->meeting_identity,action,&error); if(error) {g_autofree gchar *wire=cwc_component_serialize(event),*original=current && current->component ? cwc_component_serialize(current->component):NULL;g_test_message("Meeting input: %s / base: %s",wire,original ?: "none");} g_assert_no_error(error); g_assert_nonnull(pending->draft); return pending;
}
static CwcPending *prepare(ECalClient *client,ICalComponent *event,gboolean create,CwcMeetingAction action) {return prepare_scope(client,event,create,E_CAL_OBJ_MOD_ALL,action);}
static void apply(ECalClient *client,CwcPending *pending,const gchar *directory) { g_autoptr(GError) error=NULL; g_assert_true(cwc_outbox_store(directory,pending,&error)); g_assert_no_error(error); gboolean applied=cwc_pending_apply_in_store(client,pending,directory,NULL,&error); g_assert_no_error(error); g_assert_true(applied); g_assert_true(cwc_pending_confirm(client,pending,NULL,&error)); g_assert_no_error(error); guint count=writes(); g_assert_true(cwc_pending_apply_in_store(client,pending,directory,NULL,&error)); g_assert_no_error(error); g_assert_cmpuint(writes(),==,count); g_assert_true(cwc_outbox_remove(directory,pending->id,pending->generation,&error)); g_assert_no_error(error); }
static ICalComponent *event(const gchar *uid,gboolean organizer) {
  g_autoptr(GError) error=NULL; g_autoptr(GDateTime) start=g_date_time_new_utc(2026,3,1,9,0,0),end=g_date_time_add_hours(start,1); ICalComponent *component=cwc_event_build("Meeting backend",start,end,FALSE,&error); g_assert_no_error(error); i_cal_component_set_uid(component,uid); i_cal_component_set_sequence(component,4); if(!organizer) { g_autoptr(ICalProperty) org=i_cal_property_new_organizer("mailto:external@example.test"); i_cal_component_add_property(component,org); }
  if(!organizer) { g_autoptr(ICalProperty) other=i_cal_property_new_from_string("ATTENDEE;PARTSTAT=NEEDS-ACTION:mailto:other@example.test"); i_cal_component_add_property(component,other); }
  g_autoptr(ICalProperty) attendee=i_cal_property_new_from_string(organizer ? "ATTENDEE;ROLE=REQ-PARTICIPANT;PARTSTAT=NEEDS-ACTION;X-KEEP=value:mailto:other@example.test":"ATTENDEE;ROLE=REQ-PARTICIPANT;PARTSTAT=NEEDS-ACTION;X-KEEP=value:mailto:owner@example.test"); i_cal_component_add_property(component,attendee); return component;
}
static void attendee_state(ICalComponent *component,const gchar *address,ICalParameterPartstat expected,const gchar *name) {
  guint count=0; ICalProperty *person=i_cal_component_get_first_property(component,I_CAL_ATTENDEE_PROPERTY);
  while(person) {
    if(cwc_meeting_address_equal(address,i_cal_property_get_attendee(person))) { count++; g_autoptr(ICalParameter) status=i_cal_property_get_first_parameter(person,I_CAL_PARTSTAT_PARAMETER); g_assert_nonnull(status); g_assert_cmpint(i_cal_parameter_get_partstat(status),==,expected); if(name) { g_autoptr(ICalParameter) cn=i_cal_property_get_first_parameter(person,I_CAL_CN_PARAMETER); g_assert_nonnull(cn); g_assert_cmpstr(i_cal_parameter_get_cn(cn),==,name); } }
    g_object_unref(person); person=i_cal_component_get_next_property(component,I_CAL_ATTENDEE_PROPERTY);
  }
  g_assert_cmpuint(count,==,1);
}
static void organizer_workflow(ECalClient *client,const gchar *directory) {
  g_autoptr(GError) error=NULL; g_autoptr(ICalComponent) initial=event("organizer-concurrency",TRUE);
  g_autoptr(CwcPending) invite=prepare(client,initial,TRUE,CWC_MEETING_INVITE); apply(client,invite,directory);
  g_autoptr(CwcEditVersion) current=cwc_calendar_edit_version(client,initial,E_CAL_OBJ_MOD_ALL,NULL,&error); g_assert_no_error(error);
  i_cal_component_set_summary(current->component,"Organizer updated details");
  g_autoptr(ICalProperty) added=i_cal_property_new_from_string("ATTENDEE;CN=Added person;PARTSTAT=NEEDS-ACTION:mailto:added@example.test"); i_cal_component_add_property(current->component,added);
  g_autoptr(CwcPending) update=prepare(client,current->component,FALSE,CWC_MEETING_INVITE); g_assert_true(cwc_meeting_uses_tag(update));
  fault("{\"reply_on_report\":true,\"reply_uid\":\"organizer-concurrency\",\"reply_status\":\"DECLINED\"}"); apply(client,update,directory); fault("{}");
  g_clear_pointer(&current,cwc_edit_version_free); current=cwc_calendar_edit_version(client,initial,E_CAL_OBJ_MOD_ALL,NULL,&error); g_assert_no_error(error);
  g_assert_cmpstr(i_cal_component_get_summary(current->component),==,"Organizer updated details"); g_assert_cmpint(i_cal_component_count_properties(current->component,I_CAL_ATTENDEE_PROPERTY),==,2);
  attendee_state(current->component,"other@example.test",I_CAL_PARTSTAT_DECLINED,NULL); attendee_state(current->component,"added@example.test",I_CAL_PARTSTAT_NEEDSACTION,"Added person");
  /* Participant details chosen by the organizer use exact-resource writes. */
  g_autoptr(ICalProperty) person=i_cal_component_get_first_property(current->component,I_CAL_ATTENDEE_PROPERTY);
  while(person && !cwc_meeting_address_equal(i_cal_property_get_attendee(person),"other@example.test")) { g_object_unref(person); person=i_cal_component_get_next_property(current->component,I_CAL_ATTENDEE_PROPERTY); } g_assert_nonnull(person);
  g_autoptr(ICalParameter) cn=i_cal_parameter_new_cn("Organizer chosen name"); i_cal_property_add_parameter(person,cn);
  g_autoptr(CwcPending) details=prepare(client,current->component,FALSE,CWC_MEETING_INVITE); g_assert_false(cwc_meeting_uses_tag(details));
  fault("{\"reply_on_report\":true,\"reply_uid\":\"organizer-concurrency\",\"reply_status\":\"ACCEPTED\"}"); guint before_details=writes(); g_assert_false(cwc_pending_apply(client,details,NULL,&error)); g_assert_true(cwc_calendar_is_conflict(error)); g_clear_error(&error); g_assert_cmpuint(writes(),==,before_details); fault("{}");
  g_clear_pointer(&current,cwc_edit_version_free); current=cwc_calendar_edit_version(client,initial,E_CAL_OBJ_MOD_ALL,NULL,&error); g_assert_no_error(error);
  g_clear_object(&person); person=i_cal_component_get_first_property(current->component,I_CAL_ATTENDEE_PROPERTY);
  while(person && !cwc_meeting_address_equal(i_cal_property_get_attendee(person),"other@example.test")) { g_object_unref(person); person=i_cal_component_get_next_property(current->component,I_CAL_ATTENDEE_PROPERTY); } g_assert_nonnull(person);
  g_autoptr(ICalParameter) retry_cn=i_cal_parameter_new_cn("Organizer chosen name"); i_cal_property_add_parameter(person,retry_cn); g_clear_pointer(&details,cwc_pending_free); details=prepare(client,current->component,FALSE,CWC_MEETING_INVITE); apply(client,details,directory);
  g_clear_pointer(&current,cwc_edit_version_free); current=cwc_calendar_edit_version(client,initial,E_CAL_OBJ_MOD_ALL,NULL,&error); g_assert_no_error(error);
  attendee_state(current->component,"other@example.test",I_CAL_PARTSTAT_NEEDSACTION,"Organizer chosen name");
  g_autofree gchar *text=NULL; g_assert_true(g_file_get_contents(g_getenv("CWC_TEST_MEETING_LOG"),&text,NULL,NULL)); gchar **rows=g_strsplit(g_strchomp(text),"\n",-1); g_assert_nonnull(strstr(rows[g_strv_length(rows)-1],"\"schedule_tag\": null")); g_assert_nonnull(strstr(rows[g_strv_length(rows)-1],"\"etag_condition\": \"")); g_assert_nonnull(strstr(rows[g_strv_length(rows)-1],"\"schedule_reply\": \"T\"")); g_strfreev(rows);
  g_autoptr(ICalProperty) removed=NULL; ICalProperty *walk=i_cal_component_get_first_property(current->component,I_CAL_ATTENDEE_PROPERTY);
  while(walk) { if(cwc_meeting_address_equal(i_cal_property_get_attendee(walk),"added@example.test")) g_set_object(&removed,walk); g_object_unref(walk); walk=i_cal_component_get_next_property(current->component,I_CAL_ATTENDEE_PROPERTY); }
  g_assert_nonnull(removed); i_cal_component_remove_property(current->component,removed);
  g_autoptr(CwcPending) fewer=prepare(client,current->component,FALSE,CWC_MEETING_INVITE); g_assert_true(cwc_meeting_uses_tag(fewer));
  fault("{\"reply_on_put\":true,\"reply_status\":\"ACCEPTED\"}"); apply(client,fewer,directory); fault("{}");
  g_clear_pointer(&current,cwc_edit_version_free); current=cwc_calendar_edit_version(client,initial,E_CAL_OBJ_MOD_ALL,NULL,&error); g_assert_no_error(error); g_assert_cmpint(i_cal_component_count_properties(current->component,I_CAL_ATTENDEE_PROPERTY),==,1); attendee_state(current->component,"other@example.test",I_CAL_PARTSTAT_ACCEPTED,"Organizer chosen name");
  g_autoptr(CwcPending) stale=prepare(client,current->component,FALSE,CWC_MEETING_CANCEL);
  g_autoptr(CwcFamily) changed=cwc_calendar_family_read(client,"organizer-concurrency",NULL,&error); g_assert_no_error(error); g_autoptr(ICalComponent) root=i_cal_component_get_first_component(changed->calendar,I_CAL_VEVENT_COMPONENT); i_cal_component_set_summary(root,"Changed in another client"); g_assert_true(cwc_calendar_family_write(client,"organizer-concurrency",changed->calendar,changed->revision,NULL,&error)); g_assert_no_error(error);
  guint count=writes(); g_assert_false(cwc_pending_apply(client,stale,NULL,&error)); g_assert_true(cwc_calendar_is_conflict(error)); g_clear_error(&error); g_assert_cmpuint(writes(),==,count);
  g_clear_pointer(&current,cwc_edit_version_free); current=cwc_calendar_edit_version(client,initial,E_CAL_OBJ_MOD_ALL,NULL,&error); g_assert_no_error(error);
  g_autoptr(CwcPending) cancel=prepare(client,current->component,FALSE,CWC_MEETING_CANCEL); g_assert_true(cwc_outbox_store(directory,cancel,&error)); g_assert_no_error(error);
  fault("{\"drop_after_put\":true,\"reply_on_put\":true,\"reply_status\":\"DECLINED\"}"); cwc_pending_apply(client,cancel,NULL,&error); g_clear_error(&error); g_assert_cmpuint(writes(),==,count+1);
  g_autoptr(GSubprocess) child=g_subprocess_new(G_SUBPROCESS_FLAGS_NONE,&error,program,"--replay",directory,cancel->id,NULL); g_assert_no_error(error); g_assert_true(g_subprocess_wait_check(child,NULL,&error)); g_assert_no_error(error); g_assert_cmpuint(writes(),==,count+1); g_assert_true(cwc_outbox_remove(directory,cancel->id,cancel->generation,&error)); g_assert_no_error(error); fault("{}");
  g_clear_pointer(&current,cwc_edit_version_free); current=cwc_calendar_edit_version(client,initial,E_CAL_OBJ_MOD_ALL,NULL,&error); g_assert_no_error(error); g_assert_cmpint(i_cal_component_get_status(current->component),==,I_CAL_STATUS_CANCELLED); attendee_state(current->component,"other@example.test",I_CAL_PARTSTAT_DECLINED,"Organizer chosen name");
}

static void explicit_deliveries(const CwcPending *pending,guint expected) {
  g_autofree gchar *text=NULL;g_assert_true(g_file_get_contents(g_getenv("CWC_TEST_MEETING_LOG"),&text,NULL,NULL));g_auto(GStrv) lines=g_strsplit(text,"\n",-1);guint found=0;
  for(guint i=0;lines[i];i++) if(strstr(lines[i],pending->id)) {g_assert_nonnull(strstr(lines[i],"\"schedule_reply\": \"T\""));found++;}
  g_assert_cmpuint(found,==,expected);
}
static void explicit_delivery(const CwcPending *pending) {explicit_deliveries(pending,1);}
static void recurring_workflow(ECalClient *client,const gchar *directory) {
  g_autoptr(GError) error=NULL;fault("{}");ESourceWebdav *webdav=e_source_get_extension(e_client_get_source(E_CLIENT(client)),E_SOURCE_EXTENSION_WEBDAV_BACKEND);gboolean automatic=e_source_webdav_get_calendar_auto_schedule(webdav);e_source_webdav_set_calendar_auto_schedule(webdav,FALSE);
  g_autoptr(ICalComponent) initial=event("recurring-organizer-meeting",TRUE);g_autoptr(ICalProperty) rule=i_cal_property_new_from_string("RRULE:FREQ=DAILY;COUNT=4");i_cal_component_add_property(initial,rule);
  g_autoptr(CwcPending) invite=prepare(client,initial,TRUE,CWC_MEETING_INVITE);apply(client,invite,directory);explicit_delivery(invite);
  g_autoptr(CwcEditVersion) master_version=cwc_calendar_edit_version(client,invite->draft,E_CAL_OBJ_MOD_ALL,NULL,&error);g_assert_no_error(error);
  g_autoptr(ICalComponent) exception=cwc_component_single_instance(master_version->component);g_autoptr(ICalTime) rid=i_cal_time_new_from_string("20260302T090000Z"),end=i_cal_time_new_from_string("20260302T100000Z");i_cal_component_set_recurrenceid(exception,rid);i_cal_component_set_dtstart(exception,rid);i_cal_component_set_dtend(exception,end);e_cal_util_component_remove_x_property(exception,"X-CWC-OPERATION-ID");
  g_autoptr(ICalProperty) person=i_cal_component_get_first_property(exception,I_CAL_ATTENDEE_PROPERTY);g_autoptr(ICalParameter) cn=i_cal_parameter_new_cn("Occurrence recipient"),extra=i_cal_parameter_new_x("preserved");i_cal_parameter_set_xname(extra,"X-INSTANCE");i_cal_property_set_parameter(person,cn);i_cal_property_add_parameter(person,extra);
  g_assert_true(cwc_calendar_save_revision(client,exception,FALSE,E_CAL_OBJ_MOD_THIS,master_version->revision,NULL,&error));g_assert_no_error(error);
  g_autoptr(CwcEditVersion) occurrence=cwc_calendar_edit_version(client,exception,E_CAL_OBJ_MOD_THIS,NULL,&error);g_assert_no_error(error);i_cal_component_set_summary(occurrence->component,"Occurrence invitation");g_autoptr(CwcPending) one=prepare_scope(client,occurrence->component,FALSE,E_CAL_OBJ_MOD_THIS,CWC_MEETING_INVITE);apply(client,one,directory);explicit_delivery(one);
  g_clear_pointer(&master_version,cwc_edit_version_free);master_version=cwc_calendar_edit_version(client,initial,E_CAL_OBJ_MOD_ALL,NULL,&error);g_assert_no_error(error);g_assert_cmpstr(i_cal_component_get_summary(master_version->component),==,"Meeting backend");i_cal_component_set_summary(master_version->component,"Series invitation");g_autoptr(CwcPending) all=prepare(client,master_version->component,FALSE,CWC_MEETING_INVITE);apply(client,all,directory);explicit_delivery(all);
  g_clear_pointer(&occurrence,cwc_edit_version_free);occurrence=cwc_calendar_edit_version(client,exception,E_CAL_OBJ_MOD_THIS,NULL,&error);g_assert_no_error(error);g_assert_cmpstr(i_cal_component_get_summary(occurrence->component),==,"Occurrence invitation");attendee_state(occurrence->component,"other@example.test",I_CAL_PARTSTAT_NEEDSACTION,"Occurrence recipient");g_autoptr(ICalProperty) kept=i_cal_component_get_first_property(occurrence->component,I_CAL_ATTENDEE_PROPERTY);g_autofree gchar *kept_extra=i_cal_property_get_parameter_as_string(kept,"X-INSTANCE");g_assert_cmpstr(kept_extra,==,"preserved");
  g_clear_pointer(&master_version,cwc_edit_version_free);master_version=cwc_calendar_edit_version(client,initial,E_CAL_OBJ_MOD_ALL,NULL,&error);g_assert_no_error(error);g_assert_cmpstr(i_cal_component_get_summary(master_version->component),==,"Series invitation");
  g_autoptr(CwcPending) cancelled=prepare_scope(client,occurrence->component,FALSE,E_CAL_OBJ_MOD_THIS,CWC_MEETING_CANCEL);apply(client,cancelled,directory);explicit_delivery(cancelled);
  g_clear_pointer(&master_version,cwc_edit_version_free);master_version=cwc_calendar_edit_version(client,initial,E_CAL_OBJ_MOD_ALL,NULL,&error);g_assert_no_error(error);g_assert_cmpint(i_cal_component_get_status(master_version->component),!=,I_CAL_STATUS_CANCELLED);
  g_autoptr(ICalComponent) received=event("recurring-attendee-meeting",FALSE);g_autoptr(ICalProperty) received_rule=i_cal_property_new_from_string("RRULE:FREQ=DAILY;COUNT=4");i_cal_component_add_property(received,received_rule);g_assert_true(cwc_calendar_save_revision(client,received,TRUE,E_CAL_OBJ_MOD_ALL,NULL,NULL,&error));g_assert_no_error(error);
  g_autoptr(ICalComponent) slot=cwc_component_single_instance(received);i_cal_component_set_recurrenceid(slot,rid);i_cal_component_set_dtstart(slot,rid);i_cal_component_set_dtend(slot,end);
  g_autoptr(CwcEditVersion) received_slot=cwc_calendar_edit_version(client,slot,E_CAL_OBJ_MOD_THIS,NULL,&error);g_assert_no_error(error);g_set_object(&slot,received_slot->component);
  g_autoptr(CwcPending) accepted=prepare_scope(client,slot,FALSE,E_CAL_OBJ_MOD_THIS,CWC_MEETING_ACCEPT);apply(client,accepted,directory);explicit_delivery(accepted);
  g_autoptr(CwcEditVersion) received_master=cwc_calendar_edit_version(client,received,E_CAL_OBJ_MOD_ALL,NULL,&error);g_assert_no_error(error);attendee_state(received_master->component,"owner@example.test",I_CAL_PARTSTAT_NEEDSACTION,NULL);
  g_autoptr(CwcPending) tentative=prepare(client,received_master->component,FALSE,CWC_MEETING_TENTATIVE);apply(client,tentative,directory);explicit_delivery(tentative);
  g_autoptr(CwcEditVersion) received_one=cwc_calendar_edit_version(client,slot,E_CAL_OBJ_MOD_THIS,NULL,&error);g_assert_no_error(error);attendee_state(received_one->component,"owner@example.test",I_CAL_PARTSTAT_TENTATIVE,NULL);
  e_source_webdav_set_calendar_auto_schedule(webdav,automatic);
}

static void future_invitation(ECalClient *client,const gchar *directory) {
  g_autoptr(GError) error=NULL;fault("{}");
  g_autoptr(ICalComponent) initial=event("future-organizer-meeting",TRUE);
  g_autoptr(ICalProperty) rule=i_cal_property_new_from_string("RRULE:FREQ=DAILY;COUNT=6");i_cal_component_add_property(initial,rule);
  g_autoptr(CwcPending) invite=prepare(client,initial,TRUE,CWC_MEETING_INVITE);apply(client,invite,directory);
  g_autoptr(CwcEditVersion) master=cwc_calendar_edit_version(client,initial,E_CAL_OBJ_MOD_ALL,NULL,&error);g_assert_no_error(error);
  g_autoptr(ICalComponent) exception=cwc_component_single_instance(master->component);
  g_autoptr(ICalTime) rid=i_cal_time_new_from_string("20260305T090000Z"),end=i_cal_time_new_from_string("20260305T110000Z");
  i_cal_component_set_recurrenceid(exception,rid);i_cal_component_set_dtstart(exception,rid);i_cal_component_set_dtend(exception,end);i_cal_component_set_summary(exception,"Future exception");
  g_autoptr(ICalProperty) person=i_cal_component_get_first_property(exception,I_CAL_ATTENDEE_PROPERTY);
  g_autoptr(ICalParameter) cn=i_cal_parameter_new_cn("Future occurrence person"),local=i_cal_parameter_new_x("future-data");i_cal_parameter_set_xname(local,"X-INSTANCE");i_cal_property_set_parameter(person,cn);i_cal_property_add_parameter(person,local);
  g_assert_true(cwc_calendar_save_revision(client,exception,FALSE,E_CAL_OBJ_MOD_THIS,master->revision,NULL,&error));g_assert_no_error(error);
  g_autoptr(ICalComponent) slot=cwc_component_single_instance(initial);
  g_autoptr(ICalTime) cut=i_cal_time_new_from_string("20260303T090000Z"),cut_end=i_cal_time_new_from_string("20260303T100000Z");
  i_cal_component_set_recurrenceid(slot,cut);i_cal_component_set_dtstart(slot,cut);i_cal_component_set_dtend(slot,cut_end);
  g_autoptr(CwcEditVersion) version=cwc_calendar_edit_version(client,slot,E_CAL_OBJ_MOD_THIS_AND_FUTURE,NULL,&error);g_assert_no_error(error);
  i_cal_component_set_summary(version->component,"Future invitation");
  cwc_component_remove_properties(version->component,I_CAL_RRULE_PROPERTY);g_autoptr(ICalProperty) changed=i_cal_property_new_from_string("RRULE:FREQ=DAILY;COUNT=3");i_cal_component_add_property(version->component,changed);
  g_autoptr(ICalProperty) changed_person=i_cal_component_get_first_property(version->component,I_CAL_ATTENDEE_PROPERTY);g_autoptr(ICalParameter) role=i_cal_parameter_new_role(I_CAL_ROLE_OPTPARTICIPANT);i_cal_property_set_parameter(changed_person,role);
  g_autoptr(CwcPending) future=prepare_scope(client,version->component,FALSE,E_CAL_OBJ_MOD_THIS_AND_FUTURE,CWC_MEETING_INVITE);
  g_assert_true(cwc_outbox_store(directory,future,&error));g_assert_no_error(error);guint before=writes();
  fault("{\"drop_after_put\":true}");
  g_assert_false(cwc_pending_apply_in_store(client,future,directory,NULL,&error));g_assert_nonnull(error);g_clear_error(&error);g_assert_nonnull(future->split_plan);g_assert_cmpuint(writes(),==,before+1);
  g_autoptr(CwcPending) stored=cwc_outbox_read(directory,future->id,&error);g_assert_no_error(error);g_assert_cmpstr(stored->split_plan,==,future->split_plan);
  g_autoptr(GSubprocess) child=g_subprocess_new(G_SUBPROCESS_FLAGS_NONE,&error,program,"--replay",directory,future->id,NULL);g_assert_no_error(error);g_assert_true(g_subprocess_wait_check(child,NULL,&error));g_assert_no_error(error);
  g_assert_cmpuint(writes(),==,before+2);g_assert_true(cwc_pending_confirm(client,future,NULL,&error));g_assert_no_error(error);
  g_assert_true(cwc_pending_apply_in_store(client,future,directory,NULL,&error));g_assert_no_error(error);g_assert_cmpuint(writes(),==,before+2);explicit_deliveries(future,2);
  g_autoptr(CwcFamily) old=cwc_calendar_family_read(client,"future-organizer-meeting",NULL,&error),next=cwc_calendar_family_read(client,future->id,NULL,&error);g_assert_no_error(error);g_assert_cmpuint(old->family->len,==,1);g_assert_cmpuint(next->family->len,==,2);
  ICalComponent *next_master=NULL,*next_exception=NULL;
  for(guint i=0;i<next->family->len;i++) {ICalComponent *c=next->family->pdata[i];if(e_cal_util_component_is_instance(c)) next_exception=c;else next_master=c;}
  g_assert_nonnull(next_master);g_assert_nonnull(next_exception);g_assert_cmpstr(i_cal_component_get_summary(next_master),==,"Future invitation");g_assert_cmpstr(i_cal_component_get_summary(next_exception),==,"Future exception");
  g_autoptr(ICalProperty) related=i_cal_component_get_first_property(next_master,I_CAL_RELATEDTO_PROPERTY);g_assert_nonnull(related);g_assert_cmpstr(i_cal_property_get_relatedto(related),==,"future-organizer-meeting");
  g_autoptr(ICalProperty) kept=i_cal_component_get_first_property(next_exception,I_CAL_ATTENDEE_PROPERTY);g_autofree gchar *extra=i_cal_property_get_parameter_as_string(kept,"X-INSTANCE");g_assert_cmpstr(extra,==,"future-data");attendee_state(next_exception,"other@example.test",I_CAL_PARTSTAT_NEEDSACTION,"Future occurrence person");g_autoptr(ICalParameter) kept_role=i_cal_property_get_first_parameter(kept,I_CAL_ROLE_PARAMETER);g_assert_cmpint(i_cal_parameter_get_role(kept_role),==,I_CAL_ROLE_OPTPARTICIPANT);
  g_autoptr(ICalProperty) old_rule=i_cal_component_get_first_property(old->family->pdata[0],I_CAL_RRULE_PROPERTY);g_autoptr(ICalRecurrence) old_recur=i_cal_property_get_rrule(old_rule);g_assert_cmpint(i_cal_recurrence_get_count(old_recur),==,2);
  g_autoptr(ICalProperty) next_rule=i_cal_component_get_first_property(next_master,I_CAL_RRULE_PROPERTY);g_autoptr(ICalRecurrence) next_recur=i_cal_property_get_rrule(next_rule);g_assert_cmpint(i_cal_recurrence_get_count(next_recur),==,3);
  g_assert_true(cwc_outbox_remove(directory,future->id,future->generation,&error));g_assert_no_error(error);
}

static ICalComponent *at_day(ICalComponent *master,guint day) {
  ICalComponent *copy=cwc_component_single_instance(master);g_autofree gchar *a=g_strdup_printf("202603%02uT090000Z",day),*b=g_strdup_printf("202603%02uT100000Z",day);
  g_autoptr(ICalTime) start=i_cal_time_new_from_string(a),end=i_cal_time_new_from_string(b);i_cal_component_set_recurrenceid(copy,start);i_cal_component_set_dtstart(copy,start);i_cal_component_set_dtend(copy,end);return copy;
}
static void range_workflow(ECalClient *client,const gchar *directory,gboolean organizer) {
  g_autoptr(GError) error=NULL;fault("{}");g_autoptr(ICalComponent) initial=event(organizer ? "range-cancel-meeting":"range-reply-meeting",organizer);
  if(organizer) {g_autoptr(ICalProperty) org=i_cal_property_new_organizer("mailto:owner@example.test");i_cal_component_add_property(initial,org);}
  g_autoptr(ICalProperty) rule=i_cal_property_new_from_string("RRULE:FREQ=DAILY;COUNT=6");i_cal_component_add_property(initial,rule);
  g_assert_true(cwc_calendar_save_revision(client,initial,TRUE,E_CAL_OBJ_MOD_ALL,NULL,NULL,&error));g_assert_no_error(error);
  for(guint day=2;day<=6;day++) {
    if(day==3) continue;
    g_autoptr(CwcEditVersion) version=cwc_calendar_edit_version(client,initial,E_CAL_OBJ_MOD_ALL,NULL,&error);g_assert_no_error(error);
    g_autoptr(ICalComponent) exception=at_day(version->component,day);
    if(day==5) {
      i_cal_component_set_summary(exception,"Moved earlier but belongs to future");g_autoptr(ICalTime) start=i_cal_time_new_from_string("20260228T090000Z"),end=i_cal_time_new_from_string("20260228T110000Z");i_cal_component_set_dtstart(exception,start);i_cal_component_set_dtend(exception,end);
      g_autoptr(ICalProperty) person=i_cal_component_get_first_property(exception,I_CAL_ATTENDEE_PROPERTY);g_autoptr(ICalParameter) cn=i_cal_parameter_new_cn("Future local attendee"),extra=i_cal_parameter_new_x("keep");i_cal_parameter_set_xname(extra,"X-INSTANCE");i_cal_property_set_parameter(person,cn);i_cal_property_add_parameter(person,extra);
    }
    if(day==4) {g_autoptr(ICalProperty) id=i_cal_component_get_first_property(exception,I_CAL_RECURRENCEID_PROPERTY);g_autoptr(ICalParameter) range=i_cal_parameter_new_range(I_CAL_RANGE_THISANDFUTURE);i_cal_property_add_parameter(id,range);i_cal_component_set_location(exception,"Range boundary");}
    if(day==6) i_cal_component_set_status(exception,I_CAL_STATUS_CANCELLED);
    /* A complete resource write retains the supplied RANGE boundary. */
    g_autoptr(CwcFamily) family=cwc_calendar_family_read(client,i_cal_component_get_uid(initial),NULL,&error);g_assert_no_error(error);g_ptr_array_add(family->family,g_object_ref(exception));g_autoptr(ICalComponent) full=cwc_calendar_family_calendar(client,family->calendar,family->family);g_assert_true(cwc_calendar_family_write(client,i_cal_component_get_uid(initial),full,family->revision,NULL,&error));g_assert_no_error(error);
  }
  g_autoptr(ICalComponent) identity=at_day(initial,3);
  const CwcMeetingAction actions[]={CWC_MEETING_ACCEPT,CWC_MEETING_TENTATIVE,CWC_MEETING_DECLINE};
  for(guint pass=0;pass<(organizer ? 1:3);pass++) {
    g_autoptr(CwcEditVersion) selected=cwc_calendar_edit_version(client,identity,E_CAL_OBJ_MOD_THIS_AND_FUTURE,NULL,&error);g_assert_no_error(error);g_assert_nonnull(selected->component);
    g_autoptr(CwcPending) action=prepare_scope(client,selected->component,FALSE,E_CAL_OBJ_MOD_THIS_AND_FUTURE,organizer ? CWC_MEETING_CANCEL:actions[pass]);
    if(pass==0) {g_autoptr(ICalComponent) invalid=cwc_component_clone(action->draft);cwc_component_remove_properties(invalid,I_CAL_RRULE_PROPERTY);g_assert_false(cwc_meeting_validate_scope(invalid,action->base,action->meeting_identity,action->meeting_action,action->scope,&error));g_assert_nonnull(error);g_clear_error(&error);}
    guint count=writes();g_assert_true(cwc_outbox_store(directory,action,&error));g_assert_no_error(error);
    if(organizer || pass==2) {
      fault("{\"drop_after_put\":true}");cwc_pending_apply_in_store(client,action,directory,NULL,&error);g_clear_error(&error);g_assert_cmpuint(writes(),==,count+1);
      g_autoptr(GSubprocess) child=g_subprocess_new(G_SUBPROCESS_FLAGS_NONE,&error,program,"--replay",directory,action->id,NULL);g_assert_no_error(error);g_assert_true(g_subprocess_wait_check(child,NULL,&error));g_assert_no_error(error);
    } else {g_assert_true(cwc_pending_apply_in_store(client,action,directory,NULL,&error));g_assert_no_error(error);}
    g_assert_true(cwc_pending_confirm(client,action,NULL,&error));g_assert_no_error(error);g_assert_true(cwc_pending_apply_in_store(client,action,directory,NULL,&error));g_assert_no_error(error);g_assert_cmpuint(writes(),==,count+1);explicit_delivery(action);
    g_autoptr(CwcFamily) family=cwc_calendar_family_read(client,i_cal_component_get_uid(initial),NULL,&error);g_assert_no_error(error);g_assert_cmpuint(family->family->len,==,6);
    for(guint i=0;i<family->family->len;i++) {
      ICalComponent *component=family->family->pdata[i];g_autoptr(ICalTime) id=i_cal_component_get_recurrenceid(component);guint day=id && !i_cal_time_is_null_time(id) ? i_cal_time_get_day(id):0;
      if(day>=3 && organizer) g_assert_cmpint(i_cal_component_get_status(component),==,I_CAL_STATUS_CANCELLED);
      else if(day==6) g_assert_cmpint(i_cal_component_get_status(component),==,I_CAL_STATUS_CANCELLED);
      else if(!organizer) attendee_state(component,"owner@example.test",day<3 ? I_CAL_PARTSTAT_NEEDSACTION:pass==0 ? I_CAL_PARTSTAT_ACCEPTED:pass==1 ? I_CAL_PARTSTAT_TENTATIVE:I_CAL_PARTSTAT_DECLINED,NULL);
      else g_assert_cmpint(i_cal_component_get_status(component),!=,I_CAL_STATUS_CANCELLED);
      if(day==3 || day==4) {g_autoptr(ICalProperty) prop=i_cal_component_get_first_property(component,I_CAL_RECURRENCEID_PROPERTY);g_autoptr(ICalParameter) range=i_cal_property_get_first_parameter(prop,I_CAL_RANGE_PARAMETER);g_assert_nonnull(range);}
      if(day==5) {g_assert_cmpstr(i_cal_component_get_summary(component),==,"Moved earlier but belongs to future");g_autoptr(ICalProperty) person=i_cal_component_get_first_property(component,I_CAL_ATTENDEE_PROPERTY);g_autofree gchar *extra=i_cal_property_get_parameter_as_string(person,"X-INSTANCE");g_assert_cmpstr(extra,==,"keep");}
    }
    g_assert_true(cwc_outbox_remove(directory,action->id,action->generation,&error));g_assert_no_error(error);
  }
  if(organizer) {
    g_autoptr(CwcEditVersion) master=cwc_calendar_edit_version(client,initial,E_CAL_OBJ_MOD_ALL,NULL,&error);g_assert_no_error(error);g_autoptr(CwcPending) all=prepare(client,master->component,FALSE,CWC_MEETING_CANCEL);apply(client,all,directory);explicit_delivery(all);
    g_autoptr(CwcFamily) result=cwc_calendar_family_read(client,i_cal_component_get_uid(initial),NULL,&error);g_assert_no_error(error);for(guint i=0;i<result->family->len;i++) g_assert_cmpint(i_cal_component_get_status(result->family->pdata[i]),==,I_CAL_STATUS_CANCELLED);
  }
}

static void range_temporal(ECalClient *client,const gchar *directory,guint variant,gboolean cancel) {
  g_test_message("Temporal variant %u, cancel %d",variant,cancel);
  g_autoptr(GError) error=NULL;g_autofree gchar *uid=g_uuid_string_random();const gchar *parameter=variant==0 ? ";VALUE=DATE":variant==1 ? ";TZID=America/New_York":"";
  const gchar *start=variant==0 ? "20260307":"20260307T090000",*end=variant==0 ? "20260308":"20260307T100000",*cut=variant==0 ? "20260308":"20260308T090000",*cut_end=variant==0 ? "20260309":"20260308T100000";
  g_autofree gchar *wire=g_strdup_printf("BEGIN:VEVENT\r\nUID:%s\r\nDTSTART%s:%s\r\nDTEND%s:%s\r\nRRULE:FREQ=DAILY;COUNT=6\r\nSUMMARY:Temporal meeting\r\nORGANIZER:mailto:%s@example.test\r\nATTENDEE;PARTSTAT=NEEDS-ACTION:mailto:%s@example.test\r\nEND:VEVENT\r\n",uid,parameter,start,parameter,end,cancel ? "owner":"external",cancel ? "other":"owner");
  g_autoptr(ICalComponent) initial=i_cal_component_new_from_string(wire);e_cal_client_set_default_timezone(client,i_cal_timezone_get_builtin_timezone("America/New_York"));
  g_assert_true(cwc_calendar_save_revision(client,initial,TRUE,E_CAL_OBJ_MOD_ALL,NULL,NULL,&error));g_assert_no_error(error);
  g_autoptr(ICalComponent) identity=cwc_component_single_instance(initial);const ICalPropertyKind kinds[]={I_CAL_RECURRENCEID_PROPERTY,I_CAL_DTSTART_PROPERTY,I_CAL_DTEND_PROPERTY};
  for(guint i=0;i<3;i++) {cwc_component_remove_properties(identity,kinds[i]);g_autofree gchar *text=g_strdup_printf("%s%s:%s",i_cal_property_kind_to_string(kinds[i]),parameter,i==2 ? cut_end:cut);g_autoptr(ICalProperty) property=i_cal_property_new_from_string(text);i_cal_component_add_property(identity,property);}
  g_autoptr(CwcEditVersion) selected=cwc_calendar_edit_version(client,identity,E_CAL_OBJ_MOD_THIS_AND_FUTURE,NULL,&error);g_assert_no_error(error);g_assert_nonnull(selected->component);
  g_autoptr(CwcPending) pending=prepare_scope(client,selected->component,FALSE,E_CAL_OBJ_MOD_THIS_AND_FUTURE,cancel ? CWC_MEETING_CANCEL:CWC_MEETING_ACCEPT);apply(client,pending,directory);explicit_delivery(pending);
  g_autoptr(CwcFamily) family=cwc_calendar_family_read(client,uid,NULL,&error);g_assert_no_error(error);g_assert_cmpuint(family->family->len,==,2);
  ICalComponent *range=NULL,*master=NULL;for(guint i=0;i<family->family->len;i++) if(e_cal_util_component_is_instance(family->family->pdata[i])) range=family->family->pdata[i];else master=family->family->pdata[i];g_assert_nonnull(range);g_assert_nonnull(master);
  g_autoptr(ICalTime) recurrence=i_cal_component_get_recurrenceid(range);g_assert_cmpint(i_cal_time_is_date(recurrence),==,variant==0);g_assert_cmpint(i_cal_time_get_day(recurrence),==,8);
  if(cancel) {g_assert_cmpint(i_cal_component_get_status(range),==,I_CAL_STATUS_CANCELLED);g_assert_cmpint(i_cal_component_get_status(master),!=,I_CAL_STATUS_CANCELLED);}else {attendee_state(range,"owner@example.test",I_CAL_PARTSTAT_ACCEPTED,NULL);attendee_state(master,"owner@example.test",I_CAL_PARTSTAT_NEEDSACTION,NULL);}
  g_autoptr(GDateTime) from=g_date_time_new_utc(2026,3,6,0,0,0),to=g_date_time_new_utc(2026,3,15,0,0,0);g_autoptr(GPtrArray) all=cwc_calendar_query(client,g_date_time_to_unix(from),g_date_time_to_unix(to),NULL,&error);g_assert_no_error(error);guint found=0;
  for(guint i=0;i<all->len;i++) {CwcEvent *event=all->pdata[i];if(g_strcmp0(uid,i_cal_component_get_uid(event->component))) continue;found++;g_autoptr(ICalTime) value=i_cal_component_get_recurrenceid(event->component);guint day=i_cal_time_get_day(value);
    if(cancel) {if(day>=8) g_assert_cmpint(i_cal_component_get_status(event->component),==,I_CAL_STATUS_CANCELLED);else g_assert_cmpint(i_cal_component_get_status(event->component),!=,I_CAL_STATUS_CANCELLED);}
    else attendee_state(event->component,"owner@example.test",day>=8 ? I_CAL_PARTSTAT_ACCEPTED:I_CAL_PARTSTAT_NEEDSACTION,NULL);
  }
  g_assert_cmpuint(found,==,6);
  g_autoptr(CwcEditVersion) one=cwc_calendar_edit_version(client,identity,E_CAL_OBJ_MOD_THIS,NULL,&error);g_assert_no_error(error);g_assert_nonnull(one->component);
  if(cancel) i_cal_component_set_status(one->component,I_CAL_STATUS_CONFIRMED);
  g_autoptr(CwcPending) single=prepare_scope(client,one->component,FALSE,E_CAL_OBJ_MOD_THIS,cancel ? CWC_MEETING_INVITE:CWC_MEETING_DECLINE);apply(client,single,directory);explicit_delivery(single);
  g_clear_pointer(&family,cwc_family_free);family=cwc_calendar_family_read(client,uid,NULL,&error);g_assert_no_error(error);g_assert_cmpuint(family->family->len,==,3);
  for(guint i=0;i<family->family->len;i++) {
    ICalComponent *component=family->family->pdata[i];if(!e_cal_util_component_is_instance(component)) continue;
    g_autoptr(ICalTime) value=i_cal_component_get_recurrenceid(component);guint day=i_cal_time_get_day(value);g_assert_true(day==8 || day==9);
    g_autoptr(ICalProperty) id=i_cal_component_get_first_property(component,I_CAL_RECURRENCEID_PROPERTY);g_autoptr(ICalParameter) scope=i_cal_property_get_first_parameter(id,I_CAL_RANGE_PARAMETER);g_assert_cmpint(scope!=NULL,==,day==9);
    if(cancel) g_assert_cmpint(i_cal_component_get_status(component),==,day==8 ? I_CAL_STATUS_CONFIRMED:I_CAL_STATUS_CANCELLED);
    else attendee_state(component,"owner@example.test",day==8 ? I_CAL_PARTSTAT_DECLINED:I_CAL_PARTSTAT_ACCEPTED,NULL);
  }
  g_clear_pointer(&all,g_ptr_array_unref);all=cwc_calendar_query(client,g_date_time_to_unix(from),g_date_time_to_unix(to),NULL,&error);g_assert_no_error(error);found=0;
  for(guint i=0;i<all->len;i++) {CwcEvent *event=all->pdata[i];if(g_strcmp0(uid,i_cal_component_get_uid(event->component))) continue;found++;g_autoptr(ICalTime) value=i_cal_component_get_recurrenceid(event->component);guint day=i_cal_time_get_day(value);
    if(cancel) {if(day>=9) g_assert_cmpint(i_cal_component_get_status(event->component),==,I_CAL_STATUS_CANCELLED);else g_assert_cmpint(i_cal_component_get_status(event->component),!=,I_CAL_STATUS_CANCELLED);}
    else attendee_state(event->component,"owner@example.test",day==8 ? I_CAL_PARTSTAT_DECLINED:day>8 ? I_CAL_PARTSTAT_ACCEPTED:I_CAL_PARTSTAT_NEEDSACTION,NULL);
  }
  g_assert_cmpuint(found,==,6);
  ICalComponent *next_boundary=NULL;for(guint i=0;i<family->family->len;i++) {ICalComponent *component=family->family->pdata[i];if(!e_cal_util_component_is_instance(component)) continue;g_autoptr(ICalTime) rid=i_cal_component_get_recurrenceid(component);if(i_cal_time_get_day(rid)==9) next_boundary=component;}g_assert_nonnull(next_boundary);
  g_autoptr(CwcEditVersion) deletion=cwc_calendar_edit_version(client,next_boundary,E_CAL_OBJ_MOD_THIS,NULL,&error);g_assert_no_error(error);
  g_autoptr(CwcPending) remove=g_new0(CwcPending,1);remove->id=g_uuid_string_random();remove->calendar_uid=g_strdup(pending->calendar_uid);remove->scope=E_CAL_OBJ_MOD_THIS;remove->remove=TRUE;remove->base=cwc_component_clone(deletion->component);remove->draft=cwc_component_clone(deletion->component);remove->revision=g_strdup(deletion->revision);apply(client,remove,directory);
  g_clear_pointer(&family,cwc_family_free);family=cwc_calendar_family_read(client,uid,NULL,&error);g_assert_no_error(error);g_assert_cmpuint(family->family->len,==,3);
  g_clear_pointer(&all,g_ptr_array_unref);all=cwc_calendar_query(client,g_date_time_to_unix(from),g_date_time_to_unix(to),NULL,&error);g_assert_no_error(error);found=0;
  for(guint i=0;i<all->len;i++) {CwcEvent *event=all->pdata[i];if(g_strcmp0(uid,i_cal_component_get_uid(event->component))) continue;found++;g_autoptr(ICalTime) value=i_cal_component_get_recurrenceid(event->component);guint day=i_cal_time_get_day(value);g_assert_cmpuint(day,!=,9);
    if(cancel) {if(day>=10) g_assert_cmpint(i_cal_component_get_status(event->component),==,I_CAL_STATUS_CANCELLED);else g_assert_cmpint(i_cal_component_get_status(event->component),!=,I_CAL_STATUS_CANCELLED);}
    else attendee_state(event->component,"owner@example.test",day==8 ? I_CAL_PARTSTAT_DECLINED:day>8 ? I_CAL_PARTSTAT_ACCEPTED:I_CAL_PARTSTAT_NEEDSACTION,NULL);
  }
  g_assert_cmpuint(found,==,5);
  e_cal_client_set_default_timezone(client,i_cal_timezone_get_utc_timezone());
}

static void backend(void) {
  g_autoptr(GError) error=NULL; g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error); g_autoptr(ESource) source=cwc_calendar_create_dav(registry,"Meeting backend",g_getenv("CWC_TEST_DAV_URL"),g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD"),NULL,&error); g_assert_no_error(error); g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error); g_assert_no_error(error); g_autofree gchar *directory=g_dir_make_tmp("cwc-meeting-backend-XXXXXX",&error); g_assert_no_error(error);
  g_autoptr(ICalComponent) initial=event("organizer-meeting",TRUE); g_autoptr(CwcPending) invite=prepare(client,initial,TRUE,CWC_MEETING_INVITE); apply(client,invite,directory); g_assert_cmpuint(writes(),==,1);
  g_autoptr(CwcEditVersion) current=cwc_calendar_edit_version(client,invite->draft,E_CAL_OBJ_MOD_ALL,NULL,&error); g_assert_no_error(error); i_cal_component_set_summary(current->component,"Updated invitation"); g_autoptr(CwcPending) update=prepare(client,current->component,FALSE,CWC_MEETING_INVITE); apply(client,update,directory); g_assert_cmpuint(writes(),==,2);
  g_clear_pointer(&current,cwc_edit_version_free); current=cwc_calendar_edit_version(client,update->draft,E_CAL_OBJ_MOD_ALL,NULL,&error); g_assert_no_error(error); g_autoptr(CwcPending) cancel=prepare(client,current->component,FALSE,CWC_MEETING_CANCEL); apply(client,cancel,directory); g_assert_cmpuint(writes(),==,3);
  g_autoptr(ICalComponent) received=event("attendee-meeting",FALSE); g_assert_true(cwc_calendar_save_revision(client,received,TRUE,E_CAL_OBJ_MOD_ALL,NULL,NULL,&error)); g_assert_no_error(error);
  const CwcMeetingAction actions[]={CWC_MEETING_ACCEPT,CWC_MEETING_TENTATIVE,CWC_MEETING_DECLINE};
  for(guint k=0;k<3;k++) { g_clear_pointer(&current,cwc_edit_version_free); current=cwc_calendar_edit_version(client,received,E_CAL_OBJ_MOD_ALL,NULL,&error); g_assert_no_error(error); g_autoptr(CwcPending) reply=prepare(client,current->component,FALSE,actions[k]); apply(client,reply,directory); }
  g_clear_pointer(&current,cwc_edit_version_free); current=cwc_calendar_edit_version(client,received,E_CAL_OBJ_MOD_ALL,NULL,&error); g_assert_no_error(error);
  g_autoptr(CwcPending) unchanged_reply=prepare(client,current->component,FALSE,CWC_MEETING_DECLINE); guint unchanged_before=writes(); apply(client,unchanged_reply,directory); g_assert_cmpuint(writes(),==,unchanged_before+1);
  guint before=writes(); g_clear_pointer(&current,cwc_edit_version_free); current=cwc_calendar_edit_version(client,received,E_CAL_OBJ_MOD_ALL,NULL,&error); g_assert_no_error(error); g_autoptr(CwcPending) lost=prepare(client,current->component,FALSE,CWC_MEETING_ACCEPT); g_assert_true(cwc_outbox_store(directory,lost,&error)); g_assert_no_error(error); fault("{\"drop_after_put\":true,\"reply_on_put\":true}"); cwc_pending_apply(client,lost,NULL,&error); g_clear_error(&error); g_assert_cmpuint(writes(),==,before+1);
  g_autoptr(GSubprocess) child=g_subprocess_new(G_SUBPROCESS_FLAGS_NONE,&error,program,"--replay",directory,lost->id,NULL); g_assert_no_error(error); g_assert_true(g_subprocess_wait_check(child,NULL,&error)); g_assert_no_error(error); g_assert_cmpuint(writes(),==,before+1); g_assert_true(cwc_outbox_remove(directory,lost->id,lost->generation,&error)); g_assert_no_error(error);
  g_clear_pointer(&current,cwc_edit_version_free); current=cwc_calendar_edit_version(client,received,E_CAL_OBJ_MOD_ALL,NULL,&error); g_assert_no_error(error); g_autoptr(CwcPending) offline=prepare(client,current->component,FALSE,CWC_MEETING_DECLINE); g_assert_true(cwc_outbox_store(directory,offline,&error)); g_assert_no_error(error); control("stop"); g_assert_false(cwc_pending_apply(client,offline,NULL,&error)); g_assert_nonnull(error); cwc_pending_set_failure(offline,error); g_assert_false(offline->blocked); g_clear_error(&error); g_assert_true(cwc_outbox_store(directory,offline,&error)); g_assert_no_error(error); control("start");
  fault("{\"identity\":\"revoked@example.test\"}"); guint unchanged=writes(); g_assert_false(cwc_pending_apply(client,offline,NULL,&error)); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED); g_assert_cmpuint(writes(),==,unchanged); g_clear_error(&error); fault("{}"); g_assert_true(cwc_pending_apply(client,offline,NULL,&error)); g_assert_no_error(error); g_assert_true(cwc_outbox_remove(directory,offline->id,offline->generation,&error)); g_assert_no_error(error);
  /* Another attendee reply can change ETag while preserving Schedule-Tag,
   * either before our first read or between that read and the conditional PUT. */
  const gchar *race_faults[]={"{\"reply_on_report\":true,\"reply_status\":\"DECLINED\"}","{\"reply_on_put\":true,\"reply_status\":\"ACCEPTED\"}"};
  for(guint k=0;k<G_N_ELEMENTS(race_faults);k++) {
    g_clear_pointer(&current,cwc_edit_version_free); current=cwc_calendar_edit_version(client,received,E_CAL_OBJ_MOD_ALL,NULL,&error); g_assert_no_error(error); g_assert_nonnull(current->schedule_tag);
    g_autoptr(CwcPending) race=prepare(client,current->component,FALSE,k ? CWC_MEETING_DECLINE:CWC_MEETING_ACCEPT); fault(race_faults[k]); apply(client,race,directory); fault("{}");
    g_autoptr(CwcEditVersion) saved=cwc_calendar_edit_version(client,received,E_CAL_OBJ_MOD_ALL,NULL,&error); g_assert_no_error(error); g_assert_true(cwc_meeting_applied(race,saved->component));
    g_assert_cmpstr(saved->schedule_tag,!=,race->schedule_tag); g_assert_cmpstr(saved->revision,!=,race->revision);
    ICalProperty *person=i_cal_component_get_first_property(saved->component,I_CAL_ATTENDEE_PROPERTY); gboolean found=FALSE;
    while(person) { if(cwc_meeting_address_equal(i_cal_property_get_attendee(person),"other@example.test")) { g_autoptr(ICalParameter) status=i_cal_property_get_first_parameter(person,I_CAL_PARTSTAT_PARAMETER); g_assert_nonnull(status); g_assert_cmpint(i_cal_parameter_get_partstat(status),==,k ? I_CAL_PARTSTAT_ACCEPTED:I_CAL_PARTSTAT_DECLINED); found=TRUE; } g_object_unref(person); person=i_cal_component_get_next_property(saved->component,I_CAL_ATTENDEE_PROPERTY); } g_assert_true(found);
    g_autofree gchar *log=NULL; g_assert_true(g_file_get_contents(g_getenv("CWC_TEST_MEETING_LOG"),&log,NULL,NULL)); gchar **rows=g_strsplit(g_strchomp(log),"\n",-1); g_assert_nonnull(strstr(rows[g_strv_length(rows)-1],"\"etag_condition\": null")); g_assert_nonnull(strstr(rows[g_strv_length(rows)-1],"\"schedule_reply\": \"T\"")); g_strfreev(rows);
  }
  g_clear_pointer(&current,cwc_edit_version_free); current=cwc_calendar_edit_version(client,received,E_CAL_OBJ_MOD_ALL,NULL,&error); g_assert_no_error(error);
  g_autoptr(CwcPending) stale=prepare(client,current->component,FALSE,CWC_MEETING_TENTATIVE);
  g_autoptr(CwcFamily) changed=cwc_calendar_family_read(client,"attendee-meeting",NULL,&error); g_assert_no_error(error); g_autoptr(ICalComponent) root=i_cal_component_get_first_component(changed->calendar,I_CAL_VEVENT_COMPONENT); i_cal_component_set_summary(root,"Changed organizer details");
  g_assert_true(cwc_calendar_family_write(client,"attendee-meeting",changed->calendar,changed->revision,NULL,&error)); g_assert_no_error(error); guint stale_count=writes();
  g_assert_false(cwc_pending_apply(client,stale,NULL,&error)); g_assert_true(cwc_calendar_is_conflict(error)); g_clear_error(&error); g_assert_cmpuint(writes(),==,stale_count);
  /* Tags are optional, may occupy a separate successful propstat, and are
   * never accepted from failed propstat blocks. Invalid tags stop all writes. */
  const gchar *modes[]={"separate","missing","failed"};
  for(guint k=0;k<G_N_ELEMENTS(modes);k++) {
    g_autofree gchar *json=g_strdup_printf("{\"schedule_tag_mode\":\"%s\"}",modes[k]); fault(json);
    g_autoptr(CwcFamily) version=cwc_calendar_family_read(client,"attendee-meeting",NULL,&error); g_assert_no_error(error); g_assert_nonnull(version);
    g_assert_true(cwc_calendar_family_write(client,"attendee-meeting",version->calendar,version->revision,NULL,&error)); g_assert_no_error(error);
    g_autofree gchar *logged=NULL; g_assert_true(g_file_get_contents(g_getenv("CWC_TEST_MEETING_LOG"),&logged,NULL,NULL)); gchar **lines=g_strsplit(g_strchomp(logged),"\n",-1); const gchar *last=lines[g_strv_length(lines)-1];
    g_assert_nonnull(strstr(last,"\"etag_condition\": \""));
    g_assert_nonnull(strstr(last,"\"schedule_tag\": null"));
    if(k==0) g_assert_nonnull(version->schedule_tag); else g_assert_null(version->schedule_tag);
    g_strfreev(lines);
    g_autoptr(CwcEditVersion) optional_version=cwc_calendar_edit_version(client,received,E_CAL_OBJ_MOD_ALL,NULL,&error); g_assert_no_error(error);
    g_autoptr(CwcPending) optional=prepare(client,optional_version->component,FALSE,actions[k]);
    g_assert_cmpint(cwc_meeting_uses_tag(optional),==,k==0); apply(client,optional,directory);
    g_autofree gchar *request_log=NULL; g_assert_true(g_file_get_contents(g_getenv("CWC_TEST_MEETING_LOG"),&request_log,NULL,NULL)); gchar **requests=g_strsplit(g_strchomp(request_log),"\n",-1); const gchar *request=requests[g_strv_length(requests)-1];
    g_assert_nonnull(strstr(request,"\"schedule_reply\": \"T\""));
    g_assert_nonnull(strstr(request,k==0 ? "\"etag_condition\": null" : "\"schedule_tag\": null")); g_strfreev(requests);
  }
  const gchar *invalid_modes[]={"invalid","duplicate","unquoted","list","control","nested"};
  for(guint k=0;k<G_N_ELEMENTS(invalid_modes);k++) {
    g_autofree gchar *json=g_strdup_printf("{\"schedule_tag_mode\":\"%s\"}",invalid_modes[k]); fault(json); guint count=writes();
    g_autoptr(CwcFamily) bad=cwc_calendar_family_read(client,"attendee-meeting",NULL,&error); g_assert_null(bad); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA); g_clear_error(&error); g_assert_cmpuint(writes(),==,count);
  }
  fault("{}"); g_autoptr(CwcFamily) tagged=cwc_calendar_family_read(client,"attendee-meeting",NULL,&error); g_assert_no_error(error);
  fault("{\"schedule_tag_mode\":\"reject\"}"); guint count=writes();
  g_assert_false(cwc_calendar_family_write_scheduled(client,"attendee-meeting",tagged->calendar,tagged->schedule_tag,NULL,&error)); g_assert_true(cwc_calendar_is_conflict(error)); g_clear_error(&error); g_assert_cmpuint(writes(),==,count);
  g_assert_false(cwc_calendar_remove_revision(client,tagged->family->pdata[0],E_CAL_OBJ_MOD_ALL,tagged->revision,NULL,&error)); g_assert_true(cwc_calendar_is_conflict(error)); g_clear_error(&error); g_assert_cmpuint(writes(),==,count);
  fault("{}"); g_assert_true(cwc_calendar_remove_revision(client,tagged->family->pdata[0],E_CAL_OBJ_MOD_ALL,tagged->revision,NULL,&error)); g_assert_no_error(error);
  organizer_workflow(client,directory);
  recurring_workflow(client,directory);
  future_invitation(client,directory);
  range_workflow(client,directory,FALSE);
  range_workflow(client,directory,TRUE);
  for(guint variant=0;variant<3;variant++) {range_temporal(client,directory,variant,FALSE);range_temporal(client,directory,variant,TRUE);}
  g_autoptr(GDir) dir=g_dir_open(directory,0,&error); g_assert_no_error(error); const gchar *name; while((name=g_dir_read_name(dir))) { g_autofree gchar *path=g_build_filename(directory,name,NULL); g_assert_cmpint(g_unlink(path),==,0); } g_clear_pointer(&dir,g_dir_close); g_assert_cmpint(g_rmdir(directory),==,0);
}
int main(int argc,char **argv) { program=argv[0]; if(argc==4 && !g_strcmp0(argv[1],"--replay")) { g_autoptr(GError) error=NULL; g_autoptr(CwcPending) pending=cwc_outbox_read(argv[2],argv[3],&error); g_assert_no_error(error); g_assert_nonnull(pending); g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error); g_autoptr(ESource) source=e_source_registry_ref_source(registry,pending->calendar_uid); g_assert_nonnull(source); g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error); g_assert_no_error(error); gboolean applied=cwc_pending_apply_in_store(client,pending,argv[2],NULL,&error);if(error) g_printerr("Meeting replay: %s\n",error->message);g_assert_no_error(error);g_assert_true(applied); return 0; } g_test_init(&argc,&argv,NULL); g_test_add_func("/meeting-backend/automatic-scheduling-and-recovery",backend); return g_test_run(); }
