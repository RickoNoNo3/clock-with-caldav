/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "calendar/details.h"
#include <glib/gi18n-lib.h>
#include <string.h>
gchar *cwc_detail_value(ICalComponent *component, ICalPropertyKind kind) {
  if (i_cal_component_count_properties(component, kind) > 1) return NULL;
  g_autoptr(ICalProperty) property = i_cal_component_get_first_property(component, kind);
  return property ? i_cal_property_get_value_as_string(property) : g_strdup("");
}
gboolean cwc_detail_set(ICalComponent *component, ICalPropertyKind kind, const gchar *text, GError **error) {
  g_autofree gchar *before = cwc_detail_value(component, kind);
  if (!text) text = "";
  if (before && !g_strcmp0(before, text)) return TRUE;
  gboolean valid = !*text;
  if (kind == I_CAL_STATUS_PROPERTY)
    valid |= !g_strcmp0(text, "TENTATIVE") || !g_strcmp0(text, "CONFIRMED") || !g_strcmp0(text, "CANCELLED");
  else if (kind == I_CAL_CLASS_PROPERTY)
    valid |= !g_strcmp0(text, "PUBLIC") || !g_strcmp0(text, "PRIVATE") || !g_strcmp0(text, "CONFIDENTIAL");
  else if (kind == I_CAL_TRANSP_PROPERTY)
    valid |= !g_strcmp0(text, "OPAQUE") || !g_strcmp0(text, "TRANSPARENT");
  else if (kind == I_CAL_PRIORITY_PROPERTY)
    valid |= strlen(text) == 1 && g_ascii_isdigit(*text);
  else valid = FALSE;
  if (!valid) { g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, _("Choose a valid event detail value")); return FALSE; }
  g_autoptr(ICalProperty) first = i_cal_component_get_first_property(component, kind);
  g_autoptr(ICalProperty) replacement = NULL;
  if (*text) {
    g_autofree gchar *line = g_strdup_printf("%s:%s", i_cal_property_kind_to_string(kind), text);
    g_autoptr(ICalProperty) parsed = i_cal_property_new_from_string(line);
    if (!parsed) { g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, _("Choose a valid event detail value")); return FALSE; }
    replacement = first ? cwc_property_clone(first) : cwc_property_clone(parsed);
    ICalValue *value = i_cal_property_get_value(parsed);
    ICalValue *copy = i_cal_value_clone(value);
    i_cal_property_set_value(replacement, copy); g_object_unref(copy); g_object_unref(value);
  }
  cwc_component_remove_properties(component, kind);
  if (replacement) i_cal_component_add_property(component, replacement);
  return TRUE;
}
