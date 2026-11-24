/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/outbox.h"
#include "backends/records-pending.h"
#include "backends/availability-pending.h"
#include "calendar/import.h"
#include "calendar/people.h"
#include "calendar/revision.h"
#include <glib/gi18n-lib.h>
#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <sys/file.h>
#include <unistd.h>

/* The mutex covers threads and flock covers independently running processes.
 * Each operation is one durable file; a torn temporary file never replaces it.
 * Generations prevent an open recovery editor from overwriting a newer draft. */
G_LOCK_DEFINE_STATIC(outbox);
struct _CwcOutboxLease { gint refs, fd; };
CwcOutboxLease *cwc_outbox_lease_ref(CwcOutboxLease *lease) { g_atomic_int_inc(&lease->refs); return lease; }
void cwc_outbox_lease_unref(CwcOutboxLease *lease) {
  if (!lease || !g_atomic_int_dec_and_test(&lease->refs)) return;
  flock(lease->fd, LOCK_UN); close(lease->fd); g_free(lease);
}
typedef struct { gchar *path; gint lock_fd, dir_fd; } Store;
static gboolean io_error(GError **error, const gchar *action) {
  gint code = errno;
  g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(code), "%s: %s", action, g_strerror(code)); return FALSE;
}
static void close_store(Store *store) {
  if (store->dir_fd >= 0) close(store->dir_fd);
  if (store->lock_fd >= 0) { flock(store->lock_fd, LOCK_UN); close(store->lock_fd); }
  g_free(store->path); G_UNLOCK(outbox);
}
static gboolean open_store(Store *store, const gchar *directory, GError **error) {
  G_LOCK(outbox); store->lock_fd = store->dir_fd = -1;
  g_autofree gchar *lock = NULL;
  store->path = directory ? g_strdup(directory) : g_build_filename(g_get_user_data_dir(), "clock-with-caldav", "outbox", NULL);
  if (g_mkdir_with_parents(store->path, 0700) < 0) { io_error(error, _("Create pending-operation directory")); goto fail; }
  store->dir_fd = g_open(store->path, O_RDONLY | O_DIRECTORY | O_CLOEXEC, 0);
  if (store->dir_fd < 0) { io_error(error, _("Open pending-operation directory")); goto fail; }
  lock = g_build_filename(store->path, ".lock", NULL);
  store->lock_fd = g_open(lock, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
  if (store->lock_fd < 0) { io_error(error, _("Open pending-operation lock")); goto fail; }
  while (flock(store->lock_fd, LOCK_EX) < 0) if (errno != EINTR) { io_error(error, _("Lock pending operations")); goto fail; }
  return TRUE;
fail:
  close_store(store); return FALSE;
}
void cwc_pending_free(CwcPending *pending) {
  if (!pending) return;
  cwc_availability_change_free(pending->availability);
  g_free(pending->id); g_free(pending->calendar_uid); g_free(pending->revision); g_free(pending->last_error); g_free(pending->split_plan); g_free(pending->move_calendar); g_free(pending->move_revision); g_free(pending->meeting_identity); g_free(pending->schedule_tag);
  g_clear_object(&pending->base); g_clear_object(&pending->draft); g_clear_object(&pending->resource);g_clear_object(&pending->record_base);g_free(pending->record_binding);g_free(pending->record_href);g_free(pending->record_connection); g_free(pending);
}
static gboolean valid_id(const gchar *id, GError **error) {
  if (id && g_uuid_string_is_valid(id)) return TRUE;
  g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, _("Invalid pending-operation identifier")); return FALSE;
}
static gchar *filename(Store *store, const gchar *id) { return g_strdup_printf("%s/%s.ini", store->path, id); }
CwcOutboxLease *cwc_outbox_claim(const gchar *directory, const gchar *id, GError **error) {
  if (!valid_id(id, error)) return NULL;
  Store store; if (!open_store(&store, directory, error)) return NULL;
  g_autofree gchar *path = g_strdup_printf("%s/%s.lock", store.path, id);
  gint fd = g_open(path, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
  if (fd < 0) { io_error(error, _("Open pending-operation lock")); close_store(&store); return NULL; }
  if (flock(fd, LOCK_EX | LOCK_NB) < 0) {
    if (errno == EWOULDBLOCK) g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_BUSY, _("This pending operation is open or synchronizing"));
    else io_error(error, _("Lock pending operations"));
    close(fd); close_store(&store); return NULL;
  }
  CwcOutboxLease *lease = g_new0(CwcOutboxLease, 1); lease->refs = 1; lease->fd = fd;
  close_store(&store); return lease;
}
static gboolean validate(CwcPending *pending, GError **error) {
  if(pending->availability) return cwc_availability_pending_validate(pending,error);
  if(pending->record_kind) return cwc_records_pending_validate(pending,error);
  if(pending->record_base || pending->record_binding || pending->record_href || pending->record_connection) goto invalid;
  if (!pending->calendar_uid || !*pending->calendar_uid || !pending->draft ||
      !cwc_component_validate(pending->draft, error)) goto invalid;
  if (pending->create && pending->remove) goto invalid;
  if (pending->copy && (!pending->resource || pending->move_calendar)) goto invalid;
  if (pending->resource && (!pending->create || pending->remove || pending->scope != E_CAL_OBJ_MOD_ALL || (pending->split_plan && *pending->split_plan) ||
      !cwc_ical_resource_validate(pending->resource, i_cal_component_get_uid(pending->draft), error))) goto invalid;
  if (pending->resource) {
    g_autoptr(ICalComponent) identity = cwc_ical_resource_identity(pending->resource);
    if (!identity || !cwc_component_content_equal(identity, pending->draft)) goto invalid;
  }
  if (pending->move_calendar && (!*pending->move_calendar || !pending->resource || !pending->move_revision || !*pending->move_revision || pending->move_stage > 1 || !g_strcmp0(pending->move_calendar,pending->calendar_uid))) goto invalid;
  if (!pending->move_calendar && (pending->move_revision || pending->move_stage)) goto invalid;
  if(pending->meeting_action) {
    if(!pending->meeting_identity || !*pending->meeting_identity || pending->resource || pending->move_calendar || pending->remove || pending->copy || ((pending->split_plan && *pending->split_plan) && (pending->scope!=E_CAL_OBJ_MOD_THIS_AND_FUTURE || pending->meeting_action!=CWC_MEETING_INVITE)) || (pending->create && pending->meeting_action!=CWC_MEETING_INVITE) || (pending->scope==E_CAL_OBJ_MOD_THIS_AND_FUTURE && pending->create)) goto invalid;
    if(!cwc_meeting_validate_scope(pending->draft,pending->base,pending->meeting_identity,pending->meeting_action,pending->scope,error)) return FALSE;
  } else if(pending->meeting_identity) goto invalid;
  if (pending->schedule_tag && (!pending->meeting_action || pending->create || !cwc_meeting_tag_valid(pending->schedule_tag))) goto invalid;
  if (pending->attempts > 31 || pending->retry_at < 0) goto invalid;
  if (pending->scope != E_CAL_OBJ_MOD_THIS && pending->scope != E_CAL_OBJ_MOD_ALL && pending->scope != E_CAL_OBJ_MOD_THIS_AND_FUTURE) goto invalid;
  if (!pending->create && (!pending->base || !pending->revision || !*pending->revision ||
      g_strcmp0(i_cal_component_get_uid(pending->base), i_cal_component_get_uid(pending->draft)))) goto invalid;
  if (pending->base && !cwc_component_validate(pending->base, error)) goto invalid;
  return TRUE;
invalid:
  if (!error || !*error) g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("Invalid pending calendar operation"));
  return FALSE;
}
static CwcPending *read_data(Store *store, const gchar *id, GError **error) {
  g_autofree gchar *path = filename(store, id);
  g_autoptr(GKeyFile) file = g_key_file_new();
  if (!g_key_file_load_from_file(file, path, G_KEY_FILE_NONE, error)) return NULL;
  g_autoptr(CwcPending) pending = g_new0(CwcPending, 1); pending->id = g_strdup(id);
  g_autofree gchar *base = NULL, *draft = NULL;
  gint format = g_key_file_get_integer(file, "Operation", "format", error);
  if (format != 1 && format != 2 && format != 3 && format != 4 && format != 5 && format != 6 && format != 7) goto invalid;
#define READ(field, getter, key) do { pending->field = g_key_file_get_##getter(file, "Operation", key, error); if (error && *error) return NULL; } while (0)
  if(format==4 || format==5) { READ(meeting_identity,string,"meeting-identity"); READ(meeting_action,integer,"meeting-action"); if(!pending->meeting_action) goto invalid; }
  else if(g_key_file_has_key(file,"Operation","meeting-identity",NULL) || g_key_file_has_key(file,"Operation","meeting-action",NULL)) goto invalid;
  if(format==5) { READ(schedule_tag,string,"schedule-tag"); }
  else if(g_key_file_has_key(file,"Operation","schedule-tag",NULL)) goto invalid;
  if(format==6) {READ(record_kind,integer,"record-kind");READ(record_binding,string,"record-binding");READ(record_href,string,"record-href");READ(record_connection,string,"record-connection");if(!cwc_record_extension(pending->record_kind)) goto invalid;}
  else if(g_key_file_has_key(file,"Operation","record-kind",NULL) || g_key_file_has_key(file,"Operation","record-binding",NULL) || g_key_file_has_key(file,"Operation","record-base",NULL) || g_key_file_has_key(file,"Operation","record-href",NULL) || g_key_file_has_key(file,"Operation","record-connection",NULL)) goto invalid;
  if(format!=7) {
    gsize count=0;g_auto(GStrv) keys=g_key_file_get_keys(file,"Operation",&count,NULL);
    for(gsize i=0;i<count;i++) if(g_str_has_prefix(keys[i],"availability-")) goto invalid;
  }
  READ(calendar_uid, string, "calendar"); READ(revision, string, "revision"); READ(last_error, string, "last-error");
  if (g_key_file_has_key(file, "Operation", "split-plan", NULL)) { READ(split_plan, string, "split-plan"); }
  if (format == 3) { READ(move_calendar, string, "move-calendar"); READ(move_revision, string, "move-revision"); READ(move_stage, integer, "move-stage"); }
  else if (g_key_file_has_key(file,"Operation","move-calendar",NULL)) goto invalid;
  if (g_key_file_has_key(file,"Operation","copy",NULL)) { READ(copy,boolean,"copy"); }
  READ(create, boolean, "create"); READ(remove, boolean, "remove"); READ(scope, integer, "scope");
  READ(generation, uint64, "generation"); READ(created, int64, "created"); READ(updated, int64, "updated");
  pending->blocked = TRUE;
  if (g_key_file_has_key(file, "Operation", "blocked", NULL)) { READ(blocked, boolean, "blocked"); }
  if (g_key_file_has_key(file, "Operation", "attempts", NULL)) { READ(attempts, integer, "attempts"); }
  if (g_key_file_has_key(file, "Operation", "retry-at", NULL)) { READ(retry_at, int64, "retry-at"); }
#undef READ
  base = g_key_file_get_string(file, "Operation", "base", error); if (error && *error) return NULL;
  draft = g_key_file_get_string(file, "Operation", "draft", error); if (error && *error) return NULL;
  pending->draft = *draft ? i_cal_component_new_from_string(draft):NULL;
  if(pending->draft) cwc_people_restore_resource(pending->draft,draft);
  if (g_key_file_has_key(file, "Operation", "resource", NULL)) {
    g_autofree gchar *resource = g_key_file_get_string(file, "Operation", "resource", error); if (error && *error) return NULL;
    if (resource && *resource) { pending->resource = i_cal_component_new_from_string(resource); if (!pending->resource) goto invalid; if(format!=7) cwc_people_restore_resource(pending->resource,resource); }
  }
  if(format==6) {
    g_autofree gchar *record_base=g_key_file_get_string(file,"Operation","record-base",error);if(error && *error) return NULL;
    if(record_base && *record_base) {pending->record_base=i_cal_component_new_from_string(record_base);if(!pending->record_base) goto invalid;}
  }
  if (format!=7 && (((format == 2 || format == 3 || format == 6)) != (pending->resource != NULL) || ((format == 3) != (pending->move_calendar != NULL)))) goto invalid;
  if (*base) pending->base = i_cal_component_new_from_string(base);
  if(pending->base) cwc_people_restore_resource(pending->base,base);
  if (*base && !pending->base) goto invalid;
  if(format==7) {
    if(*base || *draft || *pending->revision || !cwc_availability_pending_decode(file,pending,error)) goto invalid;
  }
  if (!pending->generation || pending->created <= 0 || !validate(pending, error)) goto invalid;
  return g_steal_pointer(&pending);
invalid:
  if (!error || !*error) g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("Unsupported or damaged pending operation"));
  return NULL;
}
static CwcPending *read_locked(Store *store, const gchar *id, GError **error) {
  g_autoptr(GError) local = NULL;
  CwcPending *pending = read_data(store, id, &local);
  if (local) g_propagate_error(error, g_steal_pointer(&local));
  return pending;
}
CwcPending *cwc_outbox_read(const gchar *directory, const gchar *id, GError **error) {
  if (!valid_id(id, error)) return NULL;
  Store store; if (!open_store(&store, directory, error)) return NULL;
  CwcPending *pending = read_locked(&store, id, error); close_store(&store); return pending;
}
static gboolean durable_write(Store *store, const gchar *path, const gchar *text, gsize length, GError **error) {
  g_autofree gchar *temp = g_build_filename(store->path, ".pending-XXXXXX", NULL);
  gint fd = g_mkstemp_full(temp, O_RDWR | O_CLOEXEC, 0600);
  if (fd < 0) return io_error(error, _("Create pending-operation file"));
  gboolean ok = TRUE; gsize offset = 0;
  while (offset < length) {
    ssize_t written = write(fd, text + offset, length - offset);
    if (written < 0 && errno == EINTR) continue;
    if (written <= 0) { ok = io_error(error, _("Write pending operation")); break; }
    offset += written;
  }
  if (ok && fsync(fd) < 0) ok = io_error(error, _("Persist pending operation"));
  if (close(fd) < 0 && ok) ok = io_error(error, _("Close pending operation"));
  if (ok && g_rename(temp, path) < 0) ok = io_error(error, _("Commit pending operation"));
  if (ok && fsync(store->dir_fd) < 0) ok = io_error(error, _("Persist pending-operation directory"));
  if (!ok) g_unlink(temp);
  return ok;
}
gboolean cwc_outbox_store(const gchar *directory, CwcPending *pending, GError **error) {
  if (!validate(pending, error)) return FALSE;
  g_autofree gchar *id = pending->id ? g_strdup(pending->id) : g_uuid_string_random();
  if (!valid_id(id, error)) return FALSE;
  Store store; if (!open_store(&store, directory, error)) return FALSE;
  g_autoptr(GError) local = NULL; g_autoptr(CwcPending) previous = read_locked(&store, id, &local);
  g_autoptr(GKeyFile) file = NULL;
  g_autofree gchar *base = NULL, *draft = NULL, *text = NULL, *path = NULL, *resource = NULL;
  gboolean ok = FALSE;
  if (local && !g_error_matches(local, G_FILE_ERROR, G_FILE_ERROR_NOENT)) { g_propagate_error(error, g_steal_pointer(&local)); goto done; }
  if (pending->generation == G_MAXUINT64 || (previous ? previous->generation : 0) != pending->generation) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_BUSY, _("Pending operation changed; reload it before editing")); goto done;
  }
  file = g_key_file_new();
  gint64 now = g_get_real_time(), created = previous ? previous->created : now;
  /* Each format requires replay support for its complete operation semantics. */
  g_key_file_set_integer(file, "Operation", "format", pending->availability ? 7 : pending->record_kind ? 6 : pending->schedule_tag ? 5 : pending->meeting_action ? 4 : pending->move_calendar ? 3 : pending->resource ? 2 : 1);
  if(pending->record_kind) {
    g_key_file_set_integer(file,"Operation","record-kind",pending->record_kind);g_key_file_set_string(file,"Operation","record-binding",pending->record_binding);g_key_file_set_string(file,"Operation","record-href",pending->record_href ?: "");g_key_file_set_string(file,"Operation","record-connection",pending->record_connection);
    g_autofree gchar *original=pending->record_base ? cwc_component_serialize(pending->record_base):g_strdup("");g_key_file_set_string(file,"Operation","record-base",original);
  }
  if(pending->schedule_tag) g_key_file_set_string(file,"Operation","schedule-tag",pending->schedule_tag);
  if(pending->meeting_action) { g_key_file_set_string(file,"Operation","meeting-identity",pending->meeting_identity); g_key_file_set_integer(file,"Operation","meeting-action",pending->meeting_action); }
  if (pending->move_calendar) {
    g_key_file_set_string(file,"Operation","move-calendar",pending->move_calendar);
    g_key_file_set_string(file,"Operation","move-revision",pending->move_revision);
    g_key_file_set_integer(file,"Operation","move-stage",pending->move_stage);
  }
  g_key_file_set_string(file, "Operation", "calendar", pending->calendar_uid);
  g_key_file_set_string(file, "Operation", "revision", pending->availability ? "":pending->revision ?: "");
  g_key_file_set_string(file, "Operation", "last-error", pending->last_error ?: "");
  g_key_file_set_string(file, "Operation", "split-plan", pending->split_plan ?: "");
  g_key_file_set_boolean(file, "Operation", "create", pending->create); g_key_file_set_boolean(file, "Operation", "remove", pending->remove);
  g_key_file_set_boolean(file,"Operation","copy",pending->copy);
  g_key_file_set_boolean(file, "Operation", "blocked", pending->blocked);
  g_key_file_set_integer(file, "Operation", "attempts", MIN(pending->attempts, (guint)G_MAXINT));
  g_key_file_set_int64(file, "Operation", "retry-at", pending->retry_at);
  g_key_file_set_integer(file, "Operation", "scope", pending->scope);
  g_key_file_set_uint64(file, "Operation", "generation", pending->generation + 1);
  g_key_file_set_int64(file, "Operation", "created", created); g_key_file_set_int64(file, "Operation", "updated", now);
  base = pending->base ? cwc_component_serialize(pending->base) : g_strdup("");
  draft = pending->draft ? cwc_component_serialize(pending->draft):g_strdup("");
  g_key_file_set_string(file, "Operation", "base", base); g_key_file_set_string(file, "Operation", "draft", draft);
  resource = pending->resource ? cwc_component_serialize(pending->resource) : g_strdup("");
  g_key_file_set_string(file, "Operation", "resource", resource);
  if(pending->availability) cwc_availability_pending_encode(file,pending);
  gsize length; text = g_key_file_to_data(file, &length, NULL); path = filename(&store, id);
  ok = durable_write(&store, path, text, length, error);
  if (ok) { if (!pending->id) pending->id = g_steal_pointer(&id); pending->generation++; pending->created = created; pending->updated = now; }
