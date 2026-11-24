/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/resource-cache.h"
#include <glib/gi18n-lib.h>
#include "calendar/event.h"
#include <glib/gstdio.h>
#include <sys/file.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>
struct _CwcResourceCache { int fd; gchar *root, *directory, *source_uid, *binding, *event_uid; };
static gchar *hash(const gchar *text) { return g_compute_checksum_for_string(G_CHECKSUM_SHA256, text, -1); }
static gboolean io_error(GError **error) { int saved = errno; g_set_error_literal(error, G_IO_ERROR, g_io_error_from_errno(saved), g_strerror(saved)); return FALSE; }
static gboolean directory(const gchar *path, GError **error) {
  if (g_mkdir_with_parents(path, 0700) || g_chmod(path, 0700)) return io_error(error);
  return TRUE;
}
static gchar *cache_root(void) { return g_build_filename(g_get_user_cache_dir(), "clock-with-caldav", "resources-v1", NULL); }
static gchar *binding_hash(const gchar *url, const gchar *user) {
  g_autofree gchar *identity = g_strdup_printf("%zu:%s%zu:%s", strlen(url), url, strlen(user ?: ""), user ?: "");
  return hash(identity);
}
gboolean cwc_resource_cache_deleted_hint(const gchar *uid, const gchar *url, const gchar *user, const gchar *event) {
  g_autofree gchar *root = cache_root(), *source = hash(uid), *binding = binding_hash(url, user), *event_key = hash(event);
  g_autofree gchar *path = g_build_filename(root, source, binding, event_key, ".deleted.ini", NULL);
  return g_file_test(path, G_FILE_TEST_EXISTS | G_FILE_TEST_IS_SYMLINK);
}
static gboolean sync_directory(const gchar *path, GError **error) {
  int fd = g_open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC, 0); if (fd < 0) return io_error(error);
  gboolean ok = fsync(fd) == 0; if (!ok) io_error(error); close(fd); return ok;
}
static int lock_source(const gchar *root, const gchar *uid, GCancellable *cancel, GError **error) {
  if (!directory(root, error)) return -1;
  g_autofree gchar *key = hash(uid), *name = g_strconcat(key, ".lock", NULL), *path = g_build_filename(root, name, NULL);
  int fd = g_open(path, O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (fd < 0) { io_error(error); return -1; }
  if (fchmod(fd, 0600)) { io_error(error); close(fd); return -1; }
  gint64 deadline = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;
  while (flock(fd, LOCK_EX | LOCK_NB)) {
    if (errno != EAGAIN && errno != EINTR) { io_error(error); close(fd); return -1; }
    if (cancel && g_cancellable_set_error_if_cancelled(cancel, error)) { close(fd); return -1; }
    if (g_get_monotonic_time() >= deadline) { g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT, _("Calendar resource cache is busy")); close(fd); return -1; }
    g_usleep(20000);
  }
  if (cancel && g_cancellable_set_error_if_cancelled(cancel, error)) { close(fd); return -1; }
  return fd;
}
void cwc_resource_cache_close(CwcResourceCache *cache) {
  if (!cache) return;
  if (cache->fd >= 0) close(cache->fd);
  g_free(cache->root); g_free(cache->directory); g_free(cache->source_uid); g_free(cache->binding); g_free(cache->event_uid); g_free(cache);
}
void cwc_saved_resource_free(CwcSavedResource *saved) { if (saved) { g_free(saved->text); g_free(saved->etag); g_free(saved); } }
CwcResourceCache *cwc_resource_cache_open(const gchar *uid, const gchar *url, const gchar *user, const gchar *event, GCancellable *cancel, GError **error) {
  g_return_val_if_fail(uid && url && event, NULL);
  g_autoptr(CwcResourceCache) cache = g_new0(CwcResourceCache, 1); cache->fd = -1;
  cache->root = cache_root(); cache->fd = lock_source(cache->root, uid, cancel, error); if (cache->fd < 0) return NULL;
  g_autofree gchar *key = hash(uid), *removed_name = g_strconcat(key, ".removed", NULL), *removed = g_build_filename(cache->root, removed_name, NULL);
  if (g_file_test(removed, G_FILE_TEST_EXISTS)) { g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, _("Calendar source was removed")); return NULL; }
  /* A separator-free digest over length-prefixed strings binds credentials without storing secrets. */
  cache->binding = binding_hash(url, user); g_autofree gchar *event_key = hash(event);
  cache->directory = g_build_filename(cache->root, key, cache->binding, event_key, NULL);
  cache->source_uid = g_strdup(uid); cache->event_uid = g_strdup(event);
  if (!directory(cache->directory, error)) return NULL;
  /* Intermediate directories carry private permissions even with an unusual umask. */
  g_autofree gchar *source_dir = g_build_filename(cache->root, key, NULL), *binding_dir = g_build_filename(source_dir, cache->binding, NULL);
  if (g_chmod(source_dir, 0700) || g_chmod(binding_dir, 0700)) { io_error(error); return NULL; }
  return g_steal_pointer(&cache);
}
static gboolean valid_text(const gchar *text, const gchar *uid, gboolean deleted) {
  if (!text || !g_utf8_validate(text, -1, NULL)) return FALSE;
  g_autoptr(ICalComponent) calendar = i_cal_component_new_from_string(text);
  if (!calendar || i_cal_component_count_errors(calendar)) return FALSE;
  ICalComponentKind kind = i_cal_component_isa(calendar);
  if (kind != I_CAL_VCALENDAR_COMPONENT && kind != I_CAL_VEVENT_COMPONENT) return FALSE;
  ICalComponent *event = kind == I_CAL_VEVENT_COMPONENT ? g_object_ref(calendar) : i_cal_component_get_first_component(calendar, I_CAL_VEVENT_COMPONENT);
  gboolean found = FALSE;
  if (deleted && event) { g_object_unref(event); return FALSE; }
  while (event) {
    gboolean match = !g_strcmp0(i_cal_component_get_uid(event), uid); g_object_unref(event);
    if (!match) return FALSE;
    found = TRUE; event = kind == I_CAL_VEVENT_COMPONENT ? NULL : i_cal_component_get_next_component(calendar, I_CAL_VEVENT_COMPONENT);
  }
  return deleted ? kind == I_CAL_VCALENDAR_COMPONENT && !found : found;
}
static gboolean record_name(const gchar *name, guint64 *generation) {
  if (strlen(name) != 89 || name[20] != '-' || strcmp(name + 85, ".ini")) return FALSE;
  for (guint i = 0; i < 20; i++) if (!g_ascii_isdigit(name[i])) return FALSE;
  for (guint i = 21; i < 85; i++) if (!g_ascii_isxdigit(name[i])) return FALSE;
  gchar *end; errno = 0; guint64 value = g_ascii_strtoull(name, &end, 10);
  if (errno || end != name + 20 || !value) return FALSE;
  *generation = value; return TRUE;
}
static gint reverse_names(gconstpointer a, gconstpointer b) {
  const gchar *left = *(gchar *const *)a, *right = *(gchar *const *)b;
  if (!strcmp(left, right)) return 0;
  if (!strcmp(left, ".deleted.ini")) return -1;
  if (!strcmp(right, ".deleted.ini")) return 1;
  return strcmp(right, left);
}
static GPtrArray *records(CwcResourceCache *cache, GError **error) {
  g_autoptr(GDir) dir = g_dir_open(cache->directory, 0, error); if (!dir) return NULL;
  GPtrArray *names = g_ptr_array_new_with_free_func(g_free); const gchar *name; guint64 generation;
  while ((name = g_dir_read_name(dir))) if (record_name(name, &generation) || !strcmp(name, ".deleted.ini")) g_ptr_array_add(names, g_strdup(name));
  g_ptr_array_sort(names, reverse_names); return names;
}
CwcSavedResource *cwc_resource_cache_read(CwcResourceCache *cache, const gchar *etag, GError **error) {
  g_autoptr(GPtrArray) names = records(cache, error); if (!names) return NULL;
  for (guint i = 0; i < names->len && (!i || strcmp(names->pdata[0], ".deleted.ini")); i++) {
    const gchar *name = names->pdata[i];
    g_autofree gchar *path = g_build_filename(cache->directory, name, NULL);
    g_autoptr(GKeyFile) key = g_key_file_new();
    if (!g_key_file_load_from_file(key, path, G_KEY_FILE_NONE, NULL) || g_key_file_get_integer(key, "Resource", "version", NULL) != 1) continue;
    g_autofree gchar *source = g_key_file_get_string(key, "Resource", "source", NULL), *binding = g_key_file_get_string(key, "Resource", "binding", NULL),
      *uid = g_key_file_get_string(key, "Resource", "uid", NULL), *checksum = g_key_file_get_string(key, "Resource", "sha256", NULL);
    if (g_strcmp0(source, cache->source_uid) || g_strcmp0(binding, cache->binding) || g_strcmp0(uid, cache->event_uid)) continue;
    g_autoptr(CwcSavedResource) saved = g_new0(CwcSavedResource, 1);
    saved->etag = g_key_file_get_string(key, "Resource", "etag", NULL); saved->text = g_key_file_get_string(key, "Resource", "text", NULL);
    saved->deleted = g_key_file_get_boolean(key, "Resource", "deleted", NULL);
    saved->saved_at = g_key_file_get_int64(key, "Resource", "saved-at", NULL);
    if (!saved->etag || !*saved->etag || (etag && strcmp(etag, saved->etag)) || !valid_text(saved->text, uid, saved->deleted)) continue;
    g_autofree gchar *digest = hash(saved->text), *tag_hash = hash(saved->etag);
    if (g_strcmp0(digest, checksum)) continue;
    if (!strcmp(name, ".deleted.ini")) {
      saved->generation = g_key_file_get_uint64(key, "Resource", "generation", NULL);
      if (!saved->deleted || !saved->generation) continue;
    } else if (!record_name(name, &saved->generation) || strncmp(name + 21, tag_hash, 64)) continue;
    return g_steal_pointer(&saved);
  }
  g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, _("No valid saved calendar resource")); return NULL;
}
static gboolean atomic_write(const gchar *directory, const gchar *name, const gchar *data, gsize length, GError **error) {
  g_autofree gchar *temporary = g_build_filename(directory, ".write-XXXXXX", NULL), *target = g_build_filename(directory, name, NULL);
  int fd = g_mkstemp_full(temporary, O_RDWR | O_CLOEXEC, 0600); if (fd < 0) return io_error(error);
  gboolean ok = TRUE; gsize done = 0;
  while (done < length) { ssize_t count = write(fd, data + done, length - done); if (count < 0 && errno == EINTR) continue; if (count <= 0) { ok = io_error(error); break; } done += count; }
  if (ok && fsync(fd)) ok = io_error(error);
  if (close(fd) && ok) ok = io_error(error);
  if (ok && g_rename(temporary, target)) ok = io_error(error);
  if (ok) ok = sync_directory(directory, error);
  if (!ok) g_unlink(temporary);
  return ok;
}
static gboolean store(CwcResourceCache *cache, const gchar *etag, const gchar *text, gboolean deleted, GError **error) {
  if (!etag || !*etag || !valid_text(text, cache->event_uid, deleted)) { g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("Invalid calendar resource")); return FALSE; }
  g_autoptr(GPtrArray) names = records(cache, error); if (!names) return FALSE;
  guint64 generation = 0;
  for (guint i = 0; i < names->len; i++) {
    guint64 value = 0;
    if (!strcmp(names->pdata[i], ".deleted.ini")) {
      g_autofree gchar *path = g_build_filename(cache->directory, ".deleted.ini", NULL); g_autoptr(GKeyFile) marker = g_key_file_new();
      if (g_key_file_load_from_file(marker, path, G_KEY_FILE_NONE, NULL)) value = g_key_file_get_uint64(marker, "Resource", "generation", NULL);
    } else record_name(names->pdata[i], &value);
    generation = MAX(generation, value);
  }
  if (generation == G_MAXUINT64) { g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, _("Calendar cache generation exhausted")); return FALSE; }
  g_autofree gchar *tag_hash = hash(etag), *digest = hash(text), *name = deleted ? g_strdup(".deleted.ini") : g_strdup_printf("%020" G_GUINT64_FORMAT "-%s.ini", generation + 1, tag_hash);
  g_autoptr(GKeyFile) key = g_key_file_new();
  g_key_file_set_integer(key, "Resource", "version", 1);
  g_key_file_set_boolean(key, "Resource", "deleted", deleted);
  g_key_file_set_uint64(key, "Resource", "generation", generation + 1);
  g_key_file_set_string(key, "Resource", "source", cache->source_uid); g_key_file_set_string(key, "Resource", "binding", cache->binding);
  g_key_file_set_string(key, "Resource", "uid", cache->event_uid); g_key_file_set_string(key, "Resource", "etag", etag);
  g_key_file_set_string(key, "Resource", "text", text); g_key_file_set_string(key, "Resource", "sha256", digest);
  g_key_file_set_int64(key, "Resource", "saved-at", g_get_real_time());
  gsize length; g_autofree gchar *data = g_key_file_to_data(key, &length, NULL);
  if (!atomic_write(cache->directory, name, data, length, error)) return FALSE;
  guint retained = 0;
  for (guint i = 0; i < names->len; i++) {
    const gchar *old = names->pdata[i];
    if (deleted && !strcmp(old, ".deleted.ini")) continue;
    if (!deleted && strcmp(old, ".deleted.ini") && retained++ < 7) continue;
    g_autofree gchar *path = g_build_filename(cache->directory, old, NULL);
    if (g_unlink(path) && errno != ENOENT) return io_error(error);
  }
  return sync_directory(cache->directory, error);
}
gboolean cwc_resource_cache_store(CwcResourceCache *cache, const gchar *etag, const gchar *text, GError **error) {
  return store(cache, etag, text, FALSE, error);
}
gboolean cwc_resource_cache_store_deleted(CwcResourceCache *cache, const gchar *etag, GError **error) {
  return store(cache, etag ?: "deleted", "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Clock with CalDAV//EN\r\nEND:VCALENDAR\r\n", TRUE, error);
}
gboolean cwc_resource_cache_clear(CwcResourceCache *cache, GError **error) {
  g_autoptr(GPtrArray) names = records(cache, error); if (!names) return FALSE;
  for (guint i = 0; i < names->len; i++) { g_autofree gchar *path = g_build_filename(cache->directory, names->pdata[i], NULL); if (g_unlink(path) && errno != ENOENT) return io_error(error); }
  return TRUE;
}
static gboolean remove_tree(const gchar *path, GError **error) {
  if (!g_file_test(path, G_FILE_TEST_IS_DIR) || g_file_test(path, G_FILE_TEST_IS_SYMLINK)) return !g_unlink(path) || errno == ENOENT || io_error(error);
  g_autoptr(GDir) dir = g_dir_open(path, 0, error); if (!dir) return FALSE;
  const gchar *name; while ((name = g_dir_read_name(dir))) { g_autofree gchar *child = g_build_filename(path, name, NULL); if (!remove_tree(child, error)) return FALSE; }
  return !g_rmdir(path) || io_error(error);
}
gboolean cwc_resource_cache_forget(const gchar *uid, GCancellable *cancel, GError **error) {
  g_autofree gchar *root = cache_root(); int fd = lock_source(root, uid, cancel, error); if (fd < 0) return FALSE;
  g_autofree gchar *key = hash(uid), *name = g_strconcat(key, ".removed", NULL), *path = g_build_filename(root, key, NULL);
  /* The marker prevents stale clients from recreating a removed source's cache. */
  gboolean ok = atomic_write(root, name, "removed\n", 8, error);
  if (ok && g_file_test(path, G_FILE_TEST_EXISTS)) ok = remove_tree(path, error);
  close(fd); return ok;
}
