/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/date-calendar.h"
#include "calendar/preferences.h"
#include "app/repeat-editor.h"
#include <glib/gi18n-lib.h>
#include <stdio.h>
struct _CwcRepeatEditor {
  GtkDialog parent;
  ICalComponent *base;
  ICalTimezone *zone;
  GtkWidget *frequency, *interval, *days_box, *days[7], *week_start, *monthly, *end, *count, *until, *error, *date_button, *calendar, *popover, *start_label;
};
G_DEFINE_TYPE(CwcRepeatEditor, cwc_repeat_editor, GTK_TYPE_DIALOG)
static GtkWidget *attach(GtkGrid *grid, gint row, const gchar *label, GtkWidget *widget, const gchar *name) {
  GtkWidget *caption = gtk_label_new(label); gtk_label_set_xalign(GTK_LABEL(caption), 0); gtk_label_set_mnemonic_widget(GTK_LABEL(caption), widget);
  gtk_widget_set_name(widget, name); gtk_widget_set_hexpand(widget, TRUE); gtk_grid_attach(grid, caption, 0, row, 1, 1); gtk_grid_attach(grid, widget, 1, row, 1, 1); return widget;
}
static void changed(GtkWidget *widget G_GNUC_UNUSED, CwcRepeatEditor *self) {
  gint frequency = gtk_combo_box_get_active(GTK_COMBO_BOX(self->frequency)), end = gtk_combo_box_get_active(GTK_COMBO_BOX(self->end));
  gboolean preset = frequency > CWC_REPEAT_NONE && frequency < CWC_REPEAT_CUSTOM;
  gtk_widget_set_sensitive(self->interval, preset); gtk_widget_set_sensitive(self->days_box, frequency == CWC_REPEAT_WEEKLY);
  gtk_widget_set_sensitive(self->week_start, frequency == CWC_REPEAT_WEEKLY); gtk_widget_set_sensitive(self->monthly, frequency == CWC_REPEAT_MONTHLY);
  gtk_widget_set_sensitive(self->end, preset); gtk_widget_set_sensitive(self->count, preset && end == CWC_REPEAT_COUNT);
  gtk_widget_set_sensitive(self->until, preset && end == CWC_REPEAT_UNTIL); gtk_widget_set_sensitive(self->date_button, preset && end == CWC_REPEAT_UNTIL);
}
static void response(GtkDialog *dialog, gint id) {
  CwcRepeatEditor *self = CWC_REPEAT_EDITOR(dialog);
  if (id != GTK_RESPONSE_ACCEPT) { gtk_widget_destroy(GTK_WIDGET(dialog)); return; }
  CwcRepeat spec = {.frequency=gtk_combo_box_get_active(GTK_COMBO_BOX(self->frequency)), .interval=gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(self->interval)),
    .week_start=gtk_combo_box_get_active(GTK_COMBO_BOX(self->week_start)), .monthly=gtk_combo_box_get_active(GTK_COMBO_BOX(self->monthly)),
    .end=gtk_combo_box_get_active(GTK_COMBO_BOX(self->end)), .count=gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(self->count))};
  for (guint i = 0; i < 7; i++) if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(self->days[i]))) spec.weekdays |= 1u << i;
  const gchar *date = gtk_entry_get_text(GTK_ENTRY(self->until));
  if (strlen(date) > 10 && spec.end == CWC_REPEAT_UNTIL && spec.frequency > CWC_REPEAT_NONE && spec.frequency < CWC_REPEAT_CUSTOM) {
    gtk_label_set_text(GTK_LABEL(self->error), _("Use YYYY-MM-DD for the inclusive end date")); return;
  }
  g_strlcpy(spec.until, date, sizeof(spec.until)); g_autoptr(GError) error = NULL;
  g_autoptr(ICalComponent) proposal = cwc_repeat_apply(self->base, self->zone, &spec, &error);
  if (!proposal) { gtk_label_set_text(GTK_LABEL(self->error), error ? error->message : _("Check the recurrence settings")); return; }
  gboolean accepted = FALSE; g_signal_emit_by_name(self, "applied", proposal, &accepted);
  if (accepted) gtk_widget_destroy(GTK_WIDGET(dialog));
  else gtk_label_set_text(GTK_LABEL(self->error), _("The event draft changed; reopen the recurrence editor"));
}
static void use_date(GtkButton *button G_GNUC_UNUSED, CwcRepeatEditor *self) {
  guint y, m, d; cwc_date_calendar_get_date(CWC_DATE_CALENDAR(self->calendar), &y, &m, &d);
  g_autofree gchar *date = g_strdup_printf("%04u-%02u-%02u", y, m+1, d); gtk_entry_set_text(GTK_ENTRY(self->until), date); gtk_popover_popdown(GTK_POPOVER(self->popover));
}
static void show_date(GtkWidget *popover G_GNUC_UNUSED, CwcRepeatEditor *self) {
  gint y, m, d; const gchar *text = gtk_entry_get_text(GTK_ENTRY(self->until));
  if (sscanf(text, "%d-%d-%d", &y, &m, &d) != 3 || y < 1 || y > 9999 || !g_date_valid_dmy(d, m, y)) {
    g_autoptr(ICalTime) start = i_cal_component_get_dtstart(self->base); y = i_cal_time_get_year(start); m = i_cal_time_get_month(start); d = i_cal_time_get_day(start);
  }
  cwc_date_calendar_select_month(CWC_DATE_CALENDAR(self->calendar), m-1, y); cwc_date_calendar_select_day(CWC_DATE_CALENDAR(self->calendar), d);
}
static void finalize(GObject *object) {
  CwcRepeatEditor *self = CWC_REPEAT_EDITOR(object); g_clear_object(&self->base); g_clear_object(&self->zone); G_OBJECT_CLASS(cwc_repeat_editor_parent_class)->finalize(object);
}
static void cwc_repeat_editor_class_init(CwcRepeatEditorClass *klass) {
  G_OBJECT_CLASS(klass)->finalize = finalize; GTK_DIALOG_CLASS(klass)->response = response;
  g_signal_new("applied", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, g_signal_accumulator_true_handled, NULL, NULL, G_TYPE_BOOLEAN, 1, I_CAL_TYPE_COMPONENT);
}
static void cwc_repeat_editor_init(CwcRepeatEditor *self) {
  gtk_widget_set_name(GTK_WIDGET(self), "repeat-dialog"); gtk_window_set_title(GTK_WINDOW(self), _("Recurrence")); gtk_window_set_default_size(GTK_WINDOW(self), 530, 460);
  gtk_dialog_add_buttons(GTK_DIALOG(self), _("Cancel"), GTK_RESPONSE_CANCEL, _("Apply"), GTK_RESPONSE_ACCEPT, NULL);
  GtkWidget *grid = gtk_grid_new(); gtk_container_set_border_width(GTK_CONTAINER(grid), 12); gtk_grid_set_row_spacing(GTK_GRID(grid), 8); gtk_grid_set_column_spacing(GTK_GRID(grid), 10);
  self->frequency = attach(GTK_GRID(grid), 0, _("Frequency"), gtk_combo_box_text_new(), "repeat-frequency");
  const gchar *frequencies[] = {_("No recurrence rule"), _("Daily"), _("Weekly"), _("Monthly"), _("Yearly"), _("Custom rule")};
  for (guint i = 0; i < G_N_ELEMENTS(frequencies); i++) gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(self->frequency), frequencies[i]);
  self->interval = attach(GTK_GRID(grid), 1, _("Every (periods)"), gtk_spin_button_new_with_range(1, G_MAXSHORT, 1), "repeat-interval");
  self->days_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
  for (guint i = 0; i < 7; i++) {
    g_autoptr(GDateTime) date = g_date_time_new_utc(2026, 11, 16+i, 0, 0, 0); g_autofree gchar *label = g_date_time_format(date, "%a"), *name = g_strdup_printf("repeat-day-%u", i);
    self->days[i] = gtk_check_button_new_with_label(label); gtk_widget_set_name(self->days[i], name); gtk_box_pack_start(GTK_BOX(self->days_box), self->days[i], FALSE, FALSE, 0);
  }
  attach(GTK_GRID(grid), 2, _("Days of week"), self->days_box, "repeat-days"); self->week_start = attach(GTK_GRID(grid), 3, _("Week starts on"), gtk_combo_box_text_new(), "repeat-week-start");
  for (guint i = 0; i < 7; i++) { g_autoptr(GDateTime) date = g_date_time_new_utc(2026, 11, 16+i, 0, 0, 0); g_autofree gchar *label = g_date_time_format(date, "%A"); gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(self->week_start), label); }
  self->monthly = attach(GTK_GRID(grid), 4, _("Monthly pattern"), gtk_combo_box_text_new(), "repeat-monthly");
  const gchar *patterns[] = {_("Same day of month"), _("Same weekday occurrence"), _("Last weekday occurrence"), _("Last day of month")};
  for (guint i = 0; i < G_N_ELEMENTS(patterns); i++) gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(self->monthly), patterns[i]);
  self->end = attach(GTK_GRID(grid), 5, _("Ends"), gtk_combo_box_text_new(), "repeat-end");
  const gchar *ends[] = {_("Never"), _("After occurrences"), _("Through date")}; for (guint i = 0; i < G_N_ELEMENTS(ends); i++) gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(self->end), ends[i]);
  self->count = attach(GTK_GRID(grid), 6, _("Total occurrences"), gtk_spin_button_new_with_range(1, G_MAXINT, 1), "repeat-count");
  GtkWidget *date_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6); self->until = gtk_entry_new(); gtk_widget_set_name(self->until, "repeat-until"); gtk_entry_set_placeholder_text(GTK_ENTRY(self->until), "YYYY-MM-DD"); gtk_box_pack_start(GTK_BOX(date_box), self->until, TRUE, TRUE, 0);
  self->date_button = gtk_menu_button_new(); gtk_button_set_label(GTK_BUTTON(self->date_button), _("Choose date")); gtk_widget_set_name(self->date_button, "repeat-date-button"); gtk_box_pack_start(GTK_BOX(date_box), self->date_button, FALSE, FALSE, 0); attach(GTK_GRID(grid), 7, _("Inclusive end date"), date_box, "repeat-date-box");
  self->popover = gtk_popover_new(self->date_button); GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6); self->calendar = cwc_date_calendar_new(); gtk_widget_set_name(self->calendar, "repeat-calendar"); gtk_box_pack_start(GTK_BOX(box), self->calendar, FALSE, FALSE, 0);
  GtkWidget *use = gtk_button_new_with_label(_("Use date")); gtk_widget_set_name(use, "repeat-use-date"); g_signal_connect(use, "clicked", G_CALLBACK(use_date), self); gtk_box_pack_start(GTK_BOX(box), use, FALSE, FALSE, 0); gtk_container_add(GTK_CONTAINER(self->popover), box); gtk_widget_show_all(box);
  gtk_menu_button_set_popover(GTK_MENU_BUTTON(self->date_button), self->popover); g_signal_connect(self->popover, "show", G_CALLBACK(show_date), self);
  GtkWidget *note = gtk_label_new(_("Patterns follow the event start date. Additional dates, excluded dates and exception events are retained. Custom rules can be edited in the RRULE field or iCalendar page.")); gtk_label_set_line_wrap(GTK_LABEL(note), TRUE); gtk_label_set_max_width_chars(GTK_LABEL(note), 60); gtk_grid_attach(GTK_GRID(grid), note, 0, 8, 2, 1);
  gtk_grid_insert_row(GTK_GRID(grid), 0); self->start_label = gtk_label_new(NULL); gtk_label_set_xalign(GTK_LABEL(self->start_label), 0); gtk_label_set_line_wrap(GTK_LABEL(self->start_label), TRUE); gtk_label_set_selectable(GTK_LABEL(self->start_label), TRUE); gtk_grid_attach(GTK_GRID(grid), self->start_label, 0, 0, 2, 1);
  self->error = gtk_label_new(NULL); gtk_widget_set_name(self->error, "repeat-error"); gtk_label_set_line_wrap(GTK_LABEL(self->error), TRUE); gtk_label_set_max_width_chars(GTK_LABEL(self->error), 60); gtk_widget_set_margin_start(self->error, 12); gtk_widget_set_margin_end(self->error, 12);
  GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL); gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC); gtk_container_add(GTK_CONTAINER(scroll), grid); gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(self))), scroll, TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(self))), self->error, FALSE, FALSE, 4);
  g_signal_connect(self->frequency, "changed", G_CALLBACK(changed), self); g_signal_connect(self->end, "changed", G_CALLBACK(changed), self);
}
GtkWidget *cwc_repeat_editor_new(GtkWindow *parent, ICalComponent *component, ICalTimezone *zone) {
  CwcRepeatEditor *self = g_object_new(CWC_TYPE_REPEAT_EDITOR, "transient-for", parent, "destroy-with-parent", TRUE, "modal", TRUE, NULL);
  self->base = cwc_component_clone(component); self->zone = cwc_timezone_copy(zone); CwcRepeat spec;
  g_autofree gchar *start = cwc_component_time_text(component, FALSE), *name = cwc_component_timezone(component), *caption = g_strdup_printf(_("Start: %s (%s)"), start, name); gtk_label_set_text(GTK_LABEL(self->start_label), caption);
  gboolean simple = cwc_repeat_read(component, zone, &spec); if (!simple) { cwc_repeat_default(component, &spec); spec.frequency = CWC_REPEAT_CUSTOM; }
  if(spec.frequency==CWC_REPEAT_NONE)spec.week_start=(cwc_preferences_current_week_start()+6)%7;
  gtk_combo_box_set_active(GTK_COMBO_BOX(self->frequency), spec.frequency); gtk_spin_button_set_value(GTK_SPIN_BUTTON(self->interval), spec.interval);
  gtk_combo_box_set_active(GTK_COMBO_BOX(self->week_start), spec.week_start); gtk_combo_box_set_active(GTK_COMBO_BOX(self->monthly), spec.monthly);
  for (guint i = 0; i < 7; i++) gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(self->days[i]), (spec.weekdays & (1u << i)) != 0);
  gtk_combo_box_set_active(GTK_COMBO_BOX(self->end), spec.end); gtk_spin_button_set_value(GTK_SPIN_BUTTON(self->count), spec.count); gtk_entry_set_text(GTK_ENTRY(self->until), spec.until);
  changed(NULL, self); gtk_widget_show_all(GTK_WIDGET(self)); return GTK_WIDGET(self);
}
ICalComponent *cwc_repeat_editor_base(CwcRepeatEditor *self) { return self->base; }
