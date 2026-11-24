/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "calendar/pending-watch.h"
#include <glib/gstdio.h>
#include <fcntl.h>
#include <stdio.h>
static void pump(guint milliseconds) {
  gint64 end = g_get_monotonic_time() + milliseconds*1000;
  do { while (g_main_context_iteration(NULL, FALSE)); g_usleep(1000); } while (g_get_monotonic_time() < end);
}
static void changed(CwcPendingWatch *watch G_GNUC_UNUSED, guint *count) { (*count)++; }
static void wait_change(guint *count, guint previous) {
  gint64 end = g_get_monotonic_time()+8*G_USEC_PER_SEC;
  while (*count == previous && g_get_monotonic_time() < end) pump(10);
  g_assert_cmpuint(*count, >, previous);
}
static void fallback(void) {
  g_assert_cmpstr(g_getenv("CWC_TEST_ISOLATED"), ==, "1");
  g_autofree gchar *parent = g_build_filename(g_get_user_data_dir(), "clock-with-caldav", NULL);
  g_autofree gchar *path = g_build_filename(parent, "outbox", NULL);
  g_assert_cmpint(g_mkdir_with_parents(parent, 0700), ==, 0);
  g_assert_true(g_file_set_contents(path, "blocked", -1, NULL));
  guint count = 0;
  CwcPendingWatch *watch = cwc_pending_watch_new();
  g_signal_connect(watch, "changed", G_CALLBACK(changed), &count);
  wait_change(&count, 0);
  guint before = count;
  g_assert_cmpint(g_unlink(path), ==, 0); g_assert_cmpint(g_mkdir(path, 0700), ==, 0);
  g_autofree gchar *file = g_build_filename(path, "draft.ini", NULL), *temporary = g_build_filename(path, "draft.tmp", NULL);
  g_assert_true(g_file_set_contents(file, "1111", -1, NULL)); wait_change(&count, before);
  GStatBuf status; g_assert_cmpint(g_stat(file, &status), ==, 0);
  before = count;
  FILE *stream = g_fopen(file, "wb"); g_assert_nonnull(stream);
  g_assert_cmpuint(fwrite("2222", 1, 4, stream), ==, 4); g_assert_cmpint(fclose(stream), ==, 0);
  struct timespec times[] = {status.st_atim, status.st_mtim}; g_assert_cmpint(utimensat(AT_FDCWD, file, times, 0), ==, 0);
  wait_change(&count, before);
  before = count; g_assert_true(g_file_set_contents(temporary, "ignored", -1, NULL)); pump(2500); g_assert_cmpuint(count, ==, before);
  g_assert_cmpint(g_unlink(file), ==, 0); wait_change(&count, before);
  gpointer weak = watch; g_object_add_weak_pointer(G_OBJECT(watch), &weak); g_object_unref(watch); g_assert_null(weak);
  before = count; pump(2200); g_assert_cmpuint(count, ==, before);
  g_assert_cmpint(g_unlink(temporary), ==, 0); g_assert_cmpint(g_rmdir(path), ==, 0);
}
int main(int argc, char **argv) {
  g_test_init(&argc, &argv, NULL);
  g_test_add_func("/pending-watch/fallback-content-and-lifetime", fallback);
  return g_test_run();
}
