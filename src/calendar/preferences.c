/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "calendar/preferences.h"
#include "calendar/layout.h"
#include "i18n.h"
#include <glib/gstdio.h>
#include <errno.h>
#include <string.h>
#include <locale.h>
struct _CwcPreferences {
  GObject parent;
  gchar *path, *autostart_path, *executable, *language;
  gboolean background, reminders;
  guint week_start, timed_reminder, all_day_reminder;
  GError *load_error;
};
G_DEFINE_TYPE(CwcPreferences, cwc_preferences, G_TYPE_OBJECT)
static void finalize(GObject *object) {
  CwcPreferences *self=CWC_PREFERENCES(object);
  g_clear_error(&self->load_error);
  g_free(self->language);g_free(self->path); g_free(self->autostart_path); g_free(self->executable);
  G_OBJECT_CLASS(cwc_preferences_parent_class)->finalize(object);
}
static void cwc_preferences_class_init(CwcPreferencesClass *klass) {
  G_OBJECT_CLASS(klass)->finalize=finalize;
  g_signal_new("changed",G_TYPE_FROM_CLASS(klass),G_SIGNAL_RUN_LAST,0,NULL,NULL,NULL,G_TYPE_NONE,0);
}
static void cwc_preferences_init(CwcPreferences *self) {
  self->background=TRUE; self->reminders=TRUE;
  self->week_start=cwc_locale_week_start();self->timed_reminder=15;self->all_day_reminder=9*60;
}
static gboolean load(GKeyFile *file,const gchar *path,GError **error) {
  g_autoptr(GError) local=NULL;
  if(g_key_file_load_from_file(file,path,G_KEY_FILE_KEEP_COMMENTS,&local)) {
    if(g_key_file_has_key(file,"General","Version",NULL)) {
      gint version=g_key_file_get_integer(file,"General","Version",&local);
      if(local) { g_propagate_error(error,g_steal_pointer(&local)); return FALSE; }
      if(version!=1) { g_set_error(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("Unsupported preferences version: %d"),version); return FALSE; }
    }
    const gchar *keys[]={"KeepRunning","Reminders"};
    for(guint i=0;i<G_N_ELEMENTS(keys);i++) if(g_key_file_has_key(file,"Background",keys[i],NULL)) {
      g_key_file_get_boolean(file,"Background",keys[i],&local);
      if(local) { g_propagate_error(error,g_steal_pointer(&local)); return FALSE; }
    }
    return TRUE;
  }
  if(g_error_matches(local,G_FILE_ERROR,G_FILE_ERROR_NOENT)) return TRUE;
  g_propagate_error(error,g_steal_pointer(&local)); return FALSE;
}
static gboolean write_file(GKeyFile *file,const gchar *path,GError **error) {
  g_autofree gchar *directory=g_path_get_dirname(path);
  if(g_mkdir_with_parents(directory,0700)<0) {
    g_set_error(error,G_FILE_ERROR,g_file_error_from_errno(errno),_("Could not create the settings directory: %s"),g_strerror(errno)); return FALSE;
  }
  g_autoptr(GFile) target=g_file_new_for_path(path);
  gsize length=0; g_autofree gchar *text=g_key_file_to_data(file,&length,error);
  return text && g_file_replace_contents(target,text,length,NULL,FALSE,G_FILE_CREATE_PRIVATE|G_FILE_CREATE_REPLACE_DESTINATION,NULL,NULL,error);
}
static guint integer_or(GKeyFile *file,const gchar *group,const gchar *key,guint fallback,guint maximum) {
  g_autoptr(GError) error=NULL;gint value=g_key_file_get_integer(file,group,key,&error);
  return !error && value>=0 && (guint)value<=maximum ? (guint)value:fallback;
}
CwcPreferences *cwc_preferences_new(const gchar *executable) {
  g_return_val_if_fail(executable && g_path_is_absolute(executable),NULL);
  CwcPreferences *self=g_object_new(CWC_TYPE_PREFERENCES,NULL);
  self->executable=g_strdup(executable);
  self->path=g_build_filename(g_get_user_config_dir(),"clock-with-caldav","preferences.ini",NULL);
  self->autostart_path=g_build_filename(g_get_user_config_dir(),"autostart","org.xfce.ClockWithCalDAV.desktop",NULL);
  g_autoptr(GKeyFile) file=g_key_file_new();
  if(load(file,self->path,&self->load_error)) {
    if(g_key_file_has_key(file,"Background","KeepRunning",NULL)) self->background=g_key_file_get_boolean(file,"Background","KeepRunning",NULL);
    if(g_key_file_has_key(file,"Background","Reminders",NULL)) self->reminders=g_key_file_get_boolean(file,"Background","Reminders",NULL);
    self->week_start=integer_or(file,"Calendar","WeekStart",self->week_start,6);
    self->timed_reminder=integer_or(file,"Calendar","TimedReminderMinutes",15,10080);
    self->all_day_reminder=integer_or(file,"Calendar","AllDayReminderMinutes",9*60,1439);
    /* Store the locale-derived choice once; subsequent starts use this value. */
    if(!g_key_file_has_key(file,"Calendar","WeekStart",NULL)) {
      g_key_file_set_integer(file,"General","Version",1);
      g_key_file_set_integer(file,"Calendar","WeekStart",self->week_start);
      write_file(file,self->path,&self->load_error);
    }
  }
  self->language=g_key_file_get_string(file,"General","Language",NULL);
  return self;
}
const GError *cwc_preferences_load_error(CwcPreferences *self) { return self->load_error; }
gboolean cwc_preferences_background(CwcPreferences *self) { return self->background; }
gboolean cwc_preferences_reminders(CwcPreferences *self) { return self->reminders; }
guint cwc_preferences_week_start(CwcPreferences *self) { return self->week_start; }
guint cwc_preferences_timed_reminder(CwcPreferences *self) { return self->timed_reminder; }
guint cwc_preferences_all_day_reminder(CwcPreferences *self) { return self->all_day_reminder; }
guint cwc_preferences_current_week_start(void) {
  g_autofree gchar *path=g_build_filename(g_get_user_config_dir(),"clock-with-caldav","preferences.ini",NULL);
  g_autoptr(GKeyFile) file=g_key_file_new();
  guint fallback=cwc_locale_week_start();if(!load(file,path,NULL))return fallback;
  if(!g_key_file_has_key(file,"Calendar","WeekStart",NULL)) {
    g_key_file_set_integer(file,"General","Version",1);g_key_file_set_integer(file,"Calendar","WeekStart",fallback);write_file(file,path,NULL);
  }
  return integer_or(file,"Calendar","WeekStart",fallback,6);
}
static gboolean set_calendar_integer(CwcPreferences *self,const gchar *key,guint value,guint maximum,guint *field,GError **error) {
  if(value>maximum) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("The calendar preference is out of range."));return FALSE;}
  g_autoptr(GKeyFile) file=g_key_file_new();if(!load(file,self->path,error))return FALSE;
  g_key_file_set_integer(file,"General","Version",1);g_key_file_set_integer(file,"Calendar",key,value);
  if(!write_file(file,self->path,error))return FALSE;
  *field=value;g_clear_error(&self->load_error);g_signal_emit_by_name(self,"changed");return TRUE;
}
gboolean cwc_preferences_set_week_start(CwcPreferences *s,guint n,GError **e) {return set_calendar_integer(s,"WeekStart",n,6,&s->week_start,e);}
gboolean cwc_preferences_set_timed_reminder(CwcPreferences *s,guint n,GError **e) {return set_calendar_integer(s,"TimedReminderMinutes",n,10080,&s->timed_reminder,e);}
gboolean cwc_preferences_set_all_day_reminder(CwcPreferences *s,guint n,GError **e) {return set_calendar_integer(s,"AllDayReminderMinutes",n,1439,&s->all_day_reminder,e);}
gboolean cwc_preferences_autostart(CwcPreferences *self) {
  g_autoptr(GKeyFile) file=g_key_file_new();
  if(g_file_test(self->autostart_path,G_FILE_TEST_EXISTS)) {
    if(!g_key_file_load_from_file(file,self->autostart_path,G_KEY_FILE_NONE,NULL)) return FALSE;
  } else {
    const gchar * const *directories=g_get_system_config_dirs(); gboolean found=FALSE;
    for(guint i=0;directories[i];i++) {
      g_autofree gchar *path=g_build_filename(directories[i],"autostart","org.xfce.ClockWithCalDAV.desktop",NULL);
      if(g_file_test(path,G_FILE_TEST_EXISTS)) {
        found=g_key_file_load_from_file(file,path,G_KEY_FILE_NONE,NULL); break;
      }
    }
    if(!found) return FALSE;
  }
  g_autofree gchar *type=g_key_file_get_string(file,"Desktop Entry","Type",NULL);
  g_autofree gchar *command=g_key_file_get_string(file,"Desktop Entry","Exec",NULL);
  g_autoptr(GError) error=NULL;
  gboolean hidden=FALSE;
  if(g_key_file_has_key(file,"Desktop Entry","Hidden",NULL)) hidden=g_key_file_get_boolean(file,"Desktop Entry","Hidden",&error);
  return !error && !hidden && !g_strcmp0(type,"Application") && command && *command;
}
static gboolean set_boolean(CwcPreferences *self,const gchar *key,gboolean value,GError **error) {
  g_autoptr(GKeyFile) file=g_key_file_new();
  if(!load(file,self->path,error)) return FALSE;
  g_key_file_set_integer(file,"General","Version",1);
  g_key_file_set_boolean(file,"Background",key,value);
  if(!write_file(file,self->path,error)) return FALSE;
  if(!strcmp(key,"KeepRunning")) self->background=value; else self->reminders=value;
  g_clear_error(&self->load_error);
  g_signal_emit_by_name(self,"changed"); return TRUE;
}
gboolean cwc_preferences_set_background(CwcPreferences *self,gboolean value,GError **error) {
  /* Login startup has the same background lifetime as a manual launch. */
  if(!value && cwc_preferences_autostart(self) && !cwc_preferences_set_autostart(self,FALSE,error)) return FALSE;
  return set_boolean(self,"KeepRunning",value,error);
}
gboolean cwc_preferences_set_reminders(CwcPreferences *self,gboolean value,GError **error) { return set_boolean(self,"Reminders",value,error); }
static void append_argument(GString *command,const gchar *argument) {
  g_string_append_c(command,'"');
  for(const gchar *p=argument;*p;p++) {
    if(strchr("\"`$\\",*p)) g_string_append_c(command,'\\');
    g_string_append_c(command,*p); if(*p=='%') g_string_append_c(command,'%');
  }
  g_string_append_c(command,'"');
}
gboolean cwc_preferences_set_autostart(CwcPreferences *self,gboolean value,GError **error) {
  if(value && !self->background) {
    g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_FAILED,_("Enable background operation before enabling login startup.")); return FALSE;
  }
  if(value && (!g_file_test(self->executable,G_FILE_TEST_IS_REGULAR) || !g_file_test(self->executable,G_FILE_TEST_IS_EXECUTABLE))) {
    g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("The calendar executable is unavailable for login startup.")); return FALSE;
  }
  g_autoptr(GKeyFile) file=g_key_file_new();
  g_key_file_set_string(file,"Desktop Entry","Type","Application");
  g_key_file_set_string(file,"Desktop Entry","Name","Clock with CalDAV");
  g_key_file_set_locale_string(file,"Desktop Entry","Name","zh_CN","时钟与日历");
  g_key_file_set_boolean(file,"Desktop Entry","Hidden",!value);
  g_key_file_set_boolean(file,"Desktop Entry","Terminal",FALSE);
  g_key_file_set_boolean(file,"Desktop Entry","StartupNotify",FALSE);
  g_key_file_set_string(file,"Desktop Entry","Icon","x-office-calendar");
  /* The shell receives a fixed program and a separate path argument. This
   * keeps literal percent signs out of desktop executable-name validation;
   * the calendar path is never interpreted as shell source. GKeyFile adds
   * the desktop entry's outer string escapes. */
  GString *command=g_string_new("/bin/sh -c ");
  append_argument(command,"exec \"$1\" --background");
  g_string_append(command," clock-with-caldav ");
  append_argument(command,self->executable);
  g_key_file_set_string(file,"Desktop Entry","Exec",command->str); g_string_free(command,TRUE);
  g_key_file_set_string(file,"Desktop Entry","TryExec",self->executable);
  if(!write_file(file,self->autostart_path,error)) return FALSE;
  g_signal_emit_by_name(self,"changed"); return TRUE;
}

