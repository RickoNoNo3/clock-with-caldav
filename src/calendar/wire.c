/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "calendar/event.h"
#include <string.h>
/* libical stores each parsed CATEGORIES list member as a separate property.
 * Preserve that boundary when its text contains a literal comma. */
static void collect_categories(ICalComponent *component, GPtrArray *values) {
  for (ICalProperty *property = i_cal_component_get_first_property(component, I_CAL_CATEGORIES_PROPERTY); property;) {
    g_ptr_array_add(values, g_strdup(i_cal_property_get_categories(property)));
    g_object_unref(property); property = i_cal_component_get_next_property(component, I_CAL_CATEGORIES_PROPERTY);
  }
  for (ICalComponent *child = i_cal_component_get_first_component(component, I_CAL_ANY_COMPONENT); child;) {
    collect_categories(child, values); g_object_unref(child); child = i_cal_component_get_next_component(component, I_CAL_ANY_COMPONENT);
  }
}
static gchar *escape_text(const gchar *text) {
  GString *result = g_string_new(NULL);
  for (const gchar *cursor = text; *cursor; cursor++) {
    if (*cursor == '\r' || *cursor == '\n') {
      g_string_append(result, "\\n"); if (*cursor == '\r' && cursor[1] == '\n') cursor++;
    } else {
      if (*cursor == '\\' || *cursor == ',' || *cursor == ';') g_string_append_c(result, '\\');
      g_string_append_c(result, *cursor);
    }
  }
  return g_string_free(result, FALSE);
}
static const gchar *value_start(const gchar *line) {
  gboolean quoted = FALSE;
  for (const gchar *cursor = line; *cursor; cursor++) {
    if (*cursor == '"') quoted = !quoted;
    else if (*cursor == ':' && !quoted) return cursor + 1;
  }
  return NULL;
}
static void fold_line(GString *output, const gchar *line) {
  guint column = 0;
  for (const gchar *cursor = line; *cursor;) {
    gunichar character = g_utf8_get_char_validated(cursor, -1);
    guint bytes = character == (gunichar)-1 || character == (gunichar)-2 ? 1 : g_utf8_next_char(cursor) - cursor;
    if (column + bytes > 75) { g_string_append(output, "\r\n "); column = 1; }
    g_string_append_len(output, cursor, bytes); column += bytes; cursor += bytes;
  }
  g_string_append(output, "\r\n");
}
gchar *cwc_component_serialize(ICalComponent *source) {
  g_return_val_if_fail(I_CAL_IS_COMPONENT(source), NULL);
  /* Work on a copy so domain-layer iteration cursors remain untouched. */
  g_autoptr(ICalComponent) copy = cwc_component_clone(source);
  g_autofree gchar *native = i_cal_component_as_ical_string(copy);
  if (!native) return NULL;
  g_autoptr(GPtrArray) values = g_ptr_array_new_with_free_func(g_free); collect_categories(copy, values);
  if (!values->len) return g_steal_pointer(&native);
  g_auto(GStrv) physical = g_strsplit(native, "\r\n", -1);
  g_autoptr(GPtrArray) lines = g_ptr_array_new_with_free_func(g_free);
  for (guint i = 0; physical[i]; i++) {
    if ((*physical[i] == ' ' || *physical[i] == '\t') && lines->len) {
      gchar **last = (gchar **)&lines->pdata[lines->len - 1]; gchar *joined = g_strconcat(*last, physical[i] + 1, NULL); g_free(*last); *last = joined;
    } else if (*physical[i]) g_ptr_array_add(lines, g_strdup(physical[i]));
  }
  GString *output = g_string_new(NULL); guint category = 0;
  for (guint i = 0; i < lines->len; i++) {
    const gchar *line = lines->pdata[i];
    if (!g_ascii_strncasecmp(line, "CATEGORIES", 10) && (line[10] == ':' || line[10] == ';') && category < values->len) {
      const gchar *value = values->pdata[category++], *start = value_start(line);
      if (value && start) {
        g_autofree gchar *escaped = escape_text(value), *prefix = g_strndup(line, start - line), *corrected = g_strconcat(prefix, escaped, NULL);
        fold_line(output, corrected); continue;
      }
    }
    fold_line(output, line);
  }
  return g_string_free(output, FALSE);
}
