/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "calendar/attachment.h"
#include <glib/gi18n-lib.h>
#if !HAVE_AUTOPTR_ICALATTACH
G_DEFINE_AUTOPTR_CLEANUP_FUNC(ICalAttach,g_object_unref)
#endif
gchar *cwc_attachment_parameter(ICalProperty *property,ICalParameterKind kind) {
  g_autoptr(ICalParameter) p=i_cal_property_get_first_parameter(property,kind); if(!p) return NULL;
  const gchar *text=kind==I_CAL_FILENAME_PARAMETER ? i_cal_parameter_get_filename(p) : kind==I_CAL_FMTTYPE_PARAMETER ? i_cal_parameter_get_fmttype(p) : kind==I_CAL_MANAGEDID_PARAMETER ? i_cal_parameter_get_managedid(p) : kind==I_CAL_SIZE_PARAMETER ? i_cal_parameter_get_size(p):NULL;
  return g_strdup(text);
}
gchar *cwc_attachment_uri(ICalProperty *property) {
  g_autoptr(ICalAttach) a=i_cal_property_get_attach(property); return a && i_cal_attach_get_is_url(a) ? g_strdup(i_cal_attach_get_url(a)):NULL;
}
gchar *cwc_attachment_name(ICalProperty *property) {
  g_autofree gchar *name=cwc_attachment_parameter(property,I_CAL_FILENAME_PARAMETER);
  if(!name || !*name) { g_autofree gchar *uri=cwc_attachment_uri(property); if(uri && g_ascii_strncasecmp(uri,"data:",5)!=0) { gchar *query=strpbrk(uri,"?#"); if(query) *query=0; const gchar *base=strrchr(uri,'/'); if(base && base[1]) { g_clear_pointer(&name,g_free); name=g_uri_unescape_string(base+1,NULL); } } }
  if(!name || !*name) return g_strdup(_("attachment"));
  for(gchar *p=name;*p;p++) if(*p=='\\') *p='/';
  gchar *base=g_path_get_basename(name); if(!g_utf8_validate(base,-1,NULL) || !g_strcmp0(base,".") || !g_strcmp0(base,"..")) { g_free(base); return g_strdup(_("attachment")); }
  for(gchar *p=base;*p;p++) if((guchar)*p<32 || *p==127) *p='_';
  return base;
}
static gboolean metadata(const gchar *name,const gchar *type,GError **error) {
  if((name && !g_utf8_validate(name,-1,NULL)) || (type && !g_utf8_validate(type,-1,NULL))) goto invalid;
  for(const gchar *p=name ?: "";*p;p++) if((guchar)*p<32 || *p==127) goto invalid;
  if(type && *type) { if(!strchr(type,'/')) goto invalid; for(const gchar *p=type;*p;p++) if((guchar)*p<33 || *p==127 || strchr("\"\\;",*p)) goto invalid; }
  return TRUE;
invalid: g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Enter a valid attachment filename and media type")); return FALSE;
}
static ICalProperty *build(ICalProperty *old,ICalAttach *attach,const gchar *name,const gchar *type) {
  ICalProperty *p=old ? cwc_property_clone(old):i_cal_property_new_attach(attach); i_cal_property_set_attach(p,attach);
  ICalParameterKind fields[]={I_CAL_FILENAME_PARAMETER,I_CAL_FMTTYPE_PARAMETER,I_CAL_SIZE_PARAMETER,I_CAL_MANAGEDID_PARAMETER,I_CAL_ENCODING_PARAMETER,I_CAL_VALUE_PARAMETER};
  for(guint i=0;i<G_N_ELEMENTS(fields);i++) i_cal_property_remove_parameter_by_kind(p,fields[i]);
  if(name && *name) { g_autoptr(ICalParameter) value=i_cal_parameter_new_filename(name); i_cal_property_add_parameter(p,value); }
  if(type && *type) { g_autoptr(ICalParameter) value=i_cal_parameter_new_fmttype(type); i_cal_property_add_parameter(p,value); }
  return p;
}
ICalProperty *cwc_attachment_link(ICalProperty *old,const gchar *uri,const gchar *name,const gchar *type,GError **error) {
  if(!metadata(name,type,error)) return NULL;
  g_autofree gchar *scheme=uri ? g_uri_parse_scheme(uri):NULL; gboolean valid=scheme && *uri && g_utf8_validate(uri,-1,NULL);
  for(const gchar *p=uri ?: "";*p && valid;p++) if((guchar)*p<33 || *p==127) valid=FALSE;
  if(!valid) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Enter an absolute attachment URI")); return NULL; }
  g_autoptr(ICalAttach) attach=i_cal_attach_new_from_url(uri); return build(old,attach,name,type);
}
ICalProperty *cwc_attachment_embed(ICalProperty *old,GBytes *bytes,const gchar *name,const gchar *type,GError **error) {
  if(!metadata(name,type,error)) return NULL;
  gsize size=0; const guchar *data=g_bytes_get_data(bytes,&size); g_autofree gchar *encoded=g_base64_encode(data,size); ICalProperty *property=NULL;
  if(!size) { g_autofree gchar *uri=g_strdup_printf("data:%s;base64,",type && *type ? type:"application/octet-stream"); property=cwc_attachment_link(old,uri,name,type,error); }
  else {
    GBytes *owned=g_bytes_new(encoded,strlen(encoded)+1); g_autoptr(ICalAttach) attach=i_cal_attach_new_from_bytes(owned); property=build(old,attach,name,type);
    g_autoptr(ICalParameter) value=i_cal_parameter_new_value(I_CAL_VALUE_BINARY),encoding=i_cal_parameter_new_encoding(I_CAL_ENCODING_BASE64); i_cal_property_add_parameter(property,value); i_cal_property_add_parameter(property,encoding);
  }
  if(property) { g_autofree gchar *text=g_strdup_printf("%" G_GSIZE_FORMAT,size); g_autoptr(ICalParameter) p=i_cal_parameter_new_size(text); i_cal_property_add_parameter(property,p); } return property;
}
GBytes *cwc_attachment_data(ICalProperty *property,GError **error) {
  g_autoptr(ICalAttach) attach=i_cal_property_get_attach(property); const gchar *encoded=NULL;
  if(attach && !i_cal_attach_get_is_url(attach)) {
    g_autoptr(ICalParameter) encoding=i_cal_property_get_first_parameter(property,I_CAL_ENCODING_PARAMETER),value=i_cal_property_get_first_parameter(property,I_CAL_VALUE_PARAMETER);
    if(encoding && value && i_cal_parameter_get_encoding(encoding)==I_CAL_ENCODING_BASE64 && i_cal_parameter_get_value(value)==I_CAL_VALUE_BINARY) encoded=i_cal_attach_get_data(attach);
  } else if(attach) {
    const gchar *uri=i_cal_attach_get_url(attach),*comma=uri ? strchr(uri,','):NULL;
    if(uri && !g_ascii_strncasecmp(uri,"data:",5) && comma && comma-uri>=7 && !g_ascii_strncasecmp(comma-7,";base64",7)) encoded=comma+1;
  }
  if(!encoded) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("Use a Base64 embedded attachment or an HTTP(S) download link")); return NULL; }
  g_autoptr(GString) clean=g_string_new(NULL); for(const gchar *p=encoded;*p;p++) if(!g_ascii_isspace(*p)) g_string_append_c(clean,*p);
  gsize size=0; guchar *data=g_base64_decode(clean->str,&size); g_autofree gchar *canonical=g_base64_encode(data,size);
  if(g_strcmp0(canonical,clean->str)) { g_free(data); g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The attachment contains invalid Base64 data")); return NULL; }
  return g_bytes_new_take(data,size);
}