const gchar *cwc_preferences_language(CwcPreferences *self) {return self->language ?: "";}
static const CwcLanguage languages[]={
  {"en","English"},{"zh_CN","简体中文"},{"ja","日本語"},{"ko","한국어"},
  {"ru","Русский"},{"ar","العربية"},{"vi","Tiếng Việt"},{"th","ไทย"},
  {"de","Deutsch"},{"fr","Français"},{"sw","Kiswahili"}
};
const CwcLanguage *cwc_preferences_languages(gsize *length) {
  if(length) *length=G_N_ELEMENTS(languages);
  return languages;
}
static gboolean supported(const gchar *language) {
  for(guint i=0;i<G_N_ELEMENTS(languages);i++) if(!g_strcmp0(language,languages[i].code)) return TRUE;
  return FALSE;
}
const gchar *cwc_preferences_match_language(const gchar *locales) {
  g_auto(GStrv) candidates=g_strsplit(locales ?: "",":",-1);
  for(guint n=0;candidates[n];n++) {
    g_autofree gchar *locale=g_ascii_strdown(candidates[n],-1);
    g_strstrip(locale);g_strdelimit(locale,"-",'_');
    gchar *suffix=strpbrk(locale,".@");if(suffix) *suffix=0;
    if(!strcmp(locale,"c") || !strcmp(locale,"posix")) return "en";
    for(guint i=0;i<G_N_ELEMENTS(languages);i++) {
      const gchar *code=languages[i].code;
      /* Chinese variants share the Simplified Chinese catalog. */
      gsize base=strcspn(code,"_");
      if(!strncmp(locale,code,base) && (!locale[base] || locale[base]=='_')) return code;
    }
  }
  return "en";
}
static const gchar *active_language="en";
gboolean cwc_preferences_language_is_rtl(void) {return !strcmp(active_language,"ar");}
gboolean cwc_preferences_set_language(CwcPreferences *self,const gchar *language,GError **error) {
  g_return_val_if_fail(language!=NULL,FALSE);
  if(*language && !supported(language)) {
    g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Choose a supported language"));return FALSE;
  }
  g_autoptr(GKeyFile) file=g_key_file_new();if(!load(file,self->path,error)) return FALSE;
  g_key_file_set_integer(file,"General","Version",1);g_key_file_set_string(file,"General","Language",language);
  if(!write_file(file,self->path,error)) return FALSE;
  g_free(self->language);self->language=g_strdup(language);cwc_preferences_apply_language();g_signal_emit_by_name(self,"changed");return TRUE;
}
void cwc_preferences_apply_language(void) {
  static gboolean initialized;
  static gchar *system_language,*system_messages;
  if(!initialized) {
    const gchar *priority=g_getenv("LANGUAGE");
    system_messages=g_strdup(setlocale(LC_MESSAGES,NULL));
    const gchar *locale=g_getenv("LC_ALL");
    if(!locale || !*locale) locale=g_getenv("LC_MESSAGES");
    if(!locale || !*locale) locale=g_getenv("LANG");
    system_language=g_strjoin(":",priority && *priority ? priority:"",locale && *locale ? locale:system_messages,NULL);
    initialized=TRUE;
  }
  g_autofree gchar *path=g_build_filename(g_get_user_config_dir(),"clock-with-caldav","preferences.ini",NULL);
  g_autoptr(GKeyFile) file=g_key_file_new();
  g_key_file_load_from_file(file,path,G_KEY_FILE_NONE,NULL);
  g_autofree gchar *language=g_key_file_get_string(file,"General","Language",NULL);
  active_language=cwc_preferences_match_language(system_language);
  if(supported(language)) for(guint i=0;i<G_N_ELEMENTS(languages);i++)
    if(!strcmp(language,languages[i].code)) active_language=languages[i].code;
  /* Changing LC_MESSAGES invalidates gettext's catalog cache. */
  setlocale(LC_MESSAGES,"C");
  g_setenv("LANGUAGE",active_language,TRUE);
  setlocale(LC_MESSAGES,system_messages ?: "");
  const gchar *messages=setlocale(LC_MESSAGES,NULL);
  if(!messages || g_str_has_prefix(messages,"C.") || !strcmp(messages,"C") || !strcmp(messages,"POSIX")) {
    const gchar *locales[]={"en_US.UTF-8","en_GB.UTF-8","de_DE.UTF-8","fr_FR.UTF-8","ja_JP.UTF-8","ko_KR.UTF-8","ru_RU.UTF-8","ar_SA.UTF-8","vi_VN.UTF-8","th_TH.UTF-8","sw_KE.UTF-8","zh_CN.UTF-8"};
    for(guint i=0;i<G_N_ELEMENTS(locales);i++) if(setlocale(LC_MESSAGES,locales[i])) break;
  }
}
