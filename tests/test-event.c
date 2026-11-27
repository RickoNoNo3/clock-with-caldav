/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "calendar/event.h"
#include "calendar/layout.h"
#include "calendar/revision.h"
#include "calendar/placement.h"
#include "calendar/alarm.h"
#include "backends/reminder-current.h"
#include "calendar/repeat.h"
#include "calendar/details.h"
#include "calendar/recurrence.h"
static void details(void) {
  g_autoptr(ICalComponent) component = i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:details\r\nDTSTART:20260301T090000Z\r\nDTEND:20260301T100000Z\r\nSTATUS;X-STATUS=keep:X-REVIEW\r\nCLASS;X-CLASS=keep:PRIVATE\r\nTRANSP;X-TIME=keep:OPAQUE\r\nPRIORITY;X-LEVEL=keep:0\r\nX-KEEP:payload\r\nEND:VEVENT\r\n");
  g_autoptr(GError) error = NULL;
  g_assert_true(cwc_detail_set(component, I_CAL_STATUS_PROPERTY, "X-REVIEW", &error)); g_assert_no_error(error);
  g_autofree gchar *original = i_cal_component_as_ical_string(component);
  g_assert_false(cwc_detail_set(component, I_CAL_PRIORITY_PROPERTY, "10", &error)); g_assert_nonnull(error); g_clear_error(&error);
  g_assert_false(cwc_detail_set(component, I_CAL_STATUS_PROPERTY, "COMPLETED", &error)); g_assert_nonnull(error); g_clear_error(&error);
  g_autofree gchar *unchanged = i_cal_component_as_ical_string(component); g_assert_cmpstr(original, ==, unchanged);
  g_assert_true(cwc_detail_set(component, I_CAL_STATUS_PROPERTY, "CONFIRMED", &error));
  g_assert_true(cwc_detail_set(component, I_CAL_CLASS_PROPERTY, "CONFIDENTIAL", &error));
  g_assert_true(cwc_detail_set(component, I_CAL_TRANSP_PROPERTY, "TRANSPARENT", &error));
  g_assert_true(cwc_detail_set(component, I_CAL_PRIORITY_PROPERTY, "9", &error)); g_assert_no_error(error);
  g_autofree gchar *text = i_cal_component_as_ical_string(component);
  g_assert_nonnull(strstr(text, "STATUS;X-STATUS=keep:CONFIRMED")); g_assert_nonnull(strstr(text, "CLASS;X-CLASS=keep:CONFIDENTIAL"));
  g_assert_nonnull(strstr(text, "TRANSP;X-TIME=keep:TRANSPARENT")); g_assert_nonnull(strstr(text, "PRIORITY;X-LEVEL=keep:9")); g_assert_nonnull(strstr(text, "X-KEEP:payload"));
  g_autoptr(ICalComponent) roundtrip = i_cal_component_new_from_string(text);
  g_assert_true(cwc_component_content_equal(component, roundtrip));
  for (gint priority = 0; priority <= 9; priority++) {
    gchar value[] = {(gchar)('0'+priority), 0}; g_assert_true(cwc_detail_set(component, I_CAL_PRIORITY_PROPERTY, value, &error));
    g_autofree gchar *read = cwc_detail_value(component, I_CAL_PRIORITY_PROPERTY); g_assert_cmpstr(read, ==, value);
  }
  g_assert_true(cwc_detail_set(component, I_CAL_PRIORITY_PROPERTY, "", &error)); g_assert_cmpint(i_cal_component_count_properties(component, I_CAL_PRIORITY_PROPERTY), ==, 0);
  g_autoptr(ICalProperty) extra = i_cal_property_new_status(I_CAL_STATUS_TENTATIVE); i_cal_component_add_property(component, extra);
  g_assert_null(cwc_detail_value(component, I_CAL_STATUS_PROPERTY));
  g_assert_true(cwc_detail_set(component, I_CAL_STATUS_PROPERTY, "CANCELLED", &error)); g_assert_cmpint(i_cal_component_count_properties(component, I_CAL_STATUS_PROPERTY), ==, 1);
}
static void extension_clones(void) {
  g_autoptr(ICalComponent) source = i_cal_component_new_from_string("BEGIN:VCALENDAR\r\nVERSION:2.0\r\nMETHOD:X-METHOD\r\nBEGIN:VEVENT\r\nUID:extension-clone\r\nDTSTART:20260301T090000Z\r\nDTEND:20260301T100000Z\r\nSTATUS;X-PARAM=keep:X-STATUS\r\nCLASS:X-CLASS\r\nTRANSP:X-TRANSP\r\nBEGIN:VALARM\r\nACTION:X-ACTION\r\nTRIGGER:-PT5M\r\nEND:VALARM\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n");
  g_autoptr(ICalProperty) version = i_cal_component_get_first_property(source, I_CAL_VERSION_PROPERTY);
  g_autoptr(ICalComponent) event = i_cal_component_get_first_component(source, I_CAL_VEVENT_COMPONENT);
  g_autoptr(ICalComponent) copy = cwc_component_clone(source);
  g_autofree gchar *text = i_cal_component_as_ical_string(copy);
  const gchar *values[] = {"METHOD:X-METHOD", "STATUS;X-PARAM=keep:X-STATUS", "CLASS:X-CLASS", "TRANSP:X-TRANSP", "ACTION:X-ACTION"};
  for (guint i = 0; i < G_N_ELEMENTS(values); i++) g_assert_nonnull(strstr(text, values[i]));
  g_autoptr(ICalProperty) current = i_cal_component_get_current_property(source);
  g_assert_true(i_cal_object_get_native(I_CAL_OBJECT(current)) == i_cal_object_get_native(I_CAL_OBJECT(version)));
  g_autoptr(ICalComponent) current_event = i_cal_component_get_current_component(source);
  g_assert_true(i_cal_object_get_native(I_CAL_OBJECT(current_event)) == i_cal_object_get_native(I_CAL_OBJECT(event)));
  g_assert_true(cwc_component_content_equal(source, copy));
}
static void repeat_presets(void) {
  g_autoptr(ICalComponent) base = i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:repeat-presets\r\nDTSTART:20260302T090000Z\r\nDTEND:20260302T100000Z\r\nRRULE;X-KEEP=rule;X-EVOLUTION-ENDDATE=old:FREQ=WEEKLY;INTERVAL=2;BYDAY=MO,WE;WKST=SU;COUNT=5\r\nRDATE:20260303T090000Z\r\nEXDATE:20260304T090000Z\r\nX-KEEP:payload\r\nEND:VEVENT\r\n");
  CwcRepeat spec; g_assert_true(cwc_repeat_read(base, NULL, &spec)); g_assert_cmpint(spec.frequency, ==, CWC_REPEAT_WEEKLY); g_assert_cmpuint(spec.weekdays, ==, 5); g_assert_cmpint(spec.week_start, ==, 6);
  g_autoptr(GError) error = NULL; g_autoptr(ICalComponent) same = cwc_repeat_apply(base, NULL, &spec, &error); g_assert_no_error(error); g_assert_true(cwc_component_content_equal(base, same));
  spec.frequency = CWC_REPEAT_DAILY; spec.interval = 1; spec.count = 3;
  g_autoptr(ICalComponent) daily = cwc_repeat_apply(base, NULL, &spec, &error); g_assert_no_error(error);
  g_autofree gchar *text = i_cal_component_as_ical_string(daily); g_assert_nonnull(strstr(text, "X-KEEP=rule")); g_assert_null(strstr(text, "X-EVOLUTION-ENDDATE")); g_assert_nonnull(strstr(text, "RDATE:")); g_assert_nonnull(strstr(text, "EXDATE:"));
  CwcRepeat parsed; g_assert_true(cwc_repeat_read(daily, NULL, &parsed)); g_assert_cmpint(parsed.frequency, ==, CWC_REPEAT_DAILY); g_assert_cmpint(parsed.count, ==, 3);
  spec.frequency = CWC_REPEAT_WEEKLY; spec.weekdays = 2;
  g_autoptr(ICalComponent) invalid = cwc_repeat_apply(base, NULL, &spec, &error); g_assert_null(invalid); g_assert_nonnull(error); g_clear_error(&error);
  spec.frequency = CWC_REPEAT_NONE; g_autoptr(ICalComponent) none = cwc_repeat_apply(base, NULL, &spec, &error); g_assert_no_error(error);
  g_assert_cmpint(i_cal_component_count_properties(none, I_CAL_RRULE_PROPERTY), ==, 0); g_assert_cmpint(i_cal_component_count_properties(none, I_CAL_RDATE_PROPERTY), ==, 1); g_assert_cmpint(i_cal_component_count_properties(none, I_CAL_EXDATE_PROPERTY), ==, 1);
  g_autoptr(ICalComponent) complex = i_cal_component_clone(base); g_assert_true(cwc_repeat_set_rule(complex, "FREQ=MONTHLY;BYDAY=MO,TU,WE,TH,FR;BYSETPOS=-1;COUNT=5", &error)); g_assert_no_error(error); g_assert_false(cwc_repeat_read(complex, NULL, &parsed));
  spec.frequency = CWC_REPEAT_CUSTOM; g_autoptr(ICalComponent) preserved = cwc_repeat_apply(complex, NULL, &spec, &error); g_assert_no_error(error); g_assert_true(cwc_component_content_equal(complex, preserved));
  g_assert_true(cwc_component_set_times(base, "2026-01-31 09:00:00", "2026-01-31 10:00:00", "UTC", FALSE, &error)); g_assert_no_error(error);
  cwc_repeat_default(base, &spec); spec.frequency = CWC_REPEAT_MONTHLY; spec.end = CWC_REPEAT_COUNT; spec.count = 4;
  const gchar *patterns[] = {"BYMONTHDAY=31", "BYDAY=5SA", "BYDAY=-1SA", "BYMONTHDAY=-1"};
  for (guint i = 0; i < G_N_ELEMENTS(patterns); i++) {
    spec.monthly = i; g_autoptr(ICalComponent) monthly = cwc_repeat_apply(base, NULL, &spec, &error); g_assert_no_error(error);
    g_autofree gchar *value = i_cal_component_as_ical_string(monthly); g_assert_nonnull(strstr(value, patterns[i])); g_assert_true(cwc_repeat_read(monthly, NULL, &parsed)); g_assert_cmpint(parsed.monthly, ==, i);
  }
  g_assert_true(cwc_component_set_times(base, "2028-02-29", "2028-03-01", "floating", TRUE, &error)); g_assert_no_error(error);
  spec.frequency = CWC_REPEAT_YEARLY; g_autoptr(ICalComponent) yearly = cwc_repeat_apply(base, NULL, &spec, &error); g_assert_no_error(error);
  g_autofree gchar *value = i_cal_component_as_ical_string(yearly); g_assert_nonnull(strstr(value, "BYMONTH=2")); g_assert_nonnull(strstr(value, "BYMONTHDAY=29"));
}
static void repeat_until(void) {
  g_autoptr(ICalComponent) base = i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:repeat-until\r\nDTSTART;TZID=America/New_York:20260301T090000\r\nDTEND;TZID=America/New_York:20260301T100000\r\nEND:VEVENT\r\n");
  CwcRepeat spec; cwc_repeat_default(base, &spec); spec.frequency = CWC_REPEAT_DAILY; spec.end = CWC_REPEAT_UNTIL; g_strlcpy(spec.until, "2026-03-08", sizeof(spec.until));
  g_autoptr(GError) error = NULL; g_autoptr(ICalComponent) result = cwc_repeat_apply(base, NULL, &spec, &error); g_assert_no_error(error);
  g_autofree gchar *text = i_cal_component_as_ical_string(result); g_assert_nonnull(strstr(text, "UNTIL=20260309T035959Z")); CwcRepeat parsed; g_assert_true(cwc_repeat_read(result, NULL, &parsed)); g_assert_cmpstr(parsed.until, ==, "2026-03-08");
  g_assert_true(cwc_repeat_set_rule(result, "FREQ=DAILY;UNTIL=20260308T125959Z", &error)); g_assert_no_error(error); g_assert_true(cwc_repeat_read(result, NULL, &parsed)); g_assert_cmpstr(parsed.until, ==, "2026-03-07");
  g_autoptr(ICalComponent) untouched = cwc_repeat_apply(result, NULL, &parsed, &error); g_assert_no_error(error); g_assert_true(cwc_component_content_equal(result, untouched));
  const gchar *invalid_dates[] = {"2026-02-30", "2026-02-28", "2026-3-08", "2026-03-0x"};
  for (guint i = 0; i < G_N_ELEMENTS(invalid_dates); i++) {
    g_strlcpy(spec.until, invalid_dates[i], sizeof(spec.until)); g_autoptr(ICalComponent) invalid = cwc_repeat_apply(base, NULL, &spec, &error); g_assert_null(invalid); g_assert_nonnull(error); g_clear_error(&error);
  }
  g_strlcpy(spec.until, "2026-03-08", sizeof(spec.until));
  g_assert_true(cwc_component_set_times(base, "2026-03-01 09:00:00", "2026-03-01 10:00:00", "floating", FALSE, &error)); g_assert_no_error(error);
  g_autoptr(ICalComponent) floating = cwc_repeat_apply(base, NULL, &spec, &error); g_assert_no_error(error); g_autofree gchar *floating_text = i_cal_component_as_ical_string(floating); g_assert_nonnull(strstr(floating_text, "UNTIL=20260308T235959")); g_assert_null(strstr(floating_text, "235959Z"));
  g_assert_true(cwc_component_set_times(base, "2026-03-01", "2026-03-02", "floating", TRUE, &error)); g_assert_no_error(error);
  g_autoptr(ICalComponent) all_day = cwc_repeat_apply(base, NULL, &spec, &error); g_assert_no_error(error); g_autofree gchar *all_day_text = i_cal_component_as_ical_string(all_day); g_assert_nonnull(strstr(all_day_text, "UNTIL=20260308")); g_assert_null(strstr(all_day_text, "UNTIL=20260308T"));
  g_autoptr(ICalComponent) definition = i_cal_component_new_from_string("BEGIN:VTIMEZONE\r\nTZID:Custom/Repeat\r\nBEGIN:STANDARD\r\nDTSTART:19700101T000000\r\nTZOFFSETFROM:+0545\r\nTZOFFSETTO:+0545\r\nEND:STANDARD\r\nEND:VTIMEZONE\r\n");
  ICalTimezone *zone = i_cal_timezone_new(); g_assert_true(i_cal_timezone_set_component(zone, definition));
  g_autoptr(ICalComponent) custom = i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:custom-repeat\r\nDTSTART;TZID=Custom/Repeat:20260301T090000\r\nDTEND;TZID=Custom/Repeat:20260301T100000\r\nEND:VEVENT\r\n");
  g_autoptr(ICalComponent) custom_result = cwc_repeat_apply(custom, zone, &spec, &error); g_assert_no_error(error); g_autofree gchar *custom_text = i_cal_component_as_ical_string(custom_result); g_assert_nonnull(strstr(custom_text, "UNTIL=20260308T181459Z")); g_assert_true(cwc_repeat_read(custom_result, zone, &parsed)); g_assert_cmpstr(parsed.until, ==, "2026-03-08"); g_object_unref(zone);
}
static void alarms(void) {
  g_autoptr(GError) error = NULL;
  g_autoptr(ICalComponent) base = i_cal_component_new_from_string("BEGIN:VALARM\r\nUID:stable-alarm\r\nACTION:DISPLAY\r\nTRIGGER;RELATED=END;X-TRIGGER=keep:-PT15M\r\nREPEAT:2\r\nDURATION:PT30S\r\nDESCRIPTION;LANGUAGE=zh-CN:会议\\n提醒\r\nX-ALARM:opaque\r\nEND:VALARM\r\n");
  g_autoptr(CwcAlarm) spec = cwc_alarm_read(base, &error); g_assert_no_error(error); g_assert_cmpint(spec->anchor, ==, CWC_ALARM_END); g_assert_cmpint(spec->offset, ==, -900); g_assert_cmpint(spec->repeat, ==, 2); g_assert_cmpint(spec->interval, ==, 30);
  g_autoptr(ICalComponent) same = cwc_alarm_write(base, spec, &error); g_assert_no_error(error); g_assert_true(cwc_component_content_equal(base, same));
  spec->offset = -2700; spec->repeat = 3; spec->interval = 60; g_free(spec->description); spec->description = g_strdup("Changed\n会议");
  g_autoptr(ICalComponent) changed = cwc_alarm_write(base, spec, &error); g_assert_no_error(error);
  g_autoptr(ICalComponent) returned = i_cal_component_clone(changed); e_cal_util_component_set_x_property(returned, "X-EVOLUTION-ALARM-UID", "backend-generated");
  g_assert_true(cwc_component_content_equal(changed, returned));
  i_cal_component_set_description(returned, "Changed externally"); g_assert_false(cwc_component_content_equal(changed, returned));
  g_autofree gchar *text = i_cal_component_as_ical_string(changed); g_assert_nonnull(strstr(text, "X-TRIGGER=keep")); g_assert_nonnull(strstr(text, "X-ALARM:opaque")); g_assert_nonnull(strstr(text, "LANGUAGE=zh-CN")); g_assert_nonnull(strstr(text, "UID:stable-alarm"));
  g_autoptr(ICalComponent) serialized=i_cal_component_new_from_string(text);
  g_autoptr(CwcAlarm) roundtrip=cwc_alarm_read(serialized,&error);g_assert_no_error(error);
  g_assert_cmpint(roundtrip->anchor,==,CWC_ALARM_END);g_assert_cmpint(roundtrip->offset,==,-2700);
  g_assert_cmpint(roundtrip->repeat,==,3);g_assert_cmpint(roundtrip->interval,==,60);
  g_assert_cmpstr(roundtrip->description,==,"Changed\n会议");g_assert_nonnull(strstr(text,"REPEAT:3"));
  spec->anchor = CWC_ALARM_ABSOLUTE; spec->absolute = g_strdup("2028-02-29 12:34:56"); spec->repeat = 0;
  g_autoptr(ICalComponent) absolute = cwc_alarm_write(changed, spec, &error); g_assert_no_error(error);
  g_autoptr(CwcAlarm) parsed = cwc_alarm_read(absolute, &error); g_assert_no_error(error); g_assert_cmpstr(parsed->absolute, ==, spec->absolute); g_assert_cmpint(parsed->anchor, ==, CWC_ALARM_ABSOLUTE);
  g_assert_cmpint(i_cal_component_count_properties(absolute, I_CAL_REPEAT_PROPERTY), ==, 0); g_assert_cmpint(i_cal_component_count_properties(absolute, I_CAL_DURATION_PROPERTY), ==, 0);
  g_free(spec->absolute); spec->absolute = g_strdup("2028-02-30 12:34:56");
  g_autoptr(ICalComponent) invalid = cwc_alarm_write(changed, spec, &error); g_assert_null(invalid); g_assert_nonnull(error); g_clear_error(&error);
  g_autoptr(CwcAlarm) unchanged = cwc_alarm_read(base, &error); g_assert_no_error(error); g_assert_cmpint(unchanged->offset, ==, -900);
  CwcAlarm zero = {.anchor=CWC_ALARM_START, .description="Immediate"};
  g_autoptr(ICalComponent) created = cwc_alarm_write(NULL, &zero, &error); g_assert_no_error(error); g_assert_nonnull(i_cal_component_get_uid(created));
  g_autoptr(CwcAlarm) now = cwc_alarm_read(created, &error); g_assert_no_error(error); g_assert_cmpint(now->offset, ==, 0);
  g_autoptr(ICalComponent) event = i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:alarm-confirmation\r\nDTSTART:20260301T090000Z\r\nDTEND:20260301T100000Z\r\nEND:VEVENT\r\n");
  i_cal_component_add_component(event, base); g_autoptr(ICalComponent) draft = i_cal_component_clone(event); i_cal_component_add_component(draft, created);
  g_autoptr(ICalComponent) server = i_cal_component_clone(draft); ICalComponent *child = i_cal_component_get_first_component(server, I_CAL_VALARM_COMPONENT);
  while (child) { e_cal_util_component_set_x_property(child, "X-EVOLUTION-ALARM-UID", "generated-id"); g_object_unref(child); child = i_cal_component_get_next_component(server, I_CAL_VALARM_COMPONENT); }
  g_assert_true(cwc_component_changes_applied(event, draft, server)); g_assert_false(cwc_component_changes_conflict(event, draft, server));
  g_autoptr(GPtrArray) family = g_ptr_array_new(); g_ptr_array_add(family, draft); g_autofree gchar *before_revision = cwc_family_revision(family);
  family->pdata[0] = server; g_autofree gchar *after_revision = cwc_family_revision(family); g_assert_cmpstr(before_revision, !=, after_revision);
  child = i_cal_component_get_first_component(server, I_CAL_VALARM_COMPONENT); i_cal_component_set_description(child, "External change"); g_object_unref(child);
  g_assert_false(cwc_component_changes_applied(event, draft, server));
  g_autoptr(ICalComponent) audio = i_cal_component_new_from_string("BEGIN:VALARM\r\nACTION:AUDIO\r\nTRIGGER:-P1D\r\nATTACH:https://example.org/sound.ogg\r\nEND:VALARM\r\n");
  g_assert_null(cwc_alarm_read(audio, &error)); g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
}
static void placement(void) {
  g_autoptr(ICalComponent) original = i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:placement\r\nDTSTART;TZID=America/New_York:20260307T090000\r\nDTEND;TZID=Europe/Berlin:20260307T160000\r\nRECURRENCE-ID:20260307T140000Z\r\nX-KEEP:payload\r\nBEGIN:VALARM\r\nACTION:DISPLAY\r\nTRIGGER:-PT15M\r\nDESCRIPTION:Reminder\r\nEND:VALARM\r\nEND:VEVENT\r\n");
  g_autoptr(GDateTime) from = g_date_time_new_utc(2026, 3, 7, 14, 0, 0), to = g_date_time_add_hours(from, 1);
  g_autoptr(CwcEvent) event = cwc_event_new("cal", original, g_date_time_to_unix(from), g_date_time_to_unix(to));
  g_autoptr(GTimeZone) display = g_time_zone_new_identifier("America/New_York");
  g_autoptr(GDateTime) date = g_date_time_new(display, 2026, 3, 8, 0, 0, 0); g_autoptr(GError) error = NULL;
  g_autoptr(ICalComponent) moved = cwc_event_place(event, date, CWC_PLACE_DATE, &error); g_assert_no_error(error);
  g_autofree gchar *start = cwc_component_time_text(moved, FALSE), *end = cwc_component_time_text(moved, TRUE);
  g_assert_cmpstr(start, ==, "2026-03-08 09:00:00"); g_assert_cmpstr(end, ==, "2026-03-08 15:00:00");
  g_autofree gchar *raw = i_cal_component_as_ical_string(moved); g_assert_nonnull(strstr(raw, "TZID=Europe/Berlin"));
  g_assert_nonnull(strstr(raw, "X-KEEP:payload")); g_assert_nonnull(strstr(raw, "RECURRENCE-ID:20260307T140000Z")); g_assert_nonnull(strstr(raw, "BEGIN:VALARM"));
  g_autoptr(GDateTime) target = g_date_time_new(display, 2026, 3, 7, 12, 30, 0);
  g_autoptr(ICalComponent) resized = cwc_event_place(event, target, CWC_PLACE_END, &error); g_assert_no_error(error);
  g_autofree gchar *resize_start = cwc_component_time_text(resized, FALSE), *resize_end = cwc_component_time_text(resized, TRUE);
  g_assert_cmpstr(resize_start, ==, "2026-03-07 09:00:00"); g_assert_cmpstr(resize_end, ==, "2026-03-07 18:30:00");
  g_autoptr(ICalComponent) invalid = cwc_event_place(event, from, CWC_PLACE_END, &error); g_assert_null(invalid); g_assert_nonnull(error); g_clear_error(&error);
  /* A cached server timezone remains usable after the source component is copied. */
  event->start_zone = i_cal_timezone_copy(i_cal_timezone_get_builtin_timezone("America/New_York"));
  event->end_zone = i_cal_timezone_copy(i_cal_timezone_get_builtin_timezone("Europe/Berlin"));
  g_autoptr(CwcEvent) copy = cwc_event_copy(event); cwc_event_free(g_steal_pointer(&event));
  g_autoptr(ICalComponent) cached = cwc_event_place(copy, date, CWC_PLACE_DATE, &error); g_assert_no_error(error); g_assert_true(cwc_component_content_equal(cached, moved));
  g_autoptr(ICalComponent) definition = i_cal_component_new_from_string("BEGIN:VTIMEZONE\r\nTZID:Custom/Offset\r\nBEGIN:STANDARD\r\nDTSTART:19700101T000000\r\nTZOFFSETFROM:+0545\r\nTZOFFSETTO:+0545\r\nEND:STANDARD\r\nEND:VTIMEZONE\r\n");
  ICalTimezone *custom = i_cal_timezone_new(); g_assert_true(i_cal_timezone_set_component(custom, definition));
  g_autoptr(ICalComponent) custom_event = i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:custom\r\nDTSTART;TZID=Custom/Offset:20260307T194500\r\nDTEND;TZID=Custom/Offset:20260307T204500\r\nEND:VEVENT\r\n");
  CwcEvent custom_model = {.component=custom_event, .start=g_date_time_to_unix(from), .end=g_date_time_to_unix(to), .start_zone=custom, .end_zone=custom};
  g_autoptr(CwcEvent) preserved = cwc_event_copy(&custom_model); g_object_unref(custom);
  g_autoptr(GDateTime) utc_target = g_date_time_new_utc(2026, 3, 8, 16, 0, 0);
  g_autoptr(ICalComponent) custom_result = cwc_event_place(preserved, utc_target, CWC_PLACE_MOVE, &error); g_assert_no_error(error);
  g_autofree gchar *custom_start = cwc_component_time_text(custom_result, FALSE), *custom_zone = cwc_component_timezone(custom_result);
  g_assert_cmpstr(custom_start, ==, "2026-03-08 21:45:00"); g_assert_cmpstr(custom_zone, ==, "Custom/Offset");
}
static void placement_all_day_and_floating(void) {
  g_autoptr(GError) error = NULL;
  g_autoptr(ICalComponent) original = i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:allday\r\nDTSTART;VALUE=DATE:20260307\r\nDTEND;VALUE=DATE:20260310\r\nEND:VEVENT\r\n");
  CwcEvent event = {.component=original, .all_day=TRUE};
  g_autoptr(GTimeZone) display = g_time_zone_new_identifier("America/New_York"); g_autoptr(GDateTime) date = g_date_time_new(display, 2026, 3, 8, 0, 0, 0);
  g_autoptr(ICalComponent) moved = cwc_event_place(&event, date, CWC_PLACE_MOVE, &error); g_assert_no_error(error);
  g_autofree gchar *raw = i_cal_component_as_ical_string(moved); g_assert_nonnull(strstr(raw, "DTEND;VALUE=DATE:20260311"));
  g_assert_null(strstr(raw, "TZID"));
  g_autoptr(ICalComponent) floating = i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:floating\r\nDTSTART:20260301T090000\r\nDURATION:PT2H\r\nEND:VEVENT\r\n");
  g_autoptr(GDateTime) start = g_date_time_new_local(2026, 3, 1, 9, 0, 0), end = g_date_time_add_hours(start, 2), target = g_date_time_add_days(start, 1);
  CwcEvent timed = {.component=floating, .start=g_date_time_to_unix(start), .end=g_date_time_to_unix(end)};
  g_autoptr(ICalComponent) result = cwc_event_place(&timed, target, CWC_PLACE_MOVE, &error); g_assert_no_error(error);
  g_autofree gchar *zone = cwc_component_timezone(result), *finish = cwc_component_time_text(result, TRUE);
  g_assert_cmpstr(zone, ==, "floating"); g_assert_cmpstr(finish, ==, "2026-03-02 11:00:00");
  g_assert_cmpint(i_cal_component_count_properties(result, I_CAL_DURATION_PROPERTY), ==, 0);
}
static void revisions_and_merge(void) {
  g_autoptr(ICalComponent) base = i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:merge\r\nDTSTART:20261119T090000Z\r\nDTEND:20261119T100000Z\r\nSUMMARY:Original\r\nLOCATION:Old room\r\nX-USER:old\r\nX-EVOLUTION-CALDAV-ETAG:old-tag\r\nEND:VEVENT\r\n");
  g_autoptr(ICalComponent) draft = i_cal_component_clone(base), current = i_cal_component_clone(base);
  i_cal_component_set_summary(draft, "My title");
  i_cal_component_set_location(current, "Server room");
  e_cal_util_component_set_x_property(current, "X-REMOTE", "keep-server-data");
  e_cal_util_component_set_x_property(current, "X-EVOLUTION-CALDAV-ETAG", "new-tag");
  e_cal_util_component_set_x_property(draft, "X-EVOLUTION-CALDAV-ETAG", "forged-tag");
  g_autoptr(ICalComponent) merged = cwc_component_merge_changes(base, draft, current);
  g_assert_false(cwc_component_changes_conflict(base, draft, current));
  g_assert_false(cwc_component_changes_applied(base, draft, current));
  g_assert_true(cwc_component_changes_applied(base, draft, merged));
  g_assert_cmpstr(i_cal_component_get_summary(merged), ==, "My title");
  g_assert_cmpstr(i_cal_component_get_location(merged), ==, "Server room");
  g_autofree gchar *raw = i_cal_component_as_ical_string(merged);
  g_assert_nonnull(strstr(raw, "X-REMOTE:keep-server-data")); g_assert_nonnull(strstr(raw, "X-EVOLUTION-CALDAV-ETAG:new-tag"));
  g_autoptr(GPtrArray) family = g_ptr_array_new(); g_ptr_array_add(family, base); g_ptr_array_add(family, current);
  g_autofree gchar *first = cwc_family_revision(family);
  family->pdata[0] = current; family->pdata[1] = base;
  g_autofree gchar *second = cwc_family_revision(family); g_assert_cmpstr(first, ==, second);
  i_cal_component_set_summary(current, "Changed again");
  g_assert_true(cwc_component_changes_conflict(base, draft, current));
  g_autofree gchar *third = cwc_family_revision(family); g_assert_cmpstr(first, !=, third);
  cwc_component_remove_properties(draft, I_CAL_DTEND_PROPERTY);
  ICalDuration *duration = cwc_ical_duration_new_seconds(7200); i_cal_component_set_duration(draft, duration); g_object_unref(duration);
  g_clear_object(&merged); merged = cwc_component_merge_changes(base, draft, current);
  g_assert_cmpuint(i_cal_component_count_properties(merged, I_CAL_DTEND_PROPERTY), ==, 0);
  g_assert_cmpuint(i_cal_component_count_properties(merged, I_CAL_DURATION_PROPERTY), ==, 1);
  g_autoptr(ICalComponent) alias = i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:zone\r\nDTSTART;TZID=/freeassociation.sourceforge.net/America/New_York:20260301T090000\r\nRRULE;X-EVOLUTION-ENDDATE=20260308T130000Z:FREQ=WEEKLY;COUNT=2\r\nX-CWC-OPERATION-ID:old\r\nEND:VEVENT\r\n");
  g_autoptr(ICalComponent) standard = i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:zone\r\nDTSTART;TZID=America/New_York:20260301T090000\r\nRRULE:FREQ=WEEKLY;COUNT=2\r\nX-CWC-OPERATION-ID:new\r\nEND:VEVENT\r\n");
  g_assert_true(cwc_component_content_equal(alias, standard));
}
static void utc_representation(void) {
  const gchar *forms[] = {"DTSTART;TZID=Etc/UTC:20260301T103000", "DTSTART;TZID=Etc/UTC:20260301T103000Z", "DTSTART;TZID=UTC:20260301T103000", "DTSTART:20260301T103000Z"};
  g_autoptr(ICalComponent) base = i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:utc-save\r\nDTSTART;TZID=Etc/UTC:20260301T090000\r\nEND:VEVENT\r\n");
  g_autoptr(ICalComponent) draft = NULL;
  for (guint i = 0; i < G_N_ELEMENTS(forms); i++) {
    g_autofree gchar *raw = g_strdup_printf("BEGIN:VEVENT\r\nUID:utc-save\r\n%s\r\nEND:VEVENT\r\n", forms[i]);
    g_autoptr(ICalComponent) current = i_cal_component_new_from_string(raw);
    if (!draft) draft = cwc_component_clone(current);
    g_assert_true(cwc_component_content_equal(draft, current));
    g_assert_true(cwc_component_changes_applied(base, draft, current));
    g_assert_false(cwc_component_changes_conflict(base, draft, current));
  }
  const gchar *different[] = {"DTSTART:20260301T113000Z", "DTSTART:20260301T103000", "DTSTART;TZID=Europe/London:20260301T103000", "DTSTART;TZID=Unknown/UTC:20260301T103000", "DTSTART;VALUE=DATE:20260301", "DTSTART;X-KEEP=value:20260301T103000Z"};
  for (guint i = 0; i < G_N_ELEMENTS(different); i++) {
    g_autofree gchar *raw = g_strdup_printf("BEGIN:VEVENT\r\nUID:utc-save\r\n%s\r\nEND:VEVENT\r\n", different[i]);
    g_autoptr(ICalComponent) current = i_cal_component_new_from_string(raw);
    g_assert_false(cwc_component_content_equal(draft, current));
    g_assert_false(cwc_component_changes_applied(base, draft, current));
    g_assert_true(cwc_component_changes_conflict(base, draft, current));
  }
}
static void layout(void) {
  g_autoptr(GArray) spans = g_array_new(FALSE, FALSE, sizeof(CwcSpan));
  CwcSpan input[] = {{100, 200, 0, 0, NULL}, {100, 300, 0, 0, NULL}, {200, 250, 0, 0, NULL}, {300, 400, 0, 0, NULL}};
  g_array_append_vals(spans, input, G_N_ELEMENTS(input)); cwc_layout_spans(spans);
  for (guint i = 0; i < 3; i++) g_assert_cmpuint(g_array_index(spans, CwcSpan, i).lanes, ==, 2);
  g_assert_cmpuint(g_array_index(spans, CwcSpan, 3).lanes, ==, 1);
  for (guint i = 0; i < spans->len; i++) for (guint j = i + 1; j < spans->len; j++) {
    CwcSpan a = g_array_index(spans, CwcSpan, i), b = g_array_index(spans, CwcSpan, j);
    if (a.start < b.end && b.start < a.end) g_assert_cmpuint(a.lane, !=, b.lane);
  }
}
static void intervals(void) {
  CwcEvent event = {.start = 100, .end = 200};
  g_assert_false(cwc_event_overlaps(&event, 200, 300));
  g_assert_false(cwc_event_overlaps(&event, 0, 100));
  g_assert_true(cwc_event_overlaps(&event, 150, 160));
  event.end = 100;
  g_assert_true(cwc_event_overlaps(&event, 100, 101));
}
static void dates(void) {
  g_autoptr(GDateTime) start = g_date_time_new_utc(2028, 2, 29, 0, 0, 0);
  g_autoptr(GDateTime) end = g_date_time_add_days(start, 1);
  g_autoptr(GError) error = NULL;
  g_autoptr(ICalComponent) comp = cwc_event_build("闰日", start, end, TRUE, &error);
  g_assert_no_error(error); g_assert_nonnull(comp);
  g_autoptr(ICalTime) dt = i_cal_component_get_dtend(comp);
  g_assert_true(i_cal_time_is_date(dt));
  g_assert_cmpint(i_cal_time_get_month(dt), ==, 3);
  g_assert_cmpint(i_cal_time_get_day(dt), ==, 1);
  g_autoptr(ICalComponent) bad = cwc_event_build("invalid", end, start, FALSE, &error);
  g_assert_null(bad); g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
}
static void roundtrip(void) {
  const char *ics = "BEGIN:VEVENT\r\nUID:fixture\r\nDTSTART:20261119T090000Z\r\nDTEND:20261119T100000Z\r\nSUMMARY:测试🗓\r\nX-PRIVATE:keep-me\r\nRRULE:FREQ=WEEKLY;COUNT=3\r\nEXDATE:20261126T090000Z\r\nBEGIN:VALARM\r\nACTION:DISPLAY\r\nTRIGGER:-PT10M\r\nDESCRIPTION:Reminder\r\nEND:VALARM\r\nEND:VEVENT\r\n";
  g_autoptr(ICalComponent) comp = i_cal_component_new_from_string(ics);
  i_cal_component_set_summary(comp, "Changed");
  g_autofree gchar *text = i_cal_component_as_ical_string(comp);
  g_assert_nonnull(strstr(text, "X-PRIVATE:keep-me"));
  g_assert_nonnull(strstr(text, "RRULE:FREQ=WEEKLY;COUNT=3"));
  g_assert_nonnull(strstr(text, "EXDATE:"));
  g_assert_nonnull(strstr(text, "BEGIN:VALARM"));
}
static void timezone_fields(void) {
  g_autoptr(ICalComponent) comp = i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:wall-time\r\nDTSTART;TZID=America/New_York:20260301T090000\r\nDURATION:PT1H\r\nX-KEEP:stable\r\nEND:VEVENT\r\n");
  g_autoptr(GError) error = NULL;
  g_assert_true(cwc_component_set_times(comp, "2026-03-08 09:00:00", "2026-03-08 10:00:00", "America/New_York", FALSE, &error)); g_assert_no_error(error);
  g_autofree gchar *raw = i_cal_component_as_ical_string(comp);
  g_assert_nonnull(strstr(raw, "DTSTART;TZID=America/New_York:20260308T090000"));
  g_assert_nonnull(strstr(raw, "X-KEEP:stable")); g_assert_null(strstr(raw, "DURATION:"));
  g_assert_false(cwc_component_set_times(comp, "2026-02-30 09:00:00", "2026-03-08 10:00:00", "America/New_York", FALSE, &error));
  g_assert_nonnull(error); g_clear_error(&error);
  g_autofree gchar *unchanged = i_cal_component_as_ical_string(comp); g_assert_cmpstr(raw, ==, unchanged);
  g_assert_true(cwc_component_set_times(comp, "2026-03-08 09:00:00", "2026-03-08 10:00:00", "floating", FALSE, &error)); g_assert_no_error(error);
  g_autofree gchar *zone = cwc_component_timezone(comp); g_assert_cmpstr(zone, ==, "floating");
  g_assert_true(cwc_component_set_times(comp, "2026-03-08", "2026-03-09", "floating", TRUE, &error)); g_assert_no_error(error);
  g_autoptr(ICalTime) start = i_cal_component_get_dtstart(comp); g_assert_true(i_cal_time_is_date(start));
  g_clear_pointer(&raw, g_free); raw = i_cal_component_as_ical_string(comp); g_assert_null(strstr(raw, "TZID="));
  g_assert_false(cwc_component_set_times(comp, "2026-03-08 junk", "2026-03-09", "floating", TRUE, &error)); g_assert_nonnull(error);
}
static void category_wire(void) {
  g_autoptr(ICalComponent) component = i_cal_component_new_from_string("BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:wire-test\r\nCATEGORIES;X-NOTE=\"uri:with,comma\":literal\\,comma\r\nCATEGORIES;LANGUAGE=zh:研究\\nA\r\nCATEGORIES:first,second\r\nBEGIN:VALARM\r\nACTION:DISPLAY\r\nTRIGGER:-PT5M\r\nDESCRIPTION:Reminder\r\nCATEGORIES:nested\\,value\r\nEND:VALARM\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n");
  g_autoptr(ICalComponent) event = i_cal_component_get_first_component(component, I_CAL_VEVENT_COMPONENT);
  g_autoptr(ICalProperty) cursor = i_cal_component_get_first_property(event, I_CAL_CATEGORIES_PROPERTY);
  g_autofree gchar *wire = cwc_component_serialize(component); g_test_message("Category wire: %s", wire); g_assert_nonnull(strstr(wire, "literal\\,comma"));
  g_assert_nonnull(strstr(wire, "X-NOTE=\"uri:with,comma\"")); g_assert_nonnull(strstr(wire, "nested\\,value"));
  g_autoptr(ICalProperty) after = i_cal_component_get_current_property(event); g_assert_true(i_cal_object_get_native(I_CAL_OBJECT(cursor)) == i_cal_object_get_native(I_CAL_OBJECT(after)));
  g_autoptr(ICalComponent) restored = i_cal_component_new_from_string(wire); g_assert_cmpint(i_cal_component_count_errors(restored), ==, 0);
  g_autofree gchar *again = cwc_component_serialize(restored); g_assert_cmpstr(wire, ==, again);
  g_autoptr(ICalComponent) read = i_cal_component_get_first_component(restored, I_CAL_VEVENT_COMPONENT); g_assert_cmpint(i_cal_component_count_properties(read, I_CAL_CATEGORIES_PROPERTY), ==, 4);
  g_autoptr(ICalProperty) literal = i_cal_component_get_first_property(read, I_CAL_CATEGORIES_PROPERTY); g_assert_cmpstr(i_cal_property_get_categories(literal), ==, "literal,comma");
  g_autoptr(ICalComponent) distinct = i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:wire-test\r\nCATEGORIES:literal,comma\r\nEND:VEVENT\r\n");
  g_autoptr(ICalComponent) single = i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:wire-test\r\nCATEGORIES:literal\\,comma\r\nEND:VEVENT\r\n");
  g_assert_false(cwc_component_content_equal(single, distinct));
  GString *long_value = g_string_new("comma,slash\\semi;line\n");
  for (guint i = 0; i < 80; i++) g_string_append(long_value, "中文🗓");
  i_cal_property_set_categories(literal, long_value->str);
  g_clear_pointer(&wire, g_free); wire = cwc_component_serialize(restored); g_assert_true(g_utf8_validate(wire, -1, NULL));
  g_auto(GStrv) lines = g_strsplit(wire, "\r\n", -1);
  for (guint i = 0; lines[i]; i++) { g_assert_cmpuint(strlen(lines[i]), <=, 75); g_assert_true(g_utf8_validate(lines[i], -1, NULL)); }
  g_clear_object(&component); component = i_cal_component_new_from_string(wire); g_assert_cmpint(i_cal_component_count_errors(component), ==, 0);
  g_clear_object(&event); event = i_cal_component_get_first_component(component, I_CAL_VEVENT_COMPONENT);
  g_clear_object(&cursor); cursor = i_cal_component_get_first_property(event, I_CAL_CATEGORIES_PROPERTY);
  g_assert_cmpstr(i_cal_property_get_categories(cursor), ==, long_value->str); g_string_free(long_value, TRUE);
}
static void timezone_wall_values(void) {
  ICalTimezone *ny=i_cal_timezone_get_builtin_timezone("America/New_York");
  const gchar *values[]={"20261101T013000","20260308T023000","20260101T090000","20261101T063000Z"};
  const gchar *expected[]={"2026-11-01 05:30:00","2026-03-08 07:30:00","2026-01-01 14:00:00","2026-11-01 06:30:00"};
  for(guint i=0;i<G_N_ELEMENTS(values);i++) {
    g_autoptr(ICalTime) value=i_cal_time_new_from_string(values[i]);g_autofree gchar *before=i_cal_time_as_ical_string(value);
    g_autoptr(GDateTime) utc=g_date_time_new_from_unix_utc(cwc_time_as_unix(value,ny));g_autofree gchar *actual=g_date_time_format(utc,"%Y-%m-%d %H:%M:%S");g_assert_cmpstr(actual,==,expected[i]);
    g_autofree gchar *after=i_cal_time_as_ical_string(value);g_assert_cmpstr(after,==,before);
  }
  g_autoptr(ICalComponent) definition=i_cal_component_new_from_string("BEGIN:VTIMEZONE\r\nTZID:Test/Shift\r\nBEGIN:DAYLIGHT\r\nDTSTART:20260329T020000\r\nTZOFFSETFROM:+0200\r\nTZOFFSETTO:+0300\r\nEND:DAYLIGHT\r\nBEGIN:STANDARD\r\nDTSTART:20261025T030000\r\nTZOFFSETFROM:+0300\r\nTZOFFSETTO:+0200\r\nEND:STANDARD\r\nEND:VTIMEZONE\r\n");
  g_autoptr(GObject) custom_owner=G_OBJECT(i_cal_timezone_new());ICalTimezone *custom=(ICalTimezone *)custom_owner;g_assert_true(i_cal_timezone_set_component(custom,definition));
  const gchar *walls[]={"20261025T023000","20260329T023000"};const gchar *times[]={"2026-10-24 23:30:00","2026-03-29 00:30:00"};
  for(guint i=0;i<2;i++) {g_autoptr(ICalTime) value=i_cal_time_new_from_string(walls[i]);g_autoptr(GDateTime) utc=g_date_time_new_from_unix_utc(cwc_time_as_unix(value,custom));g_autofree gchar *actual=g_date_time_format(utc,"%Y-%m-%d %H:%M:%S");g_assert_cmpstr(actual,==,times[i]);}
}
static void timezone_second_occurrence(void) {
  ICalTimezone *ny=i_cal_timezone_get_builtin_timezone("America/New_York");g_autoptr(GDateTime) first=g_date_time_new_utc(2026,11,1,5,30,0),second=g_date_time_new_utc(2026,11,1,6,30,0);
  g_autoptr(ICalTime) a=cwc_time_from_unix(g_date_time_to_unix(first),FALSE,ny),b=cwc_time_from_unix(g_date_time_to_unix(second),FALSE,ny);
  g_assert_false(i_cal_time_is_utc(a));g_assert_true(i_cal_time_is_utc(b));g_assert_cmpint(cwc_time_as_unix(a,ny),==,g_date_time_to_unix(first));g_assert_cmpint(cwc_time_as_unix(b,ny),==,g_date_time_to_unix(second));
  g_autoptr(GObject) hour_owner=G_OBJECT(i_cal_duration_new_from_string("PT1H"));ICalDuration *hour=(ICalDuration *)hour_owner;gint64 end=0;g_assert_true(cwc_recurrence_duration_end(g_date_time_to_unix(second),ny,hour,&end));g_assert_cmpint(end,==,g_date_time_to_unix(second)+3600);
}
static void recurrence_repeated_clock(void) {
  g_autoptr(ICalComponent) component=i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:repeated-clock\r\nDTSTART;TZID=America/New_York:20261031T013000\r\nDTEND;TZID=America/New_York:20261031T020000\r\nRRULE:FREQ=DAILY;COUNT=3\r\nEND:VEVENT\r\n");
  g_autoptr(GPtrArray) components=g_ptr_array_new();g_ptr_array_add(components,component);
  g_autoptr(GPtrArray) events=g_ptr_array_new_with_free_func((GDestroyNotify)cwc_event_free);g_autoptr(GError) error=NULL;
  g_autoptr(GDateTime) from=g_date_time_new_utc(2026,10,31,0,0,0),to=g_date_time_new_utc(2026,11,3,0,0,0);
  g_assert_true(cwc_recurrence_expand_with_zones(NULL,NULL,components,g_date_time_to_unix(from),g_date_time_to_unix(to),events,NULL,&error));g_assert_no_error(error);g_assert_cmpuint(events->len,==,3);
  const gchar *starts[]={"2026-10-31 05:30:00","2026-11-01 05:30:00","2026-11-02 06:30:00"};
  for(guint i=0;i<3;i++) {CwcEvent *event=events->pdata[i];g_autoptr(GDateTime) utc=g_date_time_new_from_unix_utc(event->start);g_autofree gchar *text=g_date_time_format(utc,"%Y-%m-%d %H:%M:%S");g_assert_cmpstr(text,==,starts[i]);g_assert_cmpint(event->end-event->start,==,1800);g_assert_true(cwc_component_validate(event->component,&error));g_assert_no_error(error);}
  CwcEvent *fold=events->pdata[1];g_autofree gchar *rid=cwc_component_rid(fold->component);g_assert_cmpstr(rid,==,"20261101T053000Z");g_autoptr(ICalTime) end=i_cal_component_get_dtend(fold->component);g_assert_true(i_cal_time_is_utc(end));g_assert_cmpint(cwc_time_as_unix(end,fold->end_zone),==,fold->end);
}
static void independent_time_zones(void) {
  g_autoptr(ICalComponent) comp=i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:independent-zones\r\nDTSTART;TZID=America/New_York;X-START=keep:20261101T013000\r\nDTEND;X-END=keep:20261101T060000Z\r\nEND:VEVENT\r\n");
  g_autoptr(GError) error=NULL;
  g_assert_true(cwc_component_set_zoned_times(comp,"2026-11-01 01:30:00","2026-11-01 06:15:00","America/New_York","UTC",FALSE,NULL,NULL,&error));g_assert_no_error(error);
  g_autofree gchar *end_zone=cwc_component_end_timezone(comp);g_assert_cmpstr(end_zone,==,"UTC");
  g_autoptr(ICalTime) start=i_cal_component_get_dtstart(comp),end=i_cal_component_get_dtend(comp);
  ICalTimezone *ny=i_cal_timezone_get_builtin_timezone("America/New_York");g_assert_cmpint(cwc_time_as_unix(end,NULL)-cwc_time_as_unix(start,ny),==,2700);
  g_autofree gchar *wire=i_cal_component_as_ical_string(comp);g_assert_nonnull(strstr(wire,"X-START=keep"));g_assert_nonnull(strstr(wire,"X-END=keep"));
  g_assert_false(cwc_component_set_zoned_times(comp,"2026-11-01 01:30:00","2026-11-01 05:00:00","America/New_York","UTC",FALSE,NULL,NULL,&error));g_assert_nonnull(error);g_clear_error(&error);
  g_autofree gchar *unchanged=i_cal_component_as_ical_string(comp);g_assert_cmpstr(unchanged,==,wire);
  g_assert_false(cwc_component_set_zoned_times(comp,"2026-11-01 01:30:00","2026-11-01 06:00:00","America/New_York","Invalid/Zone",FALSE,NULL,NULL,&error));g_assert_nonnull(error);g_clear_error(&error);
  g_assert_true(cwc_component_set_zoned_times(comp,"2026-11-01 01:30:00","2026-11-01 13:45:00","America/New_York","Asia/Singapore",FALSE,NULL,NULL,&error));g_assert_no_error(error);
  g_autoptr(ICalComponent) definition=i_cal_component_new_from_string("BEGIN:VTIMEZONE\r\nTZID:Test/End\r\nBEGIN:STANDARD\r\nDTSTART:19700101T000000\r\nTZOFFSETFROM:+0800\r\nTZOFFSETTO:+0800\r\nEND:STANDARD\r\nEND:VTIMEZONE\r\n");
  g_autoptr(GObject) zone_owner=G_OBJECT(i_cal_timezone_new());ICalTimezone *custom=(ICalTimezone *)zone_owner;g_assert_true(i_cal_timezone_set_component(custom,definition));
  g_assert_true(cwc_component_set_zoned_times(comp,"2026-11-01 01:30:00","2026-11-01 13:45:00","America/New_York","Test/End",FALSE,ny,custom,&error));g_assert_no_error(error);
  g_assert_true(cwc_component_set_zoned_times(comp,"2026-11-01 13:30:00","2026-11-01 13:45:00","Test/End","Test/End",FALSE,ny,custom,&error));g_assert_no_error(error);
  g_autofree gchar *custom_wire=i_cal_component_as_ical_string(comp);
  g_assert_false(cwc_component_set_zoned_times(comp,"2026-11-01 01:30:00","2026-11-01 14:00:00","America/New_York","Test/End",FALSE,NULL,NULL,&error));g_assert_nonnull(error);g_clear_error(&error);
  g_autofree gchar *custom_unchanged=i_cal_component_as_ical_string(comp);g_assert_cmpstr(custom_wire,==,custom_unchanged);
  g_assert_true(cwc_component_set_zoned_times(comp,"2026-11-01","2026-11-02","UTC","Asia/Singapore",TRUE,NULL,NULL,&error));g_assert_no_error(error);
  g_autoptr(ICalTime) date=i_cal_component_get_dtstart(comp);g_assert_true(i_cal_time_is_date(date));g_autofree gchar *date_wire=i_cal_component_as_ical_string(comp);g_assert_null(strstr(date_wire,"TZID="));g_assert_nonnull(strstr(date_wire,"VALUE=DATE"));
  g_assert_true(cwc_component_set_zoned_times(comp,"2026-11-01 06:30:00","2026-11-01 07:00:00","UTC","UTC",FALSE,NULL,NULL,&error));g_assert_no_error(error);
  g_autofree gchar *timed_wire=i_cal_component_as_ical_string(comp);g_assert_null(strstr(timed_wire,"VALUE=DATE"));g_assert_nonnull(strstr(timed_wire,"X-START=keep"));
}
static void selected_instants(void) {
  const gchar *starts[]={"2026-11-01T05:30:00Z","2026-11-01T06:30:00Z","2026-11-01T05:45:00Z","2026-11-01T06:30:00Z","2026-03-01T10:00:00Z","2026-03-02T04:30:00Z","2026-03-08T06:45:00Z","2026-03-01T10:00:00Z"};
  const gchar *ends[]={"2026-11-01T05:45:00Z","2026-11-01T06:45:00Z","2026-11-01T06:15:00Z","2026-11-01T07:15:00Z","2026-03-01T11:00:00Z","2026-03-02T05:00:00Z","2026-03-08T07:15:00Z","2026-03-01T11:00:00Z"};
  const gchar *zones[]={"America/New_York","America/New_York","America/New_York","America/New_York","Asia/Singapore","America/New_York","America/New_York","+05:45"};
  const gchar *end_zones[]={"America/New_York","America/New_York","America/New_York","America/New_York","UTC","Europe/Berlin","America/New_York","+08:00"};
  for(guint i=0;i<G_N_ELEMENTS(starts);i++) {
    g_autoptr(GDateTime) first=g_date_time_new_from_iso8601(starts[i],NULL),last=g_date_time_new_from_iso8601(ends[i],NULL);
    g_autoptr(GTimeZone) a=g_time_zone_new_identifier(zones[i]),b=g_time_zone_new_identifier(end_zones[i]);g_assert_nonnull(a);g_assert_nonnull(b);
    g_autoptr(GDateTime) from=g_date_time_to_timezone(first,a),to=g_date_time_to_timezone(last,b);g_autoptr(GError) error=NULL;
    g_autoptr(ICalComponent) comp=cwc_event_build("Selected instant",from,to,FALSE,&error);g_assert_no_error(error);g_assert_nonnull(comp);
    g_autofree gchar *text=i_cal_component_as_ical_string(comp);g_autoptr(ICalComponent) parsed=i_cal_component_new_from_string(text);
    g_autoptr(ICalTime) start=i_cal_component_get_dtstart(parsed),end=i_cal_component_get_dtend(parsed);
    ICalTimezone *start_zone=i_cal_timezone_get_builtin_timezone(zones[i]),*end_zone=i_cal_timezone_get_builtin_timezone(end_zones[i]);
    g_test_message("Selected instants %u: %s to %s",i,zones[i],end_zones[i]);
    g_assert_cmpint(cwc_time_as_unix(start,start_zone),==,g_date_time_to_unix(first));g_assert_cmpint(cwc_time_as_unix(end,end_zone),==,g_date_time_to_unix(last));
    if(i==1 || i==3 || i==7) {g_assert_true(i_cal_time_is_utc(start));g_assert_nonnull(strstr(text,"DTSTART:"));}
    if(i==1 || i==2 || i==7) g_assert_true(i_cal_time_is_utc(end));
    if(i==1) {g_assert_nonnull(strstr(text,"DTSTART:20261101T063000Z"));g_assert_nonnull(strstr(text,"DTEND:20261101T064500Z"));}
    if(i==2) {g_assert_nonnull(strstr(text,"DTEND:20261101T061500Z"));g_assert_nonnull(strstr(text,"TZID=America/New_York"));}
    if(i==4) {g_autofree gchar *id=cwc_component_end_timezone(parsed);g_assert_cmpstr(id,==,"UTC");}
    if(i==5) {g_autofree gchar *id=cwc_component_end_timezone(parsed);g_assert_cmpstr(id,==,"Europe/Berlin");}
  }
  g_autoptr(GTimeZone) sg=g_time_zone_new_identifier("Asia/Singapore"),ny=g_time_zone_new_identifier("America/New_York");
  g_autoptr(GDateTime) from=g_date_time_new(sg,2026,12,31,0,0,0),to=g_date_time_new(ny,2027,1,2,0,0,0);g_autoptr(GError) error=NULL;
  g_autoptr(ICalComponent) date=cwc_event_build("Selected dates",from,to,TRUE,&error);g_assert_no_error(error);g_autofree gchar *wire=i_cal_component_as_ical_string(date);
  g_assert_nonnull(strstr(wire,"DTSTART;VALUE=DATE:20261231"));g_assert_nonnull(strstr(wire,"DTEND;VALUE=DATE:20270102"));g_assert_null(strstr(wire,"TZID="));
  g_autoptr(ICalComponent) invalid=cwc_event_build("Reverse instant",to,from,FALSE,&error);g_assert_null(invalid);g_assert_nonnull(error);
}
static void day_pieces(void) {
  const gchar *zones[]={"America/New_York","America/New_York","Australia/Lord_Howe","America/Sao_Paulo","Pacific/Apia"};
  const guint years[]={2026,2026,2026,2018,2011},months[]={11,3,4,11,12},days[]={1,8,5,4,30};
  const gchar *starts[]={"2026-11-01T05:30:00Z","2026-03-08T06:30:00Z","2026-04-04T14:45:00Z","2018-11-04T02:00:00Z","2011-12-29T00:00:00Z"};
  const gchar *ends[]={"2026-11-01T06:15:00Z","2026-03-08T07:30:00Z","2026-04-04T15:10:00Z","2018-11-05T03:00:00Z","2012-01-01T00:00:00Z"};
  const guint counts[]={2,2,2,1,0};const gint minutes[][4]={{90,120,60,75},{90,120,180,210},{105,120,90,100},{60,1440,0,0},{0,0,0,0}};
  for(guint i=0;i<G_N_ELEMENTS(zones);i++) {
    g_autoptr(GTimeZone) zone=g_time_zone_new_identifier(zones[i]);GDate date;g_date_clear(&date,1);g_date_set_dmy(&date,days[i],months[i],years[i]);
    g_autoptr(GDateTime) from=g_date_time_new_from_iso8601(starts[i],NULL),to=g_date_time_new_from_iso8601(ends[i],NULL);
    g_autoptr(GArray) pieces=cwc_layout_day_pieces(zone,&date,g_date_time_to_unix(from),g_date_time_to_unix(to));g_assert_cmpuint(pieces->len,==,counts[i]);
    for(guint j=0;j<pieces->len;j++) {CwcDayPiece piece=g_array_index(pieces,CwcDayPiece,j);g_assert_cmpfloat(piece.minute,==,minutes[i][j*2]);g_assert_cmpfloat(piece.end_minute,==,minutes[i][j*2+1]);g_assert_cmpint(piece.end,>=,piece.start);}
    if(i<3) {CwcDayPiece a=g_array_index(pieces,CwcDayPiece,0),b=g_array_index(pieces,CwcDayPiece,1);g_assert_true(a.after);g_assert_true(b.before);g_assert_cmpint(a.end,==,b.start);g_assert_cmpint(a.offset,!=,b.offset);}
  }
  g_autoptr(GTimeZone) ny=g_time_zone_new_identifier("America/New_York");GDate date;g_date_clear(&date,1);g_date_set_dmy(&date,1,11,2026);
  g_autoptr(GDateTime) first=cwc_layout_wall_time(ny,&date,90,0,FALSE),second=cwc_layout_wall_time(ny,&date,90,-18000,TRUE);g_assert_cmpint(g_date_time_to_unix(second)-g_date_time_to_unix(first),==,3600);
  g_date_set_dmy(&date,8,3,2026);g_autoptr(GDateTime) gap=cwc_layout_wall_time(ny,&date,150,0,FALSE);g_assert_cmpint(g_date_time_get_hour(gap),==,3);g_assert_cmpint(g_date_time_get_minute(gap),==,0);
  g_autoptr(GTimeZone) utc=g_time_zone_new_utc();g_date_set_dmy(&date,1,3,2026);g_autoptr(GDateTime) instant=g_date_time_new_utc(2026,3,1,0,0,0);g_autoptr(GArray) zero=cwc_layout_day_pieces(utc,&date,g_date_time_to_unix(instant),g_date_time_to_unix(instant));g_assert_cmpuint(zero->len,==,1);
}
static void calendar_date_membership(void) {
  g_autoptr(GTimeZone) apia=g_time_zone_new("Pacific/Apia"),utc=g_time_zone_new_utc(),sao=g_time_zone_new("America/Sao_Paulo");
  g_autoptr(ICalComponent) component=i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:skipped-date\r\nDTSTART;VALUE=DATE:20111230\r\nDTEND;VALUE=DATE:20111231\r\nEND:VEVENT\r\n");
  g_autoptr(CwcEvent) event=cwc_event_new("test",component,1325239200,1325239200);
  GDate date,start,end;g_date_clear(&date,1);g_date_set_dmy(&date,30,12,2011);
  g_assert_true(cwc_event_date_range(event,&start,&end));g_assert_cmpuint(g_date_get_day(&start),==,30);g_assert_cmpuint(g_date_get_day(&end),==,31);
  g_assert_true(cwc_event_on_date(event,&date,apia));g_assert_true(cwc_event_on_date(event,&date,utc));
  g_date_add_days(&date,1);g_assert_false(cwc_event_on_date(event,&date,apia));
  cwc_component_remove_properties(component,I_CAL_DTEND_PROPERTY);
  g_autoptr(CwcEvent) implicit=cwc_event_new("test",component,0,0);
  g_assert_true(cwc_event_date_range(implicit,&start,&end));g_assert_cmpuint(g_date_get_day(&end),==,31);
  g_autoptr(ICalProperty) duration=i_cal_property_new_from_string("DURATION:P1W");i_cal_component_add_property(component,duration);
  g_autoptr(CwcEvent) week=cwc_event_new("test",component,0,0);
  g_assert_true(cwc_event_date_range(week,&start,&end));g_assert_cmpuint(g_date_get_day(&end),==,6);g_assert_cmpuint(g_date_get_month(&end),==,1);g_assert_cmpuint(g_date_get_year(&end),==,2012);
  g_autoptr(ICalComponent) timed=i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:midnight\r\nDTSTART:20181105T021500Z\r\nDTEND:20181105T024500Z\r\nEND:VEVENT\r\n");
  g_autoptr(GDateTime) a=g_date_time_new_from_iso8601("2018-11-05T02:15:00Z",NULL),b=g_date_time_add_minutes(a,30);
  g_autoptr(CwcEvent) appointment=cwc_event_new("test",timed,g_date_time_to_unix(a),g_date_time_to_unix(b));
  g_date_set_dmy(&date,4,11,2018);g_assert_false(cwc_event_on_date(appointment,&date,sao));
  g_date_add_days(&date,1);g_assert_true(cwc_event_on_date(appointment,&date,sao));
  appointment->start=appointment->end=1325239200;g_date_set_dmy(&date,30,12,2011);g_assert_false(cwc_event_on_date(appointment,&date,apia));
  g_date_add_days(&date,1);g_assert_true(cwc_event_on_date(appointment,&date,apia));
}
static ICalTimezone *default_alarm_zone(const gchar *id,gpointer data G_GNUC_UNUSED,GCancellable *cancel G_GNUC_UNUSED,GError **error G_GNUC_UNUSED) {
  return i_cal_timezone_get_builtin_timezone(id);
}
static void default_alarm_dates(void) {
  ICalTimezone *zone=i_cal_timezone_get_builtin_timezone("America/New_York");g_assert_nonnull(zone);
  const gchar *dates[]={"20260307","20261031"},*ends[]={"20260308","20261101"};
  g_autoptr(GTimeZone) local=g_time_zone_new_identifier("America/New_York");
  for(guint n=0;n<2;n++) {
    g_autofree gchar *text=g_strdup_printf("BEGIN:VEVENT\r\nUID:default-alarm-%u\r\nSUMMARY:Morning reminder\r\nDTSTART;VALUE=DATE:%s\r\nDTEND;VALUE=DATE:%s\r\nRRULE:FREQ=DAILY;COUNT=3\r\nEND:VEVENT\r\n",n,dates[n],ends[n]);
    g_autoptr(ICalComponent) event=i_cal_component_new_from_string(text),alarm=cwc_alarm_default(TRUE,15,9*60);g_assert_nonnull(alarm);i_cal_component_add_component(event,alarm);
    ECalComponent *comp=e_cal_component_new_from_icalcomponent(cwc_component_clone(event));ECalComponentAlarmAction omit[]={-1};
    g_autoptr(GDateTime) from=g_date_time_new_utc(2026,n ? 10:3,n ? 30:6,0,0,0),to=g_date_time_add_days(from,6);
    ECalComponentAlarms *alarms=e_cal_util_generate_alarms_for_comp(comp,g_date_time_to_unix(from),g_date_time_to_unix(to),omit,default_alarm_zone,NULL,zone);g_assert_nonnull(alarms);
    GSList *instances=e_cal_component_alarms_get_instances(alarms);g_assert_cmpuint(g_slist_length(instances),==,3);
    for(GSList *it=instances;it;it=it->next) {
      EReminderData *data=e_reminder_data_new("test",comp,it->data);gint64 at=0;
      g_assert_true(cwc_reminder_local_time(data,zone,&at));e_reminder_data_free(data);
      g_autoptr(GDateTime) utc=g_date_time_new_from_unix_utc(at),time=g_date_time_to_timezone(utc,local);
      g_assert_cmpint(g_date_time_get_hour(time),==,9);g_assert_cmpint(g_date_time_get_minute(time),==,0);
    }
    e_cal_component_alarms_free(alarms);g_object_unref(comp);
  }
}
int main(int argc, char **argv) {
  g_test_init(&argc, &argv, NULL);
  g_test_add_func("/layout/day-pieces-and-wall-time",day_pieces);
  g_test_add_func("/event/selected-instants",selected_instants);
  g_test_add_func("/event/independent-time-zones",independent_time_zones);
  g_test_add_func("/event/categories-text-folding-and-boundaries", category_wire);
  g_test_add_func("/event/half-open-intervals", intervals);
  g_test_add_func("/event/details-and-parameter-preservation", details);
  g_test_add_func("/event/extension-enumerations-and-clone-cursors", extension_clones);
  g_test_add_func("/event/leap-day-and-exclusive-end", dates);
  g_test_add_func("/event/unknown-properties-roundtrip", roundtrip);
  g_test_add_func("/event/timezone-fields-and-duration", timezone_fields);
  g_test_add_func("/event/revisions-and-field-merge", revisions_and_merge);
  g_test_add_func("/event/utc-representation", utc_representation);
  g_test_add_func("/event/placement-timezones-and-dst", placement);
  g_test_add_func("/event/timezone-wall-values",timezone_wall_values);
  g_test_add_func("/event/recurrence-repeated-clock",recurrence_repeated_clock);
  g_test_add_func("/event/second-clock-occurrence",timezone_second_occurrence);
  g_test_add_func("/event/placement-all-day-and-floating", placement_all_day_and_floating);
  g_test_add_func("/event/default-alarm-dst",default_alarm_dates);
  g_test_add_func("/event/multiple-alarm-fields-and-preservation", alarms);
  g_test_add_func("/event/recurrence-presets-and-preservation", repeat_presets);
  g_test_add_func("/event/recurrence-inclusive-until-and-timezones", repeat_until);
  g_test_add_func("/layout/overlap-and-touching-boundaries", layout);
  g_test_add_func("/event/calendar-date-membership",calendar_date_membership);
  return g_test_run();
}
