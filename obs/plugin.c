#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <obs-module.h>
#include <obs-frontend-api.h>
#include <graphics/vec4.h>
#include "tally-ipc.h"
#include "tally-conflict.h"

OBS_DECLARE_MODULE();

extern int tally_start(void);
extern int tally_start_alternate(void);
extern uint32_t tally_preferred_ipv4(void);
extern uint16_t tally_bound_port(void);
extern void tally_stop(void);
extern int tally_health(void);
extern bool tally_rotate_key(bool confirmed);
extern bool tally_key_changed(void);
extern bool tally_recovery_pending(void);
extern void tally_publish(const char *program,const char *preview,bool studio,uint64_t *revisions);
extern void tally_pixels(uint8_t role,uint64_t revision,const uint8_t *data,size_t stride,uint16_t w,uint16_t h);
extern size_t tally_url(bool mdns,uint8_t *out,size_t capacity);
extern size_t tally_qr(bool prefer_mdns,uint8_t *out,size_t capacity);
static HWND panel, message, ip_text, mdns_text, control, copy_button;
static HINSTANCE owner_hinstance;
static const wchar_t CLASS_NAME[]=L"OBS_TALLY_LAN_TOOL_PANEL";
static bool running=false, closed=false, watchdog_warning=false;
static uint8_t qr[4096], ip[150], mdns[150];
static size_t side;
static enum {BTN_TOGGLE=100,BTN_COPY=101,BTN_MDNS=102,BTN_QR=103,BTN_PIN=104,BTN_ROTATE_KEY=105} btns;
static HBRUSH background_brush,field_brush;
static HFONT heading_font;
static HWND copy_mdns,qr_toggle,pin,rotate_key;
static bool fallback_qr;
static struct tally_ipc *listener_ipc;
static volatile LONG peer_stop_requested;
enum {TALLY_REBIND=17, TALLY_HEALTH_TIMER=18, WM_TALLY_PEER_STOP=WM_APP+0x472};
static unsigned retries;

/* Stage a tiny scene render over successive libOBS video ticks. Only CPU copying
   is done on the video tick; JPEG encoding has a bounded, separate Rust queue. */
