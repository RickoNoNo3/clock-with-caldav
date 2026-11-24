/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "calendar/meeting.h"
#include "calendar/revision.h"
#include "backends/outbox.h"
#include <glib/gstdio.h>
#include <string.h>
static const gchar *program;
static ICalComponent *fixture(void) { return i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:meeting-test\r\nDTSTAMP:20260101T000000Z\r\nSEQUENCE:4\r\nDTSTART:20260301T090000Z\r\nDTEND:20260301T100000Z\r\nSUMMARY:Meeting 中文\r\nORGANIZER;CN=Owner;SCHEDULE-AGENT=CLIENT:mailto:owner@example.test\r\nATTENDEE;CN=Other;ROLE=REQ-PARTICIPANT;PARTSTAT=ACCEPTED;X-KEEP=person:mailto:other@example.test\r\nATTENDEE;PARTSTAT=NEEDS-ACTION:mailto:third@example.test\r\nX-KEEP:event\r\nEND:VEVENT\r\n"); }
static void actions(void) {
  g_autoptr(GError) error=NULL; g_autoptr(ICalComponent) base=fixture(),invited=cwc_meeting_prepare(base,base,"owner@example.test",CWC_MEETING_INVITE,&error); g_assert_no_error(error); g_assert_nonnull(invited); g_assert_cmpint(i_cal_component_get_sequence(invited),==,4); g_autofree gchar *text=cwc_component_serialize(invited),*original=cwc_component_serialize(base); g_assert_nonnull(strstr(original,"SCHEDULE-AGENT=CLIENT")); g_assert_nonnull(strstr(text,"X-KEEP=person")); g_assert_nonnull(strstr(text,"PARTSTAT=NEEDS-ACTION"));
  g_autoptr(ICalComponent) cancelled=cwc_meeting_prepare(invited,invited,"mailto:OWNER@example.test",CWC_MEETING_CANCEL,&error); g_assert_no_error(error); g_assert_cmpint(i_cal_component_get_status(cancelled),==,I_CAL_STATUS_CANCELLED);
  const CwcMeetingAction replies[]={CWC_MEETING_ACCEPT,CWC_MEETING_TENTATIVE,CWC_MEETING_DECLINE}; const ICalParameterPartstat expected[]={I_CAL_PARTSTAT_ACCEPTED,I_CAL_PARTSTAT_TENTATIVE,I_CAL_PARTSTAT_DECLINED};
  for(guint k=0;k<3;k++) { g_autoptr(ICalComponent) reply=cwc_meeting_prepare(base,base,"other@example.test",replies[k],&error); g_assert_no_error(error); g_assert_nonnull(reply); g_autoptr(ICalProperty) person=i_cal_component_get_first_property(reply,I_CAL_ATTENDEE_PROPERTY); g_autoptr(ICalParameter) status=i_cal_property_get_first_parameter(person,I_CAL_PARTSTAT_PARAMETER); g_assert_cmpint(i_cal_parameter_get_partstat(status),==,expected[k]); g_assert_cmpint(i_cal_component_get_sequence(reply),==,4); }
  g_autoptr(ICalComponent) no_org=fixture(); cwc_component_remove_properties(no_org,I_CAL_ORGANIZER_PROPERTY); g_autoptr(ICalComponent) created=cwc_meeting_prepare(no_org,NULL,"owner@example.test",CWC_MEETING_INVITE,&error); g_assert_no_error(error); g_assert_nonnull(created);
}
static void invalid_actions(void) {
  g_autoptr(GError) error=NULL; g_autoptr(ICalComponent) base=fixture(); g_autoptr(ICalComponent) invalid=cwc_meeting_prepare(base,base,"outsider@example.test",CWC_MEETING_ACCEPT,&error); g_assert_null(invalid); g_assert_nonnull(error); g_clear_error(&error);
  invalid=cwc_meeting_prepare(base,base,"other@example.test",CWC_MEETING_INVITE,&error); g_assert_null(invalid); g_assert_nonnull(error); g_clear_error(&error);
  g_autoptr(ICalComponent) draft=fixture(); i_cal_component_set_summary(draft,"Changed by attendee"); invalid=cwc_meeting_prepare(draft,base,"other@example.test",CWC_MEETING_ACCEPT,&error); g_assert_null(invalid); g_assert_nonnull(error); g_clear_error(&error);
  g_clear_object(&draft); draft=fixture(); g_autoptr(ICalProperty) alarm_transp=i_cal_property_new_transp(I_CAL_TRANSP_TRANSPARENT); i_cal_component_add_property(draft,alarm_transp); invalid=cwc_meeting_prepare(draft,base,"other@example.test",CWC_MEETING_ACCEPT,&error); g_assert_no_error(error); g_assert_nonnull(invalid); g_clear_object(&invalid);
  i_cal_component_set_sequence(draft,5); invalid=cwc_meeting_prepare(draft,base,"other@example.test",CWC_MEETING_ACCEPT,&error); g_assert_null(invalid); g_assert_nonnull(error); g_clear_error(&error);
  g_clear_object(&draft); draft=fixture(); g_autoptr(ICalProperty) duplicate=i_cal_property_new_attendee("mailto:OTHER@example.test"); i_cal_component_add_property(draft,duplicate); invalid=cwc_meeting_prepare(draft,base,"owner@example.test",CWC_MEETING_INVITE,&error); g_assert_null(invalid); g_assert_nonnull(error); g_clear_error(&error);
  invalid=cwc_meeting_prepare(base,NULL,"other@example.test",CWC_MEETING_ACCEPT,&error); g_assert_null(invalid); g_assert_nonnull(error); g_clear_error(&error);
  invalid=cwc_meeting_prepare(base,NULL,"owner@example.test",CWC_MEETING_CANCEL,&error); g_assert_null(invalid); g_assert_nonnull(error);
}
static void delivery_status(void) {
  g_autoptr(GError) error=NULL; g_autoptr(ICalComponent) base=fixture(),draft=cwc_meeting_prepare(base,base,"owner@example.test",CWC_MEETING_INVITE,&error),server=cwc_component_clone(draft); g_assert_no_error(error);
  g_autoptr(ICalProperty) person=i_cal_component_get_first_property(server,I_CAL_ATTENDEE_PROPERTY); g_autoptr(ICalParameter) status=i_cal_parameter_new_schedulestatus("1.2"); i_cal_property_add_parameter(person,status); i_cal_property_remove_parameter_by_kind(person,I_CAL_SCHEDULEAGENT_PARAMETER); i_cal_component_set_sequence(server,5); g_assert_true(cwc_component_content_equal(draft,server)); g_assert_true(cwc_component_changes_applied(base,draft,server));
  g_autoptr(GPtrArray) first=g_ptr_array_new(),second=g_ptr_array_new(); g_ptr_array_add(first,draft); g_ptr_array_add(second,server); g_autofree gchar *before=cwc_family_revision(first),*after=cwc_family_revision(second); g_assert_cmpstr(before,!=,after);
  g_autoptr(ICalParameter) client=i_cal_parameter_new_scheduleagent(I_CAL_SCHEDULEAGENT_CLIENT); i_cal_property_add_parameter(person,client); g_autoptr(ICalComponent) prior=cwc_component_clone(server); g_autoptr(ICalParameter) updated=i_cal_property_get_first_parameter(person,I_CAL_SCHEDULESTATUS_PARAMETER); i_cal_parameter_set_schedulestatus(updated,"5.1"); g_assert_false(cwc_component_content_equal(prior,server));
}
static void reply_comparison(void) {
  g_autoptr(ICalComponent) base=fixture(), current=cwc_component_clone(base);
  g_autoptr(ICalProperty) person=i_cal_component_get_first_property(current,I_CAL_ATTENDEE_PROPERTY);
  g_autoptr(ICalParameter) status=i_cal_property_get_first_parameter(person,I_CAL_PARTSTAT_PARAMETER);
  i_cal_parameter_set_partstat(status,I_CAL_PARTSTAT_DECLINED);
  g_assert_true(cwc_meeting_scheduled_equal(base,current,"third@example.test"));
  g_assert_false(cwc_meeting_scheduled_equal(base,current,"other@example.test"));
  g_assert_false(cwc_component_content_equal(base,current));
  i_cal_component_set_summary(current,"Different meeting");
  g_assert_false(cwc_meeting_scheduled_equal(base,current,"third@example.test"));
  i_cal_component_set_summary(current,i_cal_component_get_summary(base));
  i_cal_component_set_uid(current,"different-uid"); g_assert_false(cwc_meeting_scheduled_equal(base,current,"third@example.test"));
  i_cal_component_set_uid(current,i_cal_component_get_uid(base));
  g_autoptr(ICalProperty) added=i_cal_property_new_attendee("mailto:added@example.test"); i_cal_component_add_property(current,added);
  g_assert_false(cwc_meeting_scheduled_equal(base,current,"third@example.test"));
  i_cal_component_remove_property(current,added);
  g_autoptr(ICalProperty) duplicate=i_cal_property_new_attendee("mailto:OTHER@example.test"); i_cal_component_add_property(current,duplicate);
  g_assert_false(cwc_meeting_scheduled_equal(base,current,"third@example.test"));
  i_cal_component_remove_property(current,duplicate);
  g_autoptr(ICalParameter) agent=i_cal_parameter_new_scheduleagent(I_CAL_SCHEDULEAGENT_CLIENT); i_cal_property_add_parameter(person,agent);
  g_assert_false(cwc_meeting_scheduled_equal(base,current,"third@example.test"));
}
static void tag_syntax(void) {
  const gchar *good[]={"\"\"","\"simple-123\"","\"café\""};
  const gchar *bad[]={NULL,"","unquoted","W/\"weak\"","\"one\", \"two\"","\"line\nbreak\"","\"with space\"","\"tab\t\""};
  for(guint i=0;i<G_N_ELEMENTS(good);i++) g_assert_true(cwc_meeting_tag_valid(good[i]));
  for(guint i=0;i<G_N_ELEMENTS(bad);i++) g_assert_false(cwc_meeting_tag_valid(bad[i]));
}
static void organizer_comparison(void) {
  g_autoptr(GError) error=NULL; g_autoptr(ICalComponent) raw=fixture(),base=cwc_meeting_prepare(raw,raw,"owner@example.test",CWC_MEETING_INVITE,&error); g_assert_no_error(error);
  g_autoptr(ICalComponent) draft=cwc_component_clone(base),server=cwc_component_clone(base);
  g_autoptr(ICalProperty) person=i_cal_component_get_first_property(server,I_CAL_ATTENDEE_PROPERTY); g_autoptr(ICalParameter) status=i_cal_property_get_first_parameter(person,I_CAL_PARTSTAT_PARAMETER); i_cal_parameter_set_partstat(status,I_CAL_PARTSTAT_DECLINED);
  g_assert_true(cwc_meeting_scheduled_equal(base,server,"owner@example.test")); g_assert_false(cwc_meeting_scheduled_equal(base,server,"outsider@example.test"));
  i_cal_component_set_summary(draft,"Organizer changes"); i_cal_component_set_summary(server,"Organizer changes"); i_cal_component_set_sequence(server,5);
  g_assert_true(cwc_meeting_scheduled_applied(base,draft,server,"owner@example.test"));
  g_autoptr(ICalProperty) added=i_cal_property_new_from_string("ATTENDEE;CN=Added;PARTSTAT=NEEDS-ACTION:mailto:added@example.test"); i_cal_component_add_property(draft,added); g_autoptr(ICalProperty) copy=cwc_property_clone(added); i_cal_component_add_property(server,copy);
  g_assert_true(cwc_meeting_attendee_edits_mergeable(base,draft,"owner@example.test")); g_assert_true(cwc_meeting_scheduled_applied(base,draft,server,"owner@example.test"));
  g_autoptr(ICalParameter) cn=i_cal_property_get_first_parameter(copy,I_CAL_CN_PARAMETER); i_cal_parameter_set_cn(cn,"Different"); g_assert_false(cwc_meeting_scheduled_applied(base,draft,server,"owner@example.test"));
  g_autoptr(ICalProperty) edited=i_cal_component_get_first_property(draft,I_CAL_ATTENDEE_PROPERTY); g_autoptr(ICalParameter) name=i_cal_property_get_first_parameter(edited,I_CAL_CN_PARAMETER); i_cal_parameter_set_cn(name,"Chosen by organizer");
  g_assert_false(cwc_meeting_attendee_edits_mergeable(base,draft,"owner@example.test"));
  g_autoptr(ICalProperty) own=i_cal_property_new_from_string("ATTENDEE;PARTSTAT=ACCEPTED:mailto:owner@example.test"); i_cal_component_add_property(base,own); g_autoptr(ICalComponent) self=cwc_component_clone(base); g_autoptr(ICalProperty) last=i_cal_component_get_first_property(self,I_CAL_ATTENDEE_PROPERTY);
  while(last && !cwc_meeting_address_equal(i_cal_property_get_attendee(last),"owner@example.test")) { g_object_unref(last); last=i_cal_component_get_next_property(self,I_CAL_ATTENDEE_PROPERTY); }
  g_assert_nonnull(last); g_autoptr(ICalParameter) participation=i_cal_property_get_first_parameter(last,I_CAL_PARTSTAT_PARAMETER); i_cal_parameter_set_partstat(participation,I_CAL_PARTSTAT_DECLINED); g_assert_false(cwc_meeting_scheduled_equal(base,self,"owner@example.test"));
}

static void scoped_people(void) {
  g_autoptr(GError) error=NULL;g_autoptr(ICalComponent) raw=fixture(),base=cwc_meeting_prepare(raw,raw,"owner@example.test",CWC_MEETING_INVITE,&error);g_assert_no_error(error);
  g_autoptr(ICalComponent) original=cwc_component_clone(base);g_autoptr(ICalProperty) person=i_cal_component_get_first_property(original,I_CAL_ATTENDEE_PROPERTY),org=i_cal_component_get_first_property(original,I_CAL_ORGANIZER_PROPERTY);
  g_autoptr(ICalParameter) cn=i_cal_parameter_new_cn("Occurrence person"),org_cn=i_cal_parameter_new_cn("Occurrence organizer"),local=i_cal_parameter_new_x("keep");i_cal_parameter_set_xname(local,"X-LOCAL");i_cal_property_set_parameter(person,cn);i_cal_property_add_parameter(person,local);i_cal_property_set_parameter(org,org_cn);
  g_autoptr(ICalComponent) input=cwc_component_clone(base);g_autoptr(ICalProperty) changed=i_cal_component_get_first_property(input,I_CAL_ATTENDEE_PROPERTY);g_autoptr(ICalParameter) role=i_cal_parameter_new_role(I_CAL_ROLE_OPTPARTICIPANT);i_cal_property_set_parameter(changed,role);i_cal_property_remove_parameter_by_name(changed,"X-KEEP");
  g_autoptr(ICalComponent) draft=cwc_meeting_prepare(input,base,"owner@example.test",CWC_MEETING_INVITE,&error);g_assert_no_error(error);
  g_autoptr(ICalComponent) target=cwc_component_merge_changes(base,draft,original),merged=cwc_meeting_apply_people_delta(target,original,base,draft,"owner@example.test",CWC_MEETING_INVITE,&error);g_assert_no_error(error);g_assert_nonnull(merged);
  g_autoptr(ICalProperty) result=i_cal_component_get_first_property(merged,I_CAL_ATTENDEE_PROPERTY),result_org=i_cal_component_get_first_property(merged,I_CAL_ORGANIZER_PROPERTY);
  g_autofree gchar *name=i_cal_property_get_parameter_as_string(result,"CN"),*extra=i_cal_property_get_parameter_as_string(result,"X-LOCAL"),*removed=i_cal_property_get_parameter_as_string(result,"X-KEEP"),*organization=i_cal_property_get_parameter_as_string(result_org,"CN");
  g_assert_cmpstr(name,==,"Occurrence person");g_assert_cmpstr(extra,==,"keep");g_assert_null(removed);g_assert_cmpstr(organization,==,"Occurrence organizer");g_autoptr(ICalParameter) changed_role=i_cal_property_get_first_parameter(result,I_CAL_ROLE_PARAMETER);g_assert_cmpint(i_cal_parameter_get_role(changed_role),==,I_CAL_ROLE_OPTPARTICIPANT);
  g_autoptr(ICalComponent) reply=cwc_meeting_prepare(base,base,"other@example.test",CWC_MEETING_ACCEPT,&error);g_assert_no_error(error);
  g_autoptr(ICalComponent) generic=cwc_component_merge_changes(base,reply,original),accepted=cwc_meeting_apply_people_delta(generic,original,base,reply,"other@example.test",CWC_MEETING_ACCEPT,&error);g_assert_no_error(error);g_assert_nonnull(accepted);
  g_autoptr(ICalComponent) aliased=cwc_meeting_apply_people_delta(reply,base,base,reply,"other@example.test",CWC_MEETING_ACCEPT,&error);g_assert_no_error(error);g_assert_cmpint(i_cal_component_count_properties(aliased,I_CAL_ATTENDEE_PROPERTY),==,2);
  g_autoptr(ICalProperty) own=i_cal_component_get_first_property(accepted,I_CAL_ATTENDEE_PROPERTY);g_autofree gchar *reply_name=i_cal_property_get_parameter_as_string(own,"CN"),*reply_extra=i_cal_property_get_parameter_as_string(own,"X-LOCAL");g_assert_cmpstr(reply_name,==,"Occurrence person");g_assert_cmpstr(reply_extra,==,"keep");g_autoptr(ICalParameter) state=i_cal_property_get_first_parameter(own,I_CAL_PARTSTAT_PARAMETER);g_assert_cmpint(i_cal_parameter_get_partstat(state),==,I_CAL_PARTSTAT_ACCEPTED);
}

static void pending(void) {
  g_autoptr(GError) error=NULL; g_autofree gchar *directory=g_dir_make_tmp("cwc-meeting-XXXXXX",&error); g_assert_no_error(error); g_autoptr(CwcPending) item=g_new0(CwcPending,1); item->calendar_uid=g_strdup("source"); item->revision=g_strdup("revision"); item->scope=E_CAL_OBJ_MOD_ALL; item->base=fixture(); item->meeting_identity=g_strdup("owner@example.test"); item->meeting_action=CWC_MEETING_INVITE; item->draft=cwc_meeting_prepare(item->base,item->base,item->meeting_identity,item->meeting_action,&error); g_assert_no_error(error); g_assert_true(cwc_outbox_store(directory,item,&error)); g_assert_no_error(error);
  g_autoptr(CwcPending) read=cwc_outbox_read(directory,item->id,&error); g_assert_no_error(error); g_assert_cmpint(read->meeting_action,==,CWC_MEETING_INVITE); g_assert_cmpstr(read->meeting_identity,==,item->meeting_identity); g_assert_true(cwc_component_content_equal(read->draft,item->draft));
  g_autoptr(GSubprocess) child=g_subprocess_new(G_SUBPROCESS_FLAGS_NONE,&error,program,"--read-pending",directory,item->id,NULL); g_assert_no_error(error); g_assert_true(g_subprocess_wait_check(child,NULL,&error)); g_assert_no_error(error);
  g_autofree gchar *name=g_strconcat(item->id,".ini",NULL),*path=g_build_filename(directory,name,NULL); g_autoptr(GKeyFile) file=g_key_file_new(); g_assert_true(g_key_file_load_from_file(file,path,G_KEY_FILE_NONE,&error)); g_assert_no_error(error); g_assert_cmpint(g_key_file_get_integer(file,"Operation","format",NULL),==,4);
  item->schedule_tag=g_strdup("\"original-scheduling-version\""); g_assert_true(cwc_outbox_store(directory,item,&error)); g_assert_no_error(error);
  g_clear_pointer(&read,cwc_pending_free); read=cwc_outbox_read(directory,item->id,&error); g_assert_no_error(error); g_assert_cmpstr(read->schedule_tag,==,item->schedule_tag);
  g_clear_object(&child); child=g_subprocess_new(G_SUBPROCESS_FLAGS_NONE,&error,program,"--read-tagged",directory,item->id,NULL); g_assert_no_error(error); g_assert_true(g_subprocess_wait_check(child,NULL,&error)); g_assert_no_error(error);
  g_assert_true(g_key_file_load_from_file(file,path,G_KEY_FILE_NONE,&error)); g_assert_no_error(error); g_assert_cmpint(g_key_file_get_integer(file,"Operation","format",NULL),==,5);
  g_key_file_set_integer(file,"Operation","format",4); g_assert_true(g_key_file_save_to_file(file,path,&error)); g_assert_no_error(error);
  g_clear_pointer(&read,cwc_pending_free); read=cwc_outbox_read(directory,item->id,&error); g_assert_null(read); g_assert_nonnull(error); g_clear_error(&error);
  g_key_file_set_integer(file,"Operation","format",1); g_assert_true(g_key_file_save_to_file(file,path,&error)); g_assert_no_error(error); g_clear_pointer(&read,cwc_pending_free); read=cwc_outbox_read(directory,item->id,&error); g_assert_null(read); g_assert_nonnull(error); g_clear_error(&error);
  item->meeting_action=CWC_MEETING_NONE; g_assert_false(cwc_outbox_store(directory,item,&error)); g_assert_nonnull(error); g_clear_error(&error);
  g_autoptr(GDir) dir=g_dir_open(directory,0,&error); g_assert_no_error(error); const gchar *entry; while((entry=g_dir_read_name(dir))) { g_autofree gchar *tmp=g_build_filename(directory,entry,NULL); g_assert_cmpint(g_unlink(tmp),==,0); } g_clear_pointer(&dir,g_dir_close); g_assert_cmpint(g_rmdir(directory),==,0);
}
int main(int argc,char **argv) { program=argv[0]; if(argc==4 && (!g_strcmp0(argv[1],"--read-pending") || !g_strcmp0(argv[1],"--read-tagged"))) { g_autoptr(GError) error=NULL; g_autoptr(CwcPending) item=cwc_outbox_read(argv[2],argv[3],&error); g_assert_no_error(error); g_assert_nonnull(item); g_assert_cmpint(item->meeting_action,==,CWC_MEETING_INVITE); g_assert_cmpstr(item->meeting_identity,==,"owner@example.test"); if(!g_strcmp0(argv[1],"--read-tagged")) g_assert_cmpstr(item->schedule_tag,==,"\"original-scheduling-version\""); return 0; } g_test_init(&argc,&argv,NULL); g_test_add_func("/meeting/reply-comparison",reply_comparison); g_test_add_func("/meeting/tag-syntax",tag_syntax); g_test_add_func("/meeting/organizer-comparison",organizer_comparison); g_test_add_func("/meeting/actions",actions); g_test_add_func("/meeting/invalid-and-personal",invalid_actions); g_test_add_func("/meeting/delivery-status",delivery_status); g_test_add_func("/meeting/pending-format",pending);g_test_add_func("/meeting/scoped-participant-parameters",scoped_people); return g_test_run(); }
