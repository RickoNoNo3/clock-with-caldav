/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gtk/gtk.h>
#include "calendar/alarm.h"
#define CWC_TYPE_ALARM_EDITOR (cwc_alarm_editor_get_type())
G_DECLARE_FINAL_TYPE(CwcAlarmEditor, cwc_alarm_editor, CWC, ALARM_EDITOR, GtkBox)
GtkWidget *cwc_alarm_editor_new(void);
void cwc_alarm_editor_set_component(CwcAlarmEditor *, ICalComponent *);
void cwc_alarm_editor_apply(CwcAlarmEditor *, ICalComponent *);
guint cwc_alarm_editor_generation(CwcAlarmEditor *);
