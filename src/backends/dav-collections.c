/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/oauth-source.h"
#include "backends/dav-collections.h"
#include "backends/source-settings.h"
#include "backends/records.h"
#include <glib/gi18n-lib.h>

EWebDAVSession *cwc_dav_session_open(ESourceRegistry *registry, ESource *source, GCancellable *cancel, GError **error) {
  if (!e_source_has_extension(source, E_SOURCE_EXTENSION_WEBDAV_BACKEND)) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, _("Select a CalDAV account or calendar")); return NULL;
  }
  g_autoptr(ESource) transport=cwc_oauth_source_ref(registry,source,error);if(!transport) return NULL;
  EWebDAVSession *session = e_webdav_session_new(transport);
  if(!cwc_proxy_configure_session(SOUP_SESSION(session),registry,source,error)) {g_object_unref(session);return NULL;}
  ENamedParameters *credentials = NULL;
  ESourceAuthentication *auth = e_source_get_extension(source, E_SOURCE_EXTENSION_AUTHENTICATION);
  const gchar *method=e_source_authentication_get_method(auth),*user=e_source_authentication_get_user(auth);
  /* WebDAV source reloads can select the default password method for an empty
   * account name. Such sources still make anonymous HTTP requests. */
  gboolean anonymous=!g_strcmp0(method,"none") || (!g_strcmp0(method,"plain/password") && (!user || !*user));
  if(cwc_oauth_source_is_managed(transport)) {
    credentials=e_named_parameters_new();if(user && *user) e_named_parameters_set(credentials,E_SOURCE_CREDENTIAL_USERNAME,user);
  } else if (!anonymous) {
    g_autoptr(ESourceCredentialsProvider) provider = e_source_credentials_provider_new(registry);
    if (!e_source_credentials_provider_lookup_sync(provider, source, cancel, &credentials, error)) {
      g_object_unref(session); return NULL;
    }
  }
  e_soup_session_set_credentials(E_SOUP_SESSION(session), credentials); e_named_parameters_free(credentials);
  return session;
}
void cwc_dav_catalog_free(CwcDavCatalog *catalog) {
  if (!catalog) return;
  g_ptr_array_unref(catalog->calendars); g_ptr_array_unref(catalog->homes); g_hash_table_unref(catalog->access); g_string_free(catalog->warnings, TRUE); g_free(catalog);
}
const CwcDavAccess *cwc_dav_catalog_access(CwcDavCatalog *catalog, const gchar *url) {
  return catalog && url ? g_hash_table_lookup(catalog->access, url) : NULL;
}
typedef struct { GPtrArray *homes; gchar *principal; } HomeQuery;
#if EDS_CHECK_VERSION(3, 46, 0)
static gchar *resolve_href(const GUri *request, const gchar *href) {
  g_autofree gchar *base = g_uri_to_string_partial((GUri *)request, G_URI_HIDE_USERINFO);
  return g_uri_resolve_relative(base, href, G_URI_FLAGS_NONE, NULL);
}
#else
static gchar *resolve_href(const SoupURI *request, const gchar *href) {
  SoupURI *uri = soup_uri_new_with_base((SoupURI *)request, href); if (!uri) return NULL;
  soup_uri_set_user(uri, NULL); soup_uri_set_password(uri, NULL);
  gchar *url = soup_uri_to_string(uri, FALSE); soup_uri_free(uri); return url;
}
#endif
static void add_unique(GPtrArray *array, gchar *url) {
  if (!url) return;
  for (guint i = 0; i < array->len; i++) if (!g_strcmp0(array->pdata[i], url)) { g_free(url); return; }
  g_ptr_array_add(array, url);
}
static gboolean home_properties(EWebDAVSession *session G_GNUC_UNUSED, xmlNode *node,
#if EDS_CHECK_VERSION(3, 46, 0)
                                const GUri *request,
#else
                                const SoupURI *request,
#endif
                                const gchar *href G_GNUC_UNUSED, guint status, gpointer data) {
  if (status != 200) return TRUE;
  HomeQuery *query = data;
  xmlNode *homes = e_xml_find_child(node, E_WEBDAV_NS_CALDAV, "calendar-home-set");
  for (xmlNode *child = homes ? homes->children : NULL; child; child = child->next) {
    if (child->type != XML_ELEMENT_NODE || !xmlStrEqual(child->name, BAD_CAST "href") ||
        !child->ns || !xmlStrEqual(child->ns->href, BAD_CAST E_WEBDAV_NS_DAV)) continue;
    const gchar *text = (const gchar *)e_xml_get_node_text(child);
    if (text && *text) add_unique(query->homes, resolve_href(request, text));
  }
  xmlNode *principal = e_xml_find_child(node, E_WEBDAV_NS_DAV, "current-user-principal");
  const gchar *text = principal ? (const gchar *)e_xml_find_child_and_get_text(principal, E_WEBDAV_NS_DAV, "href") : NULL;
  if (text && *text && !query->principal) query->principal = resolve_href(request, text);
  return TRUE;
}
static gboolean query_homes(EWebDAVSession *session, const gchar *url, HomeQuery *query, GCancellable *cancel, GError **error) {
  g_autoptr(EXmlDocument) xml = e_xml_document_new(E_WEBDAV_NS_DAV, "propfind");
  e_xml_document_add_namespaces(xml, "C", E_WEBDAV_NS_CALDAV, NULL);
  e_xml_document_start_element(xml, NULL, "prop");
  e_xml_document_add_empty_element(xml, E_WEBDAV_NS_CALDAV, "calendar-home-set");
  e_xml_document_add_empty_element(xml, NULL, "current-user-principal"); e_xml_document_end_element(xml);
  return e_webdav_session_propfind_sync(session, url, E_WEBDAV_DEPTH_THIS, xml, home_properties, query, cancel, error);
}
static gboolean access_properties(EWebDAVSession *session G_GNUC_UNUSED, xmlNode *node,
#if EDS_CHECK_VERSION(3, 46, 0)
                                  const GUri *request G_GNUC_UNUSED,
#else
                                  const SoupURI *request G_GNUC_UNUSED,
#endif
                                  const gchar *href G_GNUC_UNUSED, guint status, gpointer data) {
  if (status != 200) return TRUE;
  CwcDavAccess *access = data;
  xmlNode *set = e_xml_find_child(node, E_WEBDAV_NS_DAV, "current-user-privilege-set");
  if (set) access->known = TRUE;
  for (xmlNode *privilege = set ? set->children : NULL; privilege; privilege = privilege->next) {
    if (privilege->type != XML_ELEMENT_NODE || !xmlStrEqual(privilege->name, BAD_CAST "privilege") ||
        !privilege->ns || !xmlStrEqual(privilege->ns->href, BAD_CAST E_WEBDAV_NS_DAV)) continue;
    gboolean all = e_xml_find_child(privilege, E_WEBDAV_NS_DAV, "all") || e_xml_find_child(privilege, E_WEBDAV_NS_DAV, "write");
    access->write_properties |= all || e_xml_find_child(privilege, E_WEBDAV_NS_DAV, "write-properties") != NULL;
    access->bind |= all || e_xml_find_child(privilege, E_WEBDAV_NS_DAV, "bind") != NULL;
    access->unbind |= all || e_xml_find_child(privilege, E_WEBDAV_NS_DAV, "unbind") != NULL;
  }
  return TRUE;
}
gboolean cwc_dav_collection_access(ESourceRegistry *registry, ESource *source, CwcDavAccess *access, GCancellable *cancel, GError **error) {
  *access=(CwcDavAccess){0};
  g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,source);
  if(!settings->remote) return TRUE;
  g_autoptr(EWebDAVSession) session=cwc_dav_session_open(registry,source,cancel,error); if(!session) return FALSE;
  g_autoptr(EXmlDocument) xml=e_xml_document_new(E_WEBDAV_NS_DAV,"propfind");
  e_xml_document_start_element(xml,NULL,"prop");
  e_xml_document_add_empty_element(xml,NULL,"current-user-privilege-set");
  e_xml_document_end_element(xml);
  return e_webdav_session_propfind_sync(session,settings->url,E_WEBDAV_DEPTH_THIS,xml,access_properties,access,cancel,error);
}
static CwcDavAccess *query_access(CwcDavCatalog *catalog, EWebDAVSession *session, const gchar *url, GCancellable *cancel) {
  CwcDavAccess *access = g_hash_table_lookup(catalog->access, url); if (access) return access;
  access = g_new0(CwcDavAccess, 1); g_hash_table_insert(catalog->access, g_strdup(url), access);
  g_autoptr(EXmlDocument) xml = e_xml_document_new(E_WEBDAV_NS_DAV, "propfind");
  e_xml_document_start_element(xml, NULL, "prop");
  e_xml_document_add_empty_element(xml, NULL, "current-user-privilege-set");
  e_xml_document_end_element(xml);
  /* Unknown privileges leave the server responsible for enforcing each operation. */
  e_webdav_session_propfind_sync(session, url, E_WEBDAV_DEPTH_THIS, xml, access_properties, access, cancel, NULL);
  return access;
}
static gchar *parent_url(const gchar *url) {
#if EDS_CHECK_VERSION(3, 46, 0)
  g_autoptr(GUri) uri = g_uri_parse(url, G_URI_FLAGS_NONE, NULL); if (!uri) return NULL;
  g_autofree gchar *path = g_strdup(g_uri_get_path(uri));
#else
  SoupURI *uri = soup_uri_new(url); if (!uri) return NULL;
  g_autofree gchar *path = g_strdup(uri->path);
#endif
  gsize length = strlen(path); if (length > 1 && path[length-1] == '/') path[length-1] = 0;
  gchar *last = strrchr(path, '/'); if (last) last[1] = 0;
#if EDS_CHECK_VERSION(3, 46, 0)
  g_autoptr(GUri) parent = g_uri_build(G_URI_FLAGS_NONE, g_uri_get_scheme(uri), NULL, g_uri_get_host(uri), g_uri_get_port(uri), path, g_uri_get_query(uri), NULL);
  return g_uri_to_string(parent);
#else
  soup_uri_set_path(uri, path); gchar *parent = soup_uri_to_string(uri, FALSE); soup_uri_free(uri); return parent;
#endif
}
/* Discovery supplies calendar locations; the collection's own properties are
 * authoritative for editable metadata, including absent description/color. */
