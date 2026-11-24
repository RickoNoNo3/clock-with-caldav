/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/records.h"
#include "backends/dav-collections.h"
static ESource *records_test_source(ESourceRegistry *registry,ICalComponentKind kind,gboolean remote) {
  g_autoptr(GError) error=NULL;
  if(!remote) { ESource *s=cwc_records_create_local(registry,"Record tests",kind,NULL,&error); g_assert_no_error(error); return s; }
  g_autoptr(ESource) events=cwc_calendar_create_dav(registry,"Collection fixture",g_getenv("CWC_TEST_DAV_URL"),g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD"),NULL,&error); g_assert_no_error(error);
  g_autoptr(CwcDavCatalog) catalog=cwc_dav_catalog_load(registry,events,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(catalog->homes->len,>,0);
  g_autofree gchar *url=cwc_dav_collection_create(registry,events,catalog->homes->pdata[0],"Records","","#3584e4",kind==I_CAL_VTODO_COMPONENT ? E_WEBDAV_RESOURCE_SUPPORTS_TASKS:E_WEBDAV_RESOURCE_SUPPORTS_MEMOS,NULL,&error); g_assert_no_error(error);
  ESource *source=cwc_records_create_dav(registry,"Remote records",url,g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD"),kind,NULL,&error); g_assert_no_error(error); g_object_set_data_full(G_OBJECT(source),"records-test-url",g_strdup(url),g_free); return source;
}
