/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gtk/gtk.h>
#include "calendar/repeat.h"
#define CWC_TYPE_REPEAT_EDITOR (cwc_repeat_editor_get_type())
G_DECLARE_FINAL_TYPE(CwcRepeatEditor, cwc_repeat_editor, CWC, REPEAT_EDITOR, GtkDialog)
GtkWidget *cwc_repeat_editor_new(GtkWindow *, ICalComponent *, ICalTimezone *);
ICalComponent *cwc_repeat_editor_base(CwcRepeatEditor *);
