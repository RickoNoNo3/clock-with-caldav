/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gio/gio.h>
typedef struct { GSocketListener *listener; GCancellable *cancel; GThread *thread; gchar *url,*other_url; guint scenario; gint posts,gets,options,propfinds,authorized_gets,credential_leaks; } CwcAttachmentServer;
CwcAttachmentServer *cwc_attachment_server_start(guint);
void cwc_attachment_server_stop(CwcAttachmentServer *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcAttachmentServer,cwc_attachment_server_stop)
