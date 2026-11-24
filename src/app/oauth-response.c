/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/oauth-response.h"
#include <gio/gdesktopappinfo.h>
#include <glib/gstdio.h>
#include <glib/gi18n-lib.h>
#include <errno.h>
#include <string.h>
static gboolean private_scheme(const gchar *scheme) {
  if(!scheme || !*scheme) return FALSE;
  if(!strcmp(scheme,"eds-oauth2")) return TRUE;
  if(!strchr(scheme,'.') || !g_ascii_isalpha(*scheme)) return FALSE;
  for(const gchar *at=scheme;*at;at++) if(!g_ascii_isalnum(*at) && *at!='+' && *at!='-' && *at!='.') return FALSE;
  return TRUE;
}
gboolean cwc_oauth_response_ensure_scheme(const gchar *scheme,const gchar *executable,GError **error) {
  if(!private_scheme(scheme) || !executable || !g_path_is_absolute(executable) || !g_file_test(executable,G_FILE_TEST_IS_EXECUTABLE)) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Could not configure the OAuth callback handler"));return FALSE;}
  g_autofree gchar *normalized=g_ascii_strdown(scheme,-1);g_autoptr(GAppInfo) existing=g_app_info_get_default_for_uri_scheme(normalized);
  if(existing) return TRUE;
  g_autofree gchar *directory=g_build_filename(g_get_user_data_dir(),"applications",NULL),*path=g_build_filename(directory,"org.xfce.ClockWithCalDAV.OAuth2.desktop",NULL);
  if(g_mkdir_with_parents(directory,0700)) {g_set_error_literal(error,G_IO_ERROR,g_io_error_from_errno(errno),_("Could not configure the OAuth callback handler"));return FALSE;}
  g_autoptr(GKeyFile) file=g_key_file_new();g_key_file_load_from_file(file,path,G_KEY_FILE_KEEP_TRANSLATIONS,NULL);
  const gchar *group="Desktop Entry";g_key_file_set_string(file,group,"Type","Application");g_key_file_set_string(file,group,"Name",_("Clock with CalDAV"));g_key_file_set_boolean(file,group,"NoDisplay",TRUE);g_key_file_set_boolean(file,group,"Terminal",FALSE);g_key_file_set_string(file,group,"TryExec",executable);
  /* env keeps percent escapes in the executable argument out of GIO's
   * pre-expansion executable lookup. No shell evaluates the command. */
  GString *quoted=g_string_new("/usr/bin/env \"");for(const gchar *at=executable;*at;at++) {if(*at=='%') {g_string_append(quoted,"%%");continue;}if(*at=='\\' || *at=='\"' || *at=='$' || *at=='`') g_string_append_c(quoted,'\\');g_string_append_c(quoted,*at);}g_string_append(quoted,"\" --oauth-response %u");g_key_file_set_string(file,group,"Exec",quoted->str);g_string_free(quoted,TRUE);
  gsize count=0;g_auto(GStrv) previous=g_key_file_get_string_list(file,group,"MimeType",&count,NULL);g_autoptr(GPtrArray) types=g_ptr_array_new_with_free_func(g_free);
  for(gsize i=0;i<count;i++) if(previous[i] && *previous[i]) g_ptr_array_add(types,g_strdup(previous[i]));
  g_autofree gchar *type=g_strconcat("x-scheme-handler/",normalized,NULL);gboolean present=FALSE;
  for(guint i=0;i<types->len;i++) if(!strcmp(types->pdata[i],type)) present=TRUE;
  if(!present) g_ptr_array_add(types,g_strdup(type));
  g_key_file_set_string_list(file,group,"MimeType",(const gchar * const *)types->pdata,types->len);
  gsize length=0;g_autofree gchar *data=g_key_file_to_data(file,&length,error);if(!data || !g_file_set_contents(path,data,length,error)) return FALSE;
  g_autofree gchar *updater=g_find_program_in_path("update-desktop-database");
  if(!updater) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("Could not configure the OAuth callback handler"));return FALSE;}
  gchar *update_argv[]={updater,directory,NULL};gint update_status=0;
  if(!g_spawn_sync(NULL,update_argv,NULL,G_SPAWN_SEARCH_PATH,NULL,NULL,NULL,NULL,&update_status,error) || !g_spawn_check_wait_status(update_status,error)) return FALSE;
  g_autoptr(GDesktopAppInfo) info=g_desktop_app_info_new_from_filename(path);
  if(!info) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_FAILED,_("Could not configure the OAuth callback handler"));return FALSE;}
  return g_app_info_set_as_default_for_type(G_APP_INFO(info),type,error);
}
gint cwc_oauth_response_forward(const gchar *uri) {
  if(!uri || strlen(uri)>65535 || !g_utf8_validate(uri,-1,NULL)) return 2;
  g_autoptr(GUri) parsed=g_uri_parse(uri,G_URI_FLAGS_ENCODED,NULL);if(!parsed || g_uri_get_userinfo(parsed) || g_uri_get_fragment(parsed)) return 2;
  g_autoptr(GDBusConnection) bus=g_bus_get_sync(G_BUS_TYPE_SESSION,NULL,NULL);if(!bus) return 1;
  g_autoptr(GVariant) result=g_dbus_connection_call_sync(bus,"org.gnome.evolution.dataserver.OAuth2Response0","/org/gnome/evolution/dataserver/OAuth2Response","org.gnome.evolution.dataserver.OAuth2Response","ResponseURI",g_variant_new("(s)",uri),G_VARIANT_TYPE_UNIT,G_DBUS_CALL_FLAGS_NO_AUTO_START,5000,NULL,NULL);
  return result ? 0:1;
}
