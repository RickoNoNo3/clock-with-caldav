/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Exercise the production startup, command-line, actions and shutdown together. */
#define main cwc_application_main
#include "../src/app/main.c"
#undef main
#include <glib/gstdio.h>
static guint phase;
static gint64 deadline;
static GtkWidget *named(GtkWidget *root,const gchar *name) {
  if(GTK_IS_MENU_BUTTON(root)) {GtkWidget *menu=GTK_WIDGET(gtk_menu_button_get_popup(GTK_MENU_BUTTON(root)));GtkWidget *item=menu ? named(menu,name):NULL;if(item) return item;}

  if(!g_strcmp0(gtk_widget_get_name(root),name)) return root;
  if(!GTK_IS_CONTAINER(root)) return NULL;
  GList *children=gtk_container_get_children(GTK_CONTAINER(root)); GtkWidget *found=NULL;
  for(GList *it=children;it && !found;it=it->next) found=named(it->data,name);
  g_list_free(children); return found;
}
static GtkWidget *preferences_window(GtkApplication *app) {
  GtkWidget *found=NULL;
  for(GList *it=gtk_application_get_windows(app);it;it=it->next)
    if(!g_strcmp0(gtk_widget_get_name(it->data),"calendar-preferences")) { g_assert_null(found); found=it->data; }
  g_assert_nonnull(found); return found;
}
static gboolean drive(gpointer data G_GNUC_UNUSED) {
  g_assert_cmpint(g_get_monotonic_time(),<,deadline);
  GtkApplication *app=GTK_APPLICATION(g_application_get_default()); if(!app) return G_SOURCE_CONTINUE;
  CwcPreferences *p=g_object_get_data(G_OBJECT(app),"preferences");
  if(!phase) {
    if(!g_object_get_data(G_OBJECT(app),"registry")) return G_SOURCE_CONTINUE;
    GtkWidget *window=NULL;
    for(GList *it=gtk_application_get_windows(app);it;it=it->next) if(CWC_IS_WINDOW(it->data)) window=it->data;
    g_assert_nonnull(window); g_assert_nonnull(g_object_get_data(G_OBJECT(app),"synchronization")); g_assert_nonnull(g_object_get_data(G_OBJECT(app),"inbox-monitor"));
    g_signal_emit_by_name(named(window,"calendar-preferences-open"),"activate");
    GtkWidget *dialog=preferences_window(app);
    g_action_group_activate_action(G_ACTION_GROUP(app),"preferences",NULL); g_assert_true(preferences_window(app)==dialog);
    CwcReminders *manager=g_object_get_data(G_OBJECT(app),"reminders"); g_assert_nonnull(manager); GWeakRef weak; g_weak_ref_init(&weak,manager);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(named(dialog,"preferences-reminders")),FALSE);
    g_assert_null(g_object_get_data(G_OBJECT(app),"reminders")); g_assert_null(g_weak_ref_get(&weak)); g_weak_ref_clear(&weak);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(named(dialog,"preferences-reminders")),TRUE); g_assert_nonnull(g_object_get_data(G_OBJECT(app),"reminders"));
    gtk_widget_destroy(window); g_assert_null(gtk_application_get_windows(app)); phase=1;
  } else if(phase==1) {
    g_assert_null(gtk_application_get_windows(app)); g_assert_true(cwc_preferences_background(p));
    g_assert_nonnull(g_object_get_data(G_OBJECT(app),"synchronization")); g_assert_nonnull(g_object_get_data(G_OBJECT(app),"inbox-monitor"));
    GtkWidget *window=cwc_window_new(app); gtk_widget_show_all(window);
    g_action_group_activate_action(G_ACTION_GROUP(app),"preferences",NULL);
    GtkWidget *dialog=preferences_window(app);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(named(dialog,"preferences-background")),FALSE);
    g_assert_false(cwc_preferences_background(p)); g_assert_nonnull(gtk_application_get_windows(app)); phase=2;
  } else {
    g_assert_cmpuint(phase,==,2); g_assert_false(cwc_preferences_background(p));
    GList *windows=g_list_copy(gtk_application_get_windows(app));
    for(GList *it=windows;it;it=it->next) g_object_ref(it->data);
    for(GList *it=windows;it;it=it->next) gtk_widget_destroy(it->data);
    g_list_free_full(windows,g_object_unref); phase=3; return G_SOURCE_REMOVE;
  }
  return G_SOURCE_CONTINUE;
}
int main(int argc G_GNUC_UNUSED,char **argv) {
  g_assert_nonnull(g_getenv("CWC_TEST_ISOLATED"));
  deadline=g_get_monotonic_time()+20*G_USEC_PER_SEC;
  guint timer=g_timeout_add(50,drive,NULL);
  gchar *args[]={argv[0],"--date","2026-11-19",NULL};
  int result=cwc_application_main(3,args);
  if(phase!=3) g_source_remove(timer);
  g_assert_cmpint(result,==,0); g_assert_cmpuint(phase,==,3);
  g_autofree gchar *executable=g_canonicalize_filename(argv[0],NULL);
  g_autoptr(CwcPreferences) p=cwc_preferences_new(executable);
  g_assert_false(cwc_preferences_background(p)); g_assert_true(cwc_preferences_reminders(p));
  g_print("ok live reminder toggles, one preferences window, parent destruction, background lifetime and final-window exit\n");
  return 0;
}
