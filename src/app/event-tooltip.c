/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/event-tooltip.h"
#include "i18n.h"
/* The panel host keeps a separate default gettext domain. */
#undef ngettext
#define ngettext(Singular,Plural,Number) dngettext(GETTEXT_PACKAGE,Singular,Plural,Number)
typedef struct {
  gchar *title,*time,*calendar,*duration,*location,*notes,*state,*zone,*plain;
  GdkRGBA color;GtkWidget *card;
} Preview;
static void preview_free(gpointer data) {
  Preview *p=data;
  g_free(p->title);g_free(p->time);g_free(p->calendar);g_free(p->duration);g_free(p->location);
  g_free(p->notes);g_free(p->state);g_free(p->zone);g_free(p->plain);g_clear_object(&p->card);g_free(p);
}
/* A bounded plain-text paragraph keeps imported line breaks and markup from
 * turning a hover preview into a second event editor. */
static gchar *excerpt(const gchar *text,guint limit) {
  g_autofree gchar *valid=g_utf8_make_valid(text ?: "",-1);
  GString *result=g_string_new(NULL);gboolean space=FALSE;guint count=0;
  for(const gchar *it=valid;*it;it=g_utf8_next_char(it)) {
    gunichar c=g_utf8_get_char(it);
    if(g_unichar_isspace(c) || g_unichar_iscntrl(c)) {space=result->len>0;continue;}
    if(count++>=limit) {g_string_append(result,"…");break;}
    if(space) g_string_append_c(result,' ');
    space=FALSE;g_string_append_unichar(result,c);
  }
  return g_string_free(result,FALSE);
}
static gboolean same_date(GDateTime *a,GDateTime *b) {
  return g_date_time_get_year(a)==g_date_time_get_year(b) && g_date_time_get_day_of_year(a)==g_date_time_get_day_of_year(b);
}
static GDateTime *date_anchor(const GDate *date) {
  return g_date_time_new_utc(g_date_get_year(date),g_date_get_month(date),g_date_get_day(date),0,0,0);
}
static gchar *duration(gint64 seconds) {
  guint minutes=MAX(0,seconds)/60,hours=minutes/60;
  if(!seconds) return g_strdup("");
  if(!minutes) return g_strdup_printf(ngettext("%u second","%u seconds",(guint)seconds),(guint)seconds);
  if(!hours) return g_strdup_printf(ngettext("%u minute","%u minutes",minutes),minutes);
  if(minutes%60) return g_strdup_printf(_("%u h %u min"),hours,minutes%60);
  return g_strdup_printf(ngettext("%u hour","%u hours",hours),hours);
}
static Preview *preview_new(const CwcEvent *event,const CwcCalendar *calendar,GTimeZone *zone) {
  Preview *p=g_new0(Preview,1);
  p->title=excerpt(i_cal_component_get_summary(event->component),96);
  if(!*p->title) {g_free(p->title);p->title=g_strdup(_("Untitled event"));}
  p->calendar=excerpt(calendar ? calendar->name:NULL,64);
  if(!calendar || !gdk_rgba_parse(&p->color,calendar->color ?: "")) gdk_rgba_parse(&p->color,"#3584e4");
  g_autoptr(GTimeZone) local=g_time_zone_new_local();if(!zone) zone=local;
  g_autoptr(GDateTime) utc_start=g_date_time_new_from_unix_utc(event->start),utc_end=g_date_time_new_from_unix_utc(event->end);
  g_autoptr(GDateTime) start=g_date_time_to_timezone(utc_start,zone),end=g_date_time_to_timezone(utc_end,zone);
  GDate first,last;
  if(event->all_day && cwc_event_date_range(event,&first,&last)) {
    guint days=g_date_get_julian(&last)-g_date_get_julian(&first);g_date_subtract_days(&last,1);
    g_clear_pointer(&start,g_date_time_unref);g_clear_pointer(&end,g_date_time_unref);start=date_anchor(&first);end=date_anchor(&last);
    g_autofree gchar *a=g_date_time_format(start,"%x"),*b=g_date_time_format(end,"%x");
    p->time=same_date(start,end) ? g_strdup(a):g_strdup_printf("%s – %s",a,b);
    p->duration=days>1 ? g_strdup_printf(ngettext("%u day","%u days",days),days):g_strdup("");
  } else {
    gboolean offset_change=g_date_time_get_utc_offset(start)!=g_date_time_get_utc_offset(end);
    gboolean seconds=g_date_time_get_second(start) || g_date_time_get_second(end);
    const gchar *format=offset_change ? "%H:%M %Z (%z)":seconds ? "%H:%M:%S":"%H:%M";
    g_autofree gchar *date=g_date_time_format(start,"%x"),*last_date=g_date_time_format(end,"%x"),*a=g_date_time_format(start,format),*b=g_date_time_format(end,format);
    p->time=same_date(start,end) ? g_strdup_printf("%s  %s – %s",date,a,b):g_strdup_printf("%s  %s\n%s  %s",date,a,last_date,b);
    p->duration=duration(MAX(0,event->end-event->start));
    g_autoptr(GDateTime) local_start=g_date_time_to_timezone(utc_start,local),local_end=g_date_time_to_timezone(utc_end,local);
    if(offset_change || g_date_time_get_utc_offset(start)!=g_date_time_get_utc_offset(local_start) || g_date_time_get_utc_offset(end)!=g_date_time_get_utc_offset(local_end))
      p->zone=g_strdup_printf(_("Time zone: %s"),g_time_zone_get_identifier(zone));
  }
  p->location=excerpt(i_cal_component_get_location(event->component),120);
  p->notes=excerpt(i_cal_component_get_description(event->component),220);
  if(!g_strcmp0(p->notes,p->title) || !g_strcmp0(p->notes,p->location)) {g_free(p->notes);p->notes=g_strdup("");}
  GString *state=g_string_new(NULL);
  if(i_cal_component_get_status(event->component)==I_CAL_STATUS_CANCELLED) g_string_append(state,_("Cancelled"));
  else if(i_cal_component_get_status(event->component)==I_CAL_STATUS_TENTATIVE) g_string_append(state,_("Tentative"));
  if(event->pending_id) {if(state->len) g_string_append(state," · ");g_string_append(state,event->pending_blocked ? _("Needs review"):_("Pending"));}
  else if(calendar && !calendar->writable) {if(state->len) g_string_append(state," · ");g_string_append(state,_("Read-only calendar"));}
  guint attachments=i_cal_component_count_properties(event->component,I_CAL_ATTACH_PROPERTY);
  if(attachments) {if(state->len) g_string_append(state," · ");g_autofree gchar *count=g_strdup_printf(ngettext("%u attachment","%u attachments",attachments),attachments);g_string_append(state,count);}
  p->state=g_string_free(state,FALSE);
  /* The accessible description retains complete timestamps, including seconds
   * and offsets, while the visual card emphasizes the readable date range. */
  g_autofree gchar *a=g_date_time_format(start,event->all_day ? "%x":"%x %X %Z"),*b=g_date_time_format(end,event->all_day ? "%x":"%x %X %Z");
  GString *plain=g_string_new(p->title);g_string_append_printf(plain,"\n%s – %s",a,b);
  const gchar *details[]={p->calendar,p->duration,p->location,p->notes,p->state,p->zone};
  for(guint i=0;i<G_N_ELEMENTS(details);i++) if(details[i] && *details[i]) g_string_append_printf(plain,"\n%s",details[i]);
  p->plain=g_string_free(plain,FALSE);return p;
}
static void fit_lines(GtkWidget *label,gint maximum,gint columns) {
  PangoLayout *layout=gtk_widget_create_pango_layout(label,gtk_label_get_text(GTK_LABEL(label)));
  pango_layout_set_attributes(layout,gtk_label_get_attributes(GTK_LABEL(label)));
  PangoContext *context=gtk_widget_get_pango_context(label);PangoFontMetrics *metrics=pango_context_get_metrics(context,NULL,pango_context_get_language(context));
  pango_layout_set_width(layout,columns*pango_font_metrics_get_approximate_char_width(metrics));pango_font_metrics_unref(metrics);
  pango_layout_set_wrap(layout,PANGO_WRAP_WORD_CHAR);gtk_label_set_lines(GTK_LABEL(label),MIN(maximum,pango_layout_get_line_count(layout)));g_object_unref(layout);
}
static GtkWidget *label_new(const gchar *text,const gchar *name,gint lines,gboolean subdued,gint columns) {
  GtkWidget *label=gtk_label_new(text);gtk_widget_set_name(label,name);gtk_label_set_xalign(GTK_LABEL(label),0);
  gtk_label_set_line_wrap(GTK_LABEL(label),TRUE);gtk_label_set_line_wrap_mode(GTK_LABEL(label),PANGO_WRAP_WORD_CHAR);
  gtk_label_set_lines(GTK_LABEL(label),lines);gtk_label_set_ellipsize(GTK_LABEL(label),PANGO_ELLIPSIZE_END);gtk_label_set_max_width_chars(GTK_LABEL(label),columns);
  fit_lines(label,lines,columns);
  if(subdued) gtk_style_context_add_class(gtk_widget_get_style_context(label),"dim-label");
  return label;
}
static gboolean draw_color(GtkWidget *widget,cairo_t *cr,gpointer data) {
  GdkRGBA *color=data;gdk_cairo_set_source_rgba(cr,color);
  cairo_arc(cr,gtk_widget_get_allocated_width(widget)/2.,gtk_widget_get_allocated_height(widget)/2.,4,0,2*G_PI);cairo_fill(cr);return FALSE;
}
static GtkWidget *preview_widget(Preview *p) {
  GtkWidget *box=gtk_box_new(GTK_ORIENTATION_VERTICAL,8);gtk_widget_set_name(box,"event-tooltip");gtk_container_set_border_width(GTK_CONTAINER(box),10);
  GdkMonitor *monitor=NULL;GdkDisplay *display=gdk_display_get_default();GdkSeat *seat=gdk_display_get_default_seat(display);
  GdkDevice *pointer=seat ? gdk_seat_get_pointer(seat):NULL;
  if(pointer) {gint x=0,y=0;gdk_device_get_position(pointer,NULL,&x,&y);monitor=gdk_display_get_monitor_at_point(display,x,y);}
  gint cap=360;if(monitor) {GdkRectangle area;gdk_monitor_get_workarea(monitor,&area);cap=MIN(cap,MAX(80,area.width-64));}
  PangoContext *context=gtk_widget_get_pango_context(box);PangoFontMetrics *metrics=pango_context_get_metrics(context,NULL,pango_context_get_language(context));
  gint character=MAX(1,PANGO_PIXELS_CEIL(pango_font_metrics_get_approximate_char_width(metrics)));pango_font_metrics_unref(metrics);
  gint columns=MAX(8,(cap-36)/character);
  GtkWidget *title=label_new(p->title,"event-tooltip-title",2,FALSE,columns);
  PangoAttrList *attrs=pango_attr_list_new();pango_attr_list_insert(attrs,pango_attr_weight_new(PANGO_WEIGHT_BOLD));pango_attr_list_insert(attrs,pango_attr_scale_new(1.12));gtk_label_set_attributes(GTK_LABEL(title),attrs);pango_attr_list_unref(attrs);fit_lines(title,2,columns);
  gtk_box_pack_start(GTK_BOX(box),title,FALSE,FALSE,0);
  gtk_box_pack_start(GTK_BOX(box),label_new(p->time,"event-tooltip-time",2,FALSE,columns),FALSE,FALSE,0);
  if(*p->calendar || *p->duration) {
    GtkWidget *row=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);
    if(*p->calendar) {
      GtkWidget *dot=gtk_drawing_area_new();gtk_widget_set_size_request(dot,10,10);
      GdkRGBA *color=g_new(GdkRGBA,1);*color=p->color;g_object_set_data_full(G_OBJECT(dot),"color",color,g_free);g_signal_connect(dot,"draw",G_CALLBACK(draw_color),color);
      gtk_box_pack_start(GTK_BOX(row),dot,FALSE,FALSE,0);
      gtk_box_pack_start(GTK_BOX(row),label_new(p->calendar,"event-tooltip-calendar",1,TRUE,MAX(8,columns-10)),FALSE,TRUE,0);
    }
    if(*p->duration) gtk_box_pack_end(GTK_BOX(row),label_new(p->duration,"event-tooltip-duration",1,TRUE,12),FALSE,FALSE,0);
    gtk_box_pack_start(GTK_BOX(box),row,FALSE,FALSE,0);
  }
  if(*p->location) {
    GtkWidget *row=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8),*icon=gtk_image_new_from_icon_name("mark-location-symbolic",GTK_ICON_SIZE_MENU);gtk_widget_set_valign(icon,GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(row),icon,FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(row),label_new(p->location,"event-tooltip-location",2,FALSE,MAX(8,columns-3)),FALSE,TRUE,0);gtk_box_pack_start(GTK_BOX(box),row,FALSE,FALSE,0);
  }
  if(*p->notes) {
    gtk_box_pack_start(GTK_BOX(box),gtk_separator_new(GTK_ORIENTATION_HORIZONTAL),FALSE,FALSE,0);
    gtk_box_pack_start(GTK_BOX(box),label_new(p->notes,"event-tooltip-notes",3,FALSE,columns),FALSE,FALSE,0);
  }
  if(*p->state) gtk_box_pack_start(GTK_BOX(box),label_new(p->state,"event-tooltip-state",2,TRUE,columns),FALSE,FALSE,0);
  if(p->zone) gtk_box_pack_start(GTK_BOX(box),label_new(p->zone,"event-tooltip-zone",2,TRUE,columns),FALSE,FALSE,0);
  atk_object_set_description(gtk_widget_get_accessible(box),p->plain);gtk_widget_show_all(box);return box;
}
static GtkWidget *card_for(Preview *p) {
  if(!p->card) p->card=g_object_ref_sink(preview_widget(p));
  return p->card;
}
static gboolean query(GtkWidget *widget G_GNUC_UNUSED,gint x G_GNUC_UNUSED,gint y G_GNUC_UNUSED,gboolean keyboard G_GNUC_UNUSED,GtkTooltip *tooltip,gpointer data) {
  gtk_tooltip_set_custom(tooltip,card_for(data));return TRUE;
}
static void tooltip_owner(GtkWidget *widget,GtkWidget *previous G_GNUC_UNUSED,gpointer data G_GNUC_UNUSED) {
  GtkWidget *parent=gtk_widget_get_parent(widget);
  while(parent && !g_object_get_data(G_OBJECT(parent),"event-tooltip-watch")) parent=gtk_widget_get_parent(parent);
  gtk_widget_set_has_tooltip(widget,parent==NULL);
}

