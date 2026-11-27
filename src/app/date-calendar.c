/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/date-calendar.h"
#include "calendar/preferences.h"
#include "i18n.h"
#include <math.h>
struct _CwcDateCalendar {
  GtkBox parent;
  GtkWidget *heading,*month,*year,*grid,*days[42],*numbers[42],*dots[42],*names[7],*weeks[6],*arrows[4];
  guint y,m,d,marks,week_start;
  GDate dates[42];
  GtkCalendarDisplayOptions options;
  GFileMonitor *monitor;
  guint fallback;
  gboolean updating;
};
G_DEFINE_TYPE(CwcDateCalendar,cwc_date_calendar,GTK_TYPE_BOX)
enum {PROP_ZERO,PROP_YEAR,PROP_MONTH,PROP_DAY,PROP_MARKS,PROP_WEEK_START,PROP_WEEK_NUMBERS};
static void refresh(CwcDateCalendar *self);
static gboolean dot_draw(GtkWidget *w,cairo_t *cr,gpointer unused G_GNUC_UNUSED) {
  GdkRGBA color;gtk_style_context_get_color(gtk_widget_get_style_context(w),gtk_widget_get_state_flags(w),&color);
  gdk_cairo_set_source_rgba(cr,&color);cairo_arc(cr,gtk_widget_get_allocated_width(w)/2.0,2.5,2,0,2*G_PI);cairo_fill(cr);return FALSE;
}
static void choose(CwcDateCalendar *self,const GDate *date) {
  guint y=g_date_get_year(date),m=g_date_get_month(date)-1,d=g_date_get_day(date);
  gboolean changed=self->y!=y || self->m!=m;
  if(changed)self->marks=0;
  self->y=y;self->m=m;self->d=d;refresh(self);
  if(changed)g_signal_emit_by_name(self,"month-changed");
  g_signal_emit_by_name(self,"day-selected");
}
static void clicked(GtkButton *button,CwcDateCalendar *self) {
  if(self->updating)return;
  guint i=GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(button),"date-index"));
  choose(self,&self->dates[i]);
}
static gboolean double_clicked(GtkWidget *w G_GNUC_UNUSED,GdkEventButton *e,CwcDateCalendar *self) {
  if(e->type!=GDK_2BUTTON_PRESS || e->button!=1)return FALSE;
  g_signal_emit_by_name(self,"day-selected-double-click");return TRUE;
}
static void move_month(CwcDateCalendar *self,gint offset) {
  if(self->options & GTK_CALENDAR_NO_MONTH_CHANGE)return;
  gint64 month=(gint64)self->y*12+self->m+offset;
  if(month<12 || month>9999*12+11)return;
  guint y=month/12,m=month%12;
  cwc_date_calendar_select_month(self,m,y);
}
static void arrow(GtkButton *button,CwcDateCalendar *self) {move_month(self,GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button),"month-offset")));}
static gboolean scroll(GtkWidget *w,GdkEventScroll *e,gpointer unused G_GNUC_UNUSED) {
  gint step=e->direction==GDK_SCROLL_UP || e->direction==GDK_SCROLL_LEFT ? -1:e->direction==GDK_SCROLL_DOWN || e->direction==GDK_SCROLL_RIGHT ? 1:0;
  if(e->direction==GDK_SCROLL_SMOOTH && fabs(e->delta_y)>=.5)step=e->delta_y>0 ? 1:-1;
  if(step)move_month(CWC_DATE_CALENDAR(w),step);
  return step!=0;
}
static gboolean key(GtkWidget *button,GdkEventKey *e,CwcDateCalendar *self) {
  gint offset=0;
  if(e->keyval==GDK_KEY_Page_Up || e->keyval==GDK_KEY_Page_Down) {
    move_month(self,(e->keyval==GDK_KEY_Page_Up ? -1:1)*((e->state&GDK_CONTROL_MASK) ? 12:1));return TRUE;
  }
  if(e->keyval==GDK_KEY_Left)offset=-1;else if(e->keyval==GDK_KEY_Right)offset=1;
  else if(e->keyval==GDK_KEY_Up)offset=-7;else if(e->keyval==GDK_KEY_Down)offset=7;else return FALSE;
  guint i=GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(button),"date-index"));GDate date=self->dates[i];
  if(offset<0 && g_date_get_julian(&date)<=(guint)-offset)return TRUE;
  if(offset<0)g_date_subtract_days(&date,-offset);else g_date_add_days(&date,offset);
  if(g_date_get_year(&date)>9999)return TRUE;
  choose(self,&date);
  for(guint n=0;n<42;n++)if(g_date_valid(&self->dates[n]) && !g_date_compare(&date,&self->dates[n])) {gtk_widget_grab_focus(self->days[n]);break;}
  return TRUE;
}
static void refresh(CwcDateCalendar *self) {
  self->updating=TRUE;self->week_start=cwc_preferences_current_week_start();
  GDate first;g_date_clear(&first,1);g_date_set_dmy(&first,1,self->m+1,self->y);
  guint offset=(g_date_get_weekday(&first)%7+7-self->week_start)%7;if(!offset)offset=7;
  GDate date=first,limit;g_date_clear(&limit,1);g_date_set_dmy(&limit,31,12,9999);
  gint64 julian=(gint64)g_date_get_julian(&first)-offset;
  g_autoptr(GDateTime) month=g_date_time_new_utc(self->y,self->m+1,1,0,0,0);
  g_autofree gchar *month_name=g_date_time_format(month,"%B"),*year=g_strdup_printf("%u",self->y);
  gtk_label_set_text(GTK_LABEL(self->month),month_name);gtk_label_set_text(GTK_LABEL(self->year),year);
  gtk_widget_set_visible(self->heading,self->options & GTK_CALENDAR_SHOW_HEADING);
  const gchar *navigation[]={_("Previous month"),_("Next month"),_("Previous year"),_("Next year")};
  for(guint i=0;i<4;i++) {gtk_widget_set_sensitive(self->arrows[i],!(self->options & GTK_CALENDAR_NO_MONTH_CHANGE));atk_object_set_name(gtk_widget_get_accessible(self->arrows[i]),navigation[i]);gtk_widget_set_tooltip_text(self->arrows[i],navigation[i]);}
  for(guint col=0;col<7;col++) {
    g_autoptr(GDateTime) weekday=g_date_time_new_utc(2026,11,22+(self->week_start+col)%7,0,0,0);
    g_autofree gchar *text=g_date_time_format(weekday,"%a");gtk_label_set_text(GTK_LABEL(self->names[col]),text);
    gtk_widget_set_visible(self->names[col],self->options & GTK_CALENDAR_SHOW_DAY_NAMES);
  }
  for(guint i=0;i<42;i++) {
    if(julian+i<1 || julian+i>g_date_get_julian(&limit)) {
      g_date_clear(&self->dates[i],1);gtk_widget_set_sensitive(self->days[i],FALSE);gtk_label_set_text(GTK_LABEL(self->numbers[i]),"");gtk_widget_set_opacity(self->dots[i],0);continue;
    }
    g_date_set_julian(&date,julian+i);gtk_widget_set_sensitive(self->days[i],TRUE);
    self->dates[i]=date;guint day=g_date_get_day(&date);
    gboolean current=g_date_get_month(&date)==self->m+1 && g_date_get_year(&date)==self->y;
    gboolean marked=current && (self->marks & (1u<<(day-1)));
    g_autofree gchar *text=marked ? g_strdup_printf("<b>%u</b>",day):g_strdup_printf("%u",day);
    gtk_label_set_markup(GTK_LABEL(self->numbers[i]),text);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(self->days[i]),current && day==self->d);
    GtkStyleContext *style=gtk_widget_get_style_context(self->numbers[i]);
    if(current)gtk_style_context_remove_class(style,"dim-label");else gtk_style_context_add_class(style,"dim-label");
    gtk_widget_set_opacity(self->dots[i],marked ? 1:0);
    g_autoptr(GDateTime) value=g_date_time_new_utc(g_date_get_year(&date),g_date_get_month(&date),day,0,0,0);
    g_autofree gchar *name=g_date_time_format(value,"%A, %x");atk_object_set_name(gtk_widget_get_accessible(self->days[i]),name);
    if(i%7==0) {
      gchar number[8];g_snprintf(number,sizeof number,"%u",g_date_get_iso8601_week_of_year(&date));gtk_label_set_text(GTK_LABEL(self->weeks[i/7]),number);
      gtk_widget_set_visible(self->weeks[i/7],self->options & GTK_CALENDAR_SHOW_WEEK_NUMBERS);
    }
  }
  self->updating=FALSE;
}
static void settings_changed(GFileMonitor *m G_GNUC_UNUSED,GFile *f G_GNUC_UNUSED,GFile *other G_GNUC_UNUSED,GFileMonitorEvent e G_GNUC_UNUSED,CwcDateCalendar *self) {refresh(self);}
static gboolean check_week(gpointer data) {CwcDateCalendar *s=data;if(s->week_start!=cwc_preferences_current_week_start())refresh(s);return G_SOURCE_CONTINUE;}
static void focus(GtkWidget *widget) {
  CwcDateCalendar *s=CWC_DATE_CALENDAR(widget);
  for(guint i=0;i<42;i++)if(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(s->days[i]))) {gtk_widget_grab_focus(s->days[i]);return;}
  gtk_widget_grab_focus(s->arrows[0]);
}
static void dispose(GObject *object) {
  CwcDateCalendar *self=CWC_DATE_CALENDAR(object);
  if(self->monitor) {g_file_monitor_cancel(self->monitor);g_clear_object(&self->monitor);}
  if(self->fallback) {g_source_remove(self->fallback);self->fallback=0;}
  G_OBJECT_CLASS(cwc_date_calendar_parent_class)->dispose(object);
}
static void get_property(GObject *object,guint id,GValue *value,GParamSpec *spec) {
  CwcDateCalendar *s=CWC_DATE_CALENDAR(object);
  switch(id) {
    case PROP_YEAR:g_value_set_uint(value,s->y);break;
    case PROP_MONTH:g_value_set_uint(value,s->m);break;
    case PROP_DAY:g_value_set_uint(value,s->d);break;
    case PROP_MARKS:g_value_set_uint(value,s->marks);break;
    case PROP_WEEK_START:g_value_set_uint(value,s->week_start);break;
    case PROP_WEEK_NUMBERS:g_value_set_boolean(value,(s->options&GTK_CALENDAR_SHOW_WEEK_NUMBERS)!=0);break;
    default:G_OBJECT_WARN_INVALID_PROPERTY_ID(object,id,spec);
  }
}
static void cwc_date_calendar_class_init(CwcDateCalendarClass *klass) {
  G_OBJECT_CLASS(klass)->dispose=dispose;
  G_OBJECT_CLASS(klass)->get_property=get_property;
  const gchar *names[]={"year","month","day","marked-days","week-start"};
  const guint maxima[]={9999,11,31,G_MAXUINT,6};
  for(guint i=0;i<5;i++)g_object_class_install_property(G_OBJECT_CLASS(klass),i+1,g_param_spec_uint(names[i],names[i],names[i],0,maxima[i],0,G_PARAM_READABLE));
  g_object_class_install_property(G_OBJECT_CLASS(klass),PROP_WEEK_NUMBERS,g_param_spec_boolean("show-week-numbers","Week numbers","Week numbers",FALSE,G_PARAM_READABLE));
  GTK_WIDGET_CLASS(klass)->grab_focus=focus;
  g_signal_new("day-selected",G_TYPE_FROM_CLASS(klass),G_SIGNAL_RUN_LAST,0,NULL,NULL,NULL,G_TYPE_NONE,0);
  g_signal_new("month-changed",G_TYPE_FROM_CLASS(klass),G_SIGNAL_RUN_LAST,0,NULL,NULL,NULL,G_TYPE_NONE,0);
  g_signal_new("day-selected-double-click",G_TYPE_FROM_CLASS(klass),G_SIGNAL_RUN_LAST,0,NULL,NULL,NULL,G_TYPE_NONE,0);
  gtk_widget_class_set_css_name(GTK_WIDGET_CLASS(klass),"calendar");
}
static void cwc_date_calendar_init(CwcDateCalendar *self) {
  gtk_orientable_set_orientation(GTK_ORIENTABLE(self),GTK_ORIENTATION_VERTICAL);
  gtk_widget_set_direction(GTK_WIDGET(self),GTK_TEXT_DIR_LTR);gtk_widget_set_can_focus(GTK_WIDGET(self),TRUE);
  atk_object_set_name(gtk_widget_get_accessible(GTK_WIDGET(self)),_("Calendar"));
  self->options=GTK_CALENDAR_SHOW_HEADING|GTK_CALENDAR_SHOW_DAY_NAMES;
  g_autoptr(GDateTime) now=g_date_time_new_now_local();self->y=g_date_time_get_year(now);self->m=g_date_time_get_month(now)-1;self->d=g_date_time_get_day_of_month(now);
  self->heading=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,2);gtk_box_pack_start(GTK_BOX(self),self->heading,FALSE,FALSE,3);
  self->month=gtk_label_new(NULL);self->year=gtk_label_new(NULL);
  const gint offsets[]={-1,1,-12,12};
  for(guint i=0;i<4;i++) {
    self->arrows[i]=gtk_button_new_from_icon_name(i%2 ? "pan-end-symbolic":"pan-start-symbolic",GTK_ICON_SIZE_MENU);
    gtk_button_set_relief(GTK_BUTTON(self->arrows[i]),GTK_RELIEF_NONE);g_object_set_data(G_OBJECT(self->arrows[i]),"month-offset",GINT_TO_POINTER(offsets[i]));
    g_signal_connect(self->arrows[i],"clicked",G_CALLBACK(arrow),self);
  }
  gtk_box_pack_start(GTK_BOX(self->heading),self->arrows[0],FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(self->heading),self->month,FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(self->heading),self->arrows[1],FALSE,FALSE,0);
  GtkWidget *space=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,0);gtk_box_pack_start(GTK_BOX(self->heading),space,TRUE,TRUE,0);
  gtk_box_pack_start(GTK_BOX(self->heading),self->arrows[2],FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(self->heading),self->year,FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(self->heading),self->arrows[3],FALSE,FALSE,0);
  self->grid=gtk_grid_new();gtk_grid_set_column_homogeneous(GTK_GRID(self->grid),TRUE);gtk_box_pack_start(GTK_BOX(self),self->grid,TRUE,TRUE,0);
  for(guint i=0;i<7;i++) {self->names[i]=gtk_label_new(NULL);gtk_style_context_add_class(gtk_widget_get_style_context(self->names[i]),"dim-label");gtk_grid_attach(GTK_GRID(self->grid),self->names[i],i+1,0,1,1);}
  for(guint i=0;i<6;i++) {self->weeks[i]=gtk_label_new(NULL);gtk_style_context_add_class(gtk_widget_get_style_context(self->weeks[i]),"dim-label");gtk_grid_attach(GTK_GRID(self->grid),self->weeks[i],0,i+1,1,1);}
  for(guint i=0;i<42;i++) {
    self->days[i]=gtk_toggle_button_new();gtk_button_set_relief(GTK_BUTTON(self->days[i]),GTK_RELIEF_NONE);
    GtkWidget *box=gtk_box_new(GTK_ORIENTATION_VERTICAL,0);self->numbers[i]=gtk_label_new(NULL);self->dots[i]=gtk_drawing_area_new();gtk_widget_set_size_request(self->dots[i],-1,5);
    gtk_box_pack_start(GTK_BOX(box),self->numbers[i],TRUE,TRUE,0);gtk_box_pack_start(GTK_BOX(box),self->dots[i],FALSE,FALSE,0);gtk_container_add(GTK_CONTAINER(self->days[i]),box);
    gtk_grid_attach(GTK_GRID(self->grid),self->days[i],i%7+1,i/7+1,1,1);g_object_set_data(G_OBJECT(self->days[i]),"date-index",GUINT_TO_POINTER(i));
    g_signal_connect(self->days[i],"clicked",G_CALLBACK(clicked),self);g_signal_connect(self->days[i],"key-press-event",G_CALLBACK(key),self);g_signal_connect(self->dots[i],"draw",G_CALLBACK(dot_draw),NULL);
    g_signal_connect(self->days[i],"button-press-event",G_CALLBACK(double_clicked),self);
  }
  GtkCssProvider *css=gtk_css_provider_new();gtk_css_provider_load_from_data(css,"calendar button { padding: 1px 3px; min-width: 22px; min-height: 0; border: 0; box-shadow: none; }",-1,NULL);
  for(guint i=0;i<42;i++)gtk_style_context_add_provider(gtk_widget_get_style_context(self->days[i]),GTK_STYLE_PROVIDER(css),GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  g_object_unref(css);gtk_widget_show_all(GTK_WIDGET(self));refresh(self);
  g_autofree gchar *path=g_build_filename(g_get_user_config_dir(),"clock-with-caldav","preferences.ini",NULL);g_autoptr(GFile) file=g_file_new_for_path(path);
  self->monitor=g_file_monitor_file(file,G_FILE_MONITOR_NONE,NULL,NULL);if(self->monitor)g_signal_connect(self->monitor,"changed",G_CALLBACK(settings_changed),self);
  else self->fallback=g_timeout_add_seconds(1,check_week,self);
  gtk_widget_add_events(GTK_WIDGET(self),GDK_SCROLL_MASK|GDK_SMOOTH_SCROLL_MASK);g_signal_connect(self,"scroll-event",G_CALLBACK(scroll),NULL);
}
GtkWidget *cwc_date_calendar_new(void) {return g_object_new(CWC_TYPE_DATE_CALENDAR,NULL);}
void cwc_date_calendar_get_date(CwcDateCalendar *s,guint *y,guint *m,guint *d) {if(y)*y=s->y;if(m)*m=s->m;if(d)*d=s->d;}
gboolean cwc_date_calendar_select_month(CwcDateCalendar *s,guint m,guint y) {
  if(m>11 || y<1 || y>9999)return FALSE;
  if(s->y==y && s->m==m)return TRUE;
  s->y=y;s->m=m;s->d=MIN(s->d,g_date_get_days_in_month(m+1,y));s->marks=0;refresh(s);g_signal_emit_by_name(s,"month-changed");return TRUE;
}
void cwc_date_calendar_select_day(CwcDateCalendar *s,guint d) {if(d>g_date_get_days_in_month(s->m+1,s->y))return;s->d=d;refresh(s);g_signal_emit_by_name(s,"day-selected");}
void cwc_date_calendar_mark_day(CwcDateCalendar *s,guint d) {if(d<1 || d>31)return;s->marks|=1u<<(d-1);refresh(s);}
void cwc_date_calendar_clear_marks(CwcDateCalendar *s) {s->marks=0;refresh(s);}
gboolean cwc_date_calendar_get_day_is_marked(CwcDateCalendar *s,guint d) {return d>=1 && d<=31 && (s->marks&(1u<<(d-1)));}
void cwc_date_calendar_set_display_options(CwcDateCalendar *s,GtkCalendarDisplayOptions options) {s->options=options;refresh(s);}
GtkCalendarDisplayOptions cwc_date_calendar_get_display_options(CwcDateCalendar *s) {return s->options;}
void cwc_date_calendar_refresh(CwcDateCalendar *s) {refresh(s);}