done:
  close_store(&store); return ok;
}
static gint order(gconstpointer a, gconstpointer b) {
  const CwcPending *left = *(CwcPending *const *)a, *right = *(CwcPending *const *)b;
  if (left->created != right->created) return left->created < right->created ? -1 : 1;
  return g_strcmp0(left->id, right->id);
}
GPtrArray *cwc_outbox_list(const gchar *directory, GError **error) {
  Store store; if (!open_store(&store, directory, error)) return NULL;
  GPtrArray *result = g_ptr_array_new_with_free_func((GDestroyNotify)cwc_pending_free);
  GDir *dir = g_dir_open(store.path, 0, error);
  if (!dir) { g_ptr_array_unref(result); close_store(&store); return NULL; }
  const gchar *name;
  while ((name = g_dir_read_name(dir))) {
    if (!g_str_has_suffix(name, ".ini")) continue;
    g_autofree gchar *id = g_strndup(name, strlen(name) - 4);
    if (!valid_id(id, error)) goto fail;
    CwcPending *pending = read_locked(&store, id, error);
    if (!pending) { g_prefix_error(error, _("Pending operation %s: "), id); goto fail; }
    g_ptr_array_add(result, pending);
  }
  g_dir_close(dir); close_store(&store); g_ptr_array_sort(result, order); return result;
fail:
  g_dir_close(dir); close_store(&store); g_ptr_array_unref(result); return NULL;
}
gboolean cwc_outbox_remove(const gchar *directory, const gchar *id, guint64 generation, GError **error) {
  if (!valid_id(id, error)) return FALSE;
  Store store; if (!open_store(&store, directory, error)) return FALSE;
  g_autoptr(CwcPending) pending = read_locked(&store, id, error); gboolean ok = FALSE;
  g_autofree gchar *path = NULL;
  if (!pending) goto done;
  if (pending->generation != generation) { g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_BUSY, _("Pending operation changed; reload it before removing")); goto done; }
  path = filename(&store, id);
  if (g_unlink(path) < 0) { io_error(error, _("Remove pending operation")); goto done; }
  ok = fsync(store.dir_fd) == 0; if (!ok) io_error(error, _("Persist pending-operation removal"));
done:
  close_store(&store); return ok;
}
