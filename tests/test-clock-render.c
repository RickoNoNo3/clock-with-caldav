/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "panel/clock-fuzzy.h"
#include "panel/clock-lcd.h"
#include "panel/clock-analog.h"
#include "panel/clock-binary.h"
#include <glib/gstdio.h>
#include <libintl.h>
#include <locale.h>
#include <string.h>
typedef struct {guint id,interval,refs;GSourceFunc callback;gpointer data;GDestroyNotify destroy;gboolean removed,notified;guint dispatching;} Timer;
static GHashTable *timers;
static guint next_timer=0x80000000u,pending_proxies;
static gboolean real_timers;
extern guint __real_g_timeout_add_full(gint,guint,GSourceFunc,gpointer,GDestroyNotify);
extern gboolean __real_g_source_remove(guint);
static void timer_unref(Timer *t) {if(!--t->refs) g_free(t);}
static gboolean remove_timer(guint id) {Timer *t=g_hash_table_lookup(timers,GUINT_TO_POINTER(id));if(!t) return FALSE;g_hash_table_steal(timers,GUINT_TO_POINTER(id));t->removed=TRUE;if(!t->dispatching) {t->notified=TRUE;if(t->destroy) t->destroy(t->data);}timer_unref(t);return TRUE;}
guint __wrap_g_timeout_add_full(gint priority,guint interval,GSourceFunc callback,gpointer data,GDestroyNotify destroy) {if(real_timers) return __real_g_timeout_add_full(priority,interval,callback,data,destroy);Timer *t=g_new0(Timer,1);t->id=++next_timer;t->interval=interval;t->callback=callback;t->data=data;t->destroy=destroy;t->refs=1;g_hash_table_insert(timers,GUINT_TO_POINTER(t->id),t);return t->id;}
gboolean __wrap_g_source_remove(guint id) {return remove_timer(id) ? TRUE:__real_g_source_remove(id);}
static Timer *only_timer(void) {g_assert_cmpuint(g_hash_table_size(timers),==,1);GHashTableIter it;gpointer value;g_hash_table_iter_init(&it,timers);g_assert_true(g_hash_table_iter_next(&it,NULL,&value));return value;}
static void fire_timer(void) {Timer *t=only_timer();t->refs++;t->dispatching++;gboolean keep=t->callback(t->data);t->dispatching--;if(!t->removed && !keep) g_assert_true(remove_timer(t->id));if(t->removed && !t->notified) {t->notified=TRUE;if(t->destroy) t->destroy(t->data);}timer_unref(t);}
typedef struct {GAsyncReadyCallback callback;gpointer data;} ProxyCall;
extern void __real_g_dbus_proxy_new_for_bus(GBusType,GDBusProxyFlags,GDBusInterfaceInfo *,const gchar *,const gchar *,const gchar *,GCancellable *,GAsyncReadyCallback,gpointer);
static void proxy_done(GObject *source,GAsyncResult *result,gpointer data) {ProxyCall *call=data;pending_proxies--;call->callback(source,result,call->data);g_free(call);}
void __wrap_g_dbus_proxy_new_for_bus(GBusType bus,GDBusProxyFlags flags,GDBusInterfaceInfo *info,const gchar *name,const gchar *path,const gchar *interface,GCancellable *cancel,GAsyncReadyCallback callback,gpointer data) {g_assert_cmpint(bus,==,G_BUS_TYPE_SYSTEM);ProxyCall *call=g_new0(ProxyCall,1);call->callback=callback;call->data=data;pending_proxies++;__real_g_dbus_proxy_new_for_bus(G_BUS_TYPE_SESSION,flags,info,name,path,interface,cancel,proxy_done,call);}
static const gchar *local_id;
extern GTimeZone *__real_g_time_zone_new_local(void);
GTimeZone *__wrap_g_time_zone_new_local(void) { return local_id ? g_time_zone_new(local_id) : __real_g_time_zone_new_local(); }
static GDateTime *instant;
static const gchar *artifacts,*catalog;
/* Link wrapping changes only these product source calls in this executable. */
GDateTime *__wrap_g_date_time_new_now(GTimeZone *zone) {return g_date_time_to_timezone(instant,zone);}
GDateTime *__wrap_g_date_time_new_now_local(void) {g_autoptr(GTimeZone) zone=g_time_zone_new_local();return g_date_time_to_timezone(instant,zone);}
static void at(gint hour,gint minute,gint second) {g_clear_pointer(&instant,g_date_time_unref);instant=g_date_time_new_utc(2026,3,1,hour,minute,second);}
static CwcClockTime *source(void) {CwcClockTime *time=cwc_clock_time_new();g_object_set(time,"timezone","UTC",NULL);return time;}
static void pump(void) {while(g_main_context_iteration(NULL,FALSE));}
static GtkWidget *host(GtkWidget *face) {GtkWidget *window=gtk_window_new(GTK_WINDOW_TOPLEVEL);gtk_window_set_default_size(GTK_WINDOW(window),320,96);gtk_container_add(GTK_CONTAINER(window),face);gtk_widget_show_all(window);pump();return window;}
static void fuzzy(void) {
  typedef struct {guint precision,hour,minute;const gchar *en,*zh;} Case;
  const Case cases[]={
    {0,0,0,"twelve o'clock","12 点"},{0,0,2,"twelve o'clock","12 点"},{0,0,3,"five past twelve","12 点 5 分"},{0,0,7,"five past twelve","12 点 5 分"},{0,0,8,"ten past twelve","12 点 10 分"},
    {0,0,12,"ten past twelve","12 点 10 分"},{0,0,13,"quarter past twelve","12 点 15 分"},{0,0,17,"quarter past twelve","12 点 15 分"},{0,0,18,"twenty past twelve","12 点 20 分"},{0,0,22,"twenty past twelve","12 点 20 分"},{0,0,23,"twenty five past twelve","12 点 25 分"},{0,0,27,"twenty five past twelve","12 点 25 分"},{0,0,28,"half past twelve","12 点半"},
    {0,0,37,"twenty five to one","12 点 35 分"},{0,0,38,"twenty to one","12 点 40 分"},{0,0,42,"twenty to one","12 点 40 分"},{0,0,43,"quarter to one","12 点 45 分"},{0,0,47,"quarter to one","12 点 45 分"},{0,0,48,"ten to one","12 点 50 分"},{0,0,52,"ten to one","12 点 50 分"},{0,0,53,"five to one","12 点 55 分"},{0,23,59,"twelve o'clock","12 点"},
    {0,0,32,"half past twelve","12 点半"},{0,0,33,"twenty five to one","12 点 35 分"},{0,0,57,"five to one","12 点 55 分"},{0,0,58,"one o'clock","1 点"},
    {0,11,58,"twelve o'clock","12 点"},{0,12,0,"twelve o'clock","12 点"},{0,12,33,"twenty five to one","12 点 35 分"},{0,23,58,"twelve o'clock","12 点"},
    {1,0,0,"twelve o'clock","12 点"},{1,23,59,"twelve o'clock","12 点"},{1,0,6,"twelve o'clock","12 点"},{1,0,7,"quarter past twelve","12 点 15 分"},{1,0,21,"quarter past twelve","12 点 15 分"},{1,0,22,"half past twelve","12 点半"},{1,0,36,"half past twelve","12 点半"},{1,0,37,"quarter to one","12 点 45 分"},{1,0,51,"quarter to one","12 点 45 分"},{1,0,52,"one o'clock","1 点"},
    {2,0,0,"Night","晚上"},{2,2,59,"Night","晚上"},{2,3,0,"Early morning","清晨"},{2,5,59,"Early morning","清晨"},{2,6,0,"Morning","上午"},{2,8,59,"Morning","上午"},{2,9,0,"Almost noon","临近中午"},{2,11,59,"Almost noon","临近中午"},{2,12,0,"Noon","中午"},{2,14,59,"Noon","中午"},{2,15,0,"Afternoon","下午"},{2,17,59,"Afternoon","下午"},{2,18,0,"Evening","傍晚"},{2,20,59,"Evening","傍晚"},{2,21,0,"Late evening","深夜"},{2,23,59,"Late evening","深夜"}};
  g_autoptr(CwcClockTime) time=source();GtkWidget *face=cwc_clock_fuzzy_new(time,NULL),*window=host(face);
  for(guint i=0;i<G_N_ELEMENTS(cases);i++) {at(cases[i].hour,cases[i].minute,0);g_object_set(face,"fuzziness",cases[i].precision,NULL);g_signal_emit_by_name(time,"time-changed");g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(face)),==,catalog ? cases[i].zh:cases[i].en);}
  const gchar *names[]={"twelve","one","two","three","four","five","six","seven","eight","nine","ten","eleven"};
  for(guint hour=0;hour<24;hour++) {at(hour,0,0);g_object_set(face,"fuzziness",0,NULL);g_signal_emit_by_name(time,"time-changed");g_autofree gchar *expected=catalog ? g_strdup_printf("%u 点",hour%12 ?: 12):g_strdup_printf("%s o'clock",names[hour%12]);g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(face)),==,expected);}
  g_test_message("Fuzzy boundary examples: %u; hourly labels: 24",(guint)G_N_ELEMENTS(cases));gtk_widget_destroy(window);pump();
}
static cairo_surface_t *render(GtkWidget *face) {
  pump();GtkRequisition minimum,natural;gtk_widget_get_preferred_size(face,&minimum,&natural);GtkAllocation fixed={0,0,320,96};gtk_widget_size_allocate(face,&fixed);GtkAllocation a;gtk_widget_get_allocation(face,&a);g_assert_cmpint(a.width,>,0);g_assert_cmpint(a.height,>,0);cairo_surface_t *surface=cairo_image_surface_create(CAIRO_FORMAT_ARGB32,a.width,a.height);cairo_t *cr=cairo_create(surface);cairo_set_source_rgb(cr,0.05,0.05,0.05);cairo_paint(cr);gtk_widget_draw(face,cr);cairo_destroy(cr);cairo_surface_flush(surface);g_assert_cmpint(cairo_surface_status(surface),==,CAIRO_STATUS_SUCCESS);const guchar *pixels=cairo_image_surface_get_data(surface);gboolean varied=FALSE;for(gint y=0;y<a.height && !varied;y++) for(gint x=0;x<a.width;x++) if(memcmp(pixels,pixels+y*cairo_image_surface_get_stride(surface)+x*4,4)) {varied=TRUE;break;}g_assert_true(varied);return surface;
}
static gboolean equal(cairo_surface_t *a,cairo_surface_t *b) {if(cairo_image_surface_get_width(a)!=cairo_image_surface_get_width(b) || cairo_image_surface_get_height(a)!=cairo_image_surface_get_height(b)) return FALSE;gsize bytes=cairo_image_surface_get_stride(a)*cairo_image_surface_get_height(a);return !memcmp(cairo_image_surface_get_data(a),cairo_image_surface_get_data(b),bytes);}
static void save(cairo_surface_t *surface,const gchar *kind,guint variant) {if(!artifacts) return;g_autofree gchar *name=g_strdup_printf("clock-render-%s-%02u%s.png",kind,variant,catalog ? "-zh":""),*path=g_build_filename(artifacts,name,NULL);g_assert_cmpint(cairo_surface_write_to_png(surface,path),==,CAIRO_STATUS_SUCCESS);}
static void sheet(const gchar *kind,guint count) {
  if(!artifacts) return;
  cairo_surface_t *grid=cairo_image_surface_create(CAIRO_FORMAT_ARGB32,1280,120*((count+3)/4));cairo_t *cr=cairo_create(grid);cairo_set_source_rgb(cr,0.95,0.95,0.95);cairo_paint(cr);cairo_set_font_size(cr,14);
  for(guint i=0;i<count;i++) {g_autofree gchar *name=g_strdup_printf("clock-render-%s-%02u%s.png",kind,i,catalog ? "-zh":""),*path=g_build_filename(artifacts,name,NULL),*label=g_strdup_printf("%s %02u",kind,i);cairo_surface_t *face=cairo_image_surface_create_from_png(path);g_assert_cmpint(cairo_surface_status(face),==,CAIRO_STATUS_SUCCESS);gint x=320*(i%4),y=120*(i/4);cairo_set_source_rgb(cr,0.05,0.05,0.05);cairo_move_to(cr,x+8,y+18);cairo_show_text(cr,label);cairo_set_source_surface(cr,face,x,y+24);cairo_paint(cr);cairo_surface_destroy(face);}
  g_autofree gchar *name=g_strdup_printf("clock-render-%s-grid%s.png",kind,catalog ? "-zh":""),*path=g_build_filename(artifacts,name,NULL);g_assert_cmpint(cairo_surface_write_to_png(grid,path),==,CAIRO_STATUS_SUCCESS);cairo_destroy(cr);cairo_surface_destroy(grid);
}
/* A settings value must change the rendered clock, including controls whose
 * complete combination matrix is captured separately. */
