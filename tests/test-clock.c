/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "screenshot.h"
#include "config.h"
#include <gtk/gtk.h>
#include <gmodule.h>
#include <libxfce4panel/libxfce4panel.h>
#include <xfconf/xfconf.h>
#include <glib/gstdio.h>
#include <libintl.h>
#include <locale.h>
typedef struct { GTypeModule parent; } TestModule;
typedef struct { GTypeModuleClass parent; } TestModuleClass;
static const gchar *module_path;
static GType plugin_type;
G_DEFINE_TYPE(TestModule, test_module, G_TYPE_TYPE_MODULE)
static gboolean module_load(GTypeModule *module) {
  GModule *library = g_module_open(module_path, G_MODULE_BIND_LOCAL);
  g_assert_nonnull(library);
  GType (*init)(GTypeModule *, gboolean *);
  g_assert_true(g_module_symbol(library, "xfce_panel_module_init", (gpointer *)&init));
  gboolean resident = FALSE; plugin_type = init(module, &resident);
  g_assert_true(resident); g_module_make_resident(library);
  return TRUE;
}
static void module_unload(GTypeModule *module G_GNUC_UNUSED) {}
static void test_module_class_init(TestModuleClass *klass) {
  G_TYPE_MODULE_CLASS(klass)->load = module_load; G_TYPE_MODULE_CLASS(klass)->unload = module_unload;
}
static void test_module_init(TestModule *module G_GNUC_UNUSED) {}
static void pump(void) { while (g_main_context_iteration(NULL, FALSE)); }
static void settle(void) {
  gint64 until = g_get_monotonic_time() + 200000;
  do { pump(); g_usleep(1000); } while (g_get_monotonic_time() < until);
}
static void screenshot(GtkWidget *window, const gchar *out, const gchar *name) {
  pump();
  gint width, height; gtk_window_get_size(GTK_WINDOW(window), &width, &height);
  g_autoptr(GdkPixbuf) pic = cwc_test_pixbuf_from_window(gtk_widget_get_window(window), 0, 0, width, height);
  g_assert_nonnull(pic);
  g_autofree gchar *path = g_build_filename(out, name, NULL);
  g_assert_true(gdk_pixbuf_save(pic, path, "png", NULL, NULL));
}
static GtkWidget *buildable(GtkWidget *root, const gchar *name) {
  if(GTK_IS_BUILDABLE(root) && !g_strcmp0(gtk_buildable_get_name(GTK_BUILDABLE(root)),name)) return root;
  if(!GTK_IS_CONTAINER(root)) return NULL;
  GList *children=gtk_container_get_children(GTK_CONTAINER(root)); GtkWidget *found=NULL;
  for(GList *it=children;it && !found;it=it->next) found=buildable(it->data,name);
  g_list_free(children); return found;
}
static void entry_check(GtkWidget *dialog,const gchar *name,const gchar *value,gboolean valid) {
  GtkWidget *entry=buildable(dialog,name); g_assert_true(GTK_IS_ENTRY(entry));
  gtk_entry_set_text(GTK_ENTRY(entry),value); settle();
  g_assert_cmpint(gtk_style_context_has_class(gtk_widget_get_style_context(entry),"error"),==,!valid);
  g_autofree gchar *message=gtk_entry_get_icon_tooltip_text(GTK_ENTRY(entry),GTK_ENTRY_ICON_PRIMARY);
  if(valid) { g_assert_null(message); g_assert_null(gtk_entry_get_icon_name(GTK_ENTRY(entry),GTK_ENTRY_ICON_PRIMARY)); }
  else { g_assert_nonnull(message); g_assert_cmpstr(message,==,dgettext(GETTEXT_PACKAGE,!strcmp(name,"timezone-name") ? "Enter a valid timezone name, UTC offset, POSIX expression, or timezone file path." : "Enter a valid date and time format with valid Pango markup.")); g_assert_cmpuint(strlen(message),>,0); g_assert_nonnull(gtk_entry_get_icon_name(GTK_ENTRY(entry),GTK_ENTRY_ICON_PRIMARY)); }
}
static GtkWidget *label_text(GtkWidget *root,const gchar *value) {
  if(GTK_IS_LABEL(root) && !g_strcmp0(gtk_label_get_text(GTK_LABEL(root)),value)) return root;
  if(!GTK_IS_CONTAINER(root)) return NULL;
  GList *children=gtk_container_get_children(GTK_CONTAINER(root)); GtkWidget *found=NULL;
  for(GList *it=children;it && !found;it=it->next) found=label_text(it->data,value);
  g_list_free(children); return found;
}
static void layouts(GtkWidget *clock) {
  g_object_set(clock,"digital-date-format","<b>CWC DATE</b>","digital-time-format","CWC TIME",NULL);
  for(guint layout=0;layout<4;layout++) {
    g_object_set(clock,"digital-layout",layout,NULL); settle();
    GtkWidget *date=label_text(clock,"CWC DATE"),*time=label_text(clock,"CWC TIME"); g_assert_nonnull(date); g_assert_nonnull(time);
    g_assert_cmpint(gtk_widget_get_mapped(date),==,layout!=3); g_assert_cmpint(gtk_widget_get_mapped(time),==,layout!=2);
    if(layout<2) {
      gint dx,dy,tx,ty; g_assert_true(gtk_widget_translate_coordinates(date,clock,0,0,&dx,&dy)); g_assert_true(gtk_widget_translate_coordinates(time,clock,0,0,&tx,&ty));
      if(!layout) g_assert_true(dy<ty || (dy==ty && dx<tx)); else g_assert_true(ty<dy || (ty==dy && tx<dx));
    }
  }
  g_object_set(clock,"digital-layout",0,NULL); settle();
}
static void presets(GtkWidget *dialog, GtkWidget *plugin, GtkWidget *clock) {
  const gchar *choosers[]={"tooltip-chooser","digital-date-chooser","digital-time-chooser"};
  const gchar *properties[]={"tooltip-format","digital-date-format","digital-time-format"};
  for(guint i=0;i<G_N_ELEMENTS(choosers);i++) {
    GtkComboBox *combo=GTK_COMBO_BOX(buildable(dialog,choosers[i]));
    GtkWidget *entry=buildable(dialog,properties[i]);
    GtkTreeModel *model=gtk_combo_box_get_model(combo); GtkTreeIter iter;
    guint count=0; gboolean custom=FALSE;
    gtk_combo_box_set_active(combo,gtk_tree_model_iter_n_children(model,NULL)-1); settle();
    g_assert_true(gtk_tree_model_get_iter_first(model,&iter));
    do {
      g_autofree gchar *format=NULL; gboolean separator=FALSE;
      gtk_tree_model_get(model,&iter,0,&format,1,&separator,-1);
      if(separator) continue;
      gtk_combo_box_set_active_iter(combo,&iter); settle();
      if(format) {
        g_autofree gchar *stored=NULL;
        g_object_get(i ? G_OBJECT(clock) : G_OBJECT(plugin),properties[i],&stored,NULL);
        g_assert_cmpstr(stored,==,format);
        g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(entry)),==,format);
        g_assert_false(gtk_widget_get_visible(entry));
        g_assert_false(gtk_style_context_has_class(gtk_widget_get_style_context(entry),"error"));
        count++;
      } else {
        custom=TRUE; g_assert_true(gtk_widget_get_visible(entry));
        entry_check(dialog,properties[i],"CWC %Y-%m-%d",TRUE);
        g_autofree gchar *stored=NULL;
        g_object_get(i ? G_OBJECT(clock) : G_OBJECT(plugin),properties[i],&stored,NULL);
        g_assert_cmpstr(stored,==,"CWC %Y-%m-%d");
      }
    } while(gtk_tree_model_iter_next(model,&iter));
    g_assert_cmpuint(count,>=,3); g_assert_true(custom);
  }
}
static void reopened_preset(GtkWidget *plugin) {
  const gchar *choosers[]={"tooltip-chooser","digital-date-chooser","digital-time-chooser"};
  const gchar *properties[]={"tooltip-format","digital-date-format","digital-time-format"};
  const gchar *formats[]={"Week %V","%Y %B %d","%H:%M:%S"};
  GtkWidget *clock=gtk_bin_get_child(GTK_BIN(gtk_bin_get_child(GTK_BIN(plugin))));
  for(guint custom=0;custom<2;custom++) {
    for(guint i=0;i<G_N_ELEMENTS(properties);i++)
      g_object_set(i ? G_OBJECT(clock) : G_OBJECT(plugin),properties[i],
                   custom ? "CWC %Y" : dgettext(GETTEXT_PACKAGE,formats[i]),NULL);
    g_signal_emit_by_name(plugin,"configure-plugin"); settle();
    GList *windows=gtk_window_list_toplevels(); gboolean found=FALSE;
    for(GList *it=windows;it;it=it->next) g_object_ref(it->data);
    for(GList *it=windows;it;it=it->next) if(GTK_IS_DIALOG(it->data) && gtk_widget_get_visible(it->data)) {
      for(guint i=0;i<G_N_ELEMENTS(choosers);i++) {
        const gchar *format=custom ? "CWC %Y" : dgettext(GETTEXT_PACKAGE,formats[i]);
        GtkComboBox *combo=GTK_COMBO_BOX(buildable(it->data,choosers[i]));
        GtkTreeIter iter; g_assert_true(gtk_combo_box_get_active_iter(combo,&iter));
        g_autofree gchar *selected=NULL;
        gtk_tree_model_get(gtk_combo_box_get_model(combo),&iter,0,&selected,-1);
        g_assert_cmpstr(selected,==,custom ? NULL : format);
        GtkWidget *entry=buildable(it->data,properties[i]);
        g_assert_cmpint(gtk_widget_get_visible(entry),==,custom);
        g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(entry)),==,format);
      }
      gtk_widget_destroy(it->data); found=TRUE;
    }
    g_list_free_full(windows,g_object_unref); g_assert_true(found);
  }
}
/* Exercise each mode through the settings controls and verify the rendered
 * clock object receives the same values. Reopening checks the stored settings. */
