/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/scheduling.h"
#include "calendar/availability.h"
typedef struct {
  gchar *source, *collection, *inbox, *binding;
  gboolean resource_storage, timezone_references;
  gboolean privileges_known, bind, unbind;
  gboolean inbox_privileges_known, inbox_write_properties, inbox_write_content, locking, property_known;
  /* A missing property has present=FALSE. Invalid content is retained for repair. */
  gboolean present;
  gchar *text;
  ICalComponent *calendar;
  GError *property_error;
} CwcAvailabilityRemote;
void cwc_availability_remote_free(CwcAvailabilityRemote *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcAvailabilityRemote,cwc_availability_remote_free)
/* Does not require a VEVENT client, including for availability-only collections.
 * An explicit collection must share the configured credential origin. */
CwcAvailabilityRemote *cwc_availability_remote_load(ESourceRegistry *,ESource *,const gchar *,GCancellable *,GError **);

/* Complete resources retain malformed text for inspection and repair. */
typedef struct {
  gchar *href,*etag,*text,*uid,*binding;
  ICalComponent *calendar;
  GError *error;
} CwcAvailabilityResource;
void cwc_availability_resource_free(CwcAvailabilityResource *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcAvailabilityResource,cwc_availability_resource_free)
GPtrArray *cwc_availability_resources(ESourceRegistry *,ESource *,const CwcAvailabilityRemote *,GCancellable *,GError **);
CwcAvailabilityResource *cwc_availability_resource_read(ESourceRegistry *,ESource *,const CwcAvailabilityRemote *,const gchar *,GCancellable *,GError **);
typedef struct {
  gboolean submitted,acknowledged,uncertain,verified;
  gchar *href;
  CwcAvailabilityResource *current;
  GError *problem;
} CwcAvailabilityWrite;
void cwc_availability_write_free(CwcAvailabilityWrite *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcAvailabilityWrite,cwc_availability_write_free)
gchar *cwc_availability_resource_target(const CwcAvailabilityRemote *,GError **);
/* NULL baseline creates the specified child resource; NULL payload deletes a baseline.
 * Persist the generated create target before submitting or retrying an operation.
 * A returned result describes an attempted request, including uncertain outcomes.
 * verified means an independent read confirmed the complete desired state. */
CwcAvailabilityWrite *cwc_availability_resource_write(ESourceRegistry *,ESource *,const CwcAvailabilityRemote *,const gchar *,const CwcAvailabilityResource *,ICalComponent *,GCancellable *,GError **);

typedef struct {
  gboolean submitted,acknowledged,uncertain,verified,locked;
  CwcAvailabilityRemote *current;
  GError *problem,*lock_problem,*unlock_problem;
} CwcAvailabilityPropertyWrite;
void cwc_availability_property_write_free(CwcAvailabilityPropertyWrite *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcAvailabilityPropertyWrite,cwc_availability_property_write_free)
/* Compares the saved complete property and uses an advertised exclusive lock.
 * The locked flag states whether the server supplied atomic exclusion. */
CwcAvailabilityPropertyWrite *cwc_availability_property_write(ESourceRegistry *,ESource *,const CwcAvailabilityRemote *,ICalComponent *,GCancellable *,GError **);
gboolean cwc_availability_property_unlock(ESourceRegistry *,ESource *,const CwcAvailabilityRemote *,GCancellable *,GError **);

/* Checks the registered connection without making an HTTP request. */
gboolean cwc_availability_connection_check(ESourceRegistry *,ESource *,const CwcAvailabilityRemote *,GError **);

/* Resolves the registered connection identity without network I/O. */
CwcAvailabilityRemote *cwc_availability_connection_context(ESourceRegistry *,ESource *,const gchar *,GError **);
/* Restores a complete saved resource and its parse diagnostics. */
CwcAvailabilityResource *cwc_availability_resource_restore(const CwcAvailabilityRemote *,const gchar *,const gchar *,const gchar *,GError **);
