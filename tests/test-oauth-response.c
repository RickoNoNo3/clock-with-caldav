/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/oauth-response.h"
#include <gio/gdesktopappinfo.h>
#include <glib/gstdio.h>
#include <string.h>
static gchar *stub,*capture;
static gchar *contents(const gchar *file) {gchar *data=NULL;g_autoptr(GError) error=NULL;g_assert_true(g_file_get_contents(file,&data,NULL,&error));g_assert_no_error(error);return data;}
static gchar *handler_path(void) {return g_build_filename(g_get_user_data_dir(),"applications","org.xfce.ClockWithCalDAV.OAuth2.desktop",NULL);}
static void registration(void) {
  const gchar *scheme="com.example.cwc.synthetic";g_autoptr(GError) error=NULL;
  gboolean registered=cwc_oauth_response_ensure_scheme(scheme,stub,&error);if(!registered) {g_autofree gchar *debug_path=handler_path(),*debug=contents(debug_path);g_test_message("Desktop handler: %s",debug);}g_assert_no_error(error);g_assert_true(registered);g_autoptr(GSubprocess) lookup=g_subprocess_new(G_SUBPROCESS_FLAGS_NONE,NULL,g_get_prgname(),"--lookup",scheme,"org.xfce.ClockWithCalDAV.OAuth2.desktop",NULL);g_assert_nonnull(lookup);g_assert_true(g_subprocess_wait_check(lookup,NULL,&error));g_assert_no_error(error);g_autofree gchar *path=handler_path();g_autoptr(GDesktopAppInfo) info=g_desktop_app_info_new_from_filename(path);g_assert_nonnull(info);
  g_autofree gchar *before=contents(path);g_assert_nonnull(strstr(before,"NoDisplay=true"));g_assert_nonnull(strstr(before,"--oauth-response %u"));g_assert_null(strstr(before,"code="));
  g_assert_true(cwc_oauth_response_ensure_scheme(scheme,stub,&error));g_assert_no_error(error);g_autofree gchar *after=contents(path);g_assert_cmpstr(before,==,after);
  const gchar *uri="com.example.cwc.synthetic:/callback?state=synthetic&code=%24%28not-a-command%29";GList *uris=g_list_prepend(NULL,(gpointer)uri);gboolean launched=g_app_info_launch_uris(G_APP_INFO(info),uris,NULL,&error);g_list_free(uris);g_assert_no_error(error);g_assert_true(launched);
  gint64 deadline=g_get_monotonic_time()+5*G_USEC_PER_SEC;while(!g_file_test(capture,G_FILE_TEST_EXISTS) && g_get_monotonic_time()<deadline) {while(g_main_context_iteration(NULL,FALSE));g_usleep(1000);}
  g_autofree gchar *arguments=contents(capture),*expected=g_strdup_printf("--oauth-response\n%s\n",uri);g_assert_cmpstr(arguments,==,expected);
}
static void existing_choice(void) {
  const gchar *scheme="com.example.cwc.existing";g_autofree gchar *path=g_build_filename(g_get_user_data_dir(),"applications","cwc-existing-choice.desktop",NULL),*own_path=handler_path(),*before=NULL;
  if(!g_file_test(own_path,G_FILE_TEST_EXISTS)) {g_autoptr(GError) setup_error=NULL;g_assert_true(cwc_oauth_response_ensure_scheme("com.example.cwc.baseline",stub,&setup_error));g_assert_no_error(setup_error);}
  before=contents(own_path);
  const gchar *file="[Desktop Entry]\nType=Application\nName=Existing application\nExec=/bin/true %u\nTryExec=/bin/true\nNoDisplay=true\nMimeType=x-scheme-handler/com.example.cwc.existing;\n";g_autoptr(GError) error=NULL;g_assert_true(g_file_set_contents(path,file,-1,&error));g_assert_no_error(error);g_autofree gchar *applications=g_build_filename(g_get_user_data_dir(),"applications",NULL),*updater=g_find_program_in_path("update-desktop-database");g_assert_nonnull(updater);gchar *update_argv[]={updater,applications,NULL};gint update_status=0;g_assert_true(g_spawn_sync(NULL,update_argv,NULL,G_SPAWN_SEARCH_PATH,NULL,NULL,NULL,NULL,&update_status,&error));g_assert_no_error(error);g_assert_true(g_spawn_check_wait_status(update_status,&error));g_assert_no_error(error);
  g_autofree gchar *mimeapps=g_build_filename(g_get_user_config_dir(),"mimeapps.list",NULL);g_autoptr(GKeyFile) associations=g_key_file_new();g_key_file_load_from_file(associations,mimeapps,G_KEY_FILE_KEEP_COMMENTS|G_KEY_FILE_KEEP_TRANSLATIONS,NULL);g_key_file_set_string(associations,"Default Applications","x-scheme-handler/com.example.cwc.existing","cwc-existing-choice.desktop");gsize association_size=0;g_autofree gchar *association_data=g_key_file_to_data(associations,&association_size,&error);g_assert_no_error(error);g_assert_true(g_file_set_contents(mimeapps,association_data,association_size,&error));g_assert_no_error(error);
  g_autoptr(GSubprocess) lookup=g_subprocess_new(G_SUBPROCESS_FLAGS_NONE,NULL,g_get_prgname(),"--ensure-existing",scheme,stub,"cwc-existing-choice.desktop",NULL);g_assert_nonnull(lookup);g_assert_true(g_subprocess_wait_check(lookup,NULL,&error));g_assert_no_error(error);g_autofree gchar *after=contents(own_path);g_assert_cmpstr(before,==,after);
}
static void bad_input(void) {
  const gchar *schemes[]={"http","https","file","javascript","com.example;other","com.example\nother",NULL};
  for(guint i=0;schemes[i];i++) {g_autoptr(GError) error=NULL;g_assert_false(cwc_oauth_response_ensure_scheme(schemes[i],stub,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT);}
  g_autoptr(GError) error=NULL;g_assert_false(cwc_oauth_response_ensure_scheme("com.example.cwc.bad","relative-path",&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT);
  g_assert_cmpint(cwc_oauth_response_forward("not a callback"),==,2);g_assert_cmpint(cwc_oauth_response_forward("https://user:secret@example.invalid/callback?code=synthetic"),==,2);g_assert_cmpint(cwc_oauth_response_forward("com.example.cwc.synthetic:/callback#code=synthetic"),==,2);
}
static void no_receiver(void) {g_assert_cmpint(cwc_oauth_response_forward("com.example.cwc.synthetic:/callback?code=synthetic&state=unknown"),==,1);}
static void removed_executable(void) {
  const gchar *scheme="com.example.cwc.removed";g_autoptr(GError) error=NULL;g_assert_true(cwc_oauth_response_ensure_scheme(scheme,stub,&error));g_assert_no_error(error);g_assert_cmpint(g_unlink(stub),==,0);g_autoptr(GAppInfo) info=g_app_info_get_default_for_uri_scheme(scheme);g_assert_null(info);
}
int main(int argc,char **argv) {
  if(argc==4 && !strcmp(argv[1],"--lookup")) {g_autoptr(GAppInfo) selected=g_app_info_get_default_for_uri_scheme(argv[2]);return selected && !g_strcmp0(g_app_info_get_id(selected),argv[3]) ? 0:1;}
  if(argc==5 && !strcmp(argv[1],"--ensure-existing")) {g_autoptr(GError) error=NULL;if(!cwc_oauth_response_ensure_scheme(argv[2],argv[3],&error)) return 1;g_autoptr(GAppInfo) selected=g_app_info_get_default_for_uri_scheme(argv[2]);return selected && !g_strcmp0(g_app_info_get_id(selected),argv[4]) ? 0:1;}
  if(g_strcmp0(g_getenv("CWC_TEST_ISOLATED"),"1")) {g_printerr("Run URI association tests through tests/run-isolated.sh.\n");return 77;}
  g_test_init(&argc,&argv,NULL);g_autoptr(GError) error=NULL;stub=g_build_filename(g_get_user_cache_dir(),"OAuth handler with spaces % $ ` \"",NULL);capture=g_build_filename(g_get_user_cache_dir(),"oauth-handler-arguments",NULL);g_autofree gchar *target=g_shell_quote(capture),*script=g_strdup_printf("#!/bin/sh\nprintf '%%s\\n' \"$@\" > %s\n",target);
  g_assert_true(g_file_set_contents(stub,script,-1,&error));g_assert_no_error(error);g_assert_cmpint(g_chmod(stub,0700),==,0);
  g_test_add_func("/oauth-response/registration-and-arguments",registration);g_test_add_func("/oauth-response/existing-user-choice",existing_choice);g_test_add_func("/oauth-response/invalid-input",bad_input);g_test_add_func("/oauth-response/no-receiver",no_receiver);g_test_add_func("/oauth-response/removed-executable",removed_executable);gint status=g_test_run();g_free(stub);g_free(capture);return status;
}
