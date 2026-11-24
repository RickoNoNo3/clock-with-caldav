/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "backends/attachment.h"
#include "backends/managed-attachments.h"
#include "attachment-server.h"
#include <glib/gstdio.h>
static void protocol(void) {
  g_autoptr(GError) error=NULL; g_autoptr(GBytes) bytes=g_bytes_new_static("abc\0def",7);
  for(guint scenario=0;scenario<=11;scenario++) {
    g_test_message("Managed attachment scenario %u",scenario);
    g_autoptr(CwcAttachmentServer) server=cwc_attachment_server_start(scenario); g_autoptr(ESource) source=cwc_dav_source("Attachment fixture",server->url,NULL,&error); g_assert_no_error(error); g_autoptr(EWebDAVSession) session=e_webdav_session_new(source);
    g_autofree gchar *home=g_strconcat(server->url,"home/",NULL),*resource=g_strconcat(server->url,"event.ics",NULL); g_autoptr(CwcManagedAttachments) caps=cwc_managed_attachments_discover(session,home,NULL,&error);
    if(caps && caps->supported) cwc_managed_attachments_limits(session,caps,server->url,NULL,&error);
    if(scenario==3) { g_assert_nonnull(caps); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA); g_clear_error(&error); continue; }
    g_assert_no_error(error); g_assert_nonnull(caps);
    if(scenario==1) { g_assert_false(caps->supported); g_assert_null(cwc_managed_attachment_change(session,caps,resource,"\"version-1\"",CWC_ATTACHMENT_ADD,NULL,NULL,bytes,"agenda.bin","application/octet-stream",0,NULL,&error)); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED); g_clear_error(&error); continue; }
    g_assert_true(caps->supported); g_assert_true(caps->max_size_known); g_assert_cmpuint(caps->max_size,==,1024);
    g_autofree gchar *download=cwc_managed_attachment_download_uri(caps,"https://other.invalid/a%20b.bin?q=1",&error); g_assert_no_error(error); if(scenario==4 || scenario==5) { g_autofree gchar *expected=g_strconcat(server->url,"a%20b.bin?q=1",NULL); g_assert_cmpstr(download,==,expected); } else g_assert_cmpstr(download,==,"https://other.invalid/a%20b.bin?q=1");
    g_autoptr(CwcManagedAttachmentResult) result=cwc_managed_attachment_change(session,caps,resource,"\"version-1\"",CWC_ATTACHMENT_ADD,NULL,NULL,bytes,"材料.bin",scenario==0 ? "text/plain; charset=utf-8":"application/octet-stream",0,NULL,&error);
    if(scenario==8 || scenario==9 || scenario==10 || scenario==11) { g_assert_null(result); g_assert_nonnull(error); g_clear_error(&error); g_assert_cmpint(g_atomic_int_get(&server->posts),==,1); continue; }
    g_assert_no_error(error); g_assert_nonnull(result);
    if(scenario==7) { g_assert_true(result->indeterminate); g_assert_false(result->committed); g_assert_cmpint(g_atomic_int_get(&server->posts),==,1); continue; }
    g_assert_true(result->committed); g_assert_nonnull(result->calendar); if(scenario==6) { g_assert_true(result->reload); g_assert_nonnull(result->problem); continue; }
    g_assert_false(result->reload); g_assert_cmpstr(result->managed_id,==,"id-new");
    guint posted=g_atomic_int_get(&server->posts);
    g_assert_null(cwc_managed_attachment_change(session,caps,resource,"\"version-1\"",CWC_ATTACHMENT_UPDATE,"id-old","M",bytes,"a.bin","application/octet-stream",0,NULL,&error)); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT); g_clear_error(&error);
    g_assert_null(cwc_managed_attachment_change(session,caps,resource,"\"version-1\"",CWC_ATTACHMENT_ADD,NULL,"M,M",bytes,"a.bin","application/octet-stream",0,NULL,&error)); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT); g_clear_error(&error);
    g_assert_null(cwc_managed_attachment_change(session,caps,resource,"\"version-1\"",CWC_ATTACHMENT_ADD,NULL,NULL,bytes,"a.bin","application/octet-stream",2,NULL,&error)); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_NO_SPACE); g_clear_error(&error); g_assert_cmpint(g_atomic_int_get(&server->posts),==,posted);
    if(scenario==2) { g_assert_false(caps->per_instance); g_assert_null(cwc_managed_attachment_change(session,caps,resource,"\"version-1\"",CWC_ATTACHMENT_REMOVE,"id-old","M",NULL,NULL,NULL,0,NULL,&error)); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT); g_clear_error(&error); }
    g_autoptr(CwcManagedAttachmentResult) updated=cwc_managed_attachment_change(session,caps,resource,"\"version-1\"",CWC_ATTACHMENT_UPDATE,"id old",NULL,bytes,"agenda.bin","application/octet-stream",0,NULL,&error); g_assert_no_error(error); g_assert_true(updated->committed);
    g_autoptr(CwcManagedAttachmentResult) removed=cwc_managed_attachment_change(session,caps,resource,"\"version-1\"",CWC_ATTACHMENT_REMOVE,"id-old",scenario==2 ? NULL:"M,20300102T100000Z",NULL,NULL,NULL,0,NULL,&error); g_assert_no_error(error); g_assert_true(removed->committed);
  }
}
static void download(void) {
  g_assert_true(cwc_attachment_same_origin("https://Example.test/path","https://example.test:443/file"));
  g_assert_true(cwc_attachment_same_origin("http://example.test/","http://example.test:80/file"));
  g_assert_false(cwc_attachment_same_origin("https://example.test/","http://example.test/"));
  g_assert_false(cwc_attachment_same_origin("https://example.test/","https://example.test:444/"));
  g_assert_false(cwc_attachment_same_origin("/relative","https://example.test/"));
  g_autoptr(CwcAttachmentServer) server=cwc_attachment_server_start(0); g_autoptr(GError) error=NULL; g_autofree gchar *dir=g_dir_make_tmp("cwc-download-XXXXXX",&error); g_assert_no_error(error); g_autofree gchar *path=g_build_filename(dir,"attachment.bin",NULL); g_autoptr(GFile) file=g_file_new_for_path(path);
  const gchar *urls[]={"file.bin","redirect","missing","bad-redirect"};
  for(guint i=0;i<4;i++) { g_autofree gchar *url=g_strconcat(server->url,urls[i],NULL); g_autoptr(ICalProperty) p=cwc_attachment_link(NULL,url,NULL,NULL,&error); g_assert_no_error(error); gboolean ok=cwc_attachment_save_file(NULL,NULL,p,file,NULL,&error); if(i<2) { g_assert_true(ok); g_assert_no_error(error); } else { g_assert_false(ok); g_assert_nonnull(error); g_clear_error(&error); } g_autofree gchar *saved=NULL; g_assert_true(g_file_get_contents(path,&saved,NULL,&error)); g_assert_no_error(error); g_assert_cmpstr(saved,==,"downloaded bytes"); }
  g_assert_cmpint(g_atomic_int_get(&server->credential_leaks),==,0); g_remove(path); g_rmdir(dir);
}
int main(int argc,char **argv) { g_test_init(&argc,&argv,NULL); g_test_add_func("/attachment-http/managed-protocol",protocol); g_test_add_func("/attachment-http/download-and-redirect",download); return g_test_run(); }