GtkWidget *cwc_event_tooltip_create(const CwcEvent *event,const CwcCalendar *calendar,GTimeZone *zone) {
  Preview *p=preview_new(event,calendar,zone);GtkWidget *widget=preview_widget(p);preview_free(p);return widget;
}
void cwc_event_tooltip_attach(GtkWidget *widget,const CwcEvent *event,const CwcCalendar *calendar,GTimeZone *zone) {
  Preview *old=g_object_get_data(G_OBJECT(widget),"event-tooltip");
  if(old) g_signal_handlers_disconnect_by_func(widget,query,old);
  Preview *p=preview_new(event,calendar,zone);
  gtk_widget_set_tooltip_text(widget,p->plain);atk_object_set_description(gtk_widget_get_accessible(widget),p->plain);
  g_object_set_data_full(G_OBJECT(widget),"event-tooltip",p,preview_free);g_signal_connect(widget,"query-tooltip",G_CALLBACK(query),p);
  if(!g_object_get_data(G_OBJECT(widget),"event-tooltip-owner")) {
    g_object_set_data(G_OBJECT(widget),"event-tooltip-owner",GINT_TO_POINTER(TRUE));
    g_signal_connect(widget,"parent-set",G_CALLBACK(tooltip_owner),NULL);g_signal_connect(widget,"hierarchy-changed",G_CALLBACK(tooltip_owner),NULL);
  }
  tooltip_owner(widget,NULL,NULL);
}

