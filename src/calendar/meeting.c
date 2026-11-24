/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "calendar/meeting.h"
#include "calendar/people.h"
#include "calendar/revision.h"
#include <glib/gi18n-lib.h>
#include <string.h>
static gchar *address(const gchar *text) {
  const gchar *fields[CWC_PERSON_FIELDS]={0}; fields[CWC_PERSON_ADDRESS]=text; g_autoptr(ICalProperty) person=cwc_person_build(NULL,FALSE,fields,NULL); return person ? g_strdup(i_cal_property_get_attendee(person)):NULL;
}
gboolean cwc_meeting_address_equal(const gchar *left,const gchar *right) {
  g_autofree gchar *a=address(left),*b=address(right); if(!a || !b) return FALSE;
  if(!g_ascii_strncasecmp(a,"mailto:",7) && !g_ascii_strncasecmp(b,"mailto:",7)) { g_autofree gchar *x=g_uri_unescape_string(a+7,NULL),*y=g_uri_unescape_string(b+7,NULL); return x && y && !g_ascii_strcasecmp(x,y); }
  return !g_strcmp0(a,b);
}
static gboolean invalid(GError **error,const gchar *message) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,message); return FALSE; }
void cwc_meeting_strip_delivery_status(ICalProperty *property) {
  ICalPropertyKind kind=i_cal_property_isa(property); if(kind!=I_CAL_ORGANIZER_PROPERTY && kind!=I_CAL_ATTENDEE_PROPERTY) return;
  g_autoptr(ICalParameter) agent=i_cal_property_get_first_parameter(property,I_CAL_SCHEDULEAGENT_PARAMETER),extra=i_cal_property_get_next_parameter(property,I_CAL_SCHEDULEAGENT_PARAMETER);
  if(extra || (agent && i_cal_parameter_get_scheduleagent(agent)!=I_CAL_SCHEDULEAGENT_SERVER)) return;
  i_cal_property_remove_parameter_by_kind(property,I_CAL_SCHEDULESTATUS_PARAMETER);
  if(agent) i_cal_property_remove_parameter_by_kind(property,I_CAL_SCHEDULEAGENT_PARAMETER);
}
static void server(ICalProperty *person) {
  i_cal_property_remove_parameter_by_kind(person,I_CAL_SCHEDULEAGENT_PARAMETER); g_autoptr(ICalParameter) agent=i_cal_parameter_new_scheduleagent(I_CAL_SCHEDULEAGENT_SERVER); i_cal_property_add_parameter(person,agent);
  i_cal_property_remove_parameter_by_kind(person,I_CAL_SCHEDULESTATUS_PARAMETER);
}
void cwc_meeting_use_server(ICalComponent *component) {
  const ICalPropertyKind kinds[]={I_CAL_ORGANIZER_PROPERTY,I_CAL_ATTENDEE_PROPERTY};
  for(guint k=0;k<G_N_ELEMENTS(kinds);k++) {
    ICalProperty *person=i_cal_component_get_first_property(component,kinds[k]);
    while(person) {server(person);g_object_unref(person);person=i_cal_component_get_next_property(component,kinds[k]);}
  }
}
static ICalParameterPartstat partstat(CwcMeetingAction action) {
  return action==CWC_MEETING_ACCEPT ? I_CAL_PARTSTAT_ACCEPTED:action==CWC_MEETING_TENTATIVE ? I_CAL_PARTSTAT_TENTATIVE:I_CAL_PARTSTAT_DECLINED;
}
static ICalProperty *own_attendee(ICalComponent *component,const gchar *actor,guint *matches) {
  ICalProperty *found=NULL,*person=i_cal_component_get_first_property(component,I_CAL_ATTENDEE_PROPERTY); *matches=0;
  while(person) { if(cwc_meeting_address_equal(actor,i_cal_property_get_attendee(person))) { (*matches)++; g_set_object(&found,person); } g_object_unref(person); person=i_cal_component_get_next_property(component,I_CAL_ATTENDEE_PROPERTY); } return found;
}
static void reply_invariants(ICalComponent *component,const gchar *actor) {
  const ICalPropertyKind personal[]={I_CAL_TRANSP_PROPERTY,I_CAL_PERCENTCOMPLETE_PROPERTY,I_CAL_COMPLETED_PROPERTY,I_CAL_CREATED_PROPERTY,I_CAL_DTSTAMP_PROPERTY,I_CAL_LASTMODIFIED_PROPERTY};
  for(guint k=0;k<G_N_ELEMENTS(personal);k++) cwc_component_remove_properties(component,personal[k]);
  ICalComponent *alarm;
  while((alarm=i_cal_component_get_first_component(component,I_CAL_VALARM_COMPONENT))) { i_cal_component_remove_component(component,alarm); g_object_unref(alarm); }
  g_autoptr(ICalProperty) organizer=i_cal_component_get_first_property(component,I_CAL_ORGANIZER_PROPERTY); if(organizer) { i_cal_property_remove_parameter_by_kind(organizer,I_CAL_SCHEDULEAGENT_PARAMETER); i_cal_property_remove_parameter_by_kind(organizer,I_CAL_SCHEDULESTATUS_PARAMETER); }
  guint matches; g_autoptr(ICalProperty) own=own_attendee(component,actor,&matches); if(own && matches==1) i_cal_property_remove_parameter_by_kind(own,I_CAL_PARTSTAT_PARAMETER);
}
static gboolean server_agent(ICalProperty *person) {
  g_autoptr(ICalParameter) value=i_cal_property_get_first_parameter(person,I_CAL_SCHEDULEAGENT_PARAMETER),extra=i_cal_property_get_next_parameter(person,I_CAL_SCHEDULEAGENT_PARAMETER);
  return !extra && (!value || i_cal_parameter_get_scheduleagent(value)==I_CAL_SCHEDULEAGENT_SERVER);
}
gboolean cwc_meeting_validate(ICalComponent *component,ICalComponent *base,const gchar *actor,CwcMeetingAction action,GError **error) {
  if(action<CWC_MEETING_INVITE || action>CWC_MEETING_CANCEL || !actor || !*actor) return invalid(error,_("Choose a meeting action and calendar identity"));
  if(!cwc_component_validate(component,error) || (base && !cwc_component_validate(base,error))) return FALSE;
  if(base) { g_autofree gchar *before=cwc_component_rid(base),*after=cwc_component_rid(component); if(g_strcmp0(i_cal_component_get_uid(base),i_cal_component_get_uid(component)) || g_strcmp0(before,after)) return invalid(error,_("A meeting action keeps the event and recurrence identifiers")); }
  if(i_cal_component_count_properties(component,I_CAL_ORGANIZER_PROPERTY)!=1) return invalid(error,_("A meeting requires one organizer"));
  g_autoptr(ICalProperty) organizer=i_cal_component_get_first_property(component,I_CAL_ORGANIZER_PROPERTY); g_autofree gchar *org=address(i_cal_property_get_organizer(organizer)),*identity=address(actor); if(!org || !identity) return invalid(error,_("Choose a valid calendar identity"));
  if(!server_agent(organizer)) return invalid(error,_("This meeting action requires server scheduling for its recipients"));
  guint count=0,others=0; g_autoptr(GPtrArray) addresses=g_ptr_array_new_with_free_func(g_free); ICalProperty *person=i_cal_component_get_first_property(component,I_CAL_ATTENDEE_PROPERTY);
  while(person) {
    if((action==CWC_MEETING_INVITE || action==CWC_MEETING_CANCEL) && !server_agent(person)) { g_object_unref(person); return invalid(error,_("This meeting action requires server scheduling for its recipients")); }
    gchar *value=address(i_cal_property_get_attendee(person)); g_object_unref(person); if(!value) return invalid(error,_("Each meeting attendee requires a valid calendar address"));
    gboolean duplicate=FALSE; for(guint k=0;k<addresses->len;k++) if(cwc_meeting_address_equal(value,addresses->pdata[k])) duplicate=TRUE;
    if(duplicate) { g_free(value); return invalid(error,_("Merge duplicate attendee addresses before scheduling this meeting")); }
    g_ptr_array_add(addresses,value); count++; if(!cwc_meeting_address_equal(value,actor)) others++; person=i_cal_component_get_next_property(component,I_CAL_ATTENDEE_PROPERTY);
  }
  if(!count) return invalid(error,_("Add at least one attendee to the meeting"));
  if(action==CWC_MEETING_INVITE || action==CWC_MEETING_CANCEL) {
    if(action==CWC_MEETING_INVITE && i_cal_component_get_status(component)==I_CAL_STATUS_CANCELLED) return invalid(error,_("Restore the meeting status before preparing an invitation"));
    if(action==CWC_MEETING_CANCEL && !base) return invalid(error,_("Save the meeting before preparing its cancellation"));
    if(!cwc_meeting_address_equal(org,actor)) return invalid(error,_("Use the organizer's calendar identity for invitations and cancellation"));
    if(!others) return invalid(error,_("Add an attendee other than the organizer"));
    if(base && i_cal_component_count_properties(base,I_CAL_ORGANIZER_PROPERTY)) { g_autoptr(ICalProperty) before=i_cal_component_get_first_property(base,I_CAL_ORGANIZER_PROPERTY); if(!cwc_meeting_address_equal(org,i_cal_property_get_organizer(before))) return invalid(error,_("An existing meeting keeps its organizer")); }
    if(action==CWC_MEETING_CANCEL && i_cal_component_get_status(component)!=I_CAL_STATUS_CANCELLED) return invalid(error,_("Meeting cancellation requires cancelled status"));
  } else {
    if(!base) return invalid(error,_("Save the received meeting before preparing a reply"));
    if(i_cal_component_get_status(component)==I_CAL_STATUS_CANCELLED) return invalid(error,_("The organizer must update this cancelled meeting before a reply"));
    if(cwc_meeting_address_equal(org,actor)) return invalid(error,_("Use an attendee's calendar identity to reply"));
    guint matches; g_autoptr(ICalProperty) own=own_attendee(component,actor,&matches);
    if(!own || matches!=1) return invalid(error,_("This calendar identity is not a meeting attendee"));
    g_autoptr(ICalParameter) status=i_cal_property_get_first_parameter(own,I_CAL_PARTSTAT_PARAMETER),extra=i_cal_property_get_next_parameter(own,I_CAL_PARTSTAT_PARAMETER);
    if(!status || extra || i_cal_parameter_get_partstat(status)!=partstat(action)) return invalid(error,_("The participation status does not match the prepared reply"));
    g_autoptr(ICalComponent) before=cwc_component_clone(base),after=cwc_component_clone(component); reply_invariants(before,actor); reply_invariants(after,actor);
    /* SEQUENCE belongs to the organizer even though ordinary save receipts
     * allow the server to update scheduling metadata. */
    if(i_cal_component_get_sequence(base)!=i_cal_component_get_sequence(component) || !cwc_component_content_equal(before,after)) return invalid(error,_("A reply keeps the organizer's meeting details; review other unsaved changes first"));
  }
  return TRUE;
}
gboolean cwc_meeting_validate_scope(ICalComponent *component,ICalComponent *base,const gchar *actor,CwcMeetingAction action,ECalObjModType scope,GError **error) {
  if(!cwc_meeting_validate(component,base,actor,action,error)) return FALSE;
  if(scope!=E_CAL_OBJ_MOD_THIS_AND_FUTURE) return TRUE;
  if(!base || !e_cal_util_component_is_instance(component)) return invalid(error,_("Select a recurring occurrence to split the series"));
  if(action!=CWC_MEETING_INVITE) {
    g_autoptr(ICalComponent) before=i_cal_component_new(I_CAL_VEVENT_COMPONENT),after=i_cal_component_new(I_CAL_VEVENT_COMPONENT);
    ICalComponent *sources[]={base,component},*targets[]={before,after};
    const ICalPropertyKind kinds[]={I_CAL_RRULE_PROPERTY,I_CAL_RDATE_PROPERTY,I_CAL_EXRULE_PROPERTY,I_CAL_EXDATE_PROPERTY};
    for(guint i=0;i<2;i++) for(guint k=0;k<G_N_ELEMENTS(kinds);k++) {
      ICalProperty *p=i_cal_component_get_first_property(sources[i],kinds[k]);
      while(p) {g_autoptr(ICalProperty) copy=cwc_property_clone(p);i_cal_component_add_property(targets[i],copy);g_object_unref(p);p=i_cal_component_get_next_property(sources[i],kinds[k]);}
    }
    if(!cwc_component_content_equal(before,after)) return invalid(error,_("Choose an invitation to change the recurrence rule"));
  }
  return TRUE;
}
ICalComponent *cwc_meeting_prepare(ICalComponent *component,ICalComponent *base,const gchar *actor,CwcMeetingAction action,GError **error) {
  if(!component || action<CWC_MEETING_INVITE || action>CWC_MEETING_CANCEL) { invalid(error,_("Choose a meeting action and calendar identity")); return NULL; }
  g_autoptr(ICalComponent) copy=cwc_component_clone(component);
  if(action==CWC_MEETING_INVITE && !i_cal_component_count_properties(copy,I_CAL_ORGANIZER_PROPERTY)) { g_autofree gchar *uri=address(actor); if(!uri) { invalid(error,_("Choose a valid calendar identity")); return NULL; } g_autoptr(ICalProperty) org=i_cal_property_new_organizer(uri); i_cal_component_add_property(copy,org); }
  g_autoptr(ICalProperty) organizer=i_cal_component_get_first_property(copy,I_CAL_ORGANIZER_PROPERTY); if(organizer) server(organizer);
  if(action==CWC_MEETING_INVITE || action==CWC_MEETING_CANCEL) {
    ICalProperty *person=i_cal_component_get_first_property(copy,I_CAL_ATTENDEE_PROPERTY); while(person) { server(person); if(action==CWC_MEETING_INVITE && !cwc_meeting_address_equal(actor,i_cal_property_get_attendee(person))) { i_cal_property_remove_parameter_by_kind(person,I_CAL_PARTSTAT_PARAMETER); g_autoptr(ICalParameter) status=i_cal_parameter_new_partstat(I_CAL_PARTSTAT_NEEDSACTION); i_cal_property_add_parameter(person,status); } g_object_unref(person); person=i_cal_component_get_next_property(copy,I_CAL_ATTENDEE_PROPERTY); }
    if(action==CWC_MEETING_CANCEL) i_cal_component_set_status(copy,I_CAL_STATUS_CANCELLED);
  } else {
    guint matches; g_autoptr(ICalProperty) own=own_attendee(copy,actor,&matches); if(own && matches==1) { i_cal_property_remove_parameter_by_kind(own,I_CAL_PARTSTAT_PARAMETER); g_autoptr(ICalParameter) status=i_cal_parameter_new_partstat(partstat(action)); i_cal_property_add_parameter(own,status); }
  }
  if(!cwc_meeting_validate(copy,base,actor,action,error)) return NULL;
  return g_steal_pointer(&copy);
}