static gboolean collection_metadata(EWebDAVSession *session,EWebDAVDiscoveredSource *item,GCancellable *cancel,GError **error) {
  GSList *resources=NULL;
  if(!e_webdav_session_list_sync(session,item->href,E_WEBDAV_DEPTH_THIS,E_WEBDAV_LIST_SUPPORTS|E_WEBDAV_LIST_DISPLAY_NAME|E_WEBDAV_LIST_DESCRIPTION|E_WEBDAV_LIST_COLOR,&resources,cancel,error)) return FALSE;
  gboolean found=FALSE;
  for(GSList *it=resources;it && !found;it=it->next) {
    EWebDAVResource *resource=it->data;
    if(resource->kind!=E_WEBDAV_RESOURCE_KIND_CALENDAR || g_strcmp0(resource->href,item->href)) continue;
    g_free(item->display_name);item->display_name=g_strdup(resource->display_name);
    g_free(item->description);item->description=g_strdup(resource->description);
    g_free(item->color);item->color=g_strdup(resource->color);item->supports|=resource->supports;found=TRUE;
  }
  g_slist_free_full(resources,e_webdav_resource_free);
  if(!found) g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("Calendar is unavailable"));
  return found;
}
static gboolean has_xml_entity_text(const gchar *text) {
  return text && (strstr(text, "&amp;") || strstr(text, "&lt;") || strstr(text, "&gt;") ||
                  strstr(text, "&quot;") || strstr(text, "&apos;") || strstr(text, "&#"));
}
static gchar *unescape_xml_text(const gchar *text) {
  if (!text || !*text) return g_strdup(text);
  GString *decoded = g_string_sized_new(strlen(text));
  for (const gchar *p = text; *p;) {
    if (*p != '&') { g_string_append_c(decoded, *p++); continue; }
    const gchar *end = strchr(p + 1, ';');
    if (!end || end - p > 12) { g_string_append_c(decoded, *p++); continue; }
    const gchar *entity = p + 1;
    gsize length = end - entity;
    gunichar character = 0;
    if (length == 3 && !memcmp(entity, "amp", 3)) character = '&';
    else if (length == 2 && !memcmp(entity, "lt", 2)) character = '<';
    else if (length == 2 && !memcmp(entity, "gt", 2)) character = '>';
    else if (length == 4 && !memcmp(entity, "quot", 4)) character = '"';
    else if (length == 4 && !memcmp(entity, "apos", 4)) character = '\'';
    else if (length > 1 && entity[0] == '#') {
      gchar *number = g_strndup(entity + 1, length - 1);
      gchar *digits = number;
      gint base = 10;
      if (digits[0] == 'x' || digits[0] == 'X') { digits++; base = 16; }
      gchar *last = NULL;
      guint64 value = g_ascii_strtoull(digits, &last, base);
      if (last && *last == '\0' && last != digits && value <= G_MAXUINT32 && g_unichar_validate((gunichar)value))
        character = (gunichar)value;
      g_free(number);
    }
    if (!character) { g_string_append_c(decoded, *p++); continue; }
    gchar utf8[6]; gint bytes = g_unichar_to_utf8(character, utf8);
    g_string_append_len(decoded, utf8, bytes);
    p = end + 1;
  }
  return g_string_free(decoded, FALSE);
}
static gboolean davical_server(EWebDAVSession *session, const gchar *url, GCancellable *cancel) {
  g_autoptr(GError) ignored = NULL;
#if EDS_CHECK_VERSION(3, 46, 0)
  g_autoptr(SoupMessage) message = e_soup_session_new_message(E_SOUP_SESSION(session), SOUP_METHOD_OPTIONS, url, &ignored);
#else
  g_autoptr(SoupMessage) message = soup_message_new(SOUP_METHOD_OPTIONS, url);
#endif
  if (!message) return FALSE;
  g_autoptr(GInputStream) response = e_soup_session_send_message_sync(E_SOUP_SESSION(session), message, cancel, &ignored);
  if (!response) return FALSE;
#if EDS_CHECK_VERSION(3, 46, 0)
  SoupMessageHeaders *headers = soup_message_get_response_headers(message);
#else
  SoupMessageHeaders *headers = message->response_headers;
#endif
  const gchar *version = soup_message_headers_get_one(headers, "X-DAViCal-Version");
  return version && strstr(version, "DAViCal/");
}
CwcDavCatalog *cwc_dav_catalog_load(ESourceRegistry *registry, ESource *source, GCancellable *cancel, GError **error) {
  g_autoptr(EWebDAVSession) session = cwc_dav_session_open(registry, source, cancel, error); if (!session) return NULL;
  g_autoptr(CwcSourceSettings) settings = cwc_source_settings_read(registry, source);
  CwcDavCatalog *catalog = g_new0(CwcDavCatalog, 1);
  catalog->homes = g_ptr_array_new_with_free_func(g_free);
  catalog->calendars = g_ptr_array_new_with_free_func((GDestroyNotify)e_webdav_discovered_source_free);
  catalog->access = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
  catalog->warnings = g_string_new(NULL);
  HomeQuery query = {.homes = catalog->homes};
  g_autofree gchar *start_url = g_strdup(settings->url);
  g_autoptr(GError) discovery_error = NULL;
  gboolean homes_ok = query_homes(session, start_url, &query, cancel, &discovery_error);
  /* A deleted direct collection can still use its existing calendar home. */
  if (!homes_ok && g_error_matches(discovery_error, E_SOUP_SESSION_ERROR, SOUP_STATUS_NOT_FOUND)) {
    g_autofree gchar *parent = parent_url(start_url);
    if (parent && g_strcmp0(parent, start_url)) {
      g_free(start_url); start_url = g_steal_pointer(&parent); g_clear_error(&discovery_error);
      homes_ok = query_homes(session, start_url, &query, cancel, &discovery_error);
    }
  }
  if (!homes_ok) { g_propagate_error(error, g_steal_pointer(&discovery_error)); g_free(query.principal); cwc_dav_catalog_free(catalog); return NULL; }
  gboolean advertised_homes = catalog->homes->len > 0;
  GSList *direct = NULL;
  if (!e_webdav_session_list_sync(session, start_url, E_WEBDAV_DEPTH_THIS,
      E_WEBDAV_LIST_SUPPORTS | E_WEBDAV_LIST_DISPLAY_NAME | E_WEBDAV_LIST_DESCRIPTION | E_WEBDAV_LIST_COLOR,
      &direct, cancel, error)) { g_free(query.principal); cwc_dav_catalog_free(catalog); return NULL; }
  for (GSList *it = direct; it; it = it->next) {
    EWebDAVResource *resource = it->data;
    if (resource->kind != E_WEBDAV_RESOURCE_KIND_CALENDAR && resource->kind != E_WEBDAV_RESOURCE_KIND_SUBSCRIBED_ICALENDAR) continue;
    EWebDAVDiscoveredSource *item = g_new0(EWebDAVDiscoveredSource, 1);
    item->href = g_strdup(resource->href); item->display_name = g_strdup(resource->display_name);
    item->description = g_strdup(resource->description); item->color = g_strdup(resource->color); item->supports = resource->supports;
    if (resource->kind == E_WEBDAV_RESOURCE_KIND_SUBSCRIBED_ICALENDAR) item->supports |= E_WEBDAV_DISCOVER_SUPPORTS_SUBSCRIBED_ICALENDAR;
    g_ptr_array_add(catalog->calendars, item);
    g_autofree gchar *parent = parent_url(resource->href);
    if (parent) {
      add_unique(catalog->homes, g_strdup(parent));
      for (guint i = 0; i < catalog->homes->len; i++) if (!g_strcmp0(catalog->homes->pdata[i], parent)) {
        gpointer first = catalog->homes->pdata[0]; catalog->homes->pdata[0] = catalog->homes->pdata[i]; catalog->homes->pdata[i] = first; break;
      }
    }
  }
  g_slist_free_full(direct, e_webdav_resource_free);
  if (!advertised_homes && query.principal && g_strcmp0(start_url, query.principal)) {
    g_autoptr(GError) principal_error = NULL;
    if (!query_homes(session, query.principal, &query, cancel, &principal_error)) {
      if (catalog->calendars->len && !g_error_matches(principal_error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        g_string_append_printf(catalog->warnings, "%s: %s\n", query.principal, principal_error->message);
      else { g_propagate_error(error, g_steal_pointer(&principal_error)); g_free(query.principal); cwc_dav_catalog_free(catalog); return NULL; }
    }
  }
  g_free(query.principal);
  ENamedParameters *credentials = e_soup_session_dup_credentials(E_SOUP_SESSION(session));
  g_autoptr(GHashTable) seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  for (guint i = 0; i < catalog->calendars->len; i++) {
    EWebDAVDiscoveredSource *item = catalog->calendars->pdata[i]; g_hash_table_add(seen, g_strdup(item->href));
  }
  for (guint i = 0; i < MAX(1, catalog->homes->len); i++) {
    GSList *found = NULL;
    const gchar *url = catalog->homes->len ? catalog->homes->pdata[i] : start_url;
    g_autoptr(GError) home_error = NULL;
    gboolean ok = e_webdav_discover_sources_sync(source, url,
      E_WEBDAV_DISCOVER_SUPPORTS_NONE,
      credentials, NULL, NULL, &found, NULL, cancel, &home_error);
    if (!ok) {
      e_webdav_discover_free_discovered_sources(found);
      if (catalog->calendars->len && !g_error_matches(home_error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        g_string_append_printf(catalog->warnings, "%s: %s\n", url, home_error->message); continue;
      }
      g_propagate_error(error, g_steal_pointer(&home_error)); e_named_parameters_free(credentials); cwc_dav_catalog_free(catalog); return NULL;
    }
    for (GSList *it = found; it; it = it->next) {
      EWebDAVDiscoveredSource *item = it->data;
      if(item->supports & (E_WEBDAV_RESOURCE_SUPPORTS_CONTACTS | E_WEBDAV_RESOURCE_SUPPORTS_WEBDAV_NOTES)) {e_webdav_discovered_source_free(item);continue;}
      if (g_hash_table_contains(seen, item->href)) e_webdav_discovered_source_free(item);
      else { g_hash_table_add(seen, g_strdup(item->href)); g_ptr_array_add(catalog->calendars, item); }
    }
    g_slist_free(found);
  }
  e_named_parameters_free(credentials);
  for (guint i = 0; i < catalog->homes->len; i++) query_access(catalog, session, catalog->homes->pdata[i], cancel);
  for (guint i = 0; i < catalog->calendars->len; i++) {
    EWebDAVDiscoveredSource *item = catalog->calendars->pdata[i];
    g_autoptr(GError) metadata_error=NULL;
    if(!collection_metadata(session,item,cancel,&metadata_error)) {
      if(g_error_matches(metadata_error,G_IO_ERROR,G_IO_ERROR_CANCELLED)) {g_propagate_error(error,g_steal_pointer(&metadata_error));cwc_dav_catalog_free(catalog);return NULL;}
      g_string_append_printf(catalog->warnings,"%s: %s\n",item->href,metadata_error->message);
    }
    CwcDavComponents components;g_autoptr(GError) component_error=NULL;
    if(cwc_dav_components_read(session,item->href,&components,cancel,&component_error)) {if(components.calendar && components.known) item->supports|=components.supports;}
    else if(g_error_matches(component_error,G_IO_ERROR,G_IO_ERROR_CANCELLED)) {g_propagate_error(error,g_steal_pointer(&component_error));cwc_dav_catalog_free(catalog);return NULL;}
    else g_string_append_printf(catalog->warnings,"%s: %s\n",item->href,component_error->message);
    CwcDavAccess *access = query_access(catalog, session, item->href, cancel);
    g_autofree gchar *parent = parent_url(item->href);
    if (parent) {
      CwcDavAccess *parent_access = query_access(catalog, session, parent, cancel);
      access->delete_known = parent_access->known; access->remove = parent_access->unbind;
    }
  }
  gboolean encoded_metadata = FALSE;
  for (guint i = 0; i < catalog->calendars->len; i++) {
    EWebDAVDiscoveredSource *item = catalog->calendars->pdata[i];
    if (has_xml_entity_text(item->display_name) || has_xml_entity_text(item->description)) { encoded_metadata = TRUE; break; }
  }
  if (encoded_metadata && davical_server(session, start_url, cancel)) {
    for (guint i = 0; i < catalog->calendars->len; i++) {
      EWebDAVDiscoveredSource *item = catalog->calendars->pdata[i];
      if (has_xml_entity_text(item->display_name)) { gchar *decoded = unescape_xml_text(item->display_name); g_free(item->display_name); item->display_name = decoded; }
      if (has_xml_entity_text(item->description)) { gchar *decoded = unescape_xml_text(item->description); g_free(item->description); item->description = decoded; }
    }
  }
  if (cancel && g_cancellable_set_error_if_cancelled(cancel, error)) { cwc_dav_catalog_free(catalog); return NULL; }
  return catalog;
}
static gboolean validate_fields(const gchar *name, const gchar *color, GError **error) {
  if (name && *name && color && (strlen(color) == 7 || strlen(color) == 9) && color[0] == '#' &&
      strspn(color + 1, "0123456789abcdefABCDEF") == strlen(color) - 1) return TRUE;
  g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, _("Enter a calendar name and a valid color")); return FALSE;
}
static gboolean validate_url(const gchar *url, GError **error) {
  if (!url || !*url) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, _("Enter a calendar collection address")); return FALSE;
  }
  g_autoptr(ESource) source = cwc_dav_source("", url, NULL, error); return source != NULL;
}
static gboolean check_kind(EWebDAVSession *session, const gchar *url, gboolean calendar, GCancellable *cancel, GError **error) {
  if (!validate_url(url, error)) return FALSE;
  GSList *resources = NULL;
  if (!e_webdav_session_list_sync(session, url, E_WEBDAV_DEPTH_THIS, E_WEBDAV_LIST_NONE, &resources, cancel, error)) return FALSE;
  gboolean matches = FALSE;
  for (GSList *it = resources; it; it = it->next) {
    EWebDAVResource *resource = it->data;
    matches = calendar ? resource->kind == E_WEBDAV_RESOURCE_KIND_CALENDAR :
      (resource->kind == E_WEBDAV_RESOURCE_KIND_COLLECTION || resource->kind == E_WEBDAV_RESOURCE_KIND_PRINCIPAL);
    if (matches) break;
  }
  g_slist_free_full(resources, e_webdav_resource_free);
  if (!matches) g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
    calendar ? _("Select a calendar collection on the server") : _("Select a calendar home on the server"));
  return matches;
}
gchar *cwc_dav_collection_create(ESourceRegistry *registry, ESource *source, const gchar *home, const gchar *name,
                                 const gchar *description, const gchar *color, guint32 supports, GCancellable *cancel, GError **error) {
  if (!validate_fields(name, color, error) || !validate_url(home, error)) return NULL;
  const guint32 allowed = E_WEBDAV_RESOURCE_SUPPORTS_EVENTS | E_WEBDAV_RESOURCE_SUPPORTS_TASKS | E_WEBDAV_RESOURCE_SUPPORTS_MEMOS | CWC_DAV_SUPPORTS_AVAILABILITY;
  if (!(supports & allowed) || (supports & ~allowed)) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, _("Select at least one supported calendar component")); return NULL;
  }
  g_autoptr(EWebDAVSession) session = cwc_dav_session_open(registry, source, cancel, error); if (!session) return NULL;
  if (!check_kind(session, home, FALSE, cancel, error)) return NULL;
  g_autofree gchar *id = g_uuid_string_random();
