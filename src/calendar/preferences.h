/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gio/gio.h>
#define CWC_TYPE_PREFERENCES (cwc_preferences_get_type())
G_DECLARE_FINAL_TYPE(CwcPreferences, cwc_preferences, CWC, PREFERENCES, GObject)
CwcPreferences *cwc_preferences_new(const gchar *executable);
const GError *cwc_preferences_load_error(CwcPreferences *);
gboolean cwc_preferences_background(CwcPreferences *);
gboolean cwc_preferences_reminders(CwcPreferences *);
gboolean cwc_preferences_autostart(CwcPreferences *);
gboolean cwc_preferences_set_background(CwcPreferences *, gboolean, GError **);
gboolean cwc_preferences_set_reminders(CwcPreferences *, gboolean, GError **);
gboolean cwc_preferences_set_autostart(CwcPreferences *, gboolean, GError **);

const gchar *cwc_preferences_language(CwcPreferences *);
gboolean cwc_preferences_set_language(CwcPreferences *, const gchar *, GError **);
/* Apply the saved message language to the current process. */
void cwc_preferences_apply_language(void);
