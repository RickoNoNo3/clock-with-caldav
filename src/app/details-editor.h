/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gtk/gtk.h>
#include "calendar/details.h"
#define CWC_TYPE_DETAILS_EDITOR (cwc_details_editor_get_type())
G_DECLARE_FINAL_TYPE(CwcDetailsEditor, cwc_details_editor, CWC, DETAILS_EDITOR, GtkBox)
GtkWidget *cwc_details_editor_new(void);
void cwc_details_editor_set_component(CwcDetailsEditor *, ICalComponent *);
gboolean cwc_details_editor_apply(CwcDetailsEditor *, ICalComponent *, GError **);
