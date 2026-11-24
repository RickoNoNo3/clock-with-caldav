/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "backends/eds.h"
#define CONNECTION_EXTENSION "Clock with CalDAV Connection"
typedef struct { ESourceExtension parent; guint timeout; gboolean pending; } CwcConnectionSettings;
typedef struct { ESourceExtensionClass parent; } CwcConnectionSettingsClass;
G_DEFINE_TYPE(CwcConnectionSettings,cwc_connection_settings,E_TYPE_SOURCE_EXTENSION)
static void get_property(GObject *object,guint id,GValue *value,GParamSpec *spec) {
  CwcConnectionSettings *self=(CwcConnectionSettings *)object;
  if(id!=1 && id!=2) { G_OBJECT_WARN_INVALID_PROPERTY_ID(object,id,spec); return; }
  e_source_extension_property_lock(E_SOURCE_EXTENSION(self)); if(id==1) g_value_set_uint(value,self->timeout); else g_value_set_boolean(value,self->pending); e_source_extension_property_unlock(E_SOURCE_EXTENSION(self));
}
static void set_property(GObject *object,guint id,const GValue *value,GParamSpec *spec) {
  CwcConnectionSettings *self=(CwcConnectionSettings *)object;
  if(id!=1 && id!=2) { G_OBJECT_WARN_INVALID_PROPERTY_ID(object,id,spec); return; }
  e_source_extension_property_lock(E_SOURCE_EXTENSION(self)); if(id==1) self->timeout=g_value_get_uint(value); else self->pending=g_value_get_boolean(value); e_source_extension_property_unlock(E_SOURCE_EXTENSION(self));
}
static void cwc_connection_settings_class_init(CwcConnectionSettingsClass *klass) {
  GObjectClass *object=G_OBJECT_CLASS(klass); object->get_property=get_property; object->set_property=set_property;
  E_SOURCE_EXTENSION_CLASS(klass)->name=CONNECTION_EXTENSION;
  g_object_class_install_property(object,1,g_param_spec_uint("timeout","Timeout","HTTP request timeout in seconds",1,600,30,G_PARAM_READWRITE|G_PARAM_STATIC_STRINGS|E_SOURCE_PARAM_SETTING));
  g_object_class_install_property(object,2,g_param_spec_boolean("authorization-pending","Authorization pending","Account setup requires authorization",FALSE,G_PARAM_READWRITE|G_PARAM_STATIC_STRINGS|E_SOURCE_PARAM_SETTING));
}
static void cwc_connection_settings_init(CwcConnectionSettings *self) { self->timeout=30; }
guint cwc_source_timeout_get(ESource *source) {
#if EDS_CHECK_VERSION(3,54,0)
  return e_source_webdav_get_timeout(e_source_get_extension(source,E_SOURCE_EXTENSION_WEBDAV_BACKEND));
#else
  g_type_ensure(cwc_connection_settings_get_type()); guint timeout=30;
  g_object_get(e_source_get_extension(source,CONNECTION_EXTENSION),"timeout",&timeout,NULL); return timeout;
#endif
}
void cwc_source_timeout_set(ESource *source,guint timeout) {
#if EDS_CHECK_VERSION(3,54,0)
  e_source_webdav_set_timeout(e_source_get_extension(source,E_SOURCE_EXTENSION_WEBDAV_BACKEND),timeout);
#else
  g_type_ensure(cwc_connection_settings_get_type());
  g_object_set(e_source_get_extension(source,CONNECTION_EXTENSION),"timeout",timeout,NULL);
#endif
}

gboolean cwc_source_authorization_pending_get(ESource *source) {
  g_type_ensure(cwc_connection_settings_get_type());
  if(!e_source_has_extension(source,CONNECTION_EXTENSION)) return FALSE;
  gboolean pending=FALSE;
  g_object_get(e_source_get_extension(source,CONNECTION_EXTENSION),"authorization-pending",&pending,NULL);return pending;
}
void cwc_source_authorization_pending_set(ESource *source,gboolean pending) {
  g_type_ensure(cwc_connection_settings_get_type());g_object_set(e_source_get_extension(source,CONNECTION_EXTENSION),"authorization-pending",pending,NULL);
}
