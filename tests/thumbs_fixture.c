/* Compile as a separate executable: uses the production capture code with
   a real libOBS render engine and only two synthetic color scenes. */
#include "../obs/plugin.c"
#include <stdio.h>

static const char *fixture_name(void *unused){(void)unused;return "Tally test synthetic color";}
static void *fixture_create(obs_data_t *settings,obs_source_t *source){
  (void)source;
  return (void *)(uintptr_t)(obs_data_get_bool(settings,"green")?2:1);
}
static void fixture_destroy(void *v){(void)v;}
static uint32_t fixture_w(void *v){(void)v;return 640;}
static uint32_t fixture_h(void *v){(void)v;return 360;}
static void fixture_render(void *value,gs_effect_t *effect){
  (void)effect;const bool green=(uintptr_t)value==2;
  struct vec4 tint;vec4_set(&tint,green?.02f:.90f,green?.85f:.03f,.02f,1);
  gs_effect_t *solid=obs_get_base_effect(OBS_EFFECT_SOLID);
  gs_eparam_t *color=gs_effect_get_param_by_name(solid,"color");
  gs_effect_set_vec4(color,&tint);
  while(gs_effect_loop(solid,"Solid"))gs_draw_sprite(NULL,0,640,360);
}
static void fixture_step(obs_scene_t *p,obs_scene_t *v){
  obs_source_t *a=p?obs_scene_get_source(p):NULL;
  obs_source_t *b=v?obs_scene_get_source(v):NULL;
  uint64_t r[2]={0};
  tally_publish(a?obs_source_get_name(a):NULL,b?obs_source_get_name(b):NULL,b!=NULL,r);
  schedule_capture(0,r[0],a);schedule_capture(1,r[1],b);
  printf("TEST_REVISIONS %llu %llu\n",(unsigned long long)r[0],(unsigned long long)r[1]);fflush(stdout);
}
int main(int argc,char **argv){
  if(argc!=2)return 9;
  if(!obs_startup("en-US",NULL,NULL))return 1;
  struct obs_video_info vi={.graphics_module=argv[1],.fps_num=30,.fps_den=1,
              .base_width=640,.base_height=360,.output_width=640,.output_height=360,
              .output_format=VIDEO_FORMAT_RGBA,.adapter=0,.gpu_conversion=false,.colorspace=VIDEO_CS_SRGB};
  if(obs_reset_video(&vi)!=OBS_VIDEO_SUCCESS)return 2;
  struct obs_source_info s={0};
  s.id="synthetic_tally_fixture";s.type=OBS_SOURCE_TYPE_INPUT;s.output_flags=OBS_SOURCE_VIDEO|OBS_SOURCE_CUSTOM_DRAW;
  s.get_name=fixture_name;s.create=fixture_create;s.destroy=fixture_destroy;s.get_width=fixture_w;s.get_height=fixture_h;
  s.video_render=fixture_render;obs_register_source(&s);
  obs_data_t *settings=obs_data_create();
  obs_source_t *red=obs_source_create(s.id,"Red Solid",settings,NULL);
  obs_data_set_bool(settings,"green",true);
  obs_source_t *green=obs_source_create(s.id,"Green Solid",settings,NULL);
  obs_data_release(settings);
  obs_scene_t *p=obs_scene_create("Program fixture"),*v=obs_scene_create("Preview fixture");
  if(!red||!green||!p||!v)return 3;
  obs_scene_add(p,red);obs_scene_add(v,green);
  InitializeCriticalSection(&capture_mutex);
  obs_add_tick_callback(capture_tick,NULL);
  if(tally_start()<0)return 4;
  uint8_t link[256];
  if(!tally_url(false,link,sizeof link))return 5;
  printf("TEST_LINK %s\n",link);fflush(stdout);
  fixture_step(p,v);
  if(getchar()!=EOF){fixture_step(v,p);if(getchar()!=EOF){fixture_step(v,NULL);(void)getchar();}}
  clear_capture();obs_remove_tick_callback(capture_tick,NULL);
  if(grab.source){obs_enter_graphics();clear_grab();obs_leave_graphics();}
  running=true; /* service above was started through the actual Rust module */
  events(OBS_FRONTEND_EVENT_EXIT,NULL);
  const bool stopped=closed&&tally_health()==0&&tally_bound_port()==0;
  DeleteCriticalSection(&capture_mutex);
  if(!stopped)return 6;
  puts("Verified OBS exit callback cleared the actual Tally worker and listening port.");
  obs_scene_release(p);obs_scene_release(v);obs_source_release(red);obs_source_release(green);obs_shutdown();
  return 0;
}
