/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gtk/gtk.h>
#include "calendar/people.h"
#define CWC_TYPE_PEOPLE_EDITOR (cwc_people_editor_get_type())
G_DECLARE_FINAL_TYPE(CwcPeopleEditor,cwc_people_editor,CWC,PEOPLE_EDITOR,GtkBox)
GtkWidget *cwc_people_editor_new(void);
void cwc_people_editor_set_component(CwcPeopleEditor *,ICalComponent *);
gboolean cwc_people_editor_apply(CwcPeopleEditor *,ICalComponent *,GError **);
