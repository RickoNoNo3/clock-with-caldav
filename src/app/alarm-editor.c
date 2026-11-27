/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/alarm-editor.h"
#include <glib/gi18n-lib.h>
struct _CwcAlarmEditor { GtkBox parent; GtkWidget *list; guint generation; gboolean destroyed; };
G_DEFINE_TYPE(CwcAlarmEditor, cwc_alarm_editor, GTK_TYPE_BOX)
typedef struct {
  GWeakRef owner; guint generation; GtkWidget *row, *dialog, *anchor, *direction, *offset, *unit, *absolute, *repeat, *interval, *description, *error;
  ICalComponent *base;
} Form;
static void form_free(gpointer data) { Form *form = data; g_weak_ref_clear(&form->owner); g_clear_object(&form->base); g_free(form); }
static void append(CwcAlarmEditor *, ICalComponent *);
static GtkWidget *attach(GtkGrid *grid, gint row, const gchar *text, GtkWidget *widget, const gchar *name) {
  GtkWidget *label = gtk_label_new(text); gtk_label_set_xalign(GTK_LABEL(label), 0); gtk_label_set_mnemonic_widget(GTK_LABEL(label), widget);
  atk_object_set_name(gtk_widget_get_accessible(widget), text); gtk_widget_set_name(widget, name); gtk_widget_set_hexpand(widget, TRUE); gtk_grid_attach(grid, label, 0, row, 1, 1); gtk_grid_attach(grid, widget, 1, row, 1, 1); return widget;
}
static void form_changed(GtkWidget *widget G_GNUC_UNUSED, Form *form) {
  gboolean relative = gtk_combo_box_get_active(GTK_COMBO_BOX(form->anchor)) != CWC_ALARM_ABSOLUTE;
  gtk_widget_set_sensitive(form->direction, relative); gtk_widget_set_sensitive(form->offset, relative); gtk_widget_set_sensitive(form->unit, relative);
  gtk_widget_set_sensitive(form->absolute, !relative); gtk_widget_set_sensitive(form->interval, gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(form->repeat)) > 0);
}
static void form_response(GtkDialog *dialog, gint response, Form *form) {
  if (response != GTK_RESPONSE_ACCEPT) { gtk_widget_destroy(GTK_WIDGET(dialog)); return; }
  g_autoptr(CwcAlarmEditor) owner = g_weak_ref_get(&form->owner);
  if (!owner || owner->destroyed) { gtk_widget_destroy(GTK_WIDGET(dialog)); return; }
  if (owner->generation != form->generation) { gtk_label_set_text(GTK_LABEL(form->error), _("Reminders changed; reopen this editor")); return; }
  const gint units[] = {1, 60, 3600, 86400}; gint index = gtk_combo_box_get_active(GTK_COMBO_BOX(form->unit));
  gint64 offset = gtk_spin_button_get_value(GTK_SPIN_BUTTON(form->offset)) * units[MAX(0, index)];
  if (gtk_combo_box_get_active(GTK_COMBO_BOX(form->direction)) == 0) offset = -offset;
  if (offset < G_MININT || offset > G_MAXINT) { gtk_label_set_text(GTK_LABEL(form->error), _("The reminder offset is too large")); return; }
  GtkTextIter a, b; GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(form->description)); gtk_text_buffer_get_bounds(buffer, &a, &b);
  g_autofree gchar *description = gtk_text_buffer_get_text(buffer, &a, &b, FALSE);
  CwcAlarm alarm = {.anchor=gtk_combo_box_get_active(GTK_COMBO_BOX(form->anchor)), .offset=offset, .absolute=(gchar *)gtk_entry_get_text(GTK_ENTRY(form->absolute)),
    .repeat=gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(form->repeat)), .interval=gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(form->interval)), .description=description};
  g_autoptr(GError) error = NULL; g_autoptr(ICalComponent) component = cwc_alarm_write(form->base, &alarm, &error);
  if (!component) { gtk_label_set_text(GTK_LABEL(form->error), error->message); return; }
  /* Append before removing the old row to preserve order through list insertion. */
  gint position = form->row ? gtk_list_box_row_get_index(GTK_LIST_BOX_ROW(form->row)) : -1;
  append(owner, component); GtkListBoxRow *added = NULL;
  if (position >= 0) {
    GList *children = gtk_container_get_children(GTK_CONTAINER(owner->list)); added = g_list_last(children)->data; g_list_free(children);
    g_object_ref(added); gtk_container_remove(GTK_CONTAINER(owner->list), GTK_WIDGET(added)); gtk_widget_destroy(form->row);
    gtk_list_box_insert(GTK_LIST_BOX(owner->list), GTK_WIDGET(added), position); g_object_unref(added); gtk_widget_show_all(owner->list);
  }
  owner->generation++; gtk_widget_destroy(GTK_WIDGET(dialog));
}
static void open_form(CwcAlarmEditor *owner, GtkWidget *row) {
  ICalComponent *base = row ? g_object_get_data(G_OBJECT(row), "alarm") : NULL;
  g_autoptr(CwcAlarm) spec = base ? cwc_alarm_read(base, NULL) : NULL;
  if (base && !spec) { g_signal_emit_by_name(owner, "advanced"); return; }
  Form *form = g_new0(Form, 1); g_weak_ref_init(&form->owner, owner); form->generation = owner->generation; form->row = row; form->base = base ? cwc_component_clone(base) : NULL;
  GtkWidget *parent = gtk_widget_get_toplevel(GTK_WIDGET(owner));
  form->dialog = gtk_dialog_new_with_buttons(base ? _("Edit reminder") : _("Add reminder"), GTK_IS_WINDOW(parent) ? GTK_WINDOW(parent) : NULL,
    GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, _("Cancel"), GTK_RESPONSE_CANCEL, _("Apply"), GTK_RESPONSE_ACCEPT, NULL);
  gtk_widget_set_name(form->dialog, "alarm-dialog"); gtk_window_set_default_size(GTK_WINDOW(form->dialog), 500, 430); g_object_set_data_full(G_OBJECT(form->dialog), "form", form, form_free);
  GtkWidget *grid = gtk_grid_new(); gtk_container_set_border_width(GTK_CONTAINER(grid), 12); gtk_grid_set_column_spacing(GTK_GRID(grid), 10); gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
  form->anchor = attach(GTK_GRID(grid), 0, _("Trigger"), gtk_combo_box_text_new(), "alarm-anchor");
  const gchar *anchors[] = {_("Event start"), _("Event end"), _("Absolute UTC time")}; for (guint i = 0; i < G_N_ELEMENTS(anchors); i++) gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(form->anchor), anchors[i]);
  gtk_combo_box_set_active(GTK_COMBO_BOX(form->anchor), spec ? spec->anchor : CWC_ALARM_START);
  form->direction = attach(GTK_GRID(grid), 1, _("Direction"), gtk_combo_box_text_new(), "alarm-direction");
  gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(form->direction), _("Before")); gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(form->direction), _("At or after")); gtk_combo_box_set_active(GTK_COMBO_BOX(form->direction), !spec || spec->offset < 0 ? 0 : 1);
  form->offset = attach(GTK_GRID(grid), 2, _("Offset"), gtk_spin_button_new_with_range(0, (gdouble)G_MAXINT + 1, 1), "alarm-offset");
  form->unit = attach(GTK_GRID(grid), 3, _("Unit"), gtk_combo_box_text_new(), "alarm-unit");
  const gchar *units[] = {_("Seconds"), _("Minutes"), _("Hours"), _("Days")}; for (guint i = 0; i < G_N_ELEMENTS(units); i++) gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(form->unit), units[i]);
  gint64 offset = spec ? ABS((gint64)spec->offset) : 900; gint unit = offset && offset % 86400 == 0 ? 3 : offset && offset % 3600 == 0 ? 2 : offset % 60 == 0 ? 1 : 0;
  const gint scales[] = {1, 60, 3600, 86400}; gtk_combo_box_set_active(GTK_COMBO_BOX(form->unit), unit); gtk_spin_button_set_value(GTK_SPIN_BUTTON(form->offset), offset / scales[unit]);
  form->absolute = attach(GTK_GRID(grid), 4, _("UTC time"), gtk_entry_new(), "alarm-absolute"); gtk_entry_set_placeholder_text(GTK_ENTRY(form->absolute), "YYYY-MM-DD HH:MM:SS"); gtk_entry_set_text(GTK_ENTRY(form->absolute), spec && spec->absolute ? spec->absolute : "");
  form->repeat = attach(GTK_GRID(grid), 5, _("Additional occurrences"), gtk_spin_button_new_with_range(0, G_MAXINT, 1), "alarm-repeat"); gtk_spin_button_set_value(GTK_SPIN_BUTTON(form->repeat), spec ? spec->repeat : 0);
  form->interval = attach(GTK_GRID(grid), 6, _("Repeat interval (seconds)"), gtk_spin_button_new_with_range(1, G_MAXINT, 1), "alarm-interval"); gtk_spin_button_set_value(GTK_SPIN_BUTTON(form->interval), spec && spec->interval > 0 ? spec->interval : 300);
  form->description = gtk_text_view_new(); atk_object_set_name(gtk_widget_get_accessible(form->description), _("Description")); gtk_widget_set_name(form->description, "alarm-description"); gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(form->description), GTK_WRAP_WORD_CHAR);
  gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(form->description)), spec ? spec->description : _("Calendar reminder"), -1);
  GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL); atk_object_set_name(gtk_widget_get_accessible(scroll), _("Description")); gtk_widget_set_size_request(scroll, -1, 75); gtk_container_add(GTK_CONTAINER(scroll), form->description); attach(GTK_GRID(grid), 7, _("Description"), scroll, "alarm-description-scroll");
  form->error = gtk_label_new(NULL); gtk_widget_set_name(form->error, "alarm-error"); gtk_label_set_line_wrap(GTK_LABEL(form->error), TRUE); gtk_grid_attach(GTK_GRID(grid), form->error, 0, 8, 2, 1);
  gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(form->dialog))), grid, TRUE, TRUE, 0);
  g_signal_connect(form->anchor, "changed", G_CALLBACK(form_changed), form); g_signal_connect(form->repeat, "value-changed", G_CALLBACK(form_changed), form); form_changed(NULL, form);
  g_signal_connect(form->dialog, "response", G_CALLBACK(form_response), form); gtk_widget_show_all(form->dialog);
}
static void add_clicked(GtkButton *button G_GNUC_UNUSED, CwcAlarmEditor *self) { open_form(self, NULL); }
static void edit_clicked(GtkButton *button, CwcAlarmEditor *self) { open_form(self, g_object_get_data(G_OBJECT(button), "row")); }
static void delete_clicked(GtkButton *button, CwcAlarmEditor *self) { gtk_widget_destroy(g_object_get_data(G_OBJECT(button), "row")); self->generation++; }
static gchar *duration_text(gint64 value) {
  guint number = value; const gchar *format;
  if (number && number % 86400 == 0) { number /= 86400; format = g_dngettext(GETTEXT_PACKAGE, "%u day", "%u days", number); }
  else if (number && number % 3600 == 0) { number /= 3600; format = g_dngettext(GETTEXT_PACKAGE, "%u hour", "%u hours", number); }
  else if (number && number % 60 == 0) { number /= 60; format = g_dngettext(GETTEXT_PACKAGE, "%u minute", "%u minutes", number); }
  else format = g_dngettext(GETTEXT_PACKAGE, "%u second", "%u seconds", number);
  return g_strdup_printf(format, number);
}
static gchar *alarm_text(ICalComponent *alarm, CwcAlarm *spec) {
  if (!spec) {
    g_autoptr(ICalProperty) action = i_cal_component_get_first_property(alarm, I_CAL_ACTION_PROPERTY);
    ICalPropertyAction kind = action ? i_cal_property_get_action(action) : I_CAL_ACTION_NONE;
    return g_strdup(kind == I_CAL_ACTION_AUDIO ? _("Audio reminder") : kind == I_CAL_ACTION_EMAIL ? _("Email reminder") : _("Other reminder"));
  }
  gchar *trigger;
  if (spec->anchor == CWC_ALARM_ABSOLUTE) trigger = g_strdup_printf(_("At %s UTC"), spec->absolute);
  else if (!spec->offset) trigger = g_strdup(spec->anchor == CWC_ALARM_END ? _("At event end") : _("At event start"));
  else {
    g_autofree gchar *duration = duration_text(ABS((gint64)spec->offset));
    const gchar *format = spec->anchor == CWC_ALARM_END ? (spec->offset < 0 ? _("%s before event end") : _("%s after event end")) :
      (spec->offset < 0 ? _("%s before event start") : _("%s after event start"));
    trigger = g_strdup_printf(format, duration);
  }
  if (spec->repeat) {
    g_autofree gchar *count = g_strdup_printf(g_dngettext(GETTEXT_PACKAGE, "%u additional occurrence", "%u additional occurrences", spec->repeat), spec->repeat), *interval = duration_text(spec->interval);
    gchar *full = g_strdup_printf(_("%s; %s, every %s"), trigger, count, interval); g_free(trigger); trigger = full;
  }
  return trigger;
}
static void append(CwcAlarmEditor *self, ICalComponent *alarm) {
  GtkWidget *row = gtk_list_box_row_new(), *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  g_object_set_data_full(G_OBJECT(row), "alarm", cwc_component_clone(alarm), g_object_unref);
  g_autoptr(CwcAlarm) spec = cwc_alarm_read(alarm, NULL); g_autofree gchar *text = alarm_text(alarm, spec);
  GtkWidget *label = gtk_label_new(text); gtk_label_set_xalign(GTK_LABEL(label), 0); gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END); gtk_widget_set_tooltip_text(label, text);
  gtk_box_pack_start(GTK_BOX(box), label, TRUE, TRUE, 0);
  GtkWidget *edit = gtk_button_new_with_label(spec ? _("Edit") : _("iCalendar")), *remove = gtk_button_new_with_label(_("Remove"));
  gtk_widget_set_name(edit, "alarm-edit"); gtk_widget_set_name(remove, "alarm-remove");
  g_object_set_data(G_OBJECT(edit), "row", row); g_object_set_data(G_OBJECT(remove), "row", row);
  g_signal_connect(edit, "clicked", G_CALLBACK(edit_clicked), self); g_signal_connect(remove, "clicked", G_CALLBACK(delete_clicked), self);
  gtk_box_pack_end(GTK_BOX(box), remove, FALSE, FALSE, 0); gtk_box_pack_end(GTK_BOX(box), edit, FALSE, FALSE, 0);
  gtk_container_add(GTK_CONTAINER(row), box); gtk_list_box_insert(GTK_LIST_BOX(self->list), row, -1); gtk_widget_show_all(row);
}
static void destroyed(GtkWidget *widget) { CWC_ALARM_EDITOR(widget)->destroyed = TRUE; GTK_WIDGET_CLASS(cwc_alarm_editor_parent_class)->destroy(widget); }
static void cwc_alarm_editor_class_init(CwcAlarmEditorClass *klass) {
  GTK_WIDGET_CLASS(klass)->destroy = destroyed; g_signal_new("advanced", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}
static void cwc_alarm_editor_init(CwcAlarmEditor *self) {
  gtk_orientable_set_orientation(GTK_ORIENTABLE(self), GTK_ORIENTATION_VERTICAL); gtk_box_set_spacing(GTK_BOX(self), 6);
  self->list = gtk_list_box_new(); gtk_widget_set_name(self->list, "alarm-list"); gtk_list_box_set_selection_mode(GTK_LIST_BOX(self->list), GTK_SELECTION_NONE); gtk_box_pack_start(GTK_BOX(self), self->list, FALSE, FALSE, 0);
  GtkWidget *add = gtk_button_new_with_label(_("Add reminder")); gtk_widget_set_name(add, "alarm-add"); g_signal_connect(add, "clicked", G_CALLBACK(add_clicked), self); gtk_box_pack_start(GTK_BOX(self), add, FALSE, FALSE, 0);
}
GtkWidget *cwc_alarm_editor_new(void) { return g_object_new(CWC_TYPE_ALARM_EDITOR, NULL); }
guint cwc_alarm_editor_generation(CwcAlarmEditor *self) { return self->generation; }
static void clear(GtkWidget *widget, gpointer data G_GNUC_UNUSED) { gtk_widget_destroy(widget); }
void cwc_alarm_editor_set_component(CwcAlarmEditor *self, ICalComponent *component) {
  self->generation++; gtk_container_foreach(GTK_CONTAINER(self->list), clear, NULL);
  ICalComponent *alarm = i_cal_component_get_first_component(component, I_CAL_VALARM_COMPONENT);
  while (alarm) { append(self, alarm); g_object_unref(alarm); alarm = i_cal_component_get_next_component(component, I_CAL_VALARM_COMPONENT); }
}
void cwc_alarm_editor_apply(CwcAlarmEditor *self, ICalComponent *component) {
  ICalComponent *alarm;
  while ((alarm = i_cal_component_get_first_component(component, I_CAL_VALARM_COMPONENT))) { i_cal_component_remove_component(component, alarm); g_object_unref(alarm); }
  GList *rows = gtk_container_get_children(GTK_CONTAINER(self->list));
  for (GList *it = rows; it; it = it->next) { g_autoptr(ICalComponent) copy = cwc_component_clone(g_object_get_data(G_OBJECT(it->data), "alarm")); i_cal_component_add_component(component, copy); }
  g_list_free(rows);
}