#if EDS_CHECK_VERSION(3, 46, 0)
  g_autoptr(GUri) base = g_uri_parse(home, G_URI_FLAGS_NONE, error);
  const gchar *base_path = g_uri_get_path(base);
  g_autofree gchar *path = g_strdup_printf("%s%s%s/", base_path, g_str_has_suffix(base_path, "/") ? "" : "/", id);
  g_autoptr(GUri) child = g_uri_build(G_URI_FLAGS_NONE, g_uri_get_scheme(base), NULL, g_uri_get_host(base),
    g_uri_get_port(base), path, g_uri_get_query(base), NULL);
  gchar *url = g_uri_to_string(child);
#else
  SoupURI *base = soup_uri_new(home);
  g_autofree gchar *path = g_strdup_printf("%s%s%s/", base->path, g_str_has_suffix(base->path, "/") ? "" : "/", id);
  soup_uri_set_path(base, path); gchar *url = soup_uri_to_string(base, FALSE); soup_uri_free(base);
#endif
  if (!(supports & CWC_DAV_SUPPORTS_AVAILABILITY ? cwc_dav_components_create(session,url,name,description,color,supports,cancel,error):e_webdav_session_mkcalendar_sync(session, url, name, description ?: "", color, supports, cancel, error))) { g_free(url); return NULL; }
  return url;
}
gboolean cwc_dav_collection_update(ESourceRegistry *registry, ESource *source, const gchar *url, const gchar *name,
                                    const gchar *description, const gchar *color, GCancellable *cancel, GError **error) {
  if (!validate_fields(name, color, error)) return FALSE;
  g_autoptr(EWebDAVSession) session = cwc_dav_session_open(registry, source, cancel, error); if (!session) return FALSE;
  if (!check_kind(session, url, TRUE, cancel, error)) return FALSE;
  GSList *changes = NULL;
  changes = g_slist_append(changes, e_webdav_property_change_new_set(E_WEBDAV_NS_DAV, "displayname", name));
  changes = g_slist_append(changes, e_webdav_property_change_new_set(E_WEBDAV_NS_CALDAV, "calendar-description", description ?: ""));
  changes = g_slist_append(changes, e_webdav_property_change_new_set(E_WEBDAV_NS_ICAL, "calendar-color", color));
  gboolean ok = e_webdav_session_update_properties_sync(session, url, changes, cancel, error);
  g_slist_free_full(changes, e_webdav_property_change_free); return ok;
}
gboolean cwc_dav_collection_delete(ESourceRegistry *registry, ESource *source, const gchar *url, GCancellable *cancel, GError **error) {
  g_autoptr(EWebDAVSession) session = cwc_dav_session_open(registry, source, cancel, error); if (!session) return FALSE;
  if (!check_kind(session, url, TRUE, cancel, error)) return FALSE;
  return e_webdav_session_delete_sync(session, url, NULL, NULL, cancel, error);
}
gboolean cwc_dav_sources_refresh(ESourceRegistry *registry, ESource *source, GCancellable *cancel, GError **error) {
  g_autoptr(ESource) account = e_source_registry_find_extension(registry, source, E_SOURCE_EXTENSION_COLLECTION);
  if (account) return e_source_registry_refresh_backend_sync(registry, e_source_get_uid(account), cancel, error);
  if (e_source_has_extension(source, E_SOURCE_EXTENSION_CALENDAR)) {
    g_autoptr(ECalClient) client = cwc_calendar_connect(source, cancel, error);
    return client && e_client_refresh_sync(E_CLIENT(client), cancel, error);
  }
  const gchar *extension=cwc_source_selectable_extension(source);
  if(extension) {
    ICalComponentKind kind=!g_strcmp0(extension,E_SOURCE_EXTENSION_TASK_LIST) ? I_CAL_VTODO_COMPONENT:I_CAL_VJOURNAL_COMPONENT;
    g_autoptr(ECalClient) client=cwc_records_connect(source,kind,cancel,error);
    return client && e_client_refresh_sync(E_CLIENT(client),cancel,error);
  }
  return TRUE;
}
