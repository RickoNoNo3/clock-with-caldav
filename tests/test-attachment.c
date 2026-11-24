/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "backends/attachment.h"
#include <glib/gstdio.h>
static void data(void) {
  guint8 binary[]={0,1,2,255,0,13,10}; g_autoptr(GBytes) bytes=g_bytes_new(binary,sizeof binary); g_autoptr(GError) error=NULL;
  g_autoptr(ICalProperty) property=cwc_attachment_embed(NULL,bytes,"材料; \"版本\".bin","application/octet-stream",&error); g_assert_no_error(error); g_assert_nonnull(property);
  g_autofree gchar *wire=i_cal_property_as_ical_string(property); g_autoptr(ICalProperty) parsed=i_cal_property_new_from_string(wire); g_assert_nonnull(parsed); g_autoptr(GBytes) decoded=cwc_attachment_data(parsed,&error); g_assert_no_error(error); g_assert_true(g_bytes_equal(decoded,bytes));
  g_autofree gchar *name=cwc_attachment_name(parsed); g_assert_cmpstr(name,==,"材料; \"版本\".bin");
  g_autoptr(GBytes) empty=g_bytes_new(NULL,0); g_autoptr(ICalProperty) zero=cwc_attachment_embed(NULL,empty,"empty.txt","text/plain",&error); g_assert_no_error(error); g_autofree gchar *zero_wire=i_cal_property_as_ical_string(zero); g_autoptr(ICalProperty) zero_parsed=i_cal_property_new_from_string(zero_wire); g_autoptr(GBytes) zero_data=cwc_attachment_data(zero_parsed,&error); g_assert_no_error(error); g_assert_cmpuint(g_bytes_get_size(zero_data),==,0);
  g_autoptr(ICalProperty) invalid=i_cal_property_new_from_string("ATTACH;VALUE=BINARY;ENCODING=BASE64:!!!"); g_assert_null(cwc_attachment_data(invalid,&error)); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA); g_clear_error(&error);
  g_autoptr(ICalProperty) path=cwc_attachment_link(NULL,"https://example.test/document","../../bad\\name.pdf","application/pdf",&error); g_assert_no_error(error); g_autofree gchar *base=cwc_attachment_name(path); g_assert_cmpstr(base,==,"name.pdf");
  g_autoptr(ICalParameter) extra=i_cal_parameter_new_x("preserve"); i_cal_parameter_set_xname(extra,"X-ATTACH-TEST"); i_cal_property_add_parameter(path,extra);
  g_autoptr(ICalProperty) replacement=cwc_attachment_embed(path,bytes,"new.bin","application/octet-stream",&error); g_assert_no_error(error); g_autofree gchar *replaced=i_cal_property_as_ical_string(replacement); g_assert_nonnull(strstr(replaced,"X-ATTACH-TEST=preserve"));
}
static void files(void) {
  g_autoptr(GError) error=NULL; g_autofree gchar *dir=g_dir_make_tmp("cwc-attachment-files-XXXXXX",&error); g_assert_no_error(error); g_autofree gchar *input=g_build_filename(dir,"source.bin",NULL),*output=g_build_filename(dir,"saved.bin",NULL); g_assert_true(g_file_set_contents(input,"abc\0def",7,&error)); g_assert_no_error(error);
  g_autoptr(GFile) source=g_file_new_for_path(input),destination=g_file_new_for_path(output); g_autoptr(ICalProperty) property=cwc_attachment_read_file(NULL,source,NULL,&error); g_assert_no_error(error);
  g_assert_true(cwc_attachment_save_file(NULL,NULL,property,destination,NULL,&error)); g_assert_no_error(error); g_autofree gchar *saved=NULL; gsize length=0; g_assert_true(g_file_get_contents(output,&saved,&length,&error)); g_assert_no_error(error); g_assert_cmpuint(length,==,7); g_assert_cmpmem(saved,length,"abc\0def",7);
  g_autoptr(GFileOutputStream) large=g_file_replace(source,NULL,FALSE,G_FILE_CREATE_PRIVATE,NULL,&error); g_assert_no_error(error); g_assert_true(g_seekable_truncate(G_SEEKABLE(large),CWC_ATTACHMENT_INLINE_LIMIT+1,NULL,&error)); g_assert_no_error(error); g_assert_true(g_output_stream_close(G_OUTPUT_STREAM(large),NULL,&error)); g_assert_no_error(error);
  g_assert_null(cwc_attachment_read_file(NULL,source,NULL,&error)); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_NO_SPACE); g_clear_error(&error);
  g_autoptr(GCancellable) cancel=g_cancellable_new(); g_cancellable_cancel(cancel); g_assert_false(cwc_attachment_save_file(NULL,NULL,property,destination,cancel,&error)); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_CANCELLED); g_clear_error(&error);
  g_autofree gchar *again=NULL; g_assert_true(g_file_get_contents(output,&again,&length,&error)); g_assert_no_error(error); g_assert_cmpmem(again,length,saved,7); g_remove(input); g_remove(output); g_rmdir(dir);
}
int main(int argc,char **argv) { g_test_init(&argc,&argv,NULL); g_test_add_func("/attachment/data-and-metadata",data); g_test_add_func("/attachment/files-and-cancel",files); return g_test_run(); }
