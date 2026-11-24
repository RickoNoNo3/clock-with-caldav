/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <wayland-client.h>
#include <linux/input-event-codes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
/* Version 1 request ABI of wlr-virtual-pointer-unstable-v1. The private
 * compositor owns the input device throughout the command stream. */
static const struct wl_message pointer_requests[]={
  {"motion","uff",NULL},{"motion_absolute","uuuuu",NULL},{"button","uuu",NULL},
  {"axis","uuf",NULL},{"frame","",NULL},{"axis_source","u",NULL},
  {"axis_stop","uu",NULL},{"axis_discrete","uufi",NULL},{"destroy","",NULL}
};
static const struct wl_interface pointer_interface={"zwlr_virtual_pointer_v1",1,9,pointer_requests,0,NULL};
static const struct wl_interface *create_types[]={&wl_seat_interface,&pointer_interface};
static const struct wl_message manager_requests[]={{"create_virtual_pointer","?on",create_types},{"destroy","",NULL}};
static const struct wl_interface manager_interface={"zwlr_virtual_pointer_manager_v1",1,2,manager_requests,0,NULL};
static struct wl_proxy *manager;
static void global(void *data,struct wl_registry *registry,uint32_t name,const char *interface,uint32_t version) {
  (void)data;(void)version;
  if(!strcmp(interface,manager_interface.name)) manager=wl_registry_bind(registry,name,&manager_interface,1);
}
static void removed(void *data,struct wl_registry *registry,uint32_t name) {(void)data;(void)registry;(void)name;}
static const struct wl_registry_listener listener={global,removed};
static uint32_t milliseconds(void) {struct timespec now;clock_gettime(CLOCK_MONOTONIC,&now);return (uint32_t)((uint64_t)now.tv_sec*1000+now.tv_nsec/1000000);}
static void frame(struct wl_proxy *pointer) {wl_proxy_marshal_flags(pointer,4,NULL,1,0);}
int main(int argc,char **argv) {
  if(!getenv("CWC_TEST_ISOLATED") || strcmp(getenv("CWC_TEST_ISOLATED"),"1")) {fprintf(stderr,"An isolated test session is required\n");return 2;}
  if(argc!=3) {fprintf(stderr,"Usage: wayland-input WIDTH HEIGHT\n");return 2;}
  unsigned width=strtoul(argv[1],NULL,10),height=strtoul(argv[2],NULL,10);if(!width || !height) return 2;
  struct wl_display *display=wl_display_connect(NULL);if(!display) return 3;
  struct wl_registry *registry=wl_display_get_registry(display);wl_registry_add_listener(registry,&listener,NULL);
  if(wl_display_roundtrip(display)<0 || !manager) {fprintf(stderr,"Private compositor has no virtual pointer protocol\n");return 3;}
  struct wl_proxy *pointer=wl_proxy_marshal_flags(manager,0,&pointer_interface,1,0,NULL,NULL);
  if(wl_display_roundtrip(display)<0) return 3;
  puts("ready");fflush(stdout);char line[256],command[32];unsigned x,y;
  while(fgets(line,sizeof line,stdin)) {
    if(sscanf(line,"%31s %u %u",command,&x,&y)!=3 || x>=width || y>=height || (strcmp(command,"move") && strcmp(command,"click"))) return 2;
    wl_proxy_marshal_flags(pointer,1,NULL,1,0,milliseconds(),x,y,width,height);frame(pointer);
    if(wl_display_roundtrip(display)<0) return 3;
    if(!strcmp(command,"click")) {
      wl_proxy_marshal_flags(pointer,2,NULL,1,0,milliseconds(),BTN_LEFT,WL_POINTER_BUTTON_STATE_PRESSED);frame(pointer);
      if(wl_display_roundtrip(display)<0) return 3;
      usleep(100000);
      wl_proxy_marshal_flags(pointer,2,NULL,1,0,milliseconds(),BTN_LEFT,WL_POINTER_BUTTON_STATE_RELEASED);frame(pointer);
      if(wl_display_roundtrip(display)<0) return 3;
    }
    puts("ok");fflush(stdout);
  }
  wl_proxy_marshal_flags(pointer,8,NULL,1,WL_MARSHAL_FLAG_DESTROY);wl_display_roundtrip(display);
  wl_proxy_destroy(manager);wl_registry_destroy(registry);wl_display_disconnect(display);return 0;
}