static gchar *parameter_name(ICalParameter *parameter) {
  g_autofree gchar *wire=i_cal_parameter_as_ical_string(parameter);const gchar *end=wire ? strchr(wire,'='):NULL;
  return end ? g_ascii_strup(wire,end-wire):NULL;
}
static gchar *parameter_values(ICalProperty *property,const gchar *name) {
  GString *value=g_string_new(NULL);
  ICalParameter *p=property ? i_cal_property_get_first_parameter(property,I_CAL_ANY_PARAMETER):NULL;
  while(p) {g_autofree gchar *key=parameter_name(p);if(!g_strcmp0(key,name)) {g_autofree gchar *wire=i_cal_parameter_as_ical_string(p);const gchar *data=strchr(wire,'=')+1;g_string_append_printf(value,"%zu:%s",strlen(data),data);}g_object_unref(p);p=i_cal_property_get_next_parameter(property,I_CAL_ANY_PARAMETER);}
  return g_string_free(value,FALSE);
}
static void parameter_delta(ICalProperty *target,ICalProperty *before,ICalProperty *after) {
  g_autoptr(GHashTable) names=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);ICalProperty *sides[]={before,after};
  for(guint i=0;i<2;i++) {ICalParameter *p=sides[i] ? i_cal_property_get_first_parameter(sides[i],I_CAL_ANY_PARAMETER):NULL;while(p) {gchar *name=parameter_name(p);if(name) g_hash_table_add(names,name);g_object_unref(p);p=i_cal_property_get_next_parameter(sides[i],I_CAL_ANY_PARAMETER);}}
  GHashTableIter iter;gpointer name;g_hash_table_iter_init(&iter,names);
  while(g_hash_table_iter_next(&iter,&name,NULL)) {
    g_autofree gchar *a=parameter_values(before,name),*b=parameter_values(after,name);if(!g_strcmp0(a,b)) continue;
    i_cal_property_remove_parameter_by_name(target,name);
    ICalParameter *p=after ? i_cal_property_get_first_parameter(after,I_CAL_ANY_PARAMETER):NULL;
    while(p) {g_autofree gchar *key=parameter_name(p);if(!g_strcmp0(key,name)) {g_autoptr(ICalParameter) copy=i_cal_parameter_clone(p);i_cal_property_add_parameter(target,copy);}g_object_unref(p);p=i_cal_property_get_next_parameter(after,I_CAL_ANY_PARAMETER);}
  }
}
static GPtrArray *attendee_properties(ICalComponent *component) {
  GPtrArray *properties=g_ptr_array_new_with_free_func(g_object_unref);
  ICalProperty *person=i_cal_component_get_first_property(component,I_CAL_ATTENDEE_PROPERTY);
  while(person) {g_ptr_array_add(properties,person);person=i_cal_component_get_next_property(component,I_CAL_ATTENDEE_PROPERTY);}
  return properties;
}
ICalComponent *cwc_meeting_apply_people_delta(ICalComponent *target,ICalComponent *original,ICalComponent *before,ICalComponent *after,const gchar *actor,CwcMeetingAction action,GError **error) {
  g_autoptr(ICalComponent) copy=cwc_component_clone(target);
  cwc_component_remove_properties(copy,I_CAL_ORGANIZER_PROPERTY);cwc_component_remove_properties(copy,I_CAL_ATTENDEE_PROPERTY);
  g_autoptr(ICalProperty) old_org=i_cal_component_get_first_property(original,I_CAL_ORGANIZER_PROPERTY),before_org=i_cal_component_get_first_property(before,I_CAL_ORGANIZER_PROPERTY),after_org=i_cal_component_get_first_property(after,I_CAL_ORGANIZER_PROPERTY);
  if(after_org) {g_autoptr(ICalProperty) org=cwc_property_clone(old_org ?: before_org ?: after_org);parameter_delta(org,before_org,after_org);if(!before_org || g_strcmp0(i_cal_property_get_organizer(before_org),i_cal_property_get_organizer(after_org))) i_cal_property_set_organizer(org,i_cal_property_get_organizer(after_org));i_cal_component_add_property(copy,org);}
  ICalComponent *people=i_cal_component_count_properties(original,I_CAL_ATTENDEE_PROPERTY) ? original:before;
  g_autoptr(GPtrArray) original_people=attendee_properties(people),desired_people=attendee_properties(after);
  for(guint i=0;i<original_people->len;i++) {ICalProperty *person=original_people->pdata[i];
    guint n,m;const gchar *uri=i_cal_property_get_attendee(person);g_autoptr(ICalProperty) a=own_attendee(before,uri,&n),b=own_attendee(after,uri,&m);
    if(!n || m) {g_autoptr(ICalProperty) next=cwc_property_clone(person);if(n && m) {parameter_delta(next,a,b);if(g_strcmp0(i_cal_property_get_attendee(a),i_cal_property_get_attendee(b))) i_cal_property_set_attendee(next,i_cal_property_get_attendee(b));}i_cal_component_add_property(copy,next);}
  }
  for(guint i=0;i<desired_people->len;i++) {ICalProperty *person=desired_people->pdata[i];guint n,m;const gchar *uri=i_cal_property_get_attendee(person);g_autoptr(ICalProperty) a=own_attendee(before,uri,&n),existing=own_attendee(copy,uri,&m);
    if(!n) {if(existing) parameter_delta(existing,NULL,person);else {g_autoptr(ICalProperty) next=cwc_property_clone(person);i_cal_component_add_property(copy,next);}}
  }
  return cwc_meeting_prepare(copy,original,actor,action,error);
}

