/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Copyright (C) 2022 Christian Henz <chrhenz@gmx.de>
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
 * You should have received a copy of the GNU General Public License
 * along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "clock-sleep-monitor.h"

#include "common/panel-debug.h"

#include <gio/gio.h>
#include <libxfce4util/libxfce4util.h>



/* Configuration:
 *
 * - Compile time checks for runtime detection mechanisms.
 *   Currently only D-BUS is used, which is implied.
 *
 * - Compile time checks for available systems.
 *   Currently none, but could check for libraries, target OS.
 */

#define SLEEP_MONITOR_USE_LOGIND 1
#define SLEEP_MONITOR_USE_CONSOLEKIT 1



/* Base class
 *
 * Provides the signal `woke-up()` that is used to notify the timeouts
 * of wakeup events.
 */

static guint cwc_clock_sleep_monitor_woke_up_signal = 0;

typedef struct _CwcClockSleepMonitorPrivate
{
} CwcClockSleepMonitorPrivate;

G_DEFINE_ABSTRACT_TYPE (CwcClockSleepMonitor, cwc_clock_sleep_monitor, G_TYPE_OBJECT)

static void
cwc_clock_sleep_monitor_finalize (GObject *object);

static void
cwc_clock_sleep_monitor_class_init (CwcClockSleepMonitorClass *klass)
{
  GObjectClass *gobject_class;

  gobject_class = G_OBJECT_CLASS (klass);
  gobject_class->finalize = cwc_clock_sleep_monitor_finalize;

  cwc_clock_sleep_monitor_woke_up_signal = g_signal_new (g_intern_static_string ("woke-up"),
                                                     G_TYPE_FROM_CLASS (gobject_class),
                                                     G_SIGNAL_RUN_LAST,
                                                     0, NULL, NULL,
                                                     g_cclosure_marshal_VOID__VOID,
                                                     G_TYPE_NONE, 0);
}

static void
cwc_clock_sleep_monitor_init (CwcClockSleepMonitor *monitor)
{
}

static void
cwc_clock_sleep_monitor_finalize (GObject *object)
{
  G_OBJECT_CLASS (cwc_clock_sleep_monitor_parent_class)->finalize (object);
}



#if defined(SLEEP_MONITOR_USE_LOGIND) || defined(SLEEP_MONITOR_USE_CONSOLEKIT)

struct _CwcClockSleepDBusMonitor
{
  CwcClockSleepMonitor parent_instance;
  GDBusProxy *login1;
  GDBusProxy *consolekit;
  GCancellable *cancel;
};

#define CLOCK_TYPE_SLEEP_DBUS_MONITOR (cwc_clock_sleep_dbus_monitor_get_type ())
G_DECLARE_FINAL_TYPE (CwcClockSleepDBusMonitor, cwc_clock_sleep_dbus_monitor, CLOCK, SLEEP_DBUS_MONITOR, CwcClockSleepMonitor)

G_DEFINE_TYPE (CwcClockSleepDBusMonitor, cwc_clock_sleep_dbus_monitor, CLOCK_TYPE_SLEEP_MONITOR)

static void
cwc_clock_sleep_dbus_monitor_finalize (GObject *object);

static void
cwc_clock_sleep_dbus_monitor_class_init (CwcClockSleepDBusMonitorClass *klass)
{
  GObjectClass *gobject_class;

  gobject_class = G_OBJECT_CLASS (klass);
  gobject_class->finalize = cwc_clock_sleep_dbus_monitor_finalize;
}

static void
cwc_clock_sleep_dbus_monitor_init (CwcClockSleepDBusMonitor *monitor)
{
  monitor->cancel = g_cancellable_new ();
}

static void
cwc_clock_sleep_dbus_monitor_finalize (GObject *object)
{
  CwcClockSleepDBusMonitor *monitor = CLOCK_SLEEP_DBUS_MONITOR (object);
  g_return_if_fail (monitor != NULL);

  g_cancellable_cancel (monitor->cancel);
  GDBusProxy *proxies[] = { monitor->login1, monitor->consolekit };
  for (guint i = 0; i < G_N_ELEMENTS (proxies); i++)
    if (proxies[i] != NULL)
      {
        g_signal_handlers_disconnect_by_data (proxies[i], monitor);
        g_object_unref (proxies[i]);
      }
  g_clear_object (&monitor->cancel);

  G_OBJECT_CLASS (cwc_clock_sleep_dbus_monitor_parent_class)->finalize (object);
}