/* A stable container owns the tooltip across event-button input windows and
 * the GtkLayout bin window. The hovered event supplies the content and area. */
static Preview *hit_preview(GtkWidget *widget,GtkWidget *root,gint x,gint y,GtkWidget **owner) {
  if(!gtk_widget_get_mapped(widget) || !gtk_widget_is_sensitive(widget)) return NULL;
  gint left=0,top=0;if(!gtk_widget_translate_coordinates(widget,root,0,0,&left,&top)) return NULL;
  if(x<left || y<top || x>=left+gtk_widget_get_allocated_width(widget) || y>=top+gtk_widget_get_allocated_height(widget)) return NULL;
  Preview *p=g_object_get_data(G_OBJECT(widget),"event-tooltip");if(p) {*owner=widget;return p;}
  if(GTK_IS_CONTAINER(widget)) {
    GList *children=gtk_container_get_children(GTK_CONTAINER(widget));
    for(GList *it=children;it && !p;it=it->next) p=hit_preview(it->data,root,x,y,owner);
    g_list_free(children);
  }
  return p;
}
static gboolean query_container(GtkWidget *widget,gint x,gint y,gboolean keyboard,GtkTooltip *tooltip,gpointer data G_GNUC_UNUSED) {
  GtkWidget *owner=NULL;Preview *p=NULL;
  if(keyboard) {
    GtkWidget *window=gtk_widget_get_toplevel(widget);owner=GTK_IS_WINDOW(window) ? gtk_window_get_focus(GTK_WINDOW(window)):NULL;
    while(owner && gtk_widget_is_ancestor(owner,widget) && !(p=g_object_get_data(G_OBJECT(owner),"event-tooltip"))) owner=gtk_widget_get_parent(owner);
  } else p=hit_preview(widget,widget,x,y,&owner);
  if(!p || !owner) return FALSE;
  GdkRectangle area={0};gtk_widget_translate_coordinates(owner,widget,0,0,&area.x,&area.y);area.width=gtk_widget_get_allocated_width(owner);area.height=gtk_widget_get_allocated_height(owner);
  gtk_tooltip_set_tip_area(tooltip,&area);gtk_tooltip_set_custom(tooltip,card_for(p));return TRUE;
}
void cwc_event_tooltip_watch(GtkWidget *widget) {
  if(g_object_get_data(G_OBJECT(widget),"event-tooltip-watch")) return;
  g_object_set_data(G_OBJECT(widget),"event-tooltip-watch",GINT_TO_POINTER(TRUE));
  gtk_widget_set_has_tooltip(widget,TRUE);g_signal_connect(widget,"query-tooltip",G_CALLBACK(query_container),NULL);
}
