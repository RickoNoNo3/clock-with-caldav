/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "calendar/people.h"
#include <string.h>
static GPtrArray *unfold(const gchar *text) {
  GPtrArray *lines=g_ptr_array_new_with_free_func(g_free); g_auto(GStrv) physical=g_strsplit(text,"\n",-1); g_autoptr(GString) current=NULL;
  for(guint k=0;physical[k];k++) {
    gchar *line=physical[k]; gsize length=strlen(line); if(length && line[length-1]=='\r') line[--length]=0;
    if((*line==' ' || *line=='\t') && current) g_string_append(current,line+1);
    else if(*line) { if(current) g_ptr_array_add(lines,g_string_free(g_steal_pointer(&current),FALSE)); current=g_string_new(line); }
  }
  if(current) g_ptr_array_add(lines,g_string_free(g_steal_pointer(&current),FALSE));
  return lines;
}
static gchar *decode(const gchar *text,gsize length) {
  GString *value=g_string_new(NULL);
  for(gsize k=0;k<length;k++) {
    if(text[k]=='^' && k+1<length) {
      if(text[k+1]=='^') { g_string_append_c(value,'^'); k++; continue; }
      if(text[k+1]=='n' || text[k+1]=='N') { g_string_append_c(value,'\n'); k++; continue; }
      if(text[k+1]=='\'') { g_string_append_c(value,'"'); k++; continue; }
    }
    g_string_append_c(value,text[k]);
  }
  return g_string_free(value,FALSE);
}
ICalProperty *cwc_person_parse(const gchar *text) {
  ICalProperty *property=i_cal_property_new_from_string(text); if(!property) return NULL;
  ICalPropertyKind kind=i_cal_property_isa(property); if(kind!=I_CAL_ORGANIZER_PROPERTY && kind!=I_CAL_ATTENDEE_PROPERTY) return property;
  g_autoptr(GPtrArray) lines=unfold(text),names=g_ptr_array_new_with_free_func(g_free); if(lines->len!=1) return property;
  gboolean quoted=FALSE; const gchar *start=NULL;
  for(const gchar *p=lines->pdata[0];*p;p++) {
    if(*p=='"') quoted=!quoted;
    if(!quoted && (*p==';' || *p==':')) {
      if(start && p-start>=3 && !g_ascii_strncasecmp(start,"CN=",3)) {
        const gchar *value=start+3; gsize length=p-value;
        if(length>=2 && *value=='"' && value[length-1]=='"') { value++; length-=2; }
        g_ptr_array_add(names,decode(value,length));
      }
      if(*p==':') break;
      start=p+1;
    }
  }
  if(!names->len) return property;
  /* libical's heap parameter parser trims quoted CN whitespace. The content
   * line retains that information; typed setters preserve the decoded value. */
  ICalParameter *old;
  while((old=i_cal_property_get_first_parameter(property,I_CAL_CN_PARAMETER))) { i_cal_property_remove_parameter_by_kind(property,I_CAL_CN_PARAMETER); g_object_unref(old); }
  for(guint k=0;k<names->len;k++) { g_autoptr(ICalParameter) name=i_cal_parameter_new_cn(names->pdata[k]); i_cal_property_add_parameter(property,name); }
  return property;
}
void cwc_people_restore_text(ICalComponent *event,const gchar *text) {
  if(i_cal_component_isa(event)!=I_CAL_VEVENT_COMPONENT || i_cal_component_count_errors(event) || !cwc_people_has_participants(event)) return;
  g_autoptr(GPtrArray) lines=unfold(text),people=g_ptr_array_new_with_free_func(g_object_unref); guint depth=0;
  for(guint k=0;k<lines->len;k++) {
    const gchar *line=lines->pdata[k];
    if(!g_ascii_strncasecmp(line,"BEGIN:",6)) { depth++; continue; }
    if(!g_ascii_strncasecmp(line,"END:",4)) { if(depth) depth--; continue; }
    if(depth!=1) continue;
    if((!g_ascii_strncasecmp(line,"ATTENDEE",8) && (line[8]==';' || line[8]==':')) || (!g_ascii_strncasecmp(line,"ORGANIZER",9) && (line[9]==';' || line[9]==':'))) { ICalProperty *property=cwc_person_parse(line); if(property) g_ptr_array_add(people,property); }
  }
  const ICalPropertyKind kinds[]={I_CAL_ORGANIZER_PROPERTY,I_CAL_ATTENDEE_PROPERTY};
  for(guint k=0;k<G_N_ELEMENTS(kinds);k++) {
    guint count=0; for(guint j=0;j<people->len;j++) if(i_cal_property_isa(people->pdata[j])==kinds[k]) count++;
    if(count!=(guint)i_cal_component_count_properties(event,kinds[k])) continue;
    ICalProperty *property=i_cal_component_get_first_property(event,kinds[k]);
    for(guint j=0;j<people->len && property;j++) if(i_cal_property_isa(people->pdata[j])==kinds[k]) {
      ICalProperty *original=people->pdata[j]; ICalParameter *old;
      while((old=i_cal_property_get_first_parameter(property,I_CAL_CN_PARAMETER))) { i_cal_property_remove_parameter_by_kind(property,I_CAL_CN_PARAMETER); g_object_unref(old); }
      ICalParameter *name=i_cal_property_get_first_parameter(original,I_CAL_CN_PARAMETER);
      while(name) { g_autoptr(ICalParameter) copy=i_cal_parameter_new_cn(i_cal_parameter_get_cn(name)); i_cal_property_add_parameter(property,copy); g_object_unref(name); name=i_cal_property_get_next_parameter(original,I_CAL_CN_PARAMETER); }
      g_object_unref(property); property=i_cal_component_get_next_property(event,kinds[k]);
    }
    g_clear_object(&property);
  }
}