static GtkWidget *settings(GtkWidget *plugin) {
  g_signal_emit_by_name(plugin,"configure-plugin"); settle();
  GList *windows=gtk_window_list_toplevels(); GtkWidget *dialog=NULL;
  for(GList *it=windows;it;it=it->next)
    if(GTK_IS_DIALOG(it->data) && gtk_widget_get_visible(it->data) && buildable(it->data,"mode")) { g_assert_null(dialog); dialog=it->data; }
  g_list_free(windows); g_assert_nonnull(dialog); return dialog;
}
static void mode_options(GtkWidget *plugin,GtkWidget *window,const gchar *output,gboolean localized) {
  const gchar *names[][6]={
    {"show-seconds","show-military",NULL},
    {"show-seconds","show-inactive","show-grid",NULL},
    {NULL}, {NULL},
    {"show-seconds","show-military","show-meridiem","flash-separators","show-inactive",NULL}
  };
  GtkWidget *dialog=settings(plugin);
  for(guint mode=0;mode<5;mode++) {
    if(mode==2) continue;
    GtkComboBox *chooser=GTK_COMBO_BOX(buildable(dialog,"mode"));
    gtk_combo_box_set_active(chooser,mode); settle();
    GtkWidget *clock=gtk_bin_get_child(GTK_BIN(gtk_bin_get_child(GTK_BIN(plugin))));
    guint count=0; while(names[mode][count]) count++;
    guint variants=mode==1 || mode==3 ? 3:1;
    for(guint variant=0;variant<variants;variant++) {
      if(mode==1) gtk_combo_box_set_active(GTK_COMBO_BOX(buildable(dialog,"binary-mode")),variant);
      if(mode==3) gtk_range_set_value(GTK_RANGE(buildable(dialog,"hscale1")),variant);
      for(guint mask=0;mask<(1u<<count);mask++) {
        for(guint i=0;i<count;i++) {
          GtkWidget *toggle=buildable(dialog,names[mode][i]);
          g_assert_true(gtk_widget_get_visible(toggle));
          gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(toggle),!!(mask&(1u<<i)));
        }
        settle();
        for(guint i=0;i<count;i++) { gboolean actual=FALSE; g_object_get(clock,names[mode][i],&actual,NULL); g_assert_cmpint(actual,==,!!(mask&(1u<<i))); }
        if(mode==1 || mode==3) { guint actual=99; g_object_get(clock,mode==1 ? "binary-mode":"fuzziness",&actual,NULL); g_assert_cmpuint(actual,==,variant); }
        g_assert_true(gtk_widget_get_mapped(clock));
      }
    }
    g_autofree gchar *name=g_strdup_printf("clock-options-%u%s.png",mode,localized ? "-zh":""); screenshot(dialog,output,name);
    /* X11 captures require an exposed window. */
    gtk_widget_hide(dialog); settle();
    g_autofree gchar *face=g_strdup_printf("clock-face-%u%s.png",mode,localized ? "-zh":""); screenshot(window,output,face);
    gtk_widget_show(dialog); settle();
  }
  GtkToggleButton *weeks=GTK_TOGGLE_BUTTON(buildable(dialog,"show-week-numbers"));
  for(guint enabled=0;enabled<2;enabled++) { gtk_toggle_button_set_active(weeks,enabled); settle(); gboolean value=FALSE; g_object_get(plugin,"show-week-numbers",&value,NULL); g_assert_cmpint(value,==,enabled); }
  gtk_widget_destroy(dialog); settle();
  dialog=settings(plugin);
  g_assert_true(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(buildable(dialog,"show-week-numbers"))));
  for(guint mode=0;mode<5;mode++) {
    if(mode==2) continue;
    gtk_combo_box_set_active(GTK_COMBO_BOX(buildable(dialog,"mode")),mode); settle();
    for(guint i=0;names[mode][i];i++) g_assert_true(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(buildable(dialog,names[mode][i]))));
    if(mode==1) g_assert_cmpint(gtk_combo_box_get_active(GTK_COMBO_BOX(buildable(dialog,"binary-mode"))),==,2);
    if(mode==3) g_assert_cmpfloat(gtk_range_get_value(GTK_RANGE(buildable(dialog,"hscale1"))),==,2.0);
  }
  gtk_widget_destroy(dialog); settle();
  g_print("ok Clock settings: Analog 4, Binary 24, Fuzzy 3 and LCD 32 combinations; week numbers and settings reopening\n");
}
static void rendered_font(GtkWidget *clock,const gchar *text,const gchar *family,gint points,gboolean bold,gboolean italic) {
  GtkWidget *label=label_text(clock,text);g_assert_nonnull(label);
  PangoAttrList *attributes=gtk_label_get_attributes(GTK_LABEL(label));g_assert_nonnull(attributes);
  PangoAttrIterator *iter=pango_attr_list_get_iterator(attributes);PangoFontDescription *font=pango_font_description_new();
  pango_attr_iterator_get_font(iter,font,NULL,NULL);
  g_assert_cmpstr(pango_font_description_get_family(font),==,family);
  g_assert_cmpint(pango_font_description_get_size(font),==,points*PANGO_SCALE);
  g_assert_cmpint(pango_font_description_get_weight(font)>=PANGO_WEIGHT_BOLD,==,bold);
  g_assert_cmpint(pango_font_description_get_style(font)==PANGO_STYLE_ITALIC,==,italic);
  pango_font_description_free(font);pango_attr_iterator_destroy(iter);
}
static void digital_values(GtkWidget *plugin,GtkWidget *dialog,const gchar *date_font,const gchar *time_font,guint layout) {
  GtkWidget *clock=gtk_bin_get_child(GTK_BIN(gtk_bin_get_child(GTK_BIN(plugin))));
  const gchar *names[]={"digital-date-font","digital-time-font","digital-date-format","digital-time-format"};
  const gchar *expected[]={date_font,time_font,"<b>CWC DATE</b>","<i>CWC TIME</i>"};
  XfconfChannel *channel=xfconf_channel_get("xfce4-panel");
  for(guint i=0;i<G_N_ELEMENTS(names);i++) {
    g_autofree gchar *value=NULL;g_object_get(clock,names[i],&value,NULL);g_assert_cmpstr(value,==,expected[i]);
    g_autofree gchar *property=g_strconcat(xfce_panel_plugin_get_property_base(XFCE_PANEL_PLUGIN(plugin)),"/",names[i],NULL),*stored=xfconf_channel_get_string(channel,property,NULL);
    g_assert_cmpstr(stored,==,expected[i]);
    if(dialog) {
      GtkWidget *control=buildable(dialog,names[i]);g_assert_cmpint(gtk_widget_get_mapped(control),==,i%2 ? layout!=2:layout!=3);
      if(i<2) {g_autofree gchar *chosen=gtk_font_chooser_get_font(GTK_FONT_CHOOSER(control));g_assert_cmpstr(chosen,==,expected[i]);}
      else g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(control)),==,expected[i]);
    }
  }
  guint value=99;g_object_get(clock,"digital-layout",&value,NULL);g_assert_cmpuint(value,==,layout);
  GtkWidget *date=label_text(clock,"CWC DATE"),*time=label_text(clock,"CWC TIME");g_assert_nonnull(date);g_assert_nonnull(time);
  g_assert_cmpint(gtk_widget_get_mapped(date),==,layout!=3);g_assert_cmpint(gtk_widget_get_mapped(time),==,layout!=2);
  if(layout<2) {
    gint dx,dy,tx,ty;g_assert_true(gtk_widget_translate_coordinates(date,clock,0,0,&dx,&dy));g_assert_true(gtk_widget_translate_coordinates(time,clock,0,0,&tx,&ty));
    if(!layout) g_assert_true(dy<ty || (dy==ty && dx<tx));else g_assert_true(ty<dy || (ty==dy && tx<dx));
  }
}
static void digital_options(GtkWidget *plugin,GtkWidget *window,const gchar *output,gboolean localized) {
  GtkWidget *dialog=settings(plugin);gtk_combo_box_set_active(GTK_COMBO_BOX(buildable(dialog,"mode")),2);settle();
  GtkWidget *date=buildable(dialog,"digital-date-font"),*time=buildable(dialog,"digital-time-font");
  gtk_entry_set_text(GTK_ENTRY(buildable(dialog,"digital-date-format")),"<b>CWC DATE</b>");
  gtk_entry_set_text(GTK_ENTRY(buildable(dialog,"digital-time-format")),"<i>CWC TIME</i>");
  gtk_font_chooser_set_font(GTK_FONT_CHOOSER(date),"Serif 12");gtk_font_chooser_set_font(GTK_FONT_CHOOSER(time),"Monospace Italic 10");settle();
  for(guint layout=0;layout<4;layout++) {
    gtk_combo_box_set_active(GTK_COMBO_BOX(buildable(dialog,"digital-layout")),layout);settle();digital_values(plugin,dialog,"Serif 12","Monospace Italic 10",layout);
    GtkWidget *clock=gtk_bin_get_child(GTK_BIN(gtk_bin_get_child(GTK_BIN(plugin))));
    rendered_font(clock,"CWC DATE","Serif",12,TRUE,FALSE);rendered_font(clock,"CWC TIME","Monospace",10,FALSE,TRUE);
  }
  gtk_combo_box_set_active(GTK_COMBO_BOX(buildable(dialog,"digital-layout")),0);
  gtk_font_chooser_set_font(GTK_FONT_CHOOSER(date),"Sans 15");settle();digital_values(plugin,dialog,"Sans 15","Monospace Italic 10",0);
  gtk_font_chooser_set_font(GTK_FONT_CHOOSER(time),"Serif 9");settle();digital_values(plugin,dialog,"Sans 15","Serif 9",0);
  GtkWidget *clock=gtk_bin_get_child(GTK_BIN(gtk_bin_get_child(GTK_BIN(plugin))));
  rendered_font(clock,"CWC DATE","Sans",15,TRUE,FALSE);rendered_font(clock,"CWC TIME","Serif",9,FALSE,TRUE);
  g_autofree gchar *shot=g_strdup_printf("clock-digital-options%s.png",localized ? "-zh":"");screenshot(dialog,output,shot);
  gtk_widget_destroy(dialog);settle();
  /* Switching modes destroys the digital object; the replacement loads its
   * format, layout and fonts from the per-instance Xfconf configuration. */
  g_object_set(plugin,"mode",0,NULL);settle();g_object_set(plugin,"mode",2,NULL);settle();
  dialog=settings(plugin);digital_values(plugin,dialog,"Sans 15","Serif 9",0);
  clock=gtk_bin_get_child(GTK_BIN(gtk_bin_get_child(GTK_BIN(plugin))));
  rendered_font(clock,"CWC DATE","Sans",15,TRUE,FALSE);rendered_font(clock,"CWC TIME","Serif",9,FALSE,TRUE);
  gtk_widget_destroy(dialog);settle();
  g_autofree gchar *face=g_strdup_printf("clock-digital-fonts%s.png",localized ? "-zh":"");screenshot(window,output,face);
  g_print("ok Digital controls: four layouts, independent fonts, markup attributes, Xfconf and clock reconstruction\n");
}
static void rendered_timezone(GtkWidget *window,GtkWidget *dialog,const gchar *identifier,GTimeZone *zone,gboolean valid) {
  g_autoptr(GDateTime) before=g_date_time_new_now(zone);
  entry_check(dialog,"timezone-name",identifier,valid);
  g_autoptr(GDateTime) after=g_date_time_new_now(zone);
  g_autofree gchar *a=g_date_time_format(before,"CWC %Y-%m-%d %H:%M"),*b=g_date_time_format(after,"CWC %Y-%m-%d %H:%M");
  g_assert_true(label_text(window,a)!=NULL || label_text(window,b)!=NULL);
}
static void completion(GtkWidget *dialog) {
  GtkEntry *entry=GTK_ENTRY(buildable(dialog,"timezone-name"));
  GtkEntryCompletion *completion=gtk_entry_get_completion(entry); g_assert_nonnull(completion);
  GtkTreeModel *model=gtk_entry_completion_get_model(completion); g_assert_nonnull(model);
  GtkTreeIter iter,selected; gboolean singapore=FALSE,utc=FALSE,custom=FALSE;
  if(gtk_tree_model_get_iter_first(model,&iter)) do {
    g_autofree gchar *name=NULL; gtk_tree_model_get(model,&iter,0,&name,-1);
    g_assert_cmpstr(name,!=,"Broken"); g_assert_cmpstr(name,!=,"zone.tab"); g_assert_cmpstr(name,!=,"zone1970.tab"); g_assert_cmpstr(name,!=,"tzdata.zi");
    if(!strcmp(name,"Asia/Singapore")) { selected=iter; singapore=TRUE; }
    if(!strcmp(name,"UTC")) utc=TRUE;
    if(!strcmp(name,"Cwc/Test")) custom=TRUE;
  } while(gtk_tree_model_iter_next(model,&iter));
  g_assert_true(singapore); g_assert_true(utc);
  if(g_getenv("CWC_TEST_ZONEINFO")) g_assert_true(custom);
  gboolean handled=FALSE; gtk_entry_set_text(entry,"Asia/Sing"); settle();
  g_autofree gchar *chosen=NULL; gtk_tree_model_get(model,&selected,0,&chosen,-1);
  g_assert_cmpstr(chosen,==,"Asia/Singapore");
  gtk_entry_completion_complete(completion);
  g_signal_emit_by_name(completion,"match-selected",model,&selected,&handled);
  g_assert_true(handled); settle();
  g_assert_cmpstr(gtk_entry_get_text(entry),==,"Asia/Singapore");
  g_assert_false(gtk_style_context_has_class(gtk_widget_get_style_context(GTK_WIDGET(entry)),"error"));
}
static void validation(GtkWidget *dialog, GtkWidget *window) {
  completion(dialog);
  const gchar *entries[]={"tooltip-format","digital-date-format","digital-time-format"};
  const gchar *valid[]={"%Y-%m-%d %H:%M","<b>%Y</b>","<span foreground=\"red\">%H:%M</span>","%% &amp; %Z"};
  const gchar *invalid[]={"%Q","%","<b>%Y","<span invalid=\"yes\">%Y</span>",""};
  for(guint i=0;i<G_N_ELEMENTS(entries);i++) {
    for(guint j=0;j<G_N_ELEMENTS(invalid);j++) entry_check(dialog,entries[i],invalid[j],FALSE);
    for(guint j=0;j<G_N_ELEMENTS(valid);j++) entry_check(dialog,entries[i],valid[j],TRUE);
    entry_check(dialog,entries[i],"%Y-%m-%d %H:%M",TRUE);
  }
  const gchar *bad_zones[]={"Cwc/Unknown","zone.tab","Broken","/etc/hostname","/dev/null","/dev/zero","/usr/share/zoneinfo","+99:99","NOT_A_VALID_ZONE"};
  for(guint i=0;i<G_N_ELEMENTS(bad_zones);i++) entry_check(dialog,"timezone-name",bad_zones[i],FALSE);
  const gchar *zones[]={"UTC","Etc/UTC","Asia/Singapore","+08:00","EST5EDT,M3.2.0/2,M11.1.0/2","/etc/localtime",":/usr/share/zoneinfo/UTC","../zoneinfo/UTC","Asia//Singapore",""};
  for(guint i=0;i<G_N_ELEMENTS(zones);i++) entry_check(dialog,"timezone-name",zones[i],TRUE);
  entry_check(dialog,"digital-date-format","<b>CWC</b> %Y-%m-%d %H:%M",TRUE);
  g_autoptr(GTimeZone) utc=g_time_zone_new_utc(),singapore=g_time_zone_new_offset(8*3600),local=g_time_zone_new_local();
  rendered_timezone(window,dialog,"UTC",utc,TRUE);
  rendered_timezone(window,dialog,"Asia/Singapore",singapore,TRUE);
  rendered_timezone(window,dialog,"+08:00",singapore,TRUE);
  rendered_timezone(window,dialog,":/usr/share/zoneinfo/UTC",utc,TRUE);
  if(g_getenv("CWC_TEST_ZONEINFO")) rendered_timezone(window,dialog,"Cwc/Test",utc,TRUE);
  rendered_timezone(window,dialog,"zone.tab",utc,FALSE);
  rendered_timezone(window,dialog,"",local,TRUE);
}
static GtkWidget *help_window(GtkWidget *parent) {
  GList *windows=gtk_window_list_toplevels();GtkWidget *found=NULL;
  for(GList *it=windows;it;it=it->next) if(!g_strcmp0(gtk_widget_get_name(it->data),"clock-help-window") && gtk_window_get_transient_for(GTK_WINDOW(it->data))==GTK_WINDOW(parent)) {g_assert_null(found);found=it->data;}
  g_list_free(windows);return found;
}
static GtkWidget *named_widget(GtkWidget *root,const gchar *name) {
  if(!g_strcmp0(gtk_widget_get_name(root),name)) return root;
  if(GTK_IS_CONTAINER(root)) {GList *children=gtk_container_get_children(GTK_CONTAINER(root));GtkWidget *found=NULL;for(GList *it=children;it && !found;it=it->next) found=named_widget(it->data,name);g_list_free(children);return found;}return NULL;
}
static void native_help(GtkWidget *plugin,gboolean localized) {
  GtkWidget *dialog=settings(plugin);gtk_button_clicked(GTK_BUTTON(buildable(dialog,"help-button")));settle();
  GtkWidget *window=help_window(dialog);g_assert_nonnull(window);
  g_assert_cmpstr(gtk_window_get_title(GTK_WINDOW(window)),==,dgettext(GETTEXT_PACKAGE,"Clock and calendar help"));
  GtkWidget *text=named_widget(window,"clock-help-text");g_assert_true(GTK_IS_TEXT_VIEW(text));g_assert_false(gtk_text_view_get_editable(GTK_TEXT_VIEW(text)));
  GtkTextBuffer *buffer=gtk_text_view_get_buffer(GTK_TEXT_VIEW(text));GtkTextIter a,b;gtk_text_buffer_get_bounds(buffer,&a,&b);g_autofree gchar *content=gtk_text_buffer_get_text(buffer,&a,&b,FALSE);
  g_assert_nonnull(strstr(content,localized ? "日历浮窗":"Calendar popup"));g_assert_nonnull(strstr(content,"Ctrl+N"));g_assert_nonnull(strstr(content,"CalDAV"));
  gtk_button_clicked(GTK_BUTTON(buildable(dialog,"help-button")));settle();g_assert_true(help_window(dialog)==window);
  gtk_dialog_response(GTK_DIALOG(window),GTK_RESPONSE_CLOSE);settle();g_assert_null(help_window(dialog));
  gtk_button_clicked(GTK_BUTTON(buildable(dialog,"help-button")));settle();g_assert_nonnull(help_window(dialog));
  g_object_ref(dialog);gtk_widget_destroy(dialog);settle();g_assert_null(help_window(dialog));g_object_unref(dialog);
  g_print("ok Native Help: translated content, singleton, close, reopen and parent destruction\n");
}
/* Expected values are fixed by xfce4-panel-4.20.7, independently of the
 * plugin's declarations. Count every property owned by each clock class. */
