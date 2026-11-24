/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "backends/resource-cache.h"
#include <glib/gstdio.h>
#include <sys/stat.h>
static gchar *program;
static const gchar text[] = "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//CWC//Test//EN\r\nBEGIN:VTIMEZONE\r\nTZID:Custom/Test\r\nBEGIN:STANDARD\r\nDTSTART:19700101T000000\r\nTZOFFSETFROM:+0800\r\nTZOFFSETTO:+0800\r\nEND:STANDARD\r\nEND:VTIMEZONE\r\nBEGIN:VEVENT\r\nUID:cache-event\r\nDTSTART;TZID=Custom/Test:20261120T090000\r\nDTEND;TZID=Custom/Test:20261120T100000\r\nSUMMARY:中文日程\r\nSTATUS:X-REVIEW\r\nCATEGORIES:literal\\,comma\r\nDESCRIPTION:line one\\nline two\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";
static CwcResourceCache *open_cache(const gchar *source, const gchar *url, const gchar *user) {
  GError *error = NULL; CwcResourceCache *cache = cwc_resource_cache_open(source, url, user, "cache-event", NULL, &error); g_assert_no_error(error); g_assert_nonnull(cache); return cache;
}
static void missing(CwcResourceCache *cache, const gchar *etag) {
  g_autoptr(GError) error = NULL; g_autoptr(CwcSavedResource) saved = cwc_resource_cache_read(cache, etag, &error); g_assert_null(saved); g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
}
static void roundtrip(void) {
  g_autoptr(GError) error = NULL;
  g_autoptr(CwcResourceCache) cache = open_cache("source-a", "https://example/calendar", "alice");
  missing(cache, NULL); g_assert_true(cwc_resource_cache_store(cache, "tag-1", text, &error)); g_assert_no_error(error);
  g_autoptr(CwcSavedResource) saved = cwc_resource_cache_read(cache, "tag-1", &error); g_assert_no_error(error); g_assert_cmpstr(saved->text, ==, text); g_assert_cmpuint(saved->generation, ==, 1);
  g_clear_pointer(&cache, cwc_resource_cache_close);
  cache = open_cache("source-b", "https://example/calendar", "alice"); missing(cache, NULL); g_clear_pointer(&cache, cwc_resource_cache_close);
  cache = open_cache("source-a", "https://other/calendar", "alice"); missing(cache, NULL); g_clear_pointer(&cache, cwc_resource_cache_close);
  cache = open_cache("source-a", "https://example/calendar", "bob"); missing(cache, NULL); g_clear_pointer(&cache, cwc_resource_cache_close);
  cache = open_cache("source-a", "https://example/calendar", "alice");
  for (guint i = 2; i <= 12; i++) { g_autofree gchar *tag = g_strdup_printf("tag-%u", i); g_assert_true(cwc_resource_cache_store(cache, tag, text, &error)); g_assert_no_error(error); }
  for (guint i = 1; i <= 12; i++) {
    g_autofree gchar *tag = g_strdup_printf("tag-%u", i);
    if (i < 5) missing(cache, tag);
    else {
      g_autoptr(CwcSavedResource) retained = cwc_resource_cache_read(cache, tag, &error);
      g_assert_no_error(error); g_assert_nonnull(retained); g_assert_cmpstr(retained->etag, ==, tag);
    }
  }
  g_clear_pointer(&saved, cwc_saved_resource_free); saved = cwc_resource_cache_read(cache, NULL, &error); g_assert_no_error(error); g_assert_cmpuint(saved->generation, ==, 12); g_assert_cmpstr(saved->etag, ==, "tag-12");
  g_assert_true(cwc_resource_cache_clear(cache, &error)); g_assert_no_error(error); missing(cache, NULL);
  g_assert_false(cwc_resource_cache_store(cache, "bad", "BEGIN:VEVENT\r\nUID:wrong\r\nEND:VEVENT\r\n", &error)); g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
}
static void deletion_record(void) {
  g_autoptr(GError) error = NULL; g_autoptr(CwcResourceCache) cache = open_cache("deleted-version", "https://example/", "alice");
  g_assert_true(cwc_resource_cache_store(cache, "same-tag", text, &error)); g_assert_no_error(error);
  g_assert_true(cwc_resource_cache_store_deleted(cache, NULL, &error)); g_assert_no_error(error);
  g_assert_true(cwc_resource_cache_deleted_hint("deleted-version", "https://example/", "alice", "cache-event"));
  g_assert_false(cwc_resource_cache_deleted_hint("deleted-version", "https://example/", "bob", "cache-event"));
  missing(cache, "same-tag");
  g_autoptr(CwcSavedResource) saved = cwc_resource_cache_read(cache, NULL, &error); g_assert_no_error(error); g_assert_nonnull(saved); g_assert_true(saved->deleted);
  g_clear_pointer(&cache, cwc_resource_cache_close);
  gchar *argv[] = {program, "--read-deleted", NULL}; gint status;
  g_assert_true(g_spawn_sync(NULL, argv, NULL, 0, NULL, NULL, NULL, NULL, &status, &error)); g_assert_no_error(error);
  g_assert_true(g_spawn_check_wait_status(status, &error)); g_assert_no_error(error);
  cache = open_cache("deleted-version", "https://example/", "alice");
  g_assert_true(cwc_resource_cache_store(cache, "same-tag", text, &error)); g_assert_no_error(error);
  g_clear_pointer(&saved, cwc_saved_resource_free); saved = cwc_resource_cache_read(cache, NULL, &error); g_assert_no_error(error); g_assert_false(saved->deleted); g_assert_cmpstr(saved->text, ==, text);
  g_assert_false(cwc_resource_cache_deleted_hint("deleted-version", "https://example/", "alice", "cache-event"));
}
static void inspect(const gchar *path, GPtrArray *files) {
  struct stat st; g_assert_cmpint(g_lstat(path, &st), ==, 0);
  if (S_ISDIR(st.st_mode)) {
    g_assert_cmpint(st.st_mode & 0777, ==, 0700); g_autoptr(GDir) dir = g_dir_open(path, 0, NULL); const gchar *name;
    while ((name = g_dir_read_name(dir))) { g_autofree gchar *child = g_build_filename(path, name, NULL); inspect(child, files); }
  } else { g_assert_cmpint(st.st_mode & 0777, ==, 0600); if (g_str_has_suffix(path, ".ini")) g_ptr_array_add(files, g_strdup(path)); }
}
static void corruption(void) {
  g_autoptr(GError) error = NULL; g_autoptr(CwcResourceCache) cache = open_cache("corruption", "https://example/", "alice");
  g_assert_true(cwc_resource_cache_store(cache, "original", text, &error)); g_assert_no_error(error);
  g_autoptr(GPtrArray) files = g_ptr_array_new_with_free_func(g_free); g_autofree gchar *root = g_build_filename(g_get_user_cache_dir(), "clock-with-caldav", "resources-v1", NULL); inspect(root, files);
  gchar *target = NULL;
  for (guint i = 0; i < files->len; i++) { g_autoptr(GKeyFile) key = g_key_file_new(); g_assert_true(g_key_file_load_from_file(key, files->pdata[i], G_KEY_FILE_NONE, &error)); g_autofree gchar *uid = g_key_file_get_string(key, "Resource", "source", NULL); if (!g_strcmp0(uid, "corruption")) target = files->pdata[i]; }
  g_assert_nonnull(target); g_autoptr(GKeyFile) key = g_key_file_new(); g_assert_true(g_key_file_load_from_file(key, target, G_KEY_FILE_NONE, &error));
  g_key_file_set_string(key, "Resource", "text", "BEGIN:VEVENT\r\nUID:cache-event\r\nSUMMARY:tampered\r\nEND:VEVENT\r\n");
  g_assert_true(g_key_file_save_to_file(key, target, &error)); g_assert_no_error(error); missing(cache, NULL);
  g_assert_true(cwc_resource_cache_store(cache, "repaired", text, &error)); g_assert_no_error(error);
  g_autoptr(CwcSavedResource) saved = cwc_resource_cache_read(cache, NULL, &error); g_assert_no_error(error); g_assert_cmpstr(saved->etag, ==, "repaired");
}
static gpointer forget_thread(gpointer data) { GError *error = NULL; g_assert_true(cwc_resource_cache_forget(data, NULL, &error)); g_assert_no_error(error); return NULL; }
static void removal(void) {
  g_autoptr(GError) error = NULL; CwcResourceCache *cache = open_cache("removed", "https://example/", "alice");
  g_assert_true(cwc_resource_cache_store(cache, "tag", text, &error)); g_assert_no_error(error);
  GThread *thread = g_thread_new("forget", forget_thread, "removed"); g_usleep(100000);
  g_autoptr(CwcSavedResource) saved = cwc_resource_cache_read(cache, NULL, &error); g_assert_no_error(error); g_assert_nonnull(saved);
  cwc_resource_cache_close(cache); g_thread_join(thread);
  cache = cwc_resource_cache_open("removed", "https://example/", "alice", "cache-event", NULL, &error); g_assert_null(cache); g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
}
static void cancellation(void) {
  g_autoptr(CwcResourceCache) cache = open_cache("locked", "https://example/", "alice");
  g_autoptr(GCancellable) cancel = g_cancellable_new(); g_cancellable_cancel(cancel); g_autoptr(GError) error = NULL;
  g_autoptr(CwcResourceCache) other = cwc_resource_cache_open("locked", "https://example/", "alice", "cache-event", cancel, &error); g_assert_null(other); g_assert_error(error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
}
static void process_restart(void) {
  g_autoptr(GError) error = NULL; g_autoptr(CwcResourceCache) cache = open_cache("restart", "https://example/", "alice");
  g_assert_true(cwc_resource_cache_store(cache, "durable", text, &error)); g_assert_no_error(error); g_clear_pointer(&cache, cwc_resource_cache_close);
  gchar *argv[] = {program, "--read-saved", NULL}; gint status;
  g_assert_true(g_spawn_sync(NULL, argv, NULL, 0, NULL, NULL, NULL, NULL, &status, &error)); g_assert_no_error(error); g_assert_true(g_spawn_check_wait_status(status, &error)); g_assert_no_error(error);
}
int main(int argc, char **argv) {
  if (argc == 2 && !strcmp(argv[1], "--read-deleted")) {
    g_autoptr(CwcResourceCache) cache = open_cache("deleted-version", "https://example/", "alice"); g_autoptr(GError) error = NULL;
    g_autoptr(CwcSavedResource) saved = cwc_resource_cache_read(cache, NULL, &error); g_assert_no_error(error); g_assert_nonnull(saved); g_assert_true(saved->deleted); return 0;
  }
  if (argc == 2 && !strcmp(argv[1], "--read-saved")) {
    g_autoptr(CwcResourceCache) cache = open_cache("restart", "https://example/", "alice"); g_autoptr(GError) error = NULL;
    g_autoptr(CwcSavedResource) saved = cwc_resource_cache_read(cache, "durable", &error); g_assert_no_error(error); g_assert_nonnull(saved); g_assert_cmpstr(saved->text, ==, text); return 0;
  }
  program = argv[0]; g_test_init(&argc, &argv, NULL);
  g_test_add_func("/resource-cache/deleted-and-recreated", deletion_record);
  g_test_add_func("/resource-cache/roundtrip-isolation-retention", roundtrip); g_test_add_func("/resource-cache/permissions-corruption", corruption);
  g_test_add_func("/resource-cache/removal-race", removal); g_test_add_func("/resource-cache/cancellation", cancellation); g_test_add_func("/resource-cache/process-restart", process_restart);
  return g_test_run();
}
