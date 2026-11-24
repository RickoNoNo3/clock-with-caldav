/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Copyright (C) 2007-2010 Nick Schermer <nick@xfce.org>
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

#ifndef __CLOCK_H__
#define __CLOCK_H__

#include "config.h"
#include "libxfce4panel/libxfce4panel.h"
#include "i18n.h"
#if !HAVE_XFCE_PANEL_PLUGIN_AUTOPTR
G_DEFINE_AUTOPTR_CLEANUP_FUNC(XfcePanelPlugin,g_object_unref)
#endif

G_BEGIN_DECLS

#define CLOCK_TYPE_PLUGIN (cwc_clock_plugin_get_type ())
G_DECLARE_FINAL_TYPE (CwcClockPlugin, cwc_clock_plugin, CLOCK, PLUGIN, XfcePanelPlugin)

void
cwc_clock_plugin_register_type (XfcePanelTypeModule *type_module);

G_END_DECLS

#endif /* !__CLOCK_H__ */
