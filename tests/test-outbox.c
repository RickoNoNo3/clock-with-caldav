/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "backends/outbox.h"
#include <glib/gstdio.h>
#include <sys/stat.h>
static gchar *program;
static gchar *new_store(void) {
  g_autoptr(GError) error = NULL; gchar *path = g_dir_make_tmp("cwc-outbox-XXXXXX", &error); g_assert_no_error(error); return path;
}
static void remove_store(const gchar *path) {
  GDir *dir = g_dir_open(path, 0, NULL); const gchar *name;
  while ((name = g_dir_read_name(dir))) { g_autofree gchar *file = g_build_filename(path, name, NULL); g_assert_cmpint(g_unlink(file), ==, 0); }
  g_dir_close(dir); g_assert_cmpint(g_rmdir(path), ==, 0);
}
static CwcPending *operation(void) {
  CwcPending *pending = g_new0(CwcPending, 1); pending->calendar_uid = g_strdup("calendar-id"); pending->create = TRUE; pending->scope = E_CAL_OBJ_MOD_ALL;
  pending->draft = i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:outbox-event\r\nDTSTART;TZID=America/New_York:20260301T090000\r\nDTEND;TZID=America/New_York:20260301T100000\r\nSUMMARY:离线草稿 🗓\r\nDESCRIPTION:line one\\n第二行\r\nX-KEEP;X-PARAM=value:payload\r\nCATEGORIES;LANGUAGE=zh:literal\\,comma\r\nBEGIN:VALARM\r\nACTION:DISPLAY\r\nTRIGGER:-PT10M\r\nDESCRIPTION:Reminder\r\nEND:VALARM\r\nEND:VEVENT\r\n");
  return pending;
}
static void persistence(void) {
  g_autofree gchar *path = new_store(); g_autoptr(CwcPending) pending = operation(); g_autoptr(GError) error = NULL;
  g_assert_true(cwc_outbox_store(path, pending, &error)); g_assert_no_error(error); g_assert_cmpuint(pending->generation, ==, 1);
  g_autofree gchar *file = g_strdup_printf("%s/%s.ini", path, pending->id); struct stat info;
  g_assert_cmpint(g_stat(file, &info), ==, 0); g_assert_cmpint(info.st_mode & 0777, ==, 0600);
  g_assert_cmpint(g_stat(path, &info), ==, 0); g_assert_cmpint(info.st_mode & 0777, ==, 0700);
  g_autofree gchar *before = cwc_component_serialize(pending->draft);
  g_autoptr(CwcPending) read = cwc_outbox_read(path, pending->id, &error); g_assert_no_error(error); g_assert_nonnull(read);
  g_autofree gchar *after = cwc_component_serialize(read->draft); g_assert_cmpstr(before, ==, after);
  g_autoptr(ICalProperty) category = i_cal_component_get_first_property(read->draft, I_CAL_CATEGORIES_PROPERTY); g_assert_cmpint(i_cal_component_count_properties(read->draft, I_CAL_CATEGORIES_PROPERTY), ==, 1); g_assert_cmpstr(i_cal_property_get_categories(category), ==, "literal,comma");
  g_assert_cmpstr(read->calendar_uid, ==, "calendar-id"); g_assert_true(read->create); g_assert_null(read->base);
  read->base = i_cal_component_clone(read->draft); read->create = FALSE; read->revision = g_strdup("caldav:version-one"); read->last_error = g_strdup("Connection refused");
  read->blocked = TRUE; read->attempts = 3; read->retry_at = g_get_real_time()/G_USEC_PER_SEC + 30;
  i_cal_component_set_summary(read->draft, "Updated draft"); read->scope = E_CAL_OBJ_MOD_THIS_AND_FUTURE;
  g_assert_true(cwc_outbox_store(path, read, &error)); g_assert_no_error(error); g_assert_cmpuint(read->generation, ==, 2);
  g_assert_cmpint(read->created, ==, pending->created); g_assert_cmpint(read->updated, >=, pending->updated);
  g_autoptr(GPtrArray) list = cwc_outbox_list(path, &error); g_assert_no_error(error); g_assert_cmpuint(list->len, ==, 1);
  CwcPending *item = list->pdata[0]; g_assert_cmpstr(item->last_error, ==, "Connection refused"); g_assert_cmpstr(item->revision, ==, read->revision);
  g_assert_true(item->blocked); g_assert_cmpuint(item->attempts, ==, 3); g_assert_cmpint(item->retry_at, ==, read->retry_at);
  g_assert_cmpstr(i_cal_component_get_summary(item->base), ==, "离线草稿 🗓"); g_assert_cmpint(item->scope, ==, E_CAL_OBJ_MOD_THIS_AND_FUTURE);
  g_assert_false(cwc_outbox_remove(path, pending->id, 1, &error)); g_assert_error(error, G_IO_ERROR, G_IO_ERROR_BUSY); g_clear_error(&error);
  item->remove = TRUE; g_assert_true(cwc_outbox_store(path, item, &error)); g_assert_no_error(error);
  g_assert_true(cwc_outbox_remove(path, item->id, item->generation, &error)); g_assert_no_error(error);
  g_clear_pointer(&list, g_ptr_array_unref); list = cwc_outbox_list(path, &error); g_assert_no_error(error); g_assert_cmpuint(list->len, ==, 0);
  remove_store(path);
}
static void process_recovery(void) {
  g_autofree gchar *path = new_store(); g_autoptr(CwcPending) pending = operation(); g_autoptr(GError) error = NULL;
  g_assert_true(cwc_outbox_store(path, pending, &error)); g_assert_no_error(error);
  gchar *argv[] = {program, "--recover", path, pending->id, NULL}; gint status;
  g_assert_true(g_spawn_sync(NULL, argv, NULL, G_SPAWN_DEFAULT, NULL, NULL, NULL, NULL, &status, &error)); g_assert_no_error(error);
  g_assert_true(g_spawn_check_wait_status(status, &error)); g_assert_no_error(error);
  g_autoptr(CwcPending) read = cwc_outbox_read(path, pending->id, &error); g_assert_no_error(error);
  g_assert_cmpuint(read->generation, ==, 2); g_assert_cmpstr(i_cal_component_get_summary(read->draft), ==, "Recovered in another process");
  remove_store(path);
}
typedef struct { const gchar *path; CwcPending *pending; gboolean ok; GError *error; } Writer;
static gpointer write_draft(gpointer data) {
  Writer *writer = data; writer->ok = cwc_outbox_store(writer->path, writer->pending, &writer->error); return NULL;
}
static void competing_writers(void) {
  g_autofree gchar *path = new_store(); g_autoptr(CwcPending) pending = operation(); g_autoptr(GError) error = NULL;
  g_assert_true(cwc_outbox_store(path, pending, &error)); g_assert_no_error(error);
  g_autoptr(CwcPending) other = cwc_outbox_read(path, pending->id, &error); g_assert_no_error(error);
  i_cal_component_set_summary(pending->draft, "Writer A"); i_cal_component_set_summary(other->draft, "Writer B");
  Writer a = {path, pending, FALSE, NULL}, b = {path, other, FALSE, NULL};
  GThread *ta = g_thread_new("outbox-a", write_draft, &a), *tb = g_thread_new("outbox-b", write_draft, &b);
  g_thread_join(ta); g_thread_join(tb); g_assert_true(a.ok != b.ok);
  GError *loser = a.ok ? b.error : a.error; g_assert_error(loser, G_IO_ERROR, G_IO_ERROR_BUSY);
  g_clear_error(&a.error); g_clear_error(&b.error);
  g_autoptr(CwcPending) read = cwc_outbox_read(path, pending->id, &error); g_assert_no_error(error);
  g_assert_cmpstr(i_cal_component_get_summary(read->draft), ==, a.ok ? "Writer A" : "Writer B"); g_assert_cmpuint(read->generation, ==, 2);
  remove_store(path);
}
static void leases(void) {
  g_autofree gchar *path = new_store(); g_autofree gchar *id = g_uuid_string_random(); g_autoptr(GError) error = NULL;
  CwcOutboxLease *first = cwc_outbox_claim(path, id, &error); g_assert_no_error(error); g_assert_nonnull(first);
  g_assert_null(cwc_outbox_claim(path, id, &error)); g_assert_error(error, G_IO_ERROR, G_IO_ERROR_BUSY); g_clear_error(&error);
  gchar *argv[] = {program, "--claim-busy", path, id, NULL}; gint status;
  g_assert_true(g_spawn_sync(NULL, argv, NULL, G_SPAWN_DEFAULT, NULL, NULL, NULL, NULL, &status, &error)); g_assert_no_error(error);
  g_assert_true(g_spawn_check_wait_status(status, &error)); g_assert_no_error(error);
  CwcOutboxLease *second_ref = cwc_outbox_lease_ref(first); cwc_outbox_lease_unref(first);
  g_assert_null(cwc_outbox_claim(path, id, &error)); g_assert_error(error, G_IO_ERROR, G_IO_ERROR_BUSY); g_clear_error(&error);
  cwc_outbox_lease_unref(second_ref);
  first = cwc_outbox_claim(path, id, &error); g_assert_no_error(error); g_assert_nonnull(first); cwc_outbox_lease_unref(first);
  remove_store(path);
}
static void damaged_store(void) {
  g_autofree gchar *path = new_store(); g_autoptr(CwcPending) pending = operation(); g_autoptr(GError) error = NULL;
  g_assert_true(cwc_outbox_store(path, pending, &error)); g_assert_no_error(error);
  g_autofree gchar *temporary = g_build_filename(path, ".pending-leftover", NULL);
  g_assert_true(g_file_set_contents(temporary, "incomplete write", -1, &error)); g_assert_no_error(error);
  g_autoptr(GPtrArray) list = cwc_outbox_list(path, &error); g_assert_no_error(error); g_assert_cmpuint(list->len, ==, 1);
  g_autofree gchar *file = g_strdup_printf("%s/%s.ini", path, pending->id);
  g_autoptr(GKeyFile) key = g_key_file_new(); g_assert_true(g_key_file_load_from_file(key, file, G_KEY_FILE_NONE, &error)); g_assert_no_error(error);
  g_key_file_set_integer(key, "Operation", "format", 999); g_assert_true(g_key_file_save_to_file(key, file, &error)); g_assert_no_error(error);
  g_clear_pointer(&list, g_ptr_array_unref); list = cwc_outbox_list(path, &error); g_assert_null(list); g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA); g_clear_error(&error);
  g_assert_null(cwc_outbox_read(path, pending->id, NULL));
  g_assert_false(cwc_outbox_store(path, pending, &error)); g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA); g_clear_error(&error);
  g_assert_false(cwc_outbox_remove(path, pending->id, 1, &error)); g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA); g_clear_error(&error);
  g_assert_true(g_file_test(file, G_FILE_TEST_EXISTS));
  g_assert_null(cwc_outbox_read(path, "../escape", &error)); g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT); g_clear_error(&error);
  g_assert_true(g_file_set_contents(file, "[Operation]\nformat=1\n", -1, &error)); g_assert_no_error(error);
  g_assert_null(cwc_outbox_read(path, pending->id, NULL));
  remove_store(path);
}
int main(int argc, char **argv) {
  if (argc == 4 && !g_strcmp0(argv[1], "--claim-busy")) {
    g_autoptr(GError) error = NULL;
    g_assert_null(cwc_outbox_claim(argv[2], argv[3], &error)); g_assert_error(error, G_IO_ERROR, G_IO_ERROR_BUSY); return 0;
  }
  if (argc == 4 && !g_strcmp0(argv[1], "--recover")) {
    g_autoptr(GError) error = NULL; g_autoptr(CwcPending) pending = cwc_outbox_read(argv[2], argv[3], &error); g_assert_no_error(error); g_assert_nonnull(pending);
    g_assert_cmpstr(i_cal_component_get_summary(pending->draft), ==, "离线草稿 🗓");
    i_cal_component_set_summary(pending->draft, "Recovered in another process"); g_assert_true(cwc_outbox_store(argv[2], pending, &error)); g_assert_no_error(error); return 0;
  }
  program = g_canonicalize_filename(argv[0], NULL); g_test_init(&argc, &argv, NULL);
  g_test_add_func("/outbox/persistence-and-generations", persistence);
  g_test_add_func("/outbox/process-recovery", process_recovery);
  g_test_add_func("/outbox/competing-writers", competing_writers);
  g_test_add_func("/outbox/damage-and-interrupted-write", damaged_store);
  g_test_add_func("/outbox/operation-lease-across-processes", leases);
  gint result = g_test_run(); g_free(program); return result;
}
