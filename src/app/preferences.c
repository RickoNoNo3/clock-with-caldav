/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/preferences.h"
#include "i18n.h"
typedef struct {
  CwcPreferences *preferences;
  GtkWidget *background,*reminders,*autostart,*error,*language,*window,*language_label,*hint,*description;
  gboolean updating;
} Dialog;
static void disconnected(GtkWidget *window G_GNUC_UNUSED,Dialog *self) { g_signal_handlers_disconnect_by_data(self->preferences,self); }
static void release(gpointer data) { Dialog *self=data; g_signal_handlers_disconnect_by_data(self->preferences,self); g_object_unref(self->preferences); g_free(self); }
static void update(CwcPreferences *preferences,Dialog *self) {
  self->updating=TRUE;
  gtk_window_set_title(GTK_WINDOW(self->window),_("Preferences"));
  gtk_button_set_label(GTK_BUTTON(gtk_dialog_get_widget_for_response(GTK_DIALOG(self->window),GTK_RESPONSE_CLOSE)),_("Close"));
  gtk_label_set_text(GTK_LABEL(self->language_label),_("Language"));atk_object_set_name(gtk_widget_get_accessible(self->language),_("Language"));
  gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(self->language));
  gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(self->language),"",_("System language"));
  gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(self->language),"zh_CN","简体中文");gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(self->language),"en","English");
  gtk_button_set_label(GTK_BUTTON(self->background),_("Continue running after closing calendar windows"));
  gtk_button_set_label(GTK_BUTTON(self->reminders),_("Enable calendar reminders"));gtk_button_set_label(GTK_BUTTON(self->autostart),_("Start in the background when I log in"));
  gtk_label_set_text(GTK_LABEL(self->hint),_("Language changes apply immediately to the calendar and panel popup."));
  gtk_label_set_text(GTK_LABEL(self->description),_("Background operation keeps calendars, pending changes and reminders up to date. Turning it off also disables login startup. Changes take effect immediately."));
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(self->background),cwc_preferences_background(preferences));
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(self->reminders),cwc_preferences_reminders(preferences));
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(self->autostart),cwc_preferences_autostart(preferences));
  gtk_widget_set_sensitive(self->autostart,cwc_preferences_background(preferences));
  gtk_combo_box_set_active_id(GTK_COMBO_BOX(self->language),cwc_preferences_language(preferences));
  self->updating=FALSE;
}
static void toggled(GtkToggleButton *button,Dialog *self) {
  if(self->updating) return;
  g_autoptr(GError) error=NULL; gboolean value=gtk_toggle_button_get_active(button),ok;
  if(GTK_WIDGET(button)==self->background) ok=cwc_preferences_set_background(self->preferences,value,&error);
  else if(GTK_WIDGET(button)==self->reminders) ok=cwc_preferences_set_reminders(self->preferences,value,&error);
  else ok=cwc_preferences_set_autostart(self->preferences,value,&error);
  update(self->preferences,self);
  g_autofree gchar *message=ok ? NULL : g_strdup_printf(_("Could not save preferences: %s"),error->message);
  gtk_label_set_text(GTK_LABEL(self->error),message ?: "");
}
static void language_changed(GtkComboBox *combo,Dialog *self) {
  if(self->updating) return;
  const gchar *language=gtk_combo_box_get_active_id(combo);g_autoptr(GError) error=NULL;
  gboolean ok=language && cwc_preferences_set_language(self->preferences,language,&error);
  update(self->preferences,self);
  gtk_label_set_text(GTK_LABEL(self->error),ok ? "" : error ? error->message:"");
}
GtkWidget *cwc_preferences_dialog_new(GtkApplication *application,CwcPreferences *preferences) {
  GtkWindow *parent=gtk_application_get_active_window(application);
  if(!parent && gtk_application_get_windows(application)) parent=gtk_application_get_windows(application)->data;
  GtkWidget *window=gtk_dialog_new_with_buttons(_("Preferences"),parent,GTK_DIALOG_DESTROY_WITH_PARENT,_("Close"),GTK_RESPONSE_CLOSE,NULL);
  gtk_window_set_application(GTK_WINDOW(window),application); gtk_widget_set_name(window,"calendar-preferences");
  gtk_window_set_default_size(GTK_WINDOW(window),480,-1);
  GtkWidget *box=gtk_dialog_get_content_area(GTK_DIALOG(window)); gtk_container_set_border_width(GTK_CONTAINER(box),18); gtk_box_set_spacing(GTK_BOX(box),12);
  Dialog *self=g_new0(Dialog,1); self->preferences=g_object_ref(preferences);self->window=window;
  GtkWidget *language_row=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,12);
  self->language_label=gtk_label_new(_("Language"));gtk_box_pack_start(GTK_BOX(language_row),self->language_label,FALSE,FALSE,0);
  self->language=gtk_combo_box_text_new();gtk_widget_set_name(self->language,"preferences-language");
  atk_object_set_name(gtk_widget_get_accessible(self->language),_("Language"));
  gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(self->language),"",_("System language"));
  gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(self->language),"zh_CN","简体中文");
  gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(self->language),"en","English");
  gtk_box_pack_end(GTK_BOX(language_row),self->language,TRUE,TRUE,0);gtk_box_pack_start(GTK_BOX(box),language_row,FALSE,FALSE,0);
  g_signal_connect(self->language,"changed",G_CALLBACK(language_changed),self);
  GtkWidget *hint=self->hint=gtk_label_new(_("Language changes apply immediately to the calendar and panel popup."));
  gtk_label_set_line_wrap(GTK_LABEL(hint),TRUE);gtk_label_set_max_width_chars(GTK_LABEL(hint),55);gtk_label_set_xalign(GTK_LABEL(hint),0);
  gtk_style_context_add_class(gtk_widget_get_style_context(hint),"dim-label");gtk_box_pack_start(GTK_BOX(box),hint,FALSE,FALSE,0);
  self->background=gtk_check_button_new_with_label(_("Continue running after closing calendar windows")); gtk_widget_set_name(self->background,"preferences-background");
  self->reminders=gtk_check_button_new_with_label(_("Enable calendar reminders")); gtk_widget_set_name(self->reminders,"preferences-reminders");
  self->autostart=gtk_check_button_new_with_label(_("Start in the background when I log in")); gtk_widget_set_name(self->autostart,"preferences-autostart");
  GtkWidget *description=self->description=gtk_label_new(_("Background operation keeps calendars, pending changes and reminders up to date. Turning it off also disables login startup. Changes take effect immediately."));
  gtk_label_set_line_wrap(GTK_LABEL(description),TRUE); gtk_label_set_max_width_chars(GTK_LABEL(description),55); gtk_label_set_xalign(GTK_LABEL(description),0);
  self->error=gtk_label_new(NULL); gtk_widget_set_name(self->error,"preferences-error"); gtk_label_set_line_wrap(GTK_LABEL(self->error),TRUE); gtk_label_set_line_wrap_mode(GTK_LABEL(self->error),PANGO_WRAP_WORD_CHAR); gtk_label_set_max_width_chars(GTK_LABEL(self->error),55); gtk_label_set_xalign(GTK_LABEL(self->error),0); gtk_style_context_add_class(gtk_widget_get_style_context(self->error),"error");
  gtk_box_pack_start(GTK_BOX(box),description,FALSE,FALSE,0);
  GtkWidget *controls[]={self->background,self->reminders,self->autostart};
  for(guint i=0;i<G_N_ELEMENTS(controls);i++) { gtk_box_pack_start(GTK_BOX(box),controls[i],FALSE,FALSE,0); g_signal_connect(controls[i],"toggled",G_CALLBACK(toggled),self); }
  gtk_box_pack_start(GTK_BOX(box),self->error,FALSE,FALSE,0);
  update(preferences,self);
  const GError *load_error=cwc_preferences_load_error(preferences);
  if(load_error) {
    g_autofree gchar *message=g_strdup_printf(_("Could not load preferences: %s"),load_error->message);
    gtk_label_set_text(GTK_LABEL(self->error),message);
  }
  g_signal_connect(preferences,"changed",G_CALLBACK(update),self);
  g_object_set_data_full(G_OBJECT(window),"preferences-dialog",self,release);
  g_signal_connect(window,"destroy",G_CALLBACK(disconnected),self);
  g_signal_connect_swapped(window,"response",G_CALLBACK(gtk_widget_destroy),window);
  return window;
}