typedef struct {obs_source_t *source;uint64_t revision;} capture_req;
static CRITICAL_SECTION capture_mutex;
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
  EnterCriticalSection(&capture_mutex);
  obs_source_t *old=queued[role].source;
  queued[role]=(capture_req){ref,revision};
  wanted[role]=revision;
  LeaveCriticalSection(&capture_mutex);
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
  EnterCriticalSection(&capture_mutex);
  a=queued[0].source;b=queued[1].source;
  memset(queued,0,sizeof queued);memset(wanted,0,sizeof wanted);
  LeaveCriticalSection(&capture_mutex);
  if(a)obs_source_release(a);
  if(b)obs_source_release(b);
  /* grab belongs exclusively to the tick thread until its callback is removed. */
}
static void capture_tick(void *unused,float delta){
  (void)unused;(void)delta;
  if(!TryEnterCriticalSection(&capture_mutex))return;
  if(!grab.source){
    for(uint8_t i=0;i<2;i++)if(queued[i].source){
      grab.source=queued[i].source;grab.revision=queued[i].revision;grab.role=i;
      queued[i]=(capture_req){0};break;
    }
  }
  bool active=grab.source!=NULL;
  bool matching=active&&grab.revision==wanted[grab.role];
  LeaveCriticalSection(&capture_mutex);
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
static void set_utf8(HWND w,const uint8_t *src){
  wchar_t converted[256];
  if(MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,(const char*)src,-1,converted,256)>0)SetWindowTextW(w,converted);
}
static void show_stopped(const wchar_t *reason){
  SetWindowTextW(message,reason);
  SetWindowTextW(ip_text,L"");
  SetWindowTextW(mdns_text,L"");
  SetWindowTextW(control,L"Iniciar Tally");
  side=0;ip[0]=0;mdns[0]=0;fallback_qr=false;
  EnableWindow(copy_mdns,FALSE);EnableWindow(qr_toggle,FALSE);
  EnableWindow(copy_button,FALSE);EnableWindow(rotate_key,FALSE);
  InvalidateRect(panel,NULL,TRUE);
}
static void clear_running(const wchar_t *reason,bool failed){
  if(!running)return;
  const unsigned short port=tally_bound_port();
  running=false;
  watchdog_warning=false;
  if(panel)KillTimer(panel,TALLY_HEALTH_TIMER);
  struct tally_ipc *ipc=listener_ipc;listener_ipc=NULL;
  tally_ipc_close(ipc);
  InterlockedExchange(&peer_stop_requested,0);
  clear_capture();
  if(failed)blog(LOG_WARNING,"OBS Tally LAN: HTTP worker exited unexpectedly; explicit restart required");
  else {tally_stop();blog(LOG_INFO,"OBS Tally LAN: stopped (port=%u)",(unsigned)port);}
  if(panel)show_stopped(reason);
}
static void stop_running(const wchar_t *reason){clear_running(reason,false);}
static void refresh_links(bool reset_preference);
static void check_health(void){
  if(!running)return;
  const int health=tally_health();
  if(health<=0){clear_running(L"Se detuvo el servicio. Pulsa Iniciar Tally para volver a abrirlo.",true);return;}
  if(health==2&&!watchdog_warning){
    watchdog_warning=true;
    blog(LOG_WARNING,"OBS Tally LAN: transport stalled, retaining address and waiting for safe recovery");
    SetWindowTextW(message,L"Recuperando la conexi\u00f3n sin cambiar el enlace...");
  }
  if(tally_recovery_pending()){
    watchdog_warning=false;
    blog(LOG_INFO,"OBS Tally LAN: transport recovered at the same port");
    SetWindowTextW(message,L"En l\u00ednea. Escanea desde la misma Wi-Fi.");
  }
  if(tally_key_changed())refresh_links(false);
  snapshot(); /* sample actual Program/Preview even if an OBS event was missed */
}
static void remote_stop(void *p){
  HWND hwnd=(HWND)p;
  InterlockedExchange(&peer_stop_requested,1);
  PostMessageW(hwnd,WM_TALLY_PEER_STOP,0,0);
}
static void ready_panel(void){
  running=true;
  check_health();if(!running)return;
  const uint16_t port=tally_bound_port();
  listener_ipc=tally_ipc_open(port,remote_stop,panel);
  blog(LOG_INFO,"OBS Tally LAN: listening (port=%u)",(unsigned)port);
  SetTimer(panel,TALLY_HEALTH_TIMER,500,NULL);
  snapshot();
  refresh_links(true);
  SetWindowTextW(message,L"En l\u00ednea. Escanea desde la misma Wi-Fi.");
  SetWindowTextW(control,L"Detener Tally");
}
static void refresh_links(bool reset_preference){
  ip[0]=0;mdns[0]=0;
  if(tally_url(false,ip,sizeof ip))set_utf8(ip_text,ip);
  else SetWindowTextW(ip_text,L"");
  if(tally_url(true,mdns,sizeof mdns))set_utf8(mdns_text,mdns);
  else SetWindowTextW(mdns_text,L"mDNS no disponible. Usa la IP del QR.");
  if(reset_preference)fallback_qr=!mdns[0];
  if(!mdns[0])fallback_qr=true;
  side=tally_qr(!fallback_qr,qr,sizeof qr);
  SetWindowTextW(qr_toggle,fallback_qr&&mdns[0]?L"Mostrar QR mDNS":L"Mostrar QR por IP");
  EnableWindow(copy_mdns,mdns[0]!=0);EnableWindow(qr_toggle,mdns[0]!=0);
  EnableWindow(copy_button,ip[0]!=0);EnableWindow(rotate_key,running);
  InvalidateRect(panel,NULL,TRUE);
}
static void rotate_listener_key(void){
  check_health();
  if(!running)return;
  int choice=MessageBoxW(panel,
    L"El enlace y QR anteriores dejar\u00e1n de funcionar. Quienes est\u00e9n conectados tendr\u00e1n que escanear el nuevo QR. Tally seguir\u00e1 activo.",
    L"OBS Tally LAN: renovar clave de acceso",MB_OKCANCEL|MB_ICONQUESTION|MB_DEFBUTTON2);
  if(choice!=IDOK)return;
  if(!tally_rotate_key(true)){
    SetWindowTextW(message,L"No se guard\u00f3 la nueva clave. Tu enlace no cambi\u00f3.");
    return;
  }
  (void)tally_key_changed();
  refresh_links(false);
  SetWindowTextW(message,L"Clave renovada. Comparte el nuevo QR.");
}
static void toggle(void){
  check_health();
  if(running){stop_running(L"Detenido");return;}
  int result=tally_start();
  if(result==-3){
    blog(LOG_INFO,"OBS Tally LAN: preferred port occupied (port=8773)");
    const uint32_t ip_addr=tally_preferred_ipv4();
    struct tally_peer old_peer={0};
    bool verified=ip_addr&&tally_ipc_probe(ip_addr,8773,&old_peer);
    if(verified){
      const int choice=MessageBoxW(panel,
        L"Identifiqu\u00e9 otro servicio OBS Tally LAN en el puerto 8773.\\n\\n"
        L"S\u00ed: detener ese Tally y ocupar el mismo puerto (OBS no se cierra).\\n"
        L"No: dejarlo activo e iniciar este Tally en un puerto libre.\\n"
        L"Cancelar: no cambiar nada.",
        L"OBS Tally LAN: otro Tally activo",MB_YESNOCANCEL|MB_ICONQUESTION|MB_DEFBUTTON3);
      const enum tally_conflict action=tally_conflict_decide(verified,
          choice==IDYES?TALLY_REUSE:choice==IDNO?TALLY_ALTERNATE:TALLY_CANCEL);
      if(action==TALLY_REUSE){
        if(!tally_ipc_request_stop(ip_addr,8773,&old_peer)){
          show_stopped(L"No pude confirmar el Tally anterior. No se detuvo nada; reintenta.");
          return;
        }
        SetWindowTextW(message,L"Esperando que el Tally anterior libere el puerto...");
        EnableWindow(control,FALSE);
        retries=0;
        if(!SetTimer(panel,TALLY_REBIND,100,NULL)){
          EnableWindow(control,TRUE);
          show_stopped(L"El otro Tally recibi\u00f3 la orden; pulsa Iniciar nuevamente.");
        }
        return;
      }
      if(action==TALLY_CANCEL){show_stopped(L"No se cambi\u00f3 nada.");return;}
      result=tally_start_alternate();
    }else{
      const int choice=MessageBoxW(panel,
        L"El puerto 8773 est\u00e1 ocupado por un proceso no identificado como Tally.\\n\\n"
        L"\u00bfQuieres iniciar en otro puerto sin detenerlo?",
        L"OBS Tally LAN: puerto ocupado",MB_YESNO|MB_ICONQUESTION|MB_DEFBUTTON2);
      if(tally_conflict_decide(verified,choice==IDYES?TALLY_ALTERNATE:TALLY_CANCEL)!=TALLY_ALTERNATE){show_stopped(L"Puerto 8773 ocupado. No se detuvo nada.");return;}
      result=tally_start_alternate();
    }
  }
  if(result<0){
    blog(LOG_WARNING,"OBS Tally LAN: start failed (code=%d)",result);
    show_stopped(result==-1?L"No se encontr\u00f3 una direcci\u00f3n LAN.":L"No se pudo abrir el puerto de Tally.");return;
  }
  ready_panel();
}
static void clip(HWND hwnd,const uint8_t *link){
  if(!running||!link[0])return;
  wchar_t wide[256];
  const int len=MultiByteToWideChar(CP_UTF8,0,(const char*)link,-1,wide,256);
  if(len<=0||!OpenClipboard(hwnd))return;
  HGLOBAL mem=GlobalAlloc(GMEM_MOVEABLE,(size_t)len*sizeof(wchar_t));
  if(mem){void *ptr=GlobalLock(mem);if(ptr){memcpy(ptr,wide,(size_t)len*sizeof(wchar_t));GlobalUnlock(mem);if(EmptyClipboard()&&SetClipboardData(CF_UNICODETEXT,mem))mem=NULL;}if(mem)GlobalFree(mem);}
  CloseClipboard();
}
static LRESULT CALLBACK wndProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp){
  switch(msg){
    case WM_TALLY_PEER_STOP:
      if(InterlockedExchange(&peer_stop_requested,0)==1&&running)
        stop_running(L"Detenido a solicitud de tu otro Tally.");
      return 0;
    case WM_TIMER:
      if(wp==TALLY_HEALTH_TIMER){check_health();return 0;}
      if(wp==TALLY_REBIND){
        int result=tally_start();
        if(result>=0||result!=-3||++retries>=20){
          KillTimer(hwnd,TALLY_REBIND);EnableWindow(control,TRUE);
          if(result>=0)ready_panel();else show_stopped(L"Puerto a\u00fan ocupado. Reintenta o selecciona otro puerto.");
        }
        return 0;
      }
      break;

    case WM_CLOSE: ShowWindow(hwnd,SW_HIDE);return 0;
    case WM_COMMAND:
      if(LOWORD(wp)==BTN_TOGGLE&&HIWORD(wp)==BN_CLICKED)toggle();
      if(LOWORD(wp)==BTN_COPY&&HIWORD(wp)==BN_CLICKED)clip(hwnd,ip);
      if(LOWORD(wp)==BTN_ROTATE_KEY&&HIWORD(wp)==BN_CLICKED)rotate_listener_key();
      if(LOWORD(wp)==BTN_MDNS&&HIWORD(wp)==BN_CLICKED)clip(hwnd,mdns);
      if(LOWORD(wp)==BTN_QR&&HIWORD(wp)==BN_CLICKED&&running&&mdns[0]){
        fallback_qr=!fallback_qr;side=tally_qr(!fallback_qr,qr,sizeof qr);
        SetWindowTextW(qr_toggle,fallback_qr?L"Mostrar QR mDNS":L"Mostrar QR por IP");
        InvalidateRect(panel,NULL,TRUE);
      }
      if(LOWORD(wp)==BTN_PIN&&HIWORD(wp)==BN_CLICKED){
        bool on=SendMessageW(pin,BM_GETCHECK,0,0)==BST_CHECKED;
        SetWindowPos(hwnd,on?HWND_TOPMOST:HWND_NOTOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
      }
      return 0;
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORBTN:{
      HDC dc=(HDC)wp;
      HWND ctrl=(HWND)lp;
      const bool editable=ctrl==ip_text||ctrl==mdns_text;
      SetBkColor(dc,editable?RGB(35,39,66):RGB(21,25,52));
      COLORREF color=RGB(247,248,255);
      if(ctrl==message)color=running?RGB(156,241,191):RGB(255,175,174);
      SetTextColor(dc,color);
      return (LRESULT)(editable?field_brush:background_brush);
    }
    case WM_PAINT:{
      PAINTSTRUCT ps;HDC dc=BeginPaint(hwnd,&ps);
      if(side){
        RECT board={16,50,286,320};FillRect(dc,&board,GetStockObject(WHITE_BRUSH));
        int step=270/(int)(side+8);int origin=16+(270-step*(int)side)/2;
        for(size_t y=0;y<side;y++)for(size_t x=0;x<side;x++)if(qr[y*side+x]){
          RECT r={origin+step*(int)x,origin+34+step*(int)y,origin+step*(int)(x+1),origin+34+step*(int)(y+1)};
          FillRect(dc,&r,GetStockObject(BLACK_BRUSH));
        }
      }
      EndPaint(hwnd,&ps);return 0;
    }
    default:break;
  }
  return DefWindowProcW(hwnd,msg,wp,lp);
}
static HWND item(const wchar_t *kind,const wchar_t *s,int x,int y,int w,int h,DWORD style,int id){
    HWND it=CreateWindowExW(0,kind,s,WS_CHILD|WS_VISIBLE|style,x,y,w,h,panel,(HMENU)(INT_PTR)id,owner_hinstance,NULL);
    if(it)SendMessageW(it,WM_SETFONT,(WPARAM)GetStockObject(DEFAULT_GUI_FONT),TRUE);
    return it;
}
static void open_panel(void *ctx){
    (void)ctx;
    if(closed)return;
    if(!panel){
        WNDCLASSW wc={0};wc.lpfnWndProc=wndProc;wc.hInstance=owner_hinstance;wc.hCursor=LoadCursorW(NULL,MAKEINTRESOURCEW(32512));
        if(!background_brush)background_brush=CreateSolidBrush(RGB(21,25,52));
        if(!field_brush)field_brush=CreateSolidBrush(RGB(35,39,66));
        wc.hbrBackground=background_brush;wc.lpszClassName=CLASS_NAME;
        if(!RegisterClassW(&wc)&&GetLastError()!=ERROR_CLASS_ALREADY_EXISTS)return;
        panel=CreateWindowExW(WS_EX_TOPMOST,CLASS_NAME,L"OBS Tally LAN",WS_OVERLAPPED|WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX,
                               CW_USEDEFAULT,CW_USEDEFAULT,640,506,NULL,NULL,owner_hinstance,NULL);
        if(!panel)return;
        HWND title=item(L"STATIC",L"Panel de Tally local",17,13,590,30,0,0);
        if(!heading_font)heading_font=CreateFontW(-24,0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Segoe UI");
        if(heading_font)SendMessageW(title,WM_SETFONT,(WPARAM)heading_font,TRUE);
        message=item(L"STATIC",L"Detenido",303,55,295,53,0,0);
        item(L"STATIC",L"Enlace mDNS (QR principal)",17,332,570,19,0,0);
        mdns_text=item(L"EDIT",L"",17,353,588,25,WS_BORDER|ES_READONLY|ES_AUTOHSCROLL,0);
        item(L"STATIC",L"Enlace por IP (alternativo)",17,383,570,19,0,0);
        ip_text=item(L"EDIT",L"",17,403,588,25,WS_BORDER|ES_READONLY|ES_AUTOHSCROLL,0);
        control=item(L"BUTTON",L"Iniciar Tally",303,118,200,32,BS_PUSHBUTTON,BTN_TOGGLE);
        copy_mdns=item(L"BUTTON",L"Copiar enlace mDNS",303,163,200,32,BS_PUSHBUTTON,BTN_MDNS);
        copy_button=item(L"BUTTON",L"Copiar enlace IP",303,205,200,32,BS_PUSHBUTTON,BTN_COPY);
        qr_toggle=item(L"BUTTON",L"Mostrar QR por IP",303,247,200,32,BS_PUSHBUTTON,BTN_QR);
        rotate_key=item(L"BUTTON",L"Renovar clave",303,289,125,24,BS_PUSHBUTTON,BTN_ROTATE_KEY);
        pin=item(L"BUTTON",L"Siempre encima",17,437,220,20,BS_AUTOCHECKBOX,BTN_PIN);
        SendMessageW(pin,BM_SETCHECK,BST_CHECKED,0);
        EnableWindow(copy_button,FALSE);EnableWindow(copy_mdns,FALSE);EnableWindow(qr_toggle,FALSE);EnableWindow(rotate_key,FALSE);
    }
    check_health();
    ShowWindow(panel,SW_SHOWNORMAL);
    SetForegroundWindow(panel);
}
static void events(enum obs_frontend_event event,void *private_data){
    (void)private_data;
    switch(event){
      case OBS_FRONTEND_EVENT_EXIT:
        closed=true;
        if(panel)KillTimer(panel,TALLY_REBIND); if(running)stop_running(L"Detenido");else tally_stop();
        if(panel){DestroyWindow(panel);panel=NULL;}
        break;
      case OBS_FRONTEND_EVENT_SCENE_CHANGED:
      case OBS_FRONTEND_EVENT_PREVIEW_SCENE_CHANGED:
      case OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED:
      case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
      case OBS_FRONTEND_EVENT_STUDIO_MODE_ENABLED:
      case OBS_FRONTEND_EVENT_STUDIO_MODE_DISABLED:
      case OBS_FRONTEND_EVENT_FINISHED_LOADING:
      case OBS_FRONTEND_EVENT_TRANSITION_STOPPED:
        snapshot();break;
      default:break;
    }
}
bool obs_module_load(void){
    owner_hinstance=GetModuleHandleW(NULL);
    InitializeCriticalSection(&capture_mutex);
    obs_add_tick_callback(capture_tick,NULL);
    obs_frontend_add_tools_menu_item("OBS Tally LAN",open_panel,NULL);
    obs_frontend_add_event_callback(events,NULL);
    blog(LOG_INFO,"OBS Tally LAN: loaded (server initially stopped)");
    return true;
}
void obs_module_unload(void){
    obs_frontend_remove_event_callback(events,NULL);
    obs_remove_tick_callback(capture_tick,NULL);
    clear_capture();
    if(grab.source){obs_enter_graphics();clear_grab();obs_leave_graphics();}
    closed=true;
    if(panel)KillTimer(panel,TALLY_REBIND); if(running)stop_running(L"Detenido");else tally_stop();
    if(panel){DestroyWindow(panel);panel=NULL;}
    DeleteCriticalSection(&capture_mutex);
    UnregisterClassW(CLASS_NAME,owner_hinstance);
    if(background_brush)DeleteObject(background_brush);
    if(field_brush)DeleteObject(field_brush);
    if(heading_font)DeleteObject(heading_font);
}
const char *obs_module_name(void){return "OBS Tally LAN";}
const char *obs_module_description(void){return "Read-only Program & Preview tally over local WebSocket";}