gboolean cwc_meeting_tag_valid(const gchar *value) {
  gsize size = value ? strlen(value) : 0;
  if (size < 2 || value[0] != '"' || value[size - 1] != '"') return FALSE;
  for (gsize i = 1; i + 1 < size; i++) {
    guchar c = value[i]; if (c < 0x21 || c == '"' || c == 0x7f) return FALSE;
  }
  return TRUE;
}
/* RFC 6638 merges the complete ATTENDEE properties of other participants.
 * Keep the address set, our attendee, and every other event field comparable. */
static gboolean strip_other_attendees(ICalComponent *copy, ICalComponent *other, const gchar *actor) {
  guint own_count = 0, other_own_count = 0;
  g_autoptr(ICalProperty) own = own_attendee(copy, actor, &own_count), other_own = own_attendee(other, actor, &other_own_count);
  g_autoptr(ICalProperty) organizer = i_cal_component_get_first_property(copy, I_CAL_ORGANIZER_PROPERTY);
  g_autoptr(ICalProperty) other_organizer = i_cal_component_get_first_property(other, I_CAL_ORGANIZER_PROPERTY);
  gboolean owner = organizer && other_organizer &&
    i_cal_component_count_properties(copy, I_CAL_ORGANIZER_PROPERTY) == 1 &&
    i_cal_component_count_properties(other, I_CAL_ORGANIZER_PROPERTY) == 1 &&
    cwc_meeting_address_equal(actor, i_cal_property_get_organizer(organizer)) &&
    cwc_meeting_address_equal(actor, i_cal_property_get_organizer(other_organizer));
  if (own_count > 1 || other_own_count > 1 || own_count != other_own_count || (!owner && own_count != 1)) return FALSE;
  g_autoptr(GPtrArray) remove = g_ptr_array_new_with_free_func(g_object_unref);
  ICalProperty *person = i_cal_component_get_first_property(copy, I_CAL_ATTENDEE_PROPERTY);
  while (person) {
    const gchar *uri = i_cal_property_get_attendee(person);
    if (!cwc_meeting_address_equal(actor, uri)) {
      guint count = 0; g_autoptr(ICalProperty) match = own_attendee(other, uri, &count);
      if (count != 1 || !server_agent(person) || !server_agent(match)) { g_object_unref(person); return FALSE; }
      g_ptr_array_add(remove, person);
    } else g_object_unref(person);
    person = i_cal_component_get_next_property(copy, I_CAL_ATTENDEE_PROPERTY);
  }
  for (guint i = 0; i < remove->len; i++) i_cal_component_remove_property(copy, remove->pdata[i]);
  return TRUE;
}
gboolean cwc_meeting_scheduled_equal(ICalComponent *left, ICalComponent *right, const gchar *actor) {
  if (!left || !right || g_strcmp0(i_cal_component_get_uid(left), i_cal_component_get_uid(right))) return FALSE;
  g_autofree gchar *a = cwc_component_rid(left), *b = cwc_component_rid(right);
  if (g_strcmp0(a, b)) return FALSE;
  g_autoptr(ICalComponent) first = cwc_component_clone(left), second = cwc_component_clone(right);
  return strip_other_attendees(first, right, actor) && strip_other_attendees(second, left, actor) && cwc_component_content_equal(first, second);
}