typedef struct {const gchar *name;gchar kind;guint value,maximum;const gchar *text;} ClockDefault;
static void clock_defaults(GObjectClass *klass,const ClockDefault *expected,guint count) {
  guint length=0,owned=0;GParamSpec **properties=g_object_class_list_properties(klass,&length);
  for(guint i=0;i<length;i++) if(properties[i]->owner_type==G_TYPE_FROM_CLASS(klass)) owned++;
  g_free(properties);g_assert_cmpuint(owned,==,count);
  for(guint i=0;i<count;i++) {
    const ClockDefault *item=&expected[i];GParamSpec *spec=g_object_class_find_property(klass,item->name);g_assert_nonnull(spec);
    const GValue *value=g_param_spec_get_default_value(spec);g_assert_true(spec->flags&G_PARAM_WRITABLE);
    g_assert_cmpint(!!(spec->flags&G_PARAM_READABLE),==,item->kind!='e');
    switch(item->kind) {
      case 'b':g_assert_true(G_IS_PARAM_SPEC_BOOLEAN(spec));g_assert_cmpint(g_value_get_boolean(value),==,item->value);break;
      case 'u':g_assert_true(G_IS_PARAM_SPEC_UINT(spec));g_assert_cmpuint(g_value_get_uint(value),==,item->value);g_assert_cmpuint(G_PARAM_SPEC_UINT(spec)->minimum,==,0);g_assert_cmpuint(G_PARAM_SPEC_UINT(spec)->maximum,==,item->maximum);break;
      case 'e':g_assert_true(G_IS_PARAM_SPEC_ENUM(spec));g_assert_cmpint(g_value_get_enum(value),==,GTK_ORIENTATION_HORIZONTAL);break;
      case 's':g_assert_true(G_IS_PARAM_SPEC_STRING(spec));g_assert_cmpstr(g_value_get_string(value),==,item->text);break;
      default:g_assert_not_reached();
    }
  }
}
#define DIRECTION_DEFAULTS {"orientation",'e',0,0,NULL},{"container-orientation",'e',0,0,NULL}
static void mode_defaults(GObject *clock,guint mode) {
  static const ClockDefault analog[]={DIRECTION_DEFAULTS,{"show-seconds",'b',FALSE,0,NULL},{"show-military",'b',FALSE,0,NULL}};
  static const ClockDefault binary[]={DIRECTION_DEFAULTS,{"show-seconds",'b',FALSE,0,NULL},{"binary-mode",'u',0,2,NULL},{"show-inactive",'b',TRUE,0,NULL},{"show-grid",'b',FALSE,0,NULL}};
  static const ClockDefault digital[]={DIRECTION_DEFAULTS,{"digital-layout",'u',0,3,NULL},{"digital-date-font",'s',0,0,"Sans Regular 8"},{"digital-date-format",'s',0,0,"%Y-%m-%d"},{"digital-time-font",'s',0,0,"Sans Regular 8"},{"digital-time-format",'s',0,0,"%R"}};
  static const ClockDefault fuzzy[]={DIRECTION_DEFAULTS,{"fuzziness",'u',0,2,NULL}};
  static const ClockDefault lcd[]={DIRECTION_DEFAULTS,{"show-seconds",'b',FALSE,0,NULL},{"show-military",'b',FALSE,0,NULL},{"show-meridiem",'b',TRUE,0,NULL},{"flash-separators",'b',FALSE,0,NULL},{"show-inactive",'b',TRUE,0,NULL}};
  const ClockDefault *groups[]={analog,binary,digital,fuzzy,lcd};const guint counts[]={G_N_ELEMENTS(analog),G_N_ELEMENTS(binary),G_N_ELEMENTS(digital),G_N_ELEMENTS(fuzzy),G_N_ELEMENTS(lcd)};
  clock_defaults(G_OBJECT_GET_CLASS(clock),groups[mode],counts[mode]);
}
#undef DIRECTION_DEFAULTS
int main(int argc, char **argv) {
  if(g_getenv("CWC_TEST_FOREIGN_DOMAIN")) {
    g_assert_nonnull(setlocale(LC_ALL,""));
    bindtextdomain(GETTEXT_PACKAGE,g_getenv("CWC_TEST_LOCALEDIR"));bind_textdomain_codeset(GETTEXT_PACKAGE,"UTF-8");
    textdomain("clock-test-untranslated-host");
    g_assert_cmpstr(dgettext(GETTEXT_PACKAGE,"Clock"),!=,"Clock");
    g_assert_cmpstr(g_dgettext(GETTEXT_PACKAGE,"Clock"),==,"Clock");
  }
  gtk_init(&argc, &argv);
  g_assert_cmpint(argc, >=, 3); module_path = argv[1]; const gchar *output = argv[2];
  g_mkdir_with_parents(output, 0755);
  g_autoptr(GError) error = NULL; g_assert_true(xfconf_init(&error)); g_assert_no_error(error);
  TestModule *module = g_object_new(test_module_get_type(), NULL); g_assert_true(g_type_module_use(G_TYPE_MODULE(module)));
  GtkWidget *window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  gtk_window_set_default_size(GTK_WINDOW(window), 400, 64);
  GtkWidget *plugin = g_object_new(plugin_type, "name", "clock-with-caldav", "unique-id", 71, "display-name", "Clock with CalDAV", NULL);
  gtk_container_add(GTK_CONTAINER(window), plugin); gtk_widget_show_all(window); settle();
  if(g_getenv("CWC_TEST_FOREIGN_DOMAIN")) g_assert_cmpstr(textdomain(NULL),==,"clock-test-untranslated-host");
  static const ClockDefault plugin_defaults[]={
    {"mode",'u',2,4,NULL},{"tooltip-format",'s',0,0,"%A %d %B %Y"},
    {"command",'s',0,0,NULL},{"show-week-numbers",'b',TRUE,0,NULL},
    {"rotate-vertically",'b',TRUE,0,NULL},{"time-config-tool",'s',0,0,"time-admin"}};
  clock_defaults(G_OBJECT_GET_CLASS(plugin),plugin_defaults,G_N_ELEMENTS(plugin_defaults));
  static const ClockDefault timezone_default[]={ {"timezone",'s',0,0,""} };
  GObjectClass *time_class=g_type_class_ref(g_type_from_name("CwcClockTime"));g_assert_nonnull(time_class);
  clock_defaults(time_class,timezone_default,G_N_ELEMENTS(timezone_default));g_type_class_unref(time_class);
  guint initial_mode=0;g_object_get(plugin,"mode",&initial_mode,NULL);g_assert_cmpuint(initial_mode,==,2);
  const gchar *locale=g_getenv("CWC_TEST_LOCALEDIR");
  if(locale) {
    g_assert_nonnull(setlocale(LC_ALL,"")); bindtextdomain(GETTEXT_PACKAGE,locale); bind_textdomain_codeset(GETTEXT_PACKAGE,"UTF-8");
    g_assert_cmpstr(dgettext(GETTEXT_PACKAGE,"Enter a valid date and time format with valid Pango markup."),==,"请输入有效的日期时间格式，并使用正确的 Pango 标记。");
  }
  const gchar *types[] = {"CwcClockAnalog", "CwcClockBinary", "CwcClockDigital", "CwcClockFuzzy", "CwcClockLcd"};
  for (guint mode = 0; mode < 5; mode++) {
    g_object_set(plugin, "mode", mode, NULL); settle();
    GtkWidget *button = gtk_bin_get_child(GTK_BIN(plugin)), *clock = gtk_bin_get_child(GTK_BIN(button));
    g_assert_cmpstr(G_OBJECT_TYPE_NAME(clock), ==, types[mode]);
    mode_defaults(G_OBJECT(clock),mode);
    if (mode == 2) {
      g_object_set(clock, "digital-date-format", "%Y-%m-%d %H:%M", NULL);
      g_autofree gchar *format = NULL; g_object_get(clock, "digital-date-format", &format, NULL);
      g_assert_cmpstr(format, ==, "%Y-%m-%d %H:%M");
    }
    g_autofree gchar *name = g_strdup_printf("clock-%u.png", mode); screenshot(window, output, name);
  }
  g_object_set(plugin,"mode",2,NULL); settle();
  g_signal_emit_by_name(plugin, "configure-plugin"); pump();
  GList *windows = gtk_window_list_toplevels();
  for (GList *it = windows; it; it = it->next) g_object_ref(it->data);
  gboolean found = FALSE;
  for (GList *it = windows; it; it = it->next) if (it->data != window && gtk_widget_get_visible(it->data) && GTK_IS_DIALOG(it->data)) {
    g_assert_cmpstr(gtk_window_get_title(GTK_WINDOW(it->data)),==,dgettext(GETTEXT_PACKAGE,"Clock"));
    GtkWidget *button=gtk_bin_get_child(GTK_BIN(plugin)),*clock=gtk_bin_get_child(GTK_BIN(button)); layouts(clock);
    presets(it->data,plugin,clock);
    validation(it->data,window);
    screenshot(it->data, output, locale ? "clock-preferences-zh.png" : "clock-preferences.png");
    entry_check(it->data,"timezone-name","zone.tab",FALSE);
    entry_check(it->data,"digital-date-format","<b>%Y",FALSE);
    screenshot(it->data, output, locale ? "clock-validation-zh.png" : "clock-validation.png");
    entry_check(it->data,"timezone-name","",TRUE);
    entry_check(it->data,"digital-date-format","%Y-%m-%d %H:%M",TRUE); gtk_widget_destroy(it->data); found = TRUE;
  }
  g_list_free_full(windows, g_object_unref); g_assert_true(found);
  reopened_preset(plugin);
  mode_options(plugin,window,output,locale!=NULL);
  digital_options(plugin,window,output,locale!=NULL);
  native_help(plugin,locale!=NULL);
  g_print("ok Clock 34 property definitions and defaults match xfce4-panel-4.20.7\n");
  g_print("ok Clock modes, preset selection and reopening, format/markup and timezone validation, correction and dialog lifecycle\n");
  gtk_widget_destroy(window); pump(); xfconf_shutdown();
  return 0;
}
