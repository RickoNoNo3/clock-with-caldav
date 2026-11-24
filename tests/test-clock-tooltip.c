/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Compile the actual plugin in this executable to inspect GTK tooltip state. */
#include "../src/panel/clock.c"
typedef struct {guint id,interval,refs;GSourceFunc callback;gpointer data;GDestroyNotify destroy;gboolean removed,notified;guint dispatching;} Timer;
static GHashTable *timers;
static guint next_timer=0x80000000u;
static gboolean real_timers;
extern guint __real_g_timeout_add_full(gint,guint,GSourceFunc,gpointer,GDestroyNotify);
extern gboolean __real_g_source_remove(guint);
static void timer_unref(Timer *t) {if(!--t->refs) g_free(t);}
static gboolean remove_timer(guint id) {Timer *t=g_hash_table_lookup(timers,GUINT_TO_POINTER(id));if(!t) return FALSE;g_hash_table_steal(timers,GUINT_TO_POINTER(id));t->removed=TRUE;if(!t->dispatching) {t->notified=TRUE;if(t->destroy) t->destroy(t->data);}timer_unref(t);return TRUE;}
guint __wrap_g_timeout_add_full(gint priority,guint interval,GSourceFunc callback,gpointer data,GDestroyNotify destroy) {if(real_timers) return __real_g_timeout_add_full(priority,interval,callback,data,destroy);Timer *t=g_new0(Timer,1);t->id=++next_timer;t->interval=interval;t->callback=callback;t->data=data;t->destroy=destroy;t->refs=1;g_hash_table_insert(timers,GUINT_TO_POINTER(t->id),t);return t->id;}
gboolean __wrap_g_source_remove(guint id) {return remove_timer(id) ? TRUE:__real_g_source_remove(id);}
static void fire_timer(guint id) {Timer *t=g_hash_table_lookup(timers,GUINT_TO_POINTER(id));g_assert_nonnull(t);t->refs++;t->dispatching++;gboolean keep=t->callback(t->data);t->dispatching--;if(!t->removed && !keep) g_assert_true(remove_timer(t->id));if(t->removed && !t->notified) {t->notified=TRUE;if(t->destroy) t->destroy(t->data);}timer_unref(t);}