static void
on_prepare_sleep_signal (GDBusProxy *proxy,
                         gchar *sender_name,
                         gchar *signal_name,
                         GVariant *parameters,
                         CwcClockSleepMonitor *monitor)
{
  const gchar *format_string = "(b)";
  gboolean going_to_sleep;
  g_autoptr(CwcClockSleepMonitor) hold = g_object_ref (monitor);
  CwcClockSleepDBusMonitor *dbus = CLOCK_SLEEP_DBUS_MONITOR (monitor);
  if (proxy == dbus->consolekit && dbus->login1 != NULL)
    {
      g_autofree gchar *owner = g_dbus_proxy_get_name_owner (dbus->login1);
      if (owner != NULL)
        return;
    }

  if (strcmp (signal_name, "PrepareForSleep") != 0)
    return;

  if (!g_variant_check_format_string (parameters, format_string, FALSE))
    {
      panel_debug (PANEL_DEBUG_CLOCK, "ignoring sleep signal with signature %s", g_variant_get_type_string (parameters));
      return;
    }

  g_variant_get (parameters, format_string, &going_to_sleep);

  if (!going_to_sleep)
    g_signal_emit (G_OBJECT (monitor), cwc_clock_sleep_monitor_woke_up_signal, 0);
}

static void
proxy_ready (GObject *source_object G_GNUC_UNUSED,
             GAsyncResult *res,
             gpointer data)
{
  GWeakRef *weak = data;
  g_autoptr(GError) error = NULL;
  g_autoptr(GDBusProxy) proxy = g_dbus_proxy_new_for_bus_finish (res, &error);
  g_autoptr(CwcClockSleepDBusMonitor) monitor = g_weak_ref_get (weak);
  g_weak_ref_clear (weak);
  g_free (weak);
  if (monitor == NULL)
    return;
  if (proxy == NULL)
    {
      panel_debug (PANEL_DEBUG_CLOCK, "could not get sleep proxy: %s", error->message);
      return;
    }

  GDBusProxy **slot = !strcmp (g_dbus_proxy_get_name (proxy), "org.freedesktop.login1")
                       ? &monitor->login1 : &monitor->consolekit;
  /* Keep proxies without an owner so a provider can start or restart later. */
  if (*slot != NULL)
    {
      g_signal_handlers_disconnect_by_data (*slot, monitor);
      g_object_unref (*slot);
    }
  *slot = g_steal_pointer (&proxy);
  g_signal_connect (*slot, "g-signal", G_CALLBACK (on_prepare_sleep_signal), monitor);
}

static void
watch_sleep_service (CwcClockSleepDBusMonitor *monitor,
                     const gchar *name,
                     const gchar *path,
                     const gchar *interface)
{
  GWeakRef *weak = g_new0 (GWeakRef, 1);
  g_weak_ref_init (weak, monitor);
  g_dbus_proxy_new_for_bus (G_BUS_TYPE_SYSTEM,
                           G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START | G_DBUS_PROXY_FLAGS_DO_NOT_LOAD_PROPERTIES,
                           NULL, name, path, interface, monitor->cancel, proxy_ready, weak);
}

static CwcClockSleepMonitor *
cwc_clock_sleep_dbus_monitor_create (void)
{
  CwcClockSleepDBusMonitor *monitor = g_object_new (CLOCK_TYPE_SLEEP_DBUS_MONITOR, NULL);
  watch_sleep_service (monitor, "org.freedesktop.login1", "/org/freedesktop/login1", "org.freedesktop.login1.Manager");
  watch_sleep_service (monitor, "org.freedesktop.ConsoleKit", "/org/freedesktop/ConsoleKit/Manager", "org.freedesktop.ConsoleKit.Manager");
  return CLOCK_SLEEP_MONITOR (monitor);
}

#endif /* defined (SLEEP_MONITOR_USE_LOGIND) || defined (SLEEP_MONITOR_USE_CONSOLEKIT) */



/* Factory registration
 *
 * Collect available implementations in a reasonable order.
 */

typedef CwcClockSleepMonitor *(*SleepMonitorFactory) (void);

static SleepMonitorFactory sleep_monitor_factories[] = {
#if defined(SLEEP_MONITOR_USE_LOGIND) || defined(SLEEP_MONITOR_USE_CONSOLEKIT)
  cwc_clock_sleep_dbus_monitor_create,
#endif
  NULL
};

CwcClockSleepMonitor *
cwc_clock_sleep_monitor_create (void)
{
  SleepMonitorFactory *factory_ptr = &sleep_monitor_factories[0];
  CwcClockSleepMonitor *monitor = NULL;

  for (; monitor == NULL && *factory_ptr != NULL; factory_ptr++)
    monitor = (*factory_ptr) ();

  if (monitor == NULL && sleep_monitor_factories[0] != NULL)
    panel_debug (PANEL_DEBUG_CLOCK, "could not instantiate a sleep monitor");

  return monitor;
}
