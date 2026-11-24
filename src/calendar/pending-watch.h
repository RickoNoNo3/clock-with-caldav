/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gio/gio.h>
#define CWC_TYPE_PENDING_WATCH (cwc_pending_watch_get_type())
G_DECLARE_FINAL_TYPE(CwcPendingWatch, cwc_pending_watch, CWC, PENDING_WATCH, GObject)
CwcPendingWatch *cwc_pending_watch_new(void);

CwcPendingWatch *cwc_pending_watch_new_for_directory(const gchar *);
