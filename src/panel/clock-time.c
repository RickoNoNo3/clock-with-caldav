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


#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "clock-time.h"
#include <gio/gio.h>
#include "clock.h"

#include "common/panel-private.h"

static void
cwc_clock_time_finalize (GObject *object);
static void
cwc_clock_time_get_property (GObject *object,
                         guint prop_id,
                         GValue *value,
                         GParamSpec *pspec);
static void
cwc_clock_time_set_property (GObject *object,
                         guint prop_id,
                         const GValue *value,
                         GParamSpec *pspec);



#define DEFAULT_TIMEZONE ""

enum
{
  PROP_0,
  PROP_TIMEZONE
};

struct _CwcClockTime
{
  GObject __parent__;

  gchar *timezone_name;
  GTimeZone *timezone;
};

struct _CwcClockTimeTimeout
{
  guint references;
  guint64 generation;
  gboolean disposed;
  guint interval;
  guint timeout_id;
  guint timeout_counter;
  guint restart : 1;
  CwcClockTime *time;
  guint time_changed_id;
  CwcClockSleepMonitor *sleep_monitor;
};

enum
{
  TIME_CHANGED,
  LAST_SIGNAL
};

static guint cwc_clock_time_signals[LAST_SIGNAL] = { 0 };


G_DEFINE_TYPE (CwcClockTime, cwc_clock_time, G_TYPE_OBJECT)



