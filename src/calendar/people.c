/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "calendar/people.h"
#include <glib/gi18n-lib.h>
#include <libxml/uri.h>
#include <string.h>
static const ICalParameterKind kinds[CWC_PERSON_FIELDS]={I_CAL_NO_PARAMETER,I_CAL_CN_PARAMETER,I_CAL_ROLE_PARAMETER,I_CAL_PARTSTAT_PARAMETER,I_CAL_CUTYPE_PARAMETER,I_CAL_RSVP_PARAMETER,I_CAL_SENTBY_PARAMETER,I_CAL_DIR_PARAMETER,I_CAL_LANGUAGE_PARAMETER};
static gboolean invalid(GError **error,const gchar *message) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,message); return FALSE; }
gchar *cwc_person_value(ICalProperty *property,CwcPersonField field) {
  if(!property) return g_strdup("");
  if(field==CWC_PERSON_ADDRESS) return g_strdup(i_cal_property_isa(property)==I_CAL_ORGANIZER_PROPERTY ? i_cal_property_get_organizer(property) : i_cal_property_get_attendee(property));
  ICalParameter *parameter=i_cal_property_get_first_parameter(property,kinds[field]); if(!parameter) return g_strdup("");
  g_autoptr(ICalParameter) next=i_cal_property_get_next_parameter(property,kinds[field]); if(next) { g_object_unref(parameter); return NULL; }
  gchar *value=NULL;
  switch(field) {
    case CWC_PERSON_NAME: value=g_strdup(i_cal_parameter_get_cn(parameter)); break;
    case CWC_PERSON_SENT_BY: value=g_strdup(i_cal_parameter_get_sentby(parameter)); break;
    case CWC_PERSON_DIRECTORY: value=g_strdup(i_cal_parameter_get_dir(parameter)); break;
    case CWC_PERSON_LANGUAGE: value=g_strdup(i_cal_parameter_get_language(parameter)); break;
    default: { g_autofree gchar *wire=i_cal_parameter_as_ical_string(parameter); const gchar *start=wire ? strchr(wire,'=') : NULL; value=start ? g_strdup(start+1) : NULL; break; }
  }
  g_object_unref(parameter); return value;
}
static gboolean clean(const gchar *text) {
  if(!g_utf8_validate(text,-1,NULL)) return FALSE;
  for(const gchar *p=text;*p;p=g_utf8_next_char(p)) if(g_unichar_iscntrl(g_utf8_get_char(p))) return FALSE;
  return TRUE;
}
static gchar *address(const gchar *text,gboolean email,GError **error) {
  g_autofree gchar *scheme=NULL,*input=NULL,*absolute=NULL,*encoded=NULL,*mailbox=NULL;
  if(!*text || !clean(text)) goto fail;
  for(const gchar *p=text;*p;p=g_utf8_next_char(p)) if(g_unichar_isspace(g_utf8_get_char(p))) goto fail;
  scheme=g_uri_parse_scheme(text);
  if(email && !scheme && strchr(text,'@')) {
    /* A bare mailbox treats #, ?, and % as address characters, rather than
     * URI fragment, query, or escape delimiters. */
    mailbox=g_uri_escape_string(text,"@",FALSE); input=g_strconcat("mailto:",mailbox,NULL);
  } else input=g_strdup(text);
  absolute=g_uri_parse_scheme(input); if(!absolute) goto fail;
  /* Encode non-ASCII characters while retaining URI delimiters and existing escapes. */
  encoded=g_uri_escape_string(input,":/?#[]@!$&'()*+,;=%",FALSE);
  xmlURIPtr uri=xmlParseURI(encoded); if(!uri || !uri->scheme || !strchr(encoded,':')[1]) { if(uri) xmlFreeURI(uri); goto fail; }
  xmlFreeURI(uri); return g_steal_pointer(&encoded);
fail:
  invalid(error,email ? _("Enter a calendar address as an email address or an absolute URI") : _("Enter an absolute URI for the directory")); return NULL;
}
static gboolean listed(const gchar *value,const gchar *const *list) { for(guint k=0;list[k];k++) if(!g_strcmp0(value,list[k])) return TRUE; return FALSE; }
static ICalParameter *parameter(CwcPersonField field,const gchar *value,GError **error) {
  g_autofree gchar *wire=NULL;
  static const gchar *const roles[]={"CHAIR","REQ-PARTICIPANT","OPT-PARTICIPANT","NON-PARTICIPANT",NULL};
  static const gchar *const states[]={"NEEDS-ACTION","ACCEPTED","DECLINED","TENTATIVE","DELEGATED",NULL};
  static const gchar *const types[]={"INDIVIDUAL","GROUP","RESOURCE","ROOM","UNKNOWN",NULL};
  if(!clean(value)) { invalid(error,_("Participant fields contain unsupported control characters")); return NULL; }
  switch(field) {
    case CWC_PERSON_NAME: return i_cal_parameter_new_cn(value);
    case CWC_PERSON_SENT_BY: case CWC_PERSON_DIRECTORY: {
      g_autofree gchar *uri=address(value,field==CWC_PERSON_SENT_BY,error); if(!uri) return NULL;
      return field==CWC_PERSON_SENT_BY ? i_cal_parameter_new_sentby(uri) : i_cal_parameter_new_dir(uri);
    }
    case CWC_PERSON_LANGUAGE: {
      g_auto(GStrv) parts=g_strsplit(value,"-",-1);
      for(guint k=0;parts[k];k++) {
        if(!*parts[k] || strlen(parts[k])>8) goto fail;
        for(const gchar *p=parts[k];*p;p++) if(k ? !g_ascii_isalnum(*p) : !g_ascii_isalpha(*p)) goto fail;
      }
      return i_cal_parameter_new_language(value);
    }
    case CWC_PERSON_ROLE: if(!listed(value,roles)) goto fail; break;
    case CWC_PERSON_STATUS: if(!listed(value,states)) goto fail; break;
    case CWC_PERSON_TYPE: if(!listed(value,types)) goto fail; break;
    case CWC_PERSON_RSVP: if(g_strcmp0(value,"TRUE") && g_strcmp0(value,"FALSE")) goto fail; break;
    default: goto fail;
  }
  const gchar *name=i_cal_parameter_kind_to_string(kinds[field]); wire=g_strdup_printf("%s=%s",name,value); return i_cal_parameter_new_from_string(wire);
fail:
  invalid(error,_("Choose a valid participant field value")); return NULL;
}
ICalProperty *cwc_person_build(ICalProperty *original,gboolean organizer,const gchar *const *values,GError **error) {
  ICalPropertyKind kind=organizer ? I_CAL_ORGANIZER_PROPERTY : I_CAL_ATTENDEE_PROPERTY;
  if(original && i_cal_property_isa(original)!=kind) { invalid(error,_("Choose a valid participant field value")); return NULL; }
  g_autoptr(ICalProperty) result=original ? cwc_property_clone(original) : (organizer ? i_cal_property_new_organizer("") : i_cal_property_new_attendee(""));
  for(guint field=0;field<CWC_PERSON_FIELDS;field++) {
    const gchar *value=values[field]; if(!value) continue;
    g_autofree gchar *before=cwc_person_value(original,field); if(before && !g_strcmp0(before,value)) continue;
    if(field==CWC_PERSON_ADDRESS) {
      g_autofree gchar *uri=address(value,TRUE,error); if(!uri) return NULL;
      if(organizer) i_cal_property_set_organizer(result,uri); else i_cal_property_set_attendee(result,uri);
    } else {
      if(organizer && field>=CWC_PERSON_ROLE && field<=CWC_PERSON_RSVP) { invalid(error,_("Participation fields belong to attendees")); return NULL; }
      g_autoptr(ICalParameter) replacement=*value ? parameter(field,value,error) : NULL;
      if(*value && !replacement) return NULL;
      ICalParameter *old;
      while((old=i_cal_property_get_first_parameter(result,kinds[field]))) { i_cal_property_remove_parameter_by_kind(result,kinds[field]); g_object_unref(old); }
      if(replacement) i_cal_property_add_parameter(result,replacement);
    }
  }
  const gchar *uri=organizer ? i_cal_property_get_organizer(result) : i_cal_property_get_attendee(result);
  if(!uri || !*uri) { invalid(error,_("Enter a calendar address for each person")); return NULL; }
  return g_steal_pointer(&result);
}
gboolean cwc_people_replace(ICalComponent *component,const GPtrArray *people,GError **error) {
  guint organizers=0;
  for(guint k=0;k<people->len;k++) { ICalPropertyKind kind=i_cal_property_isa(people->pdata[k]); if(kind==I_CAL_ORGANIZER_PROPERTY) organizers++; else if(kind!=I_CAL_ATTENDEE_PROPERTY) return invalid(error,_("Choose a valid participant field value")); }
  if(organizers>1) return invalid(error,_("Keep one organizer for this event"));
  cwc_component_remove_properties(component,I_CAL_ORGANIZER_PROPERTY); cwc_component_remove_properties(component,I_CAL_ATTENDEE_PROPERTY);
  for(guint k=0;k<people->len;k++) i_cal_component_add_property(component,people->pdata[k]);
  return TRUE;
}
