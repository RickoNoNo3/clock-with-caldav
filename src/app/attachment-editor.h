/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gtk/gtk.h>
#include "calendar/attachment.h"
#define CWC_TYPE_ATTACHMENT_EDITOR (cwc_attachment_editor_get_type())
G_DECLARE_FINAL_TYPE(CwcAttachmentEditor,cwc_attachment_editor,CWC,ATTACHMENT_EDITOR,GtkBox)
GtkWidget *cwc_attachment_editor_new(void);
void cwc_attachment_editor_set_component(CwcAttachmentEditor *,ICalComponent *);
void cwc_attachment_editor_set_source(CwcAttachmentEditor *,const gchar *);
void cwc_attachment_editor_set_writable(CwcAttachmentEditor *,gboolean);
gboolean cwc_attachment_editor_apply(CwcAttachmentEditor *,ICalComponent *,GError **);
/* Asynchronously imports a selected file into the attachment draft. */
void cwc_attachment_editor_add_file(CwcAttachmentEditor *,GFile *);