/* Match the original VEVENT by UID and RECURRENCE-ID before restoring CN.
 * The native parser still owns syntax validation and every other field. */
static void restore_event_slice(const GPtrArray *events,const gchar *text) {
  g_autoptr(ICalComponent) identity=i_cal_component_new_from_string(text); if(!identity || i_cal_component_count_errors(identity)) return;
  const gchar *uid=i_cal_component_get_uid(identity); if(!uid) return;
  g_autofree gchar *rid=cwc_component_rid(identity); ICalComponent *match=NULL; guint count=0;
  for(guint k=0;k<events->len;k++) {
    ICalComponent *event=events->pdata[k]; g_autofree gchar *other=cwc_component_rid(event);
    if(!g_strcmp0(uid,i_cal_component_get_uid(event)) && !g_strcmp0(rid,other)) { match=event; count++; }
  }
  if(count==1) cwc_people_restore_text(match,text);
}
gboolean cwc_people_has_participants(ICalComponent *event) {
  return i_cal_component_count_properties(event,I_CAL_ORGANIZER_PROPERTY)>0 || i_cal_component_count_properties(event,I_CAL_ATTENDEE_PROPERTY)>0;
}
void cwc_people_restore_resource(ICalComponent *calendar,const gchar *text) {
  if(!calendar || i_cal_component_count_errors(calendar)) return;
  if(i_cal_component_isa(calendar)==I_CAL_VEVENT_COMPONENT) { cwc_people_restore_text(calendar,text); return; }
  if(i_cal_component_isa(calendar)!=I_CAL_VCALENDAR_COMPONENT) return;
  g_autoptr(GPtrArray) events=g_ptr_array_new_with_free_func(g_object_unref); gboolean needed=FALSE;
  ICalComponent *event=i_cal_component_get_first_component(calendar,I_CAL_VEVENT_COMPONENT);
  while(event) { needed|=cwc_people_has_participants(event); g_ptr_array_add(events,event); event=i_cal_component_get_next_component(calendar,I_CAL_VEVENT_COMPONENT); }
  if(!needed) return;
  g_autoptr(GPtrArray) lines=unfold(text); g_autoptr(GString) slice=NULL; guint depth=0;
  for(guint k=0;k<lines->len;k++) {
    const gchar *line=lines->pdata[k];
    if(!g_ascii_strncasecmp(line,"BEGIN:",6)) { depth++; if(depth==2 && !g_ascii_strcasecmp(line+6,"VEVENT")) slice=g_string_new(NULL); }
    if(slice) { g_string_append(slice,line); g_string_append(slice,"\r\n"); }
    if(!g_ascii_strncasecmp(line,"END:",4)) {
      if(depth==2 && slice) { restore_event_slice(events,slice->str); g_string_free(g_steal_pointer(&slice),TRUE); }
      if(depth) depth--;
    }
  }
}