static void rendered_option(GtkWidget *face,const gchar *name) {
  g_object_set(face,name,FALSE,NULL);cairo_surface_t *off=render(face);
  g_object_set(face,name,TRUE,NULL);cairo_surface_t *on=render(face);
  g_assert_false(equal(off,on));cairo_surface_destroy(off);cairo_surface_destroy(on);
}
static void faces(void) {
  g_autoptr(CwcClockTime) time=source();at(13,37,23);GtkWidget *analog=cwc_clock_analog_new(time,NULL),*window=host(analog);
  for(guint bits=0;bits<4;bits++) {g_object_set(analog,"show-seconds",!!(bits&1),"show-military",!!(bits&2),NULL);pump();cairo_surface_t *a=render(analog);save(a,"analog",bits);cairo_surface_destroy(a);}
  g_object_set(analog,"show-seconds",FALSE,"show-military",FALSE,NULL);at(13,37,23);cairo_surface_t *normal=render(analog);at(1,37,23);cairo_surface_t *am=render(analog);g_assert_true(equal(normal,am));g_object_set(analog,"show-seconds",TRUE,NULL);at(13,37,23);cairo_surface_t *seconds=render(analog);g_assert_false(equal(normal,seconds));g_object_set(analog,"show-military",TRUE,NULL);cairo_surface_t *military=render(analog);g_assert_false(equal(seconds,military));cairo_surface_destroy(normal);cairo_surface_destroy(am);cairo_surface_destroy(seconds);cairo_surface_destroy(military);gtk_widget_destroy(window);pump();
  for(guint mode=0;mode<3;mode++) {
    GtkWidget *binary=cwc_clock_binary_new(time,NULL);window=host(binary);g_object_set(binary,"binary-mode",mode,NULL);
    g_object_set(binary,"show-seconds",FALSE,"show-grid",FALSE,"show-inactive",FALSE,NULL);
    rendered_option(binary,"show-grid");g_object_set(binary,"show-grid",FALSE,NULL);rendered_option(binary,"show-inactive");
    for(guint bits=0;bits<8;bits++) {g_object_set(binary,"show-seconds",!!(bits&1),"show-inactive",!!(bits&2),"show-grid",!!(bits&4),NULL);pump();cairo_surface_t *a=render(binary);save(a,"binary",mode*8+bits);cairo_surface_destroy(a);}
    g_object_set(binary,"show-seconds",FALSE,"show-inactive",FALSE,"show-grid",FALSE,NULL);at(13,37,23);cairo_surface_t *a=render(binary);at(13,37,25);cairo_surface_t *b=render(binary);g_assert_true(equal(a,b));cairo_surface_destroy(a);cairo_surface_destroy(b);g_object_set(binary,"show-seconds",TRUE,NULL);at(13,37,23);a=render(binary);at(13,37,25);b=render(binary);g_assert_false(equal(a,b));cairo_surface_destroy(a);cairo_surface_destroy(b);gtk_widget_destroy(window);pump();
  }
  sheet("analog",4);sheet("binary",24);
}
static void lcd(void) {
  g_autoptr(CwcClockTime) time=source();at(13,37,23);GtkWidget *face=cwc_clock_lcd_new(time,NULL),*window=host(face);
  g_object_set(face,"show-seconds",FALSE,"show-inactive",FALSE,"flash-separators",FALSE,NULL);
  rendered_option(face,"show-inactive");rendered_option(face,"show-seconds");
  for(guint bits=0;bits<32;bits++) {g_object_set(face,"show-seconds",!!(bits&1),"show-military",!!(bits&2),"show-meridiem",!!(bits&4),"flash-separators",!!(bits&8),"show-inactive",!!(bits&16),NULL);pump();cairo_surface_t *a=render(face);save(a,"lcd",bits);cairo_surface_destroy(a);}
  g_object_set(face,"show-seconds",FALSE,"show-military",FALSE,"show-meridiem",FALSE,"flash-separators",TRUE,"show-inactive",FALSE,NULL);at(13,37,22);cairo_surface_t *even=render(face);at(13,37,23);cairo_surface_t *odd=render(face);g_assert_false(equal(even,odd));g_object_set(face,"flash-separators",FALSE,NULL);cairo_surface_t *steady=render(face);g_assert_true(equal(even,steady));cairo_surface_destroy(odd);cairo_surface_destroy(steady);
  at(1,37,23);cairo_surface_t *am=render(face);g_assert_true(equal(even,am));g_object_set(face,"show-military",TRUE,NULL);at(13,37,23);cairo_surface_t *military=render(face);g_assert_false(equal(am,military));cairo_surface_destroy(even);cairo_surface_destroy(am);cairo_surface_destroy(military);
  g_object_set(face,"show-military",FALSE,"show-meridiem",TRUE,NULL);at(1,37,23);am=render(face);at(13,37,23);cairo_surface_t *pm=render(face);g_assert_false(equal(am,pm));cairo_surface_destroy(am);cairo_surface_destroy(pm);gtk_widget_destroy(window);pump();sheet("lcd",32);
}
static void contexts(void) {
  if(!catalog) {g_test_skip("Run with the Chinese test locale for translation context checks");return;}
  g_autoptr(GError) error=NULL;g_autofree gchar *directory=g_dir_make_tmp("cwc-clock-context-XXXXXX",&error);g_assert_no_error(error);g_autofree gchar *language=g_build_filename(directory,"zh_CN",NULL),*messages=g_build_filename(language,"LC_MESSAGES",NULL);g_assert_cmpint(g_mkdir_with_parents(messages,0700),==,0);g_autofree gchar *po=g_build_filename(directory,"context.po",NULL),*mo=g_build_filename(messages,GETTEXT_PACKAGE ".mo",NULL);
  const gchar *text="msgid \"\"\nmsgstr \"Content-Type: text/plain; charset=UTF-8\\nLanguage: zh_CN\\n\"\n\nmsgid \"%0 o'clock\"\nmsgstr \"general %0\"\n\nmsgctxt \"one\"\nmsgid \"%0 o'clock\"\nmsgstr \"singular %0\"\n\nmsgctxt \"am\"\nmsgid \"one\"\nmsgstr \"AM-ONE\"\n\nmsgctxt \"pm\"\nmsgid \"one\"\nmsgstr \"PM-ONE\"\n";g_assert_true(g_file_set_contents(po,text,-1,&error));g_assert_no_error(error);gchar *argv[]={"msgfmt",po,"-o",mo,NULL};gint status;g_assert_true(g_spawn_sync(NULL,argv,NULL,G_SPAWN_SEARCH_PATH,NULL,NULL,NULL,NULL,&status,&error));g_assert_no_error(error);g_assert_true(g_spawn_check_wait_status(status,&error));g_assert_no_error(error);bindtextdomain(GETTEXT_PACKAGE,directory);
  g_autoptr(CwcClockTime) time=source();at(1,0,0);GtkWidget *face=cwc_clock_fuzzy_new(time,NULL),*window=host(face);g_signal_emit_by_name(time,"time-changed");g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(face)),==,"singular AM-ONE");at(13,0,0);g_signal_emit_by_name(time,"time-changed");g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(face)),==,"singular PM-ONE");gtk_widget_destroy(window);pump();bindtextdomain(GETTEXT_PACKAGE,catalog);g_unlink(po);g_unlink(mo);g_rmdir(messages);g_rmdir(language);g_rmdir(directory);
}
typedef struct {CwcClockTimeTimeout *timer;guint calls,change;gboolean release;gchar *text;} Tick;
static void tick(Tick *counter,CwcClockTime *time) {counter->calls++;g_free(counter->text);counter->text=cwc_clock_time_strdup_strftime(time,"%Y-%m-%d %H:%M:%S.%f");if(counter->release && counter->timer) {CwcClockTimeTimeout *timer=counter->timer;counter->timer=NULL;cwc_clock_time_timeout_free(timer);}else if(counter->change && counter->timer) {guint interval=counter->change;counter->change=0;cwc_clock_time_timeout_set_interval(counter->timer,interval);}}
static void clock_at(const gchar *iso) {g_clear_pointer(&instant,g_date_time_unref);instant=g_date_time_new_from_iso8601(iso,NULL);g_assert_nonnull(instant);}
static void timer_lifecycle(void) {
  g_assert_cmpuint(g_hash_table_size(timers),==,0);g_autoptr(CwcClockTime) time=source();Tick count={0};clock_at("2026-03-01T23:59:58.750000Z");count.timer=cwc_clock_time_timeout_new(60,time,NULL,G_CALLBACK(tick),&count);g_assert_cmpuint(count.calls,==,1);g_assert_cmpuint(only_timer()->interval,==,1250);
  clock_at("2026-03-02T00:00:00Z");fire_timer();g_assert_cmpstr(count.text,==,"2026-03-02 00:00:00.000000");g_assert_cmpuint(only_timer()->interval,==,60000);
  clock_at("2026-03-02T12:34:17.450000Z");fire_timer();g_assert_cmpuint(only_timer()->interval,==,42550);g_assert_cmpuint(count.calls,==,3);
  clock_at("2026-03-02T11:03:59.900000Z");cwc_clock_time_timeout_restart(count.timer);g_assert_cmpuint(count.calls,==,4);g_assert_cmpuint(only_timer()->interval,==,100);
  clock_at("2026-03-02T11:04:00Z");fire_timer();g_assert_cmpuint(only_timer()->interval,==,60000);clock_at("2026-03-02T11:04:00.250000Z");cwc_clock_time_timeout_set_interval(count.timer,1);g_assert_cmpuint(only_timer()->interval,==,750);guint calls=count.calls;cwc_clock_time_timeout_set_interval(count.timer,1);g_assert_cmpuint(count.calls,==,calls);
  clock_at("2026-03-02T11:04:01Z");fire_timer();g_assert_cmpuint(only_timer()->interval,==,1000);count.change=60;clock_at("2026-03-02T11:04:02.500000Z");fire_timer();g_assert_cmpuint(only_timer()->interval,==,57500);cwc_clock_time_timeout_free(count.timer);count.timer=NULL;g_assert_cmpuint(g_hash_table_size(timers),==,0);g_free(count.text);
  for(guint stage=0;stage<3;stage++) {Tick self={0};clock_at("2026-03-01T09:00:00.250000Z");self.timer=cwc_clock_time_timeout_new(1,time,NULL,G_CALLBACK(tick),&self);if(stage==1) {clock_at("2026-03-01T09:00:01Z");fire_timer();}self.release=TRUE;if(stage==2) cwc_clock_time_timeout_restart(self.timer);else {clock_at("2026-03-01T09:00:02Z");fire_timer();}g_assert_null(self.timer);g_assert_cmpuint(g_hash_table_size(timers),==,0);guint before=self.calls;g_signal_emit_by_name(time,"time-changed");g_assert_cmpuint(self.calls,==,before);g_free(self.text);}
  Tick seconds={0};clock_at("2026-03-01T09:00:00Z");seconds.timer=cwc_clock_time_timeout_new(1,time,NULL,G_CALLBACK(tick),&seconds);clock_at("2026-03-01T09:00:01Z");fire_timer();for(guint i=0;i<10;i++) {clock_at("2026-03-01T09:00:02.450000Z");fire_timer();}g_assert_cmpuint(only_timer()->interval,==,550);cwc_clock_time_timeout_free(seconds.timer);g_free(seconds.text);g_assert_cmpuint(g_hash_table_size(timers),==,0);
}
static void format_precision(void) {
  const gchar *seconds[]={"%S","%f","%OS","%_S","%-S","%0S","%ES","%EX","%Ec","%r","%s","%T","%X","%%%S"};
  const gchar *minutes[]={NULL,"","plain text","%Y-%m-%d %H:%M","%Od","%Om","%OH","%%S","%%f","%%%%S","%","%O","%_","%0E"};
  for(guint i=0;i<G_N_ELEMENTS(seconds);i++) g_assert_cmpuint(cwc_clock_time_interval_from_format(seconds[i]),==,CLOCK_INTERVAL_SECOND);
  for(guint i=0;i<G_N_ELEMENTS(minutes);i++) g_assert_cmpuint(cwc_clock_time_interval_from_format(minutes[i]),==,CLOCK_INTERVAL_MINUTE);
  g_test_message("Format precision: 14 second-level and 14 minute-level or incomplete formats verified");
}
static void local_zone(void) {
  g_autoptr(CwcClockTime) time=source();
  g_object_set(time,"timezone","",NULL);
  clock_at("2026-12-31T12:30:00Z");
  const gchar *zones[]={"UTC","Pacific/Kiritimati","America/New_York"};
  const gchar *expected[]={"2026-12-31 12:30 +0000","2027-01-01 02:30 +1400","2026-12-31 07:30 -0500"};
  for(guint i=0;i<G_N_ELEMENTS(zones);i++) {
    local_id=zones[i];
    g_autofree gchar *text=cwc_clock_time_strdup_strftime(time,"%Y-%m-%d %H:%M %z");
    g_assert_cmpstr(text,==,expected[i]);
  }
  g_object_set(time,"timezone","Asia/Singapore",NULL);
  for(guint i=0;i<G_N_ELEMENTS(zones);i++) {
    local_id=zones[i];
    g_autofree gchar *text=cwc_clock_time_strdup_strftime(time,"%Y-%m-%d %H:%M %z");
    g_assert_cmpstr(text,==,"2026-12-31 20:30 +0800");
  }
  local_id=NULL;
}
static void wait_proxies(void) {gint64 until=g_get_monotonic_time()+5*G_USEC_PER_SEC;while(pending_proxies) {pump();g_assert_cmpint(g_get_monotonic_time(),<,until);g_usleep(1000);}}
static void own(GDBusConnection *bus,const gchar *name,gboolean acquire) {g_autoptr(GError) error=NULL;g_autoptr(GVariant) result=g_dbus_connection_call_sync(bus,"org.freedesktop.DBus","/org/freedesktop/DBus","org.freedesktop.DBus",acquire ? "RequestName":"ReleaseName",acquire ? g_variant_new("(su)",name,0u):g_variant_new("(s)",name),G_VARIANT_TYPE("(u)"),G_DBUS_CALL_FLAGS_NONE,5000,NULL,&error);g_assert_no_error(error);g_assert_nonnull(result);guint code;g_variant_get(result,"(u)",&code);g_assert_cmpuint(code,==,1);}
static void barrier_received(GDBusConnection *bus G_GNUC_UNUSED,const gchar *sender G_GNUC_UNUSED,const gchar *path G_GNUC_UNUSED,const gchar *interface G_GNUC_UNUSED,const gchar *signal G_GNUC_UNUSED,GVariant *body G_GNUC_UNUSED,gpointer data) {(*(guint *)data)++;}
static void emit_sleep(GDBusConnection *bus,gboolean login,const gchar *signal,GVariant *body) {g_autoptr(GError) error=NULL;g_assert_true(g_dbus_connection_emit_signal(bus,NULL,login ? "/org/freedesktop/login1":"/org/freedesktop/ConsoleKit/Manager",login ? "org.freedesktop.login1.Manager":"org.freedesktop.ConsoleKit.Manager",signal,body,&error));g_assert_no_error(error);}
static void barrier(GDBusConnection *bus,guint *seen) {guint expected=*seen+1;g_autoptr(GError) error=NULL;g_assert_true(g_dbus_connection_emit_signal(bus,NULL,"/org/example/ClockTests","org.example.ClockTests","Barrier",g_variant_new("()"),&error));g_assert_no_error(error);g_assert_true(g_dbus_connection_flush_sync(bus,NULL,&error));g_assert_no_error(error);gint64 until=g_get_monotonic_time()+5*G_USEC_PER_SEC;while(*seen<expected) {pump();g_assert_cmpint(g_get_monotonic_time(),<,until);g_usleep(1000);}}
static void weak_gone(gpointer data,GObject *object G_GNUC_UNUSED) {(*(guint *)data)++;}
static void real_timer_destruction(void) {
  g_assert_cmpuint(g_hash_table_size(timers),==,0);real_timers=TRUE;
  for(guint stage=0;stage<2;stage++) {CwcClockTime *time=source();guint gone=0;g_object_weak_ref(G_OBJECT(time),weak_gone,&gone);Tick count={0};clock_at("2026-03-01T09:00:00.999000Z");count.timer=cwc_clock_time_timeout_new(1,time,NULL,G_CALLBACK(tick),&count);g_object_unref(time);if(stage) {gint64 until=g_get_monotonic_time()+3*G_USEC_PER_SEC;while(count.calls<2) {pump();g_assert_cmpint(g_get_monotonic_time(),<,until);g_usleep(1000);}}count.release=TRUE;guint expected=count.calls+1;gint64 until=g_get_monotonic_time()+3*G_USEC_PER_SEC;while(count.calls<expected) {pump();g_assert_cmpint(g_get_monotonic_time(),<,until);g_usleep(1000);}g_assert_null(count.timer);g_assert_cmpuint(gone,==,1);g_free(count.text);}
  real_timers=FALSE;g_assert_cmpuint(g_hash_table_size(timers),==,0);
}
static void sleep_lifecycle(void) {
  g_assert_nonnull(g_getenv("DBUS_SESSION_BUS_ADDRESS"));g_autoptr(GError) error=NULL;g_autoptr(GDBusConnection) bus=g_bus_get_sync(G_BUS_TYPE_SESSION,NULL,&error);g_assert_no_error(error);guint seen=0;guint subscription=g_dbus_connection_signal_subscribe(bus,NULL,"org.example.ClockTests","Barrier","/org/example/ClockTests",NULL,G_DBUS_SIGNAL_FLAGS_NONE,barrier_received,&seen,NULL);
  CwcClockSleepMonitor *monitor=cwc_clock_sleep_monitor_create();g_assert_nonnull(monitor);wait_proxies();g_autoptr(CwcClockTime) time=source();Tick count={0};clock_at("2026-03-01T23:59:58.750000Z");count.timer=cwc_clock_time_timeout_new(60,time,monitor,G_CALLBACK(tick),&count);g_assert_cmpuint(count.calls,==,1);
  own(bus,"org.freedesktop.ConsoleKit",TRUE);clock_at("2026-03-02T00:00:00Z");emit_sleep(bus,FALSE,"PrepareForShutdown",g_variant_new("(b)",FALSE));emit_sleep(bus,FALSE,"PrepareForSleep",g_variant_new("(s)","invalid"));emit_sleep(bus,FALSE,"PrepareForSleep",g_variant_new("(b)",TRUE));emit_sleep(bus,FALSE,"PrepareForSleep",g_variant_new("(b)",FALSE));barrier(bus,&seen);g_assert_cmpuint(count.calls,==,2);g_assert_cmpstr(count.text,==,"2026-03-02 00:00:00.000000");g_assert_cmpuint(only_timer()->interval,==,60000);
  own(bus,"org.freedesktop.login1",TRUE);emit_sleep(bus,FALSE,"PrepareForSleep",g_variant_new("(b)",FALSE));emit_sleep(bus,TRUE,"PrepareForSleep",g_variant_new("(b)",TRUE));emit_sleep(bus,TRUE,"PrepareForSleep",g_variant_new("(b)",FALSE));barrier(bus,&seen);g_assert_cmpuint(count.calls,==,3);
  own(bus,"org.freedesktop.login1",FALSE);emit_sleep(bus,FALSE,"PrepareForSleep",g_variant_new("(b)",FALSE));barrier(bus,&seen);g_assert_cmpuint(count.calls,==,4);own(bus,"org.freedesktop.login1",TRUE);emit_sleep(bus,TRUE,"PrepareForSleep",g_variant_new("(b)",FALSE));barrier(bus,&seen);g_assert_cmpuint(count.calls,==,5);
  cwc_clock_time_timeout_free(count.timer);g_object_unref(monitor);emit_sleep(bus,TRUE,"PrepareForSleep",g_variant_new("(b)",FALSE));barrier(bus,&seen);g_assert_cmpuint(count.calls,==,5);g_assert_cmpuint(g_hash_table_size(timers),==,0);g_free(count.text);own(bus,"org.freedesktop.login1",FALSE);own(bus,"org.freedesktop.ConsoleKit",FALSE);
  guint destroyed=0;for(guint i=0;i<32;i++) {CwcClockSleepMonitor *early=cwc_clock_sleep_monitor_create();g_object_weak_ref(G_OBJECT(early),weak_gone,&destroyed);g_object_unref(early);}g_assert_cmpuint(destroyed,==,32);wait_proxies();g_assert_cmpuint(destroyed,==,32);g_dbus_connection_signal_unsubscribe(bus,subscription);
}
int main(int argc,char **argv) {
  gtk_test_init(&argc,&argv,NULL);timers=g_hash_table_new(g_direct_hash,g_direct_equal);catalog=g_getenv("CWC_TEST_LOCALEDIR");artifacts=g_getenv("CWC_TEST_ARTIFACT_DIR");if(artifacts) g_mkdir_with_parents(artifacts,0700);if(catalog) {g_assert_nonnull(setlocale(LC_ALL,""));bindtextdomain(GETTEXT_PACKAGE,catalog);bind_textdomain_codeset(GETTEXT_PACKAGE,"UTF-8");}textdomain("cwc-clock-render-unrelated");
  GtkCssProvider *css=gtk_css_provider_new();gtk_css_provider_load_from_data(css,"* { color: #fafafa; background-color: #101010; }",-1,NULL);gtk_style_context_add_provider_for_screen(gdk_screen_get_default(),GTK_STYLE_PROVIDER(css),GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);g_object_unref(css);g_object_set(gtk_settings_get_default(),"gtk-enable-animations",FALSE,NULL);at(0,0,0);g_test_add_func("/clock-render/fuzzy-boundaries",fuzzy);g_test_add_func("/clock-render/drawing-combinations",faces);g_test_add_func("/clock-render/lcd-behavior",lcd);g_test_add_func("/clock-render/translation-contexts",contexts);g_test_add_func("/clock-render/timer-lifecycle",timer_lifecycle);g_test_add_func("/clock-render/real-timer-destruction",real_timer_destruction);g_test_add_func("/clock-render/sleep-service-lifecycle",sleep_lifecycle);g_test_add_func("/clock-render/local-zone",local_zone);g_test_add_func("/clock-render/format-precision",format_precision);gint result=g_test_run();g_clear_pointer(&instant,g_date_time_unref);g_assert_cmpuint(g_hash_table_size(timers),==,0);g_hash_table_unref(timers);return result;
}