static GDateTime *instant;
GDateTime *__wrap_g_date_time_new_now(GTimeZone *zone) {return g_date_time_to_timezone(instant,zone);}
GDateTime *__wrap_g_date_time_new_now_local(void) {g_autoptr(GTimeZone) zone=g_time_zone_new_local();return g_date_time_to_timezone(instant,zone);}
extern void __real_g_dbus_proxy_new_for_bus(GBusType,GDBusProxyFlags,GDBusInterfaceInfo *,const gchar *,const gchar *,const gchar *,GCancellable *,GAsyncReadyCallback,gpointer);
void __wrap_g_dbus_proxy_new_for_bus(GBusType bus,GDBusProxyFlags flags,GDBusInterfaceInfo *info,const gchar *name,const gchar *path,const gchar *interface,GCancellable *cancel,GAsyncReadyCallback callback,gpointer data) {
  g_assert_cmpint(bus,==,G_BUS_TYPE_SYSTEM);
  __real_g_dbus_proxy_new_for_bus(G_BUS_TYPE_SESSION,flags,info,name,path,interface,cancel,callback,data);
}
static void at(const gchar *iso) {g_clear_pointer(&instant,g_date_time_unref);instant=g_date_time_new_from_iso8601(iso,NULL);g_assert_nonnull(instant);}
static void pump(void) {while(g_main_context_iteration(NULL,FALSE));}
static void settle(void) {gint64 end=g_get_monotonic_time()+200000;do {pump();g_usleep(1000);}while(g_get_monotonic_time()<end);}
typedef struct {GTypeModule parent;} TestModule;
typedef struct {GTypeModuleClass parent;} TestModuleClass;
static GType plugin_type;
G_DEFINE_TYPE(TestModule,test_module,G_TYPE_TYPE_MODULE)
static gboolean module_load(GTypeModule *module) {gboolean resident=FALSE;plugin_type=xfce_panel_module_init(module,&resident);g_assert_true(resident);return TRUE;}
static void module_unload(GTypeModule *module G_GNUC_UNUSED) {}
static void test_module_class_init(TestModuleClass *klass) {G_TYPE_MODULE_CLASS(klass)->load=module_load;G_TYPE_MODULE_CLASS(klass)->unload=module_unload;}
static void test_module_init(TestModule *module G_GNUC_UNUSED) {}
static void crossing(CwcClockPlugin *plugin,gboolean enter) {
  GdkEvent *event=gdk_event_new(enter ? GDK_ENTER_NOTIFY:GDK_LEAVE_NOTIFY);gboolean handled=FALSE;
  g_signal_emit_by_name(plugin->button,enter ? "enter-notify-event":"leave-notify-event",event,&handled);gdk_event_free(event);
}
static void tooltip(CwcClockPlugin *plugin,const gchar *expected) {g_autofree gchar *text=gtk_widget_get_tooltip_markup(GTK_WIDGET(plugin));g_assert_cmpstr(text,==,expected);}
static guint latest(guint interval) {Timer *timer=g_hash_table_lookup(timers,GUINT_TO_POINTER(next_timer));g_assert_nonnull(timer);g_assert_cmpuint(timer->interval,==,interval);return timer->id;}
static GtkWidget *label_value(GtkWidget *root,const gchar *value) {
  if(GTK_IS_LABEL(root) && !g_strcmp0(gtk_label_get_text(GTK_LABEL(root)),value)) return root;
  if(!GTK_IS_CONTAINER(root)) return NULL;
  GList *children=gtk_container_get_children(GTK_CONTAINER(root));GtkWidget *found=NULL;
  for(GList *i=children;i && !found;i=i->next) found=label_value(i->data,value);
  g_list_free(children);return found;
}
static void runtime(void) {
  at("2026-12-31T23:59:58.500000Z");
  TestModule *module=g_object_new(test_module_get_type(),NULL);g_assert_true(g_type_module_use(G_TYPE_MODULE(module)));
  GtkWidget *window=gtk_window_new(GTK_WINDOW_TOPLEVEL);
  CwcClockPlugin *plugin=g_object_new(plugin_type,"name","clock-with-caldav","unique-id",72,"display-name","Clock with CalDAV",NULL);
  gtk_container_add(GTK_CONTAINER(window),GTK_WIDGET(plugin));gtk_widget_show_all(window);settle();
  panel_properties_unbind(G_OBJECT(plugin));panel_properties_unbind(G_OBJECT(plugin->time));
  g_object_set(plugin,"mode",0,"tooltip-format","%Y-%m-%d %H:%M",NULL);g_object_set(plugin->time,"timezone","UTC",NULL);settle();panel_properties_unbind(G_OBJECT(plugin->clock));
  g_assert_cmpuint(g_hash_table_size(timers),==,1);crossing(plugin,TRUE);g_assert_cmpuint(g_hash_table_size(timers),==,2);
  tooltip(plugin,"2026-12-31 23:59");guint id=latest(1500);
  at("2027-01-01T00:00:00Z");fire_timer(id);tooltip(plugin,"2027-01-01 00:00");id=latest(60000);
  at("2027-01-01T00:00:00.250000Z");g_object_set(plugin,"tooltip-format","%Y-%m-%d %H:%M:%S",NULL);
  g_assert_false(g_hash_table_contains(timers,GUINT_TO_POINTER(id)));tooltip(plugin,"2027-01-01 00:00:00");id=latest(750);
  at("2027-01-01T00:00:01Z");fire_timer(id);tooltip(plugin,"2027-01-01 00:00:01");id=latest(1000);
  g_object_set(plugin,"tooltip-format","<b>fresh %H:%M:%S</b>",NULL);tooltip(plugin,"<b>fresh 00:00:01</b>");g_assert_cmpuint(latest(1000),==,id);
  g_object_set(plugin,"tooltip-format","%Y-%m-%d %H:%M",NULL);g_assert_false(g_hash_table_contains(timers,GUINT_TO_POINTER(id)));id=latest(59000);tooltip(plugin,"2027-01-01 00:00");
  g_object_set(plugin->time,"timezone","Pacific/Kiritimati",NULL);tooltip(plugin,"2027-01-01 14:00");
  /* Remove the face's subscription to test the tooltip's own wake handler. */
  gtk_widget_destroy(plugin->clock);plugin->clock=NULL;g_assert_cmpuint(g_hash_table_size(timers),==,1);
  at("2027-01-02T10:59:59.900000Z");g_signal_emit_by_name(plugin->sleep_monitor,"woke-up");tooltip(plugin,"2027-01-03 00:59");id=latest(100);
  crossing(plugin,FALSE);g_assert_null(plugin->tooltip_timeout);g_assert_cmpuint(g_hash_table_size(timers),==,0);
  at("2027-01-04T12:34:56Z");crossing(plugin,TRUE);tooltip(plugin,"2027-01-05 02:34");latest(4000);
  crossing(plugin,TRUE);g_assert_cmpuint(g_hash_table_size(timers),==,1);
  crossing(plugin,FALSE);g_assert_cmpuint(g_hash_table_size(timers),==,0);
  g_object_set(plugin,"tooltip-format","%OS",NULL);at("2027-01-05T00:00:06.125000Z");crossing(plugin,TRUE);tooltip(plugin,"06");latest(875);
  g_object_set(plugin,"tooltip-format","%f",NULL);tooltip(plugin,"125000");latest(875);
  crossing(plugin,FALSE);
  cwc_clock_plugin_set_mode(plugin);g_object_set(plugin,"mode",2,NULL);settle();panel_properties_unbind(G_OBJECT(plugin->clock));
  g_object_set(plugin->time,"timezone","UTC",NULL);
  g_object_set(plugin->clock,"digital-time-format","TIME %H:%M","digital-date-format","DATE %OS","digital-layout",2,NULL);
  g_assert_nonnull(label_value(plugin->clock,"DATE 06"));id=latest(875);
  at("2027-01-05T00:00:07.000000Z");fire_timer(id);id=latest(1000);g_assert_nonnull(label_value(plugin->clock,"DATE 07"));
  g_object_set(plugin->clock,"digital-layout",3,NULL);latest(53000);g_assert_true(gtk_widget_get_mapped(label_value(plugin->clock,"TIME 00:00")));
  g_object_set(plugin->clock,"digital-layout",0,NULL);latest(1000);
  g_object_set(plugin->clock,"digital-date-format","DATE %Y-%m-%d","digital-time-format","TIME %f",NULL);g_assert_nonnull(label_value(plugin->clock,"TIME 000000"));
  g_object_set(plugin->clock,"digital-layout",2,NULL);latest(53000);
  g_object_set(plugin->clock,"digital-layout",1,NULL);latest(1000);
  g_test_message("Modified tooltip formats and visible Digital label precision verified");
  gtk_widget_destroy(window);pump();g_assert_cmpuint(g_hash_table_size(timers),==,0);
  g_test_message("Tooltip year boundary, live precision and markup, timezone, independent wake, leave/reenter and destruction verified");
}
int main(int argc,char **argv) {
  gtk_test_init(&argc,&argv,NULL);g_autoptr(GError) error=NULL;g_assert_true(xfconf_init(&error));g_assert_no_error(error);
  timers=g_hash_table_new(g_direct_hash,g_direct_equal);g_test_add_func("/clock-tooltip/runtime",runtime);gint status=g_test_run();g_hash_table_unref(timers);g_clear_pointer(&instant,g_date_time_unref);xfconf_shutdown();return status;
}
