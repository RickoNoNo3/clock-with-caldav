/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Copyright (C) 2013      Andrzej <ndrwrdck@gmail.com>
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the Free
 * Software Foundation; either version 2 of the License, or (at your option)
 * any later version.
 *
 * This library is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
 */

#ifndef __CLOCK_TIME_H__
#define __CLOCK_TIME_H__

#include "clock-sleep-monitor.h"

#include "libxfce4panel/libxfce4panel.h"

#include <glib-object.h>
#include <libxfce4util/libxfce4util.h>

G_BEGIN_DECLS

/* Default database for named TZif files; TZDIR overrides it at runtime. */
#define ZONEINFO_DIR "/usr/share/zoneinfo/"

gboolean
cwc_clock_time_timezone_valid (const gchar *identifier);

#define CLOCK_INTERVAL_SECOND (1)
#define CLOCK_INTERVAL_MINUTE (60)

typedef struct _CwcClockTimeTimeout CwcClockTimeTimeout;

#define CLOCK_TYPE_TIME (cwc_clock_time_get_type ())
G_DECLARE_FINAL_TYPE (CwcClockTime, cwc_clock_time, CLOCK, TIME, GObject)

void
cwc_clock_time_register_type (XfcePanelTypeModule *type_module);

CwcClockTime *
cwc_clock_time_new (void);

CwcClockTimeTimeout *
cwc_clock_time_timeout_new (guint interval,
                        CwcClockTime *time,
                        CwcClockSleepMonitor *sleep_monitor,
                        GCallback c_handler,
                        gpointer gobject);

void
cwc_clock_time_timeout_set_interval (CwcClockTimeTimeout *timeout,
                                 guint interval);

void
cwc_clock_time_timeout_restart (CwcClockTimeTimeout *timeout);

void
cwc_clock_time_timeout_free (CwcClockTimeTimeout *timeout);

GDateTime *
cwc_clock_time_get_time (CwcClockTime *time);

gchar *
cwc_clock_time_strdup_strftime (CwcClockTime *time,
                            const gchar *format);

guint
cwc_clock_time_interval_from_format (const gchar *format);

G_END_DECLS

#endif /* !__CLOCK_TIME_H__ */
