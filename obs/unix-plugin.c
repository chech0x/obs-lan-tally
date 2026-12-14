#include <pthread.h>
#include <string.h>
#include <obs-module.h>
#include <obs-frontend-api.h>
#include <graphics/vec4.h>
#include "tally-unix.h"
#ifdef __APPLE__
#include <stdatomic.h>
#include "tally-ipc.h"
static struct tally_ipc *control;
static atomic_bool peer_stop;
static void request_peer_stop(void *unused){(void)unused;atomic_store(&peer_stop,true);}
static void close_control(void){
    tally_ipc_close(control);control=NULL;atomic_store(&peer_stop,false);
}
#endif

OBS_DECLARE_MODULE();

extern int tally_start(void);
extern int tally_start_alternate(void);
extern void tally_stop(void);
extern uint16_t tally_bound_port(void);
extern void tally_publish(const char *program,const char *preview,bool studio,uint64_t *revisions);
extern void tally_pixels(uint8_t role,uint64_t revision,const uint8_t *data,size_t stride,uint16_t w,uint16_t h);
static bool running=false,closed=false;
/* Stage a tiny scene render over successive libOBS video ticks. Only CPU copying
   is done on the video tick; JPEG encoding has a bounded, separate Rust queue. */
typedef struct {obs_source_t *source;uint64_t revision;} capture_req;
static pthread_mutex_t capture_mutex=PTHREAD_MUTEX_INITIALIZER;
static capture_req queued[2];
static uint64_t wanted[2];
static struct {
  obs_source_t *source;
  uint64_t revision;
  uint8_t role;
  unsigned stage;
  uint16_t width,height;
  gs_texrender_t *texture;
  gs_stagesurf_t *surface;
} grab;
static void schedule_capture(uint8_t role,uint64_t revision,obs_source_t *source){
  if(!revision)return;
  obs_source_t *ref=source?obs_source_get_ref(source):NULL;
  pthread_mutex_lock(&capture_mutex);
  obs_source_t *old=queued[role].source;
  queued[role]=(capture_req){ref,revision};
  wanted[role]=revision;
  pthread_mutex_unlock(&capture_mutex);
  if(old)obs_source_release(old);
}
static void clear_grab(void){
  if(grab.surface)gs_stagesurface_destroy(grab.surface);
  if(grab.texture)gs_texrender_destroy(grab.texture);
  if(grab.source)obs_source_release(grab.source);
  memset(&grab,0,sizeof grab);
}
static void clear_capture(void){
  obs_source_t *a,*b;
  pthread_mutex_lock(&capture_mutex);
  a=queued[0].source;b=queued[1].source;
  memset(queued,0,sizeof queued);memset(wanted,0,sizeof wanted);
  pthread_mutex_unlock(&capture_mutex);
  if(a)obs_source_release(a);
  if(b)obs_source_release(b);
  /* grab belongs exclusively to the tick thread until its callback is removed. */
}
static void capture_tick(void *unused,float delta){
  (void)unused;(void)delta;
  if(pthread_mutex_trylock(&capture_mutex)!=0)return;
  if(!grab.source){
    for(uint8_t i=0;i<2;i++)if(queued[i].source){
      grab.source=queued[i].source;grab.revision=queued[i].revision;grab.role=i;
      queued[i]=(capture_req){0};break;
    }
  }
  bool active=grab.source!=NULL;
  bool matching=active&&grab.revision==wanted[grab.role];
  pthread_mutex_unlock(&capture_mutex);
  if(!active)return;
  obs_enter_graphics();
  if(!matching){clear_grab();obs_leave_graphics();return;}
  if(grab.stage==0){
    const uint32_t sw=obs_source_get_width(grab.source), sh=obs_source_get_height(grab.source);
    if(!sw||!sh){clear_grab();obs_leave_graphics();return;}
    grab.width=(uint16_t)(sw>=sh?320:(uint64_t)sw*320/sh);
    grab.height=(uint16_t)(sh>=sw?320:(uint64_t)sh*320/sw);
    if(!grab.width)grab.width=1;
    if(!grab.height)grab.height=1;
    grab.texture=gs_texrender_create(GS_RGBA,GS_ZS_NONE);
    grab.surface=gs_stagesurface_create(grab.width,grab.height,GS_RGBA);
    if(!grab.texture||!grab.surface||!gs_texrender_begin_with_color_space(grab.texture,grab.width,grab.height,GS_CS_SRGB)){
      clear_grab();obs_leave_graphics();return;
    }
    struct vec4 background;
    vec4_set(&background,0,0,0,1);
    gs_clear(GS_CLEAR_COLOR,&background,0,0);
    gs_projection_push();gs_viewport_push();gs_blend_state_push();
    gs_ortho(0,(float)sw,0,(float)sh,-100,100);
    gs_set_viewport(0,0,grab.width,grab.height);
    obs_source_video_render(grab.source);
    gs_blend_state_pop();gs_viewport_pop();gs_projection_pop();
    gs_texrender_end(grab.texture);
    grab.stage=1;
  }else if(grab.stage==1){
    gs_stage_texture(grab.surface,gs_texrender_get_texture(grab.texture));grab.stage=2;
  }else{
    uint8_t *data=NULL;uint32_t stride=0;
    if(gs_stagesurface_map(grab.surface,&data,&stride)){
      tally_pixels(grab.role,grab.revision,data,stride,grab.width,grab.height);
      gs_stagesurface_unmap(grab.surface);
    }
    clear_grab();
  }
  obs_leave_graphics();
}
static void snapshot(void){
    if(!running||closed)return;
    const bool studio=obs_frontend_preview_program_mode_active();
    obs_source_t *program=obs_frontend_get_current_scene();
    obs_source_t *preview=studio?obs_frontend_get_current_preview_scene():NULL;
    uint64_t revisions[2]={0};
    tally_publish(program?obs_source_get_name(program):NULL,preview?obs_source_get_name(preview):NULL,studio,revisions);
    schedule_capture(0,revisions[0],program);schedule_capture(1,revisions[1],preview);
    if(program)obs_source_release(program);
    if(preview)obs_source_release(preview);
}
bool tally_unix_active(void){
#ifdef __APPLE__
    if(running&&atomic_exchange(&peer_stop,false)){
        tally_unix_stop();
        blog(LOG_INFO,"OBS Tally LAN: stopped on request from another local Tally");
    }
#endif
    if(running&&tally_health()<=0){
        running=false;clear_capture();
#ifdef __APPLE__
        close_control();
#endif
        blog(LOG_WARNING,"OBS Tally LAN: HTTP worker exited unexpectedly; explicit restart required");
    }
    if(running){
        if(tally_recovery_pending()){
            blog(LOG_INFO,"OBS Tally LAN: transport recovered at the same port");
        }
        snapshot(); /* sample actual Program/Preview even if an event was missed */
    }
    return running;
}
int tally_unix_start(bool alternate){
    if(closed)return -2;
    const int result=alternate?tally_start_alternate():tally_start();
    if(result>=0){running=true;
#ifdef __APPLE__
        if(result==0&&tally_bound_port()==8773){
            close_control();
            control=tally_ipc_open(8773,request_peer_stop,NULL);
            if(!control)blog(LOG_WARNING,"OBS Tally LAN: local port handoff unavailable; server still works");
        }
#endif
        if(tally_unix_active())snapshot();
        blog(LOG_INFO,"OBS Tally LAN: start requested (port=%u)",(unsigned)tally_bound_port());}
    else blog(LOG_WARNING,"OBS Tally LAN: start failed (code=%d)",result);
    return result;
}
void tally_unix_stop(void){
#ifdef __APPLE__
    close_control();
#endif
    if(running){
        const uint16_t port=tally_bound_port();
        running=false;clear_capture();tally_stop();
        blog(LOG_INFO,"OBS Tally LAN: stopped (port=%u)",(unsigned)port);
    }else tally_stop();
}
static void tools_menu(void *data){(void)data;if(!closed)tally_ui_show();}
static void events(enum obs_frontend_event event,void *data){
    (void)data;
    switch(event){
    case OBS_FRONTEND_EVENT_EXIT:
        closed=true;
        tally_unix_stop();
        tally_ui_close();
        break;
    case OBS_FRONTEND_EVENT_SCENE_CHANGED:
    case OBS_FRONTEND_EVENT_PREVIEW_SCENE_CHANGED:
    case OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED:
    case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
    case OBS_FRONTEND_EVENT_STUDIO_MODE_ENABLED:
    case OBS_FRONTEND_EVENT_STUDIO_MODE_DISABLED:
    case OBS_FRONTEND_EVENT_FINISHED_LOADING:
    case OBS_FRONTEND_EVENT_TRANSITION_STOPPED:
        snapshot();
        break;
    default:break;
    }
}
bool obs_module_load(void){
    obs_add_tick_callback(capture_tick,NULL);
    obs_frontend_add_tools_menu_item("OBS Tally LAN",tools_menu,NULL);
    obs_frontend_add_event_callback(events,NULL);
    blog(LOG_INFO,"OBS Tally LAN: loaded (server initially stopped)");
    return true;
}
void obs_module_unload(void){
    closed=true;
    obs_frontend_remove_event_callback(events,NULL);
    obs_remove_tick_callback(capture_tick,NULL);
    tally_unix_stop();
    clear_capture();
    if(grab.source){obs_enter_graphics();clear_grab();obs_leave_graphics();}
    tally_ui_close();
}
const char *obs_module_name(void){return "OBS Tally LAN";}
const char *obs_module_description(void){return "Read-only Program and Preview tally over local WebSocket";}
