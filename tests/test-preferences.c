/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "screenshot.h"
#include "config.h"
#include "app/preferences.h"
#include "app/date-calendar.h"
#include "calendar/layout.h"
#include <gio/gdesktopappinfo.h>
#include <glib/gstdio.h>
#include <sys/stat.h>
#include <libintl.h>
#include <locale.h>
static gchar *executable,*config,*autostart,*system_autostart;
static void reset(void) { g_remove(config); g_remove(autostart); g_remove(system_autostart); }
static void pump(void) { while(g_main_context_iteration(NULL,FALSE)); }
static GtkWidget *named(GtkWidget *root,const gchar *name) {
  if(!g_strcmp0(gtk_widget_get_name(root),name)) return root;
  if(!GTK_IS_CONTAINER(root)) return NULL;
  GList *children=gtk_container_get_children(GTK_CONTAINER(root)); GtkWidget *found=NULL;
  for(GList *it=children;it && !found;it=it->next) found=named(it->data,name);
  g_list_free(children); return found;
}
static void persistence(void) {
  reset();
  g_autoptr(CwcPreferences) p=cwc_preferences_new(executable);
  g_assert_true(cwc_preferences_background(p)); g_assert_true(cwc_preferences_reminders(p));
  g_assert_false(cwc_preferences_autostart(p));
  g_autoptr(GError) error=NULL;
  g_assert_true(cwc_preferences_set_reminders(p,FALSE,&error)); g_assert_no_error(error);
  g_autoptr(GKeyFile) file=g_key_file_new(); g_assert_true(g_key_file_load_from_file(file,config,G_KEY_FILE_NONE,&error)); g_assert_no_error(error);
  g_key_file_set_string(file,"Extension","Unknown","保留"); g_assert_true(g_key_file_save_to_file(file,config,&error)); g_assert_no_error(error);
  g_assert_true(cwc_preferences_set_background(p,FALSE,&error)); g_assert_no_error(error);
  g_assert_true(g_key_file_load_from_file(file,config,G_KEY_FILE_NONE,&error)); g_assert_no_error(error);
  g_autofree gchar *unknown=g_key_file_get_string(file,"Extension","Unknown",NULL); g_assert_cmpstr(unknown,==,"保留");
  g_autoptr(CwcPreferences) copy=cwc_preferences_new(executable);
  g_assert_false(cwc_preferences_background(copy)); g_assert_false(cwc_preferences_reminders(copy));
  struct stat st; g_assert_cmpint(g_stat(config,&st),==,0); g_assert_cmpint(st.st_mode&0777,==,0600);
  g_assert_true(cwc_preferences_set_background(p,TRUE,&error)); g_assert_true(cwc_preferences_set_reminders(p,TRUE,&error)); g_assert_no_error(error);
}
static void invalid(void) {
  reset();
  g_autoptr(CwcPreferences) seed=cwc_preferences_new(executable); g_assert_true(cwc_preferences_set_reminders(seed,TRUE,NULL));
  g_autofree gchar *original=NULL; g_assert_true(g_file_get_contents(config,&original,NULL,NULL));
  const gchar *bad[]={"[broken","[General]\nVersion=99\n","[Background]\nReminders=perhaps\n"};
  for(guint i=0;i<G_N_ELEMENTS(bad);i++) {
    g_assert_true(g_file_set_contents(config,bad[i],-1,NULL));
    g_autoptr(CwcPreferences) p=cwc_preferences_new(executable);
    g_assert_nonnull(cwc_preferences_load_error(p)); g_assert_true(cwc_preferences_background(p)); g_assert_true(cwc_preferences_reminders(p));
    g_autoptr(GError) error=NULL; g_assert_false(cwc_preferences_set_reminders(p,FALSE,&error)); g_assert_nonnull(error);
    g_autofree gchar *text=NULL; g_assert_true(g_file_get_contents(config,&text,NULL,NULL)); g_assert_cmpstr(text,==,bad[i]);
  }
  g_assert_true(g_file_set_contents(config,original,-1,NULL));
}
static void language(void) {
  reset();g_autoptr(GError) error=NULL;
  g_autoptr(CwcPreferences) p=cwc_preferences_new(executable);
  g_assert_cmpstr(cwc_preferences_language(p),==,"");
  g_assert_true(cwc_preferences_set_language(p,"zh_CN",&error));g_assert_no_error(error);
  g_assert_true(cwc_preferences_set_reminders(p,FALSE,&error));g_assert_no_error(error);
  g_autoptr(CwcPreferences) restored=cwc_preferences_new(executable);
  g_assert_cmpstr(cwc_preferences_language(restored),==,"zh_CN");g_assert_false(cwc_preferences_reminders(restored));
  g_assert_false(cwc_preferences_set_language(p,"unsupported",&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT);g_clear_error(&error);
  g_assert_cmpstr(cwc_preferences_language(p),==,"zh_CN");
  g_assert_true(cwc_preferences_set_language(p,"",&error));g_assert_no_error(error);
}
static void language_matching(void) {
  const gchar *inputs[]={"en_GB.UTF-8","zh-Hant-TW","ja_JP.UTF-8","ko_KR","ru_RU@variant","ar_EG","vi_VN","th_TH","de_AT","fr_CA","sw_TZ","es_ES:fr_CA:en","xx_XX","C.UTF-8",""};
  const gchar *expected[]={"en","zh_CN","ja","ko","ru","ar","vi","th","de","fr","sw","fr","en","en","en"};
  for(guint i=0;i<G_N_ELEMENTS(inputs);i++) g_assert_cmpstr(cwc_preferences_match_language(inputs[i]),==,expected[i]);
  reset();cwc_preferences_apply_language();g_assert_false(g_file_test(config,G_FILE_TEST_EXISTS));
  g_autoptr(CwcPreferences) p=cwc_preferences_new(executable);gsize count;
  const CwcLanguage *languages=cwc_preferences_languages(&count);g_assert_cmpuint(count,==,11);
  for(gsize i=0;i<count;i++) {
    g_assert_true(cwc_preferences_set_language(p,languages[i].code,NULL));
    g_assert_cmpint(cwc_preferences_language_is_rtl(),==,!strcmp(languages[i].code,"ar"));
    if(strcmp(languages[i].code,"en")) g_assert_cmpstr(dgettext(GETTEXT_PACKAGE,"New event"),!=,"New event");
  }
  g_assert_true(cwc_preferences_set_language(p,"en",NULL));
}
static void first_language(void) {
  if(g_test_subprocess()) {
    reset();cwc_preferences_apply_language();
    g_assert_cmpstr(g_getenv("LANGUAGE"),==,"ja");
    g_assert_cmpstr(dgettext(GETTEXT_PACKAGE,"New event"),==,"新しい日程");
    g_assert_false(g_file_test(config,G_FILE_TEST_EXISTS));return;
  }
  g_autofree gchar *saved=g_strdup(g_getenv("LANGUAGE"));
  g_setenv("LANGUAGE","xx_XX:ja_JP.UTF-8:en",TRUE);
  g_test_trap_subprocess(NULL,10*G_USEC_PER_SEC,0);
  if(saved) g_setenv("LANGUAGE",saved,TRUE);else g_unsetenv("LANGUAGE");
  g_test_trap_assert_passed();
}
static void startup(void) {
  reset();
  g_autoptr(CwcPreferences) p=cwc_preferences_new(executable); g_autoptr(GError) error=NULL;
  g_autofree gchar *system_directory=g_path_get_dirname(system_autostart);
  g_assert_cmpint(g_mkdir_with_parents(system_directory,0700),==,0);
  g_assert_true(g_file_set_contents(system_autostart,"[Desktop Entry]\nType=Application\nExec=clock-with-caldav --background\n",-1,&error)); g_assert_no_error(error);
  g_assert_true(cwc_preferences_autostart(p));
  g_assert_true(cwc_preferences_set_autostart(p,FALSE,&error)); g_assert_no_error(error); g_assert_false(cwc_preferences_autostart(p));
  g_assert_true(g_file_test(system_autostart,G_FILE_TEST_EXISTS));
  g_assert_true(cwc_preferences_set_autostart(p,TRUE,&error)); g_assert_no_error(error); g_assert_true(cwc_preferences_autostart(p));
  g_autoptr(GDesktopAppInfo) app=g_desktop_app_info_new_from_filename(autostart); g_assert_nonnull(app);
  g_assert_true(g_app_info_launch(G_APP_INFO(app),NULL,NULL,&error)); g_assert_no_error(error);
  g_autofree gchar *marker=g_build_filename(g_get_user_runtime_dir(),"startup-arguments",NULL);
  gint64 until=g_get_monotonic_time()+5*G_USEC_PER_SEC;
  while(!g_file_test(marker,G_FILE_TEST_EXISTS) && g_get_monotonic_time()<until) { pump(); g_usleep(10000); }
  g_autofree gchar *args=NULL; g_assert_true(g_file_get_contents(marker,&args,NULL,&error)); g_assert_no_error(error); g_assert_cmpstr(args,==,"--background\n");
  g_assert_true(cwc_preferences_set_background(p,FALSE,&error)); g_assert_no_error(error); g_assert_false(cwc_preferences_autostart(p));
  g_autoptr(GKeyFile) desktop=g_key_file_new(); g_assert_true(g_key_file_load_from_file(desktop,autostart,G_KEY_FILE_NONE,NULL)); g_assert_true(g_key_file_get_boolean(desktop,"Desktop Entry","Hidden",NULL));
  g_assert_false(cwc_preferences_set_autostart(p,TRUE,&error)); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_FAILED); g_clear_error(&error);
  g_assert_true(cwc_preferences_set_background(p,TRUE,&error)); g_assert_no_error(error);
  g_autoptr(CwcPreferences) unavailable=cwc_preferences_new(g_get_user_runtime_dir());
  g_assert_false(cwc_preferences_set_autostart(unavailable,TRUE,&error)); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT); g_clear_error(&error);
  g_autofree gchar *directory=g_path_get_dirname(autostart),*backup=g_strconcat(directory,".saved",NULL);
  g_assert_cmpint(g_rename(directory,backup),==,0); g_assert_true(g_file_set_contents(directory,"blocked",-1,NULL));
  g_assert_false(cwc_preferences_set_autostart(p,TRUE,&error)); g_assert_nonnull(error); g_clear_error(&error);
  g_assert_cmpint(g_remove(directory),==,0); g_assert_cmpint(g_rename(backup,directory),==,0); g_assert_false(cwc_preferences_autostart(p));
}
static void screenshot(GtkWidget *window,const gchar *stem) {
  const gchar *directory=g_getenv("CWC_TEST_ARTIFACT_DIR"); if(!directory) return;
  gint64 until=g_get_monotonic_time()+200000;
  do { pump(); g_usleep(1000); } while(g_get_monotonic_time()<until);
  g_assert_cmpint(g_mkdir_with_parents(directory,0755),==,0);
  gint width,height; gtk_window_get_size(GTK_WINDOW(window),&width,&height);
  g_autoptr(GdkPixbuf) pic=cwc_test_pixbuf_from_window(gtk_widget_get_window(window),0,0,width,height); g_assert_nonnull(pic);
  g_autofree gchar *name=g_strdup_printf("%s%s.png",stem,g_getenv("CWC_TEST_LOCALEDIR") ? "-zh" : "");
  g_autofree gchar *path=g_build_filename(directory,name,NULL); g_assert_true(gdk_pixbuf_save(pic,path,"png",NULL,NULL));
}
static void ui(void) {
  reset();
  g_autoptr(CwcPreferences) p=cwc_preferences_new(executable); g_autoptr(GError) error=NULL;
  g_autoptr(GtkApplication) app=gtk_application_new("org.xfce.ClockWithCalDAV.PreferencesTest",G_APPLICATION_NON_UNIQUE);
  g_assert_true(g_application_register(G_APPLICATION(app),NULL,&error)); g_assert_no_error(error);
  GtkWidget *dialog=cwc_preferences_dialog_new(app,p); g_object_ref_sink(dialog); gtk_widget_show_all(dialog); pump();
  if(g_getenv("CWC_TEST_LOCALEDIR")) g_assert_cmpstr(gtk_window_get_title(GTK_WINDOW(dialog)),==,"偏好设置");
  GtkWidget *combo=named(dialog,"preferences-language");
  g_assert_cmpstr(gtk_combo_box_get_active_id(GTK_COMBO_BOX(combo)),==,"");
  gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo),"zh_CN");g_assert_cmpstr(cwc_preferences_language(p),==,"zh_CN");
  g_assert_cmpstr(gtk_window_get_title(GTK_WINDOW(dialog)),==,"偏好设置");
  g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(named(dialog,"preferences-reminders"))),==,"启用日程提醒");
  gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo),"en");g_assert_cmpstr(cwc_preferences_language(p),==,"en");
  g_assert_cmpstr(gtk_window_get_title(GTK_WINDOW(dialog)),==,"Preferences");
  g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(named(dialog,"preferences-reminders"))),==,"Enable calendar reminders");
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(named(dialog,"preferences-error"))),==,"");
  gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo),"");g_assert_cmpstr(cwc_preferences_language(p),==,"");
  GtkWidget *reminders=named(dialog,"preferences-reminders"),*background=named(dialog,"preferences-background"),*start=named(dialog,"preferences-autostart");
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(reminders),FALSE); g_assert_false(cwc_preferences_reminders(p));
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(start),TRUE); g_assert_true(cwc_preferences_autostart(p));
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(background),FALSE); g_assert_false(cwc_preferences_background(p)); g_assert_false(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(start))); g_assert_false(gtk_widget_get_sensitive(start));
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(background),TRUE); g_assert_true(gtk_widget_get_sensitive(start));
  g_autofree gchar *directory=g_path_get_dirname(config),*backup=g_strconcat(directory,".saved",NULL);
  g_assert_cmpint(g_rename(directory,backup),==,0); g_assert_true(g_file_set_contents(directory,"blocked",-1,NULL));
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(reminders),TRUE);
  g_assert_false(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(reminders))); g_assert_false(cwc_preferences_reminders(p));
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(named(dialog,"preferences-error"))),!=,"");
  if(g_getenv("CWC_TEST_LOCALEDIR")) g_assert_true(g_str_has_prefix(gtk_label_get_text(GTK_LABEL(named(dialog,"preferences-error"))),"无法保存偏好设置："));
  screenshot(dialog,"preferences-error");
  g_assert_cmpint(g_remove(directory),==,0); g_assert_cmpint(g_rename(backup,directory),==,0);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(reminders),TRUE); g_assert_true(cwc_preferences_reminders(p));
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(named(dialog,"preferences-error"))),==,"");
  for(gsize i=0,count; cwc_preferences_languages(&count) && i<count;i++) {
    const CwcLanguage *languages=cwc_preferences_languages(NULL);
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo),languages[i].code);
    g_assert_cmpint(gtk_widget_get_direction(dialog),==,!strcmp(languages[i].code,"ar") ? GTK_TEXT_DIR_RTL:GTK_TEXT_DIR_LTR);
    if(strcmp(languages[i].code,"en")) g_assert_cmpstr(gtk_window_get_title(GTK_WINDOW(dialog)),!=,"Preferences");
  }
  gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo),"en");
  screenshot(dialog,"preferences");
  gtk_widget_destroy(dialog); g_assert_true(cwc_preferences_set_reminders(p,FALSE,&error)); g_assert_no_error(error); g_object_unref(dialog);
}
static GtkWidget *number_button(GtkWidget *root,const gchar *number) {
  if(GTK_IS_LABEL(root) && !g_strcmp0(gtk_label_get_text(GTK_LABEL(root)),number) && !gtk_style_context_has_class(gtk_widget_get_style_context(root),"dim-label")) {
    GtkWidget *box=gtk_widget_get_parent(root),*button=box ? gtk_widget_get_parent(box):NULL;
    if(GTK_IS_TOGGLE_BUTTON(button))return button;
  }
  if(GTK_IS_CONTAINER(root)) {GList *children=gtk_container_get_children(GTK_CONTAINER(root));GtkWidget *found=NULL;for(GList *it=children;it && !found;it=it->next)found=number_button(it->data,number);g_list_free(children);return found;}return NULL;
}
static void calendar_defaults(void) {
  reset();g_autoptr(CwcPreferences) p=cwc_preferences_new(executable);
  g_assert_cmpuint(cwc_preferences_week_start(p),==,cwc_locale_week_start());
  g_assert_cmpuint(cwc_preferences_timed_reminder(p),==,15);g_assert_cmpuint(cwc_preferences_all_day_reminder(p),==,540);
  g_assert_true(cwc_preferences_set_timed_reminder(p,42,NULL));g_assert_true(cwc_preferences_set_all_day_reminder(p,485,NULL));
  GtkWidget *window=gtk_window_new(GTK_WINDOW_TOPLEVEL),*calendar=cwc_date_calendar_new();gtk_container_add(GTK_CONTAINER(window),calendar);gtk_widget_show_all(window);
  cwc_date_calendar_select_month(CWC_DATE_CALENDAR(calendar),10,2026);cwc_date_calendar_select_day(CWC_DATE_CALENDAR(calendar),25);
  for(guint first=0;first<7;first++) {
    g_assert_true(cwc_preferences_set_week_start(p,first,NULL));cwc_date_calendar_refresh(CWC_DATE_CALENDAR(calendar));
    GtkWidget *one=number_button(calendar,"1");g_assert_nonnull(one);gint column=-1;
    gtk_container_child_get(GTK_CONTAINER(gtk_widget_get_parent(one)),one,"left-attach",&column,NULL);
    g_assert_cmpint(column,==,(7-first)%7+1);
    guint y,m,d;cwc_date_calendar_get_date(CWC_DATE_CALENDAR(calendar),&y,&m,&d);g_assert_cmpuint(y,==,2026);g_assert_cmpuint(m,==,10);g_assert_cmpuint(d,==,25);
    g_autoptr(CwcPreferences) restored=cwc_preferences_new(executable);g_assert_cmpuint(cwc_preferences_week_start(restored),==,first);g_assert_cmpuint(cwc_preferences_timed_reminder(restored),==,42);g_assert_cmpuint(cwc_preferences_all_day_reminder(restored),==,485);
  }
  GtkWidget *one=number_button(calendar,"1");gtk_button_clicked(GTK_BUTTON(one));guint day;cwc_date_calendar_get_date(CWC_DATE_CALENDAR(calendar),NULL,NULL,&day);g_assert_cmpuint(day,==,1);
  GdkEventKey event={.type=GDK_KEY_PRESS,.keyval=GDK_KEY_Right};gboolean handled=FALSE;g_signal_emit_by_name(one,"key-press-event",&event,&handled);g_assert_true(handled);cwc_date_calendar_get_date(CWC_DATE_CALENDAR(calendar),NULL,NULL,&day);g_assert_cmpuint(day,==,2);
  cwc_date_calendar_select_month(CWC_DATE_CALENDAR(calendar),0,1);cwc_date_calendar_select_month(CWC_DATE_CALENDAR(calendar),11,9999);
  g_autoptr(GError) error=NULL;g_assert_false(cwc_preferences_set_week_start(p,7,&error));g_assert_nonnull(error);g_clear_error(&error);g_assert_false(cwc_preferences_set_all_day_reminder(p,1440,&error));g_assert_nonnull(error);
  gtk_widget_destroy(window);reset();
}
int main(int argc,char **argv) {
  g_autofree gchar *system_directory=g_build_filename(g_getenv("XDG_CONFIG_HOME"),"system",NULL);
  g_setenv("XDG_CONFIG_DIRS",system_directory,TRUE);
  gtk_test_init(&argc,&argv,NULL);
  bindtextdomain(GETTEXT_PACKAGE,g_getenv("CWC_TEST_RUNTIME_LOCALEDIR") ?: LOCALEDIR);bind_textdomain_codeset(GETTEXT_PACKAGE,"UTF-8");
  const gchar *locale=g_getenv("CWC_TEST_LOCALEDIR");
  if(locale) {
    g_assert_nonnull(setlocale(LC_ALL,""));
    bindtextdomain(GETTEXT_PACKAGE,locale); bind_textdomain_codeset(GETTEXT_PACKAGE,"UTF-8");
    g_assert_cmpstr(g_dgettext(GETTEXT_PACKAGE,"Enable calendar reminders"),==,"启用日程提醒");
  }
  g_assert_nonnull(g_getenv("CWC_TEST_ISOLATED"));
  config=g_build_filename(g_get_user_config_dir(),"clock-with-caldav","preferences.ini",NULL);
  autostart=g_build_filename(g_get_user_config_dir(),"autostart","org.xfce.ClockWithCalDAV.desktop",NULL);
  system_autostart=g_build_filename(system_directory,"autostart","org.xfce.ClockWithCalDAV.desktop",NULL);
  executable=g_build_filename(g_get_user_runtime_dir(),"日历 with =equal \"quotes\" $dollar `ticks` %percent \\slash",NULL);
  g_autofree gchar *marker=g_build_filename(g_get_user_runtime_dir(),"startup-arguments",NULL),*quoted=g_shell_quote(marker);
  g_autofree gchar *script=g_strdup_printf("#!/bin/sh\nprintf '%%s\\n' \"$@\" > %s\n",quoted);
  g_assert_true(g_file_set_contents(executable,script,-1,NULL)); g_assert_cmpint(g_chmod(executable,0700),==,0);
  g_test_add_func("/preferences/calendar-defaults",calendar_defaults);
  g_test_add_func("/preferences/language",language);
  g_test_add_func("/preferences/matching",language_matching);
  g_test_add_func("/preferences/first-language",first_language);
  g_test_add_func("/preferences/persistence",persistence); g_test_add_func("/preferences/invalid-file",invalid);
  g_test_add_func("/preferences/autostart",startup); g_test_add_func("/preferences/dialog",ui);
  int result=g_test_run(); g_free(executable); g_free(config); g_free(autostart); g_free(system_autostart); return result;
}