static void
cwc_clock_time_class_init (CwcClockTimeClass *klass)
{
  GObjectClass *gobject_class;

  gobject_class = G_OBJECT_CLASS (klass);
  gobject_class->finalize = cwc_clock_time_finalize;
  gobject_class->get_property = cwc_clock_time_get_property;
  gobject_class->set_property = cwc_clock_time_set_property;

  g_object_class_install_property (gobject_class,
                                   PROP_TIMEZONE,
                                   g_param_spec_string ("timezone",
                                                        NULL, NULL,
                                                        DEFAULT_TIMEZONE,
                                                        G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

  cwc_clock_time_signals[TIME_CHANGED] = g_signal_new (g_intern_static_string ("time-changed"),
                                                   G_TYPE_FROM_CLASS (gobject_class),
                                                   G_SIGNAL_RUN_LAST,
                                                   0, NULL, NULL,
                                                   g_cclosure_marshal_VOID__VOID,
                                                   G_TYPE_NONE, 0);
}



static void
cwc_clock_time_init (CwcClockTime *time)
{
  time->timezone_name = g_strdup (DEFAULT_TIMEZONE);
  time->timezone = NULL;
}



static void
cwc_clock_time_finalize (GObject *object)
{
  CwcClockTime *time = CLOCK_TIME (object);

  g_free (time->timezone_name);

  if (time->timezone != NULL)
    g_time_zone_unref (time->timezone);

  G_OBJECT_CLASS (cwc_clock_time_parent_class)->finalize (object);
}



static void
cwc_clock_time_get_property (GObject *object,
                         guint prop_id,
                         GValue *value,
                         GParamSpec *pspec)
{
  CwcClockTime *time = CLOCK_TIME (object);

  switch (prop_id)
    {
    case PROP_TIMEZONE:
      g_value_set_string (value, time->timezone_name);
      break;

    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
      break;
    }
}



static GTimeZone *
cwc_clock_time_parse_timezone (const gchar *identifier)
{
  const gchar *name = *identifier == ':' ? identifier + 1 : identifier;
  const gchar *directory = g_getenv ("TZDIR");
  g_autofree gchar *filename = g_path_is_absolute (name) ? g_strdup (name)
    : g_build_filename (directory ? directory : ZONEINFO_DIR, name, NULL);
  if (g_file_test (filename, G_FILE_TEST_EXISTS))
    {
      if (!g_file_test (filename, G_FILE_TEST_IS_REGULAR))
        return NULL;
      g_autoptr(GFile) file = g_file_new_for_path (filename);
      g_autoptr(GFileInputStream) stream = g_file_read (file, NULL, NULL);
      guint8 header[44];
      gsize length = 0;
      if (!stream || !g_input_stream_read_all (G_INPUT_STREAM (stream), header,
            sizeof header, &length, NULL, NULL)
          || length < sizeof header || memcmp (header, "TZif", 4) != 0)
        return NULL;
    }
#if GLIB_CHECK_VERSION(2, 68, 0)
  return g_time_zone_new_identifier (identifier);
#else
  GTimeZone *zone = g_time_zone_new (identifier);
  /* GLib 2.64 names an unsuccessful lookup UTC rather than the input. */
  if (g_strcmp0 (g_time_zone_get_identifier (zone), identifier) != 0)
    {
      g_time_zone_unref (zone);
      return NULL;
    }
  return zone;
#endif
}



gboolean
cwc_clock_time_timezone_valid (const gchar *identifier)
{
  if (xfce_str_is_empty (identifier))
    return TRUE;
  g_autoptr(GTimeZone) zone = cwc_clock_time_parse_timezone (identifier);
  return zone != NULL;
}



static void
cwc_clock_time_set_property (GObject *object,
                         guint prop_id,
                         const GValue *value,
                         GParamSpec *pspec)
{
  CwcClockTime *time = CLOCK_TIME (object);
  const gchar *str_value;

  switch (prop_id)
    {
    case PROP_TIMEZONE:
      str_value = g_value_get_string (value);
      if (g_strcmp0 (time->timezone_name, str_value) != 0)
        {
          g_free (time->timezone_name);
          if (time->timezone != NULL)
            g_time_zone_unref (time->timezone);
          if (xfce_str_is_empty (str_value))
            {
              time->timezone_name = g_strdup (DEFAULT_TIMEZONE);
              time->timezone = NULL;
            }
          else
            {
              time->timezone_name = g_strdup (str_value);
              time->timezone = cwc_clock_time_parse_timezone (str_value);
              if (time->timezone == NULL)
                time->timezone = g_time_zone_new_utc ();
            }

          g_signal_emit (G_OBJECT (time), cwc_clock_time_signals[TIME_CHANGED], 0);
        }
      break;

    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
      break;
    }
}



GDateTime *
cwc_clock_time_get_time (CwcClockTime *time)
{
  GDateTime *date_time;

  panel_return_val_if_fail (CLOCK_IS_TIME (time), NULL);

  if (time->timezone != NULL)
    date_time = g_date_time_new_now (time->timezone);
  else
    date_time = g_date_time_new_now_local ();

  return date_time;
}



gchar *
cwc_clock_time_strdup_strftime (CwcClockTime *time,
                            const gchar *format)
{
  GDateTime *date_time;
  gchar *str;

  panel_return_val_if_fail (CLOCK_IS_TIME (time), NULL);

  date_time = cwc_clock_time_get_time (time);
  str = g_date_time_format (date_time, format);

  g_date_time_unref (date_time);

  /* Explicitely return NULL if a format specifier fails */
  if (xfce_str_is_empty (str))
    {
      g_free (str);
      return NULL;
    }
  return str;
}



guint
cwc_clock_time_interval_from_format (const gchar *format)
{
  const gchar *p;

  if (G_UNLIKELY (xfce_str_is_empty (format)))
    return CLOCK_INTERVAL_MINUTE;

  for (p = format; *p != '\0'; ++p)
    {
      if (p[0] == '%' && p[1] != '\0')
        {
          ++p;
          /* Padding and locale modifiers do not change a conversion's
           * precision. A doubled percent introduces a literal percent. */
          if (*p == '%')
            continue;
          while (*p != '\0' && strchr ("-_0^#", *p) != NULL)
            ++p;
          if (*p == 'E' || *p == 'O')
            ++p;
          if (*p == '\0')
            break;
          switch (*p)
            {
            case 'c':
            case 'f':
            case 'N':
            case 'r':
            case 's':
            case 'S':
            case 'T':
            case 'X':
              return CLOCK_INTERVAL_SECOND;
            }
        }
    }

  return CLOCK_INTERVAL_MINUTE;
}



/* Callbacks may remove their timer or change its interval while handling an
 * update. A temporary reference and generation keep the active dispatch valid. */
static CwcClockTimeTimeout *
timeout_ref (CwcClockTimeTimeout *timeout)
{
  timeout->references++;
  return timeout;
}

static void
timeout_unref (CwcClockTimeTimeout *timeout)
{
  if (--timeout->references == 0)
    g_slice_free (CwcClockTimeTimeout, timeout);
}

typedef struct
{
  CwcClockTimeTimeout *timeout;
  guint64 generation;
  guint id;
} ClockTimeoutSource;

static void cwc_clock_time_timeout_destroyed (gpointer user_data);

static guint
timeout_schedule (CwcClockTimeTimeout *timeout, guint delay, GSourceFunc callback)
{
  ClockTimeoutSource *source = g_new0 (ClockTimeoutSource, 1);
  source->timeout = timeout_ref (timeout);
  source->generation = timeout->generation;
  source->id = g_timeout_add_full (G_PRIORITY_HIGH, delay, callback, source,
                                  cwc_clock_time_timeout_destroyed);
  return source->id;
}

static gboolean
cwc_clock_time_timeout_running (gpointer user_data)
{
  ClockTimeoutSource *source = user_data;
  CwcClockTimeTimeout *timeout = timeout_ref (source->timeout);
  guint64 generation = source->generation;
  if (timeout->disposed || generation != timeout->generation)
    {
      timeout_unref (timeout);
      return FALSE;
    }
  g_autoptr(CwcClockTime) dispatch_time = g_object_ref (timeout->time);
  gboolean keep;

  g_signal_emit (G_OBJECT (dispatch_time), cwc_clock_time_signals[TIME_CHANGED], 0);
  if (timeout->disposed || generation != timeout->generation)
    {
      timeout_unref (timeout);
      return FALSE;
    }

  if (timeout->interval == CLOCK_INTERVAL_MINUTE)
    {
      GDateTime *time = cwc_clock_time_get_time (timeout->time);
      timeout->restart = (g_date_time_get_second (time) != 0);
      g_date_time_unref (time);
    }
  else if (++timeout->timeout_counter == 10)
    {
      GDateTime *time = cwc_clock_time_get_time (timeout->time);
      timeout->restart = (g_date_time_get_microsecond (time) / 100000 != 0);
      g_date_time_unref (time);
      timeout->timeout_counter = 0;
    }

  keep = !timeout->restart;
  timeout_unref (timeout);
  return keep;
}

static void
cwc_clock_time_timeout_destroyed (gpointer user_data)
{
  ClockTimeoutSource *source = user_data;
  CwcClockTimeTimeout *timeout = source->timeout;
  if (timeout->timeout_id == source->id)
    {
      timeout->timeout_id = 0;
      if (!timeout->disposed && source->generation == timeout->generation && timeout->restart)
        cwc_clock_time_timeout_set_interval (timeout, timeout->interval);
    }
  timeout_unref (timeout);
  g_free (source);
}

static gboolean
cwc_clock_time_timeout_sync (gpointer user_data)
{
  ClockTimeoutSource *source = user_data;
  CwcClockTimeTimeout *timeout = timeout_ref (source->timeout);
  guint64 generation = source->generation;
  if (timeout->disposed || generation != timeout->generation)
    {
      timeout_unref (timeout);
      return FALSE;
    }
  g_autoptr(CwcClockTime) dispatch_time = g_object_ref (timeout->time);
  g_signal_emit (G_OBJECT (dispatch_time), cwc_clock_time_signals[TIME_CHANGED], 0);
  if (!timeout->disposed && generation == timeout->generation)
    timeout->timeout_id = timeout_schedule (timeout, timeout->interval * 1000, cwc_clock_time_timeout_running);
  timeout_unref (timeout);
  return FALSE;
}

CwcClockTimeTimeout *
cwc_clock_time_timeout_new (guint interval,
                           CwcClockTime *time,
                           CwcClockSleepMonitor *sleep_monitor,
                           GCallback c_handler,
                           gpointer gobject)
{
  CwcClockTimeTimeout *timeout;
  panel_return_val_if_fail (CLOCK_IS_TIME (time), NULL);
  panel_return_val_if_fail (sleep_monitor == NULL || CLOCK_IS_SLEEP_MONITOR (sleep_monitor), NULL);
  panel_return_val_if_fail (interval > 0, NULL);

  timeout = g_slice_new0 (CwcClockTimeTimeout);
  timeout->references = 1;
  timeout->time = g_object_ref (time);
  timeout->time_changed_id = g_signal_connect_swapped (G_OBJECT (time), "time-changed", c_handler, gobject);
  if (sleep_monitor != NULL)
    {
      timeout->sleep_monitor = g_object_ref (sleep_monitor);
      g_signal_connect_swapped (G_OBJECT (sleep_monitor), "woke-up",
                                G_CALLBACK (cwc_clock_time_timeout_restart), timeout);
    }
  cwc_clock_time_timeout_set_interval (timeout, interval);
  return timeout;
}

void
cwc_clock_time_timeout_set_interval (CwcClockTimeTimeout *timeout,
                                    guint interval)
{
  GDateTime *time;
  guint next_interval;
  guint64 generation;
  gboolean restart;
  panel_return_if_fail (timeout != NULL);
  panel_return_if_fail (interval > 0);
  if (timeout->disposed || (!timeout->restart && timeout->interval == interval))
    return;

  timeout_ref (timeout);
  generation = ++timeout->generation;
  g_autoptr(CwcClockTime) dispatch_time = g_object_ref (timeout->time);
  restart = timeout->restart;
  timeout->interval = interval;
  timeout->restart = FALSE;
  if (timeout->timeout_id != 0)
    g_source_remove (timeout->timeout_id);
  timeout->timeout_id = 0;
  timeout->timeout_counter = 0;

  if (!restart)
    g_signal_emit (G_OBJECT (dispatch_time), cwc_clock_time_signals[TIME_CHANGED], 0);
  if (timeout->disposed || generation != timeout->generation)
    {
      timeout_unref (timeout);
      return;
    }

  time = cwc_clock_time_get_time (timeout->time);
  if (interval == CLOCK_INTERVAL_MINUTE)
    next_interval = (60 - g_date_time_get_second (time)) * 1000 - g_date_time_get_microsecond (time) / 1000;
  else
    next_interval = 1000 - g_date_time_get_microsecond (time) / 1000;
  g_date_time_unref (time);
  timeout->timeout_id = timeout_schedule (timeout, next_interval, cwc_clock_time_timeout_sync);
  timeout_unref (timeout);
}

void
cwc_clock_time_timeout_restart (CwcClockTimeTimeout *timeout)
{
  guint64 generation;
  panel_return_if_fail (timeout != NULL);
  if (timeout->disposed)
    return;
  timeout_ref (timeout);
  generation = timeout->generation;
  g_autoptr(CwcClockTime) dispatch_time = g_object_ref (timeout->time);
  g_signal_emit (G_OBJECT (dispatch_time), cwc_clock_time_signals[TIME_CHANGED], 0);
  if (!timeout->disposed && generation == timeout->generation)
    {
      timeout->restart = TRUE;
      cwc_clock_time_timeout_set_interval (timeout, timeout->interval);
    }
  timeout_unref (timeout);
}

void
cwc_clock_time_timeout_free (CwcClockTimeTimeout *timeout)
{
  panel_return_if_fail (timeout != NULL);
  if (timeout->disposed)
    return;
  timeout->disposed = TRUE;
  timeout->restart = FALSE;
  if (timeout->timeout_id != 0)
    g_source_remove (timeout->timeout_id);
  timeout->timeout_id = 0;
  if (timeout->time_changed_id != 0)
    g_signal_handler_disconnect (timeout->time, timeout->time_changed_id);
  if (timeout->sleep_monitor != NULL)
    {
      g_signal_handlers_disconnect_by_data (timeout->sleep_monitor, timeout);
      g_object_unref (timeout->sleep_monitor);
    }
  g_object_unref (timeout->time);
  timeout_unref (timeout);
}

CwcClockTime *
cwc_clock_time_new (void)
{
  return g_object_new (CLOCK_TYPE_TIME, NULL);
}
