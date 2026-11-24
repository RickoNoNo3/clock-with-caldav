/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "calendar/people.h"
#include <string.h>
/* Local EDS transport may normalize CN before returning it to the client.
 * Keep only the lost SP/HTAB suffix, bound to the property kind, URI and
 * native CN. Canonical application components contain the restored name
 * without this parameter; writes prepare an owned component copy. */
#define TAIL_PARAMETER "X-CWC-CN-TAIL-1"
static gchar *fingerprint(ICalProperty *person,const gchar *name) {
  gboolean organizer=i_cal_property_isa(person)==I_CAL_ORGANIZER_PROPERTY;
  const gchar *uri=organizer ? i_cal_property_get_organizer(person) : i_cal_property_get_attendee(person);
  g_autofree gchar *input=g_strdup_printf("%u:%zu:%s:%zu:%s",organizer,strlen(uri ?: ""),uri ?: "",strlen(name),name);
  return g_compute_checksum_for_string(G_CHECKSUM_SHA256,input,-1);
}
static gboolean whitespace(const guchar *tail,gsize length) { if(!length) return FALSE; for(gsize k=0;k<length;k++) if(tail[k]!=' ' && tail[k]!='\t') return FALSE; return TRUE; }
static GPtrArray *markers(ICalProperty *person) {
  GPtrArray *items=g_ptr_array_new_with_free_func(g_object_unref); ICalParameter *parameter=i_cal_property_get_first_parameter(person,I_CAL_X_PARAMETER);
  while(parameter) { if(!g_ascii_strcasecmp(i_cal_parameter_get_xname(parameter) ?: "",TAIL_PARAMETER)) g_ptr_array_add(items,parameter); else g_object_unref(parameter); parameter=i_cal_property_get_next_parameter(person,I_CAL_X_PARAMETER); }
  return items;
}
static void set_name(ICalProperty *person,const gchar *text) {
  g_autoptr(ICalParameter) cn=i_cal_property_get_first_parameter(person,I_CAL_CN_PARAMETER);
  if(cn) i_cal_parameter_set_cn(cn,text); else { g_autoptr(ICalParameter) added=i_cal_parameter_new_cn(text); i_cal_property_add_parameter(person,added); }
}
static void restore(ICalProperty *person) {
  g_autoptr(GPtrArray) owned=markers(person); if(!owned->len) return;
  g_autofree gchar *payload=owned->len==1 ? g_strdup(i_cal_parameter_get_x(owned->pdata[0])) : NULL;
  for(guint k=0;k<owned->len;k++) i_cal_property_remove_parameter_by_ref(person,owned->pdata[k]);
  if(!payload || strlen(payload)<66 || payload[64]!='.') return;
  for(guint k=0;k<64;k++) if(!g_ascii_isxdigit(payload[k])) return;
  gsize length=0; g_autofree guchar *decoded=g_base64_decode(payload+65,&length); if(!whitespace(decoded,length)) return;
  g_autofree gchar *canonical=g_base64_encode(decoded,length); if(g_strcmp0(canonical,payload+65)) return;
  payload[64]=0;
  g_autofree gchar *current=cwc_person_value(person,CWC_PERSON_NAME); if(!current) return;
  g_autofree gchar *hash=fingerprint(person,current),*tail=g_strndup((const gchar *)decoded,length);
  if(!g_ascii_strcasecmp(hash,payload)) { g_autofree gchar *full=g_strconcat(current,tail,NULL); set_name(person,full); return; }

}
/* Probe the installed parser rather than assuming a particular libical
 * release needs the suffix. Restoration also accepts persisted v1 values. */
static void prepare(ICalProperty *person) {
  restore(person);
  g_autofree gchar *original=cwc_person_value(person,CWC_PERSON_NAME); if(!original || !*original) return;
  g_autofree gchar *wire=i_cal_property_as_ical_string(person); g_autoptr(ICalProperty) parsed=wire ? i_cal_property_new_from_string(wire) : NULL; if(!parsed) return;
  g_autofree gchar *normalized=cwc_person_value(parsed,CWC_PERSON_NAME); if(!normalized || !g_strcmp0(original,normalized) || !g_str_has_prefix(original,normalized)) return;
  const gchar *tail=original+strlen(normalized); gsize length=strlen(tail); if(!whitespace((const guchar *)tail,length)) return;
  g_autofree gchar *hash=fingerprint(person,normalized),*encoded=g_base64_encode((const guchar *)tail,length),*payload=g_strconcat(hash,".",encoded,NULL);
  g_autoptr(ICalParameter) marker=i_cal_parameter_new_x(payload); i_cal_parameter_set_xname(marker,TAIL_PARAMETER); i_cal_property_add_parameter(person,marker);
}
static void walk(ICalComponent *component,gboolean writing) {
  ICalProperty *property=i_cal_component_get_first_property(component,I_CAL_ANY_PROPERTY);
  while(property) { ICalPropertyKind kind=i_cal_property_isa(property); if(kind==I_CAL_ORGANIZER_PROPERTY || kind==I_CAL_ATTENDEE_PROPERTY) { if(writing) prepare(property); else restore(property); } g_object_unref(property); property=i_cal_component_get_next_property(component,I_CAL_ANY_PROPERTY); }
  ICalComponent *child=i_cal_component_get_first_component(component,I_CAL_ANY_COMPONENT);
  while(child) { walk(child,writing); g_object_unref(child); child=i_cal_component_get_next_component(component,I_CAL_ANY_COMPONENT); }
}
void cwc_people_prepare_local(ICalComponent *component) { walk(component,TRUE); }
void cwc_people_restore_local(ICalComponent *component) { walk(component,FALSE); }
