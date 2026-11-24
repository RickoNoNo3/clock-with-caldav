/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Test-only realtime input; monotonic clocks and host clock state are unchanged. */
#define _GNU_SOURCE
#include <time.h>
#include <sys/time.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <fcntl.h>
#include <stdlib.h>
#include <stdint.h>
static int instant(int64_t *value) {
  const char *path=getenv("CWC_TEST_REALTIME");if(!path) return 0;
  int fd=open(path,O_RDONLY|O_CLOEXEC);if(fd<0) return 0;
  char text[64];ssize_t length=read(fd,text,sizeof text-1);close(fd);if(length<=0) return 0;
  text[length]=0;char *end;*value=strtoll(text,&end,10);return end!=text && (*end==0 || *end=='\n');
}
int clock_gettime(clockid_t id,struct timespec *out) {
  int64_t value;if((id==CLOCK_REALTIME || id==CLOCK_REALTIME_COARSE) && instant(&value)) {out->tv_sec=value/1000000;out->tv_nsec=(value%1000000)*1000;return 0;}
  return syscall(SYS_clock_gettime,id,out);
}
int gettimeofday(struct timeval *out,void *zone) {
  int result=syscall(SYS_gettimeofday,out,zone);int64_t value;
  if(!result && instant(&value)) {out->tv_sec=value/1000000;out->tv_usec=value%1000000;}return result;
}
time_t time(time_t *out) {
  struct timespec value;if(clock_gettime(CLOCK_REALTIME,&value)) return (time_t)-1;
  if(out) *out=value.tv_sec;
  return value.tv_sec;
}