static gboolean attendee_details_equal(ICalProperty *left, ICalProperty *right) {
  if (!left || !right) return FALSE;
  g_autoptr(ICalComponent) a = i_cal_component_new(I_CAL_VEVENT_COMPONENT), b = i_cal_component_new(I_CAL_VEVENT_COMPONENT);
  g_autoptr(ICalProperty) x = cwc_property_clone(left), y = cwc_property_clone(right);
  /* Addresses are matched before this projection; the server owns PARTSTAT. */
  i_cal_property_set_attendee(x, "mailto:matched@example.invalid"); i_cal_property_set_attendee(y, "mailto:matched@example.invalid");
  i_cal_property_remove_parameter_by_kind(x, I_CAL_PARTSTAT_PARAMETER); i_cal_property_remove_parameter_by_kind(y, I_CAL_PARTSTAT_PARAMETER);
  cwc_meeting_strip_delivery_status(x); cwc_meeting_strip_delivery_status(y);
  i_cal_component_add_property(a, x); i_cal_component_add_property(b, y);
  return cwc_component_content_equal(a, b);
}
gboolean cwc_meeting_attendee_edits_mergeable(ICalComponent *base, ICalComponent *draft, const gchar *actor) {
  if (!base || !draft) return FALSE;
  ICalProperty *person = i_cal_component_get_first_property(draft, I_CAL_ATTENDEE_PROPERTY);
  while (person) {
    const gchar *uri = i_cal_property_get_attendee(person); guint count;
    g_autoptr(ICalProperty) before = own_attendee(base, uri, &count);
    gboolean valid = count <= 1 && (cwc_meeting_address_equal(actor, uri) || !count || attendee_details_equal(before, person));
    g_object_unref(person); if (!valid) return FALSE;
    person = i_cal_component_get_next_property(draft, I_CAL_ATTENDEE_PROPERTY);
  }
  return TRUE;
}
gboolean cwc_meeting_scheduled_applied(ICalComponent *base, ICalComponent *draft, ICalComponent *current, const gchar *actor) {
  if (!base || !cwc_meeting_scheduled_equal(draft, current, actor)) return FALSE;
  ICalProperty *person = i_cal_component_get_first_property(draft, I_CAL_ATTENDEE_PROPERTY);
  while (person) {
    const gchar *uri = i_cal_property_get_attendee(person); guint count, matches;
    g_autoptr(ICalProperty) before = own_attendee(base, uri, &count), after = own_attendee(current, uri, &matches);
    gboolean changed = !count || !attendee_details_equal(before, person);
    gboolean valid = count <= 1 && matches == 1 && (!changed || attendee_details_equal(person, after));
    g_object_unref(person); if (!valid) return FALSE;
    person = i_cal_component_get_next_property(draft, I_CAL_ATTENDEE_PROPERTY);
  }
  return TRUE;
}
