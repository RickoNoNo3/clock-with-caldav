/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/details-editor.h"
#include <glib/gi18n-lib.h>
struct _CwcDetailsEditor { GtkBox parent; GtkWidget *choices[4], *categories, *category_scroll; GPtrArray *rows; guint serial; };
typedef struct { CwcDetailsEditor *owner; GtkWidget *row, *text; ICalProperty *property; } Category;
G_DEFINE_TYPE(CwcDetailsEditor, cwc_details_editor, GTK_TYPE_BOX)
static const ICalPropertyKind kinds[] = {I_CAL_STATUS_PROPERTY, I_CAL_CLASS_PROPERTY, I_CAL_TRANSP_PROPERTY, I_CAL_PRIORITY_PROPERTY};
static const gchar *ids[][12] = {{"", "TENTATIVE", "CONFIRMED", "CANCELLED", NULL}, {"", "PUBLIC", "PRIVATE", "CONFIDENTIAL", NULL}, {"", "OPAQUE", "TRANSPARENT", NULL}, {"", "0", "1", "2", "3", "4", "5", "6", "7", "8", "9", NULL}};
static const gchar *labels[][12] = {{N_("Not specified"), N_("Tentative"), N_("Confirmed"), N_("Cancelled"), NULL}, {N_("Not specified"), N_("Public"), N_("Private"), N_("Confidential"), NULL}, {N_("Not specified"), N_("Busy"), N_("Free"), NULL}, {N_("Not specified"), N_("0 — Undefined"), N_("1 — Highest"), "2", "3", "4", N_("5 — Normal"), "6", "7", "8", N_("9 — Lowest"), NULL}};
static void category_free(gpointer data) { Category *row = data; g_clear_object(&row->property); g_free(row); }
static void size_categories(CwcDetailsEditor *self) {
  gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(self->category_scroll), MIN(160, MAX(54, MIN(self->rows->len, 3)*54)));
}
static void remove_category(GtkButton *button G_GNUC_UNUSED, Category *row) {
  CwcDetailsEditor *self = row->owner; gtk_widget_destroy(row->row); g_ptr_array_remove(self->rows, row); size_categories(self);
}
static gchar *category_input(const gchar *value) {
  if (!value) return NULL;
  GString *text = g_string_new(NULL);
  for (const gchar *p = value; *p; p++) { if (*p == ',' || *p == '\\') g_string_append_c(text, '\\'); g_string_append_c(text, *p); }
  return g_string_free(text, FALSE);
}
static GPtrArray *category_values(const gchar *text) {
  GPtrArray *values = g_ptr_array_new_with_free_func(g_free); GString *value = g_string_new(NULL);
  for (const gchar *p = text; *p; p++) {
    if (*p == '\\' && (p[1] == '\\' || p[1] == ',')) g_string_append_c(value, *++p);
    else if (*p == ',') { if (value->len) g_ptr_array_add(values, g_string_free(value, FALSE)); else g_string_free(value, TRUE); value = g_string_new(NULL); }
    else g_string_append_c(value, *p);
  }
  if (value->len) g_ptr_array_add(values, g_string_free(value, FALSE)); else g_string_free(value, TRUE);
  return values;
}
static void add_category(CwcDetailsEditor *self, ICalProperty *property) {
  Category *row = g_new0(Category, 1); row->owner = self; row->property = property ? cwc_property_clone(property) : NULL;
  row->row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6); row->text = gtk_text_view_new();
  g_autofree gchar *name = g_strdup_printf("event-category-%u", self->serial++); gtk_widget_set_name(row->text, name);
  atk_object_set_name(gtk_widget_get_accessible(row->text), _("Category"));
  gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(row->text), GTK_WRAP_WORD_CHAR);
  g_autofree gchar *value = category_input(property ? i_cal_property_get_categories(property) : "");
  gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(row->text)), value ?: _("Edit this value on the iCalendar page"), -1);
  gtk_text_view_set_editable(GTK_TEXT_VIEW(row->text), value != NULL);
  GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL); gtk_widget_set_size_request(scroll, -1, 48); gtk_widget_set_hexpand(scroll, TRUE);
  gtk_container_add(GTK_CONTAINER(scroll), row->text); gtk_box_pack_start(GTK_BOX(row->row), scroll, TRUE, TRUE, 0);
  GtkWidget *remove = gtk_button_new_with_label(_("Remove"));
  g_autofree gchar *remove_name = g_strdup_printf("%s-remove", name); gtk_widget_set_name(remove, remove_name);
  g_signal_connect(remove, "clicked", G_CALLBACK(remove_category), row); gtk_box_pack_start(GTK_BOX(row->row), remove, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(self->categories), row->row, FALSE, FALSE, 0); g_ptr_array_add(self->rows, row); size_categories(self); gtk_widget_show_all(row->row);
}
static void add_clicked(GtkButton *button G_GNUC_UNUSED, CwcDetailsEditor *self) { add_category(self, NULL); }
static void finalize(GObject *object) { g_ptr_array_unref(CWC_DETAILS_EDITOR(object)->rows); G_OBJECT_CLASS(cwc_details_editor_parent_class)->finalize(object); }
static void cwc_details_editor_class_init(CwcDetailsEditorClass *klass) { G_OBJECT_CLASS(klass)->finalize = finalize; }
static void cwc_details_editor_init(CwcDetailsEditor *self) {
  self->rows = g_ptr_array_new_with_free_func(category_free); gtk_orientable_set_orientation(GTK_ORIENTABLE(self), GTK_ORIENTATION_VERTICAL); gtk_box_set_spacing(GTK_BOX(self), 8);
  GtkWidget *grid = gtk_grid_new(); gtk_grid_set_row_spacing(GTK_GRID(grid), 6); gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
  const gchar *captions[] = {_("Status"), _("Privacy"), _("Availability"), _("Priority")};
  const gchar *names[] = {"event-status", "event-privacy", "event-availability", "event-priority"};
  for (guint i = 0; i < 4; i++) {
    GtkWidget *label = gtk_label_new(captions[i]); gtk_label_set_xalign(GTK_LABEL(label), 0); self->choices[i] = gtk_combo_box_text_new();
    gtk_widget_set_name(self->choices[i], names[i]); gtk_widget_set_hexpand(self->choices[i], TRUE);
    gtk_label_set_mnemonic_widget(GTK_LABEL(label), self->choices[i]);
    gtk_grid_attach(GTK_GRID(grid), label, 0, i, 1, 1); gtk_grid_attach(GTK_GRID(grid), self->choices[i], 1, i, 1, 1);
  }
  gtk_box_pack_start(GTK_BOX(self), grid, FALSE, FALSE, 0);
  GtkWidget *caption = gtk_label_new(_("Categories")); gtk_label_set_xalign(GTK_LABEL(caption), 0); gtk_box_pack_start(GTK_BOX(self), caption, FALSE, FALSE, 0);
  self->categories = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL); self->category_scroll = scroll; gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scroll), 54); gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll), 160); gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), TRUE);
  gtk_container_add(GTK_CONTAINER(scroll), self->categories); gtk_box_pack_start(GTK_BOX(self), scroll, FALSE, FALSE, 0);
  GtkWidget *hint = gtk_label_new(_("Commas separate categories. Use \\, for a literal comma.")); gtk_label_set_xalign(GTK_LABEL(hint), 0); gtk_box_pack_start(GTK_BOX(self), hint, FALSE, FALSE, 0);
  GtkWidget *add = gtk_button_new_with_label(_("Add category")); gtk_widget_set_name(add, "event-category-add"); g_signal_connect(add, "clicked", G_CALLBACK(add_clicked), self); gtk_box_pack_start(GTK_BOX(self), add, FALSE, FALSE, 0);
}
GtkWidget *cwc_details_editor_new(void) { return g_object_new(CWC_TYPE_DETAILS_EDITOR, NULL); }
void cwc_details_editor_set_component(CwcDetailsEditor *self, ICalComponent *component) {
  for (guint i = 0; i < self->rows->len; i++) gtk_widget_destroy(((Category *)self->rows->pdata[i])->row);
  g_ptr_array_set_size(self->rows, 0); self->serial = 0; size_categories(self);
  for (guint i = 0; i < 4; i++) {
    gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(self->choices[i]));
    for (guint j = 0; ids[i][j]; j++) gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(self->choices[i]), ids[i][j], _(labels[i][j]));
    g_autofree gchar *value = cwc_detail_value(component, kinds[i]);
    if (!value || !gtk_combo_box_set_active_id(GTK_COMBO_BOX(self->choices[i]), value)) {
      gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(self->choices[i]), "preserve", _("Keep current value (iCalendar)")); gtk_combo_box_set_active_id(GTK_COMBO_BOX(self->choices[i]), "preserve");
    }
  }
  for (ICalProperty *property = i_cal_component_get_first_property(component, I_CAL_CATEGORIES_PROPERTY); property;) {
    add_category(self, property); g_object_unref(property); property = i_cal_component_get_next_property(component, I_CAL_CATEGORIES_PROPERTY);
  }
}
gboolean cwc_details_editor_apply(CwcDetailsEditor *self, ICalComponent *component, GError **error) {
  g_autoptr(GPtrArray) categories = g_ptr_array_new_with_free_func(g_object_unref);
  for (guint i = 0; i < self->rows->len; i++) {
    Category *row = self->rows->pdata[i]; GtkTextIter a, b; GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(row->text)); gtk_text_buffer_get_bounds(buffer, &a, &b);
    g_autofree gchar *text = gtk_text_buffer_get_text(buffer, &a, &b, FALSE);
    g_autofree gchar *before = category_input(row->property ? i_cal_property_get_categories(row->property) : "");
    if (row->property && (!before || !g_strcmp0(before, text))) {
      g_ptr_array_add(categories, cwc_property_clone(row->property)); continue;
    }
    if (!*text) continue;
    for (const gchar *cursor = text; *cursor; cursor = g_utf8_next_char(cursor)) {
      gunichar character = g_utf8_get_char(cursor);
      if (g_unichar_iscntrl(character) && character != '\n' && character != '\t') {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, _("Categories contain unsupported control characters")); return FALSE;
      }
    }
    g_autoptr(GPtrArray) values = category_values(text);
    for (guint j = 0; j < values->len; j++) {
      ICalProperty *property = row->property ? cwc_property_clone(row->property) : i_cal_property_new_categories(values->pdata[j]);
      if (row->property) i_cal_property_set_categories(property, values->pdata[j]);
      g_ptr_array_add(categories, property);
    }
  }
  for (guint i = 0; i < 4; i++) {
    const gchar *id = gtk_combo_box_get_active_id(GTK_COMBO_BOX(self->choices[i]));
    if (g_strcmp0(id, "preserve") && !cwc_detail_set(component, kinds[i], id, error)) return FALSE;
  }
  cwc_component_remove_properties(component, I_CAL_CATEGORIES_PROPERTY);
  for (guint i = 0; i < categories->len; i++) i_cal_component_add_property(component, categories->pdata[i]);
  return TRUE;
}
