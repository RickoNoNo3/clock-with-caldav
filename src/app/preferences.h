/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gtk/gtk.h>
#include "calendar/preferences.h"
GtkWidget *cwc_preferences_dialog_new(GtkApplication *, CwcPreferences *);
