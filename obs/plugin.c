#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <obs-module.h>
#include <obs-frontend-api.h>
#include <graphics/vec4.h>

OBS_DECLARE_MODULE();

extern int tally_start(void);
extern int tally_start_alternate(void);
extern void tally_stop(void);
extern void tally_publish(const char *program,const char *preview,bool studio,uint64_t *revisions);
extern void tally_pixels(uint8_t role,uint64_t revision,const uint8_t *data,size_t stride,uint16_t w,uint16_t h);
extern size_t tally_url(bool mdns,uint8_t *out,size_t capacity);
extern size_t tally_qr(bool prefer_mdns,uint8_t *out,size_t capacity);
static HWND panel, message, ip_text, mdns_text, control, copy_button;
static HINSTANCE owner_hinstance;
static const wchar_t CLASS_NAME[]=L"OBS_TALLY_LAN_TOOL_PANEL";
static bool running=false, closed=false;
static uint8_t qr[4096], ip[150], mdns[150];
static size_t side;
static enum {BTN_TOGGLE=100,BTN_COPY=101,BTN_MDNS=102,BTN_QR=103,BTN_PIN=104} btns;
static HBRUSH background_brush,field_brush;
static HFONT heading_font;
static HWND copy_mdns,qr_toggle,pin;
static bool fallback_qr;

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
  EnableWindow(copy_button,FALSE);
  InvalidateRect(panel,NULL,TRUE);
}
static void toggle(void){
  if(running){running=false;clear_capture();tally_stop();show_stopped(L"Detenido");return;}
  int result=tally_start();
  if(result==-3){
    const int choice=MessageBoxW(panel,
      L"El puerto 8773 est\u00e1 ocupado.\n\n"
      L"S\u00ed: iniciar este Tally en otro puerto sin detener nada.\n"
      L"No: dejar todo como est\u00e1. Para reutilizar 8773, det\u00e9n el otro Tally desde su propio panel y reintenta.",
      L"OBS Tally LAN: puerto ocupado",MB_YESNO|MB_ICONQUESTION|MB_DEFBUTTON2);
    if(choice!=IDYES){
      show_stopped(L"Puerto 8773 ocupado; no se detuvo ning\u00fan proceso.");
      return;
    }
    result=tally_start_alternate();
  }
  if(result<0){show_stopped(result==-1?L"No se encontr\u00f3 una direcci\u00f3n LAN.":L"No se pudo abrir el puerto de Tally.");return;}
  running=true;
  snapshot();
  if(tally_url(false,ip,sizeof ip))set_utf8(ip_text,ip);
  if(tally_url(true,mdns,sizeof mdns))set_utf8(mdns_text,mdns);
  else SetWindowTextW(mdns_text,L"mDNS no disponible. Usa la IP del QR.");
  fallback_qr=!mdns[0];
  side=tally_qr(!fallback_qr,qr,sizeof qr);
  SetWindowTextW(qr_toggle,L"Mostrar QR por IP");
  EnableWindow(copy_mdns,mdns[0]!=0);EnableWindow(qr_toggle,mdns[0]!=0);
  SetWindowTextW(message,L"En l\u00ednea. Escanea desde la misma Wi-Fi.");
  SetWindowTextW(control,L"Detener Tally");
  EnableWindow(copy_button,TRUE);
  InvalidateRect(panel,NULL,TRUE);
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
    case WM_CLOSE: ShowWindow(hwnd,SW_HIDE);return 0;
    case WM_COMMAND:
      if(LOWORD(wp)==BTN_TOGGLE&&HIWORD(wp)==BN_CLICKED)toggle();
      if(LOWORD(wp)==BTN_COPY&&HIWORD(wp)==BN_CLICKED)clip(hwnd,ip);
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
    default:return DefWindowProcW(hwnd,msg,wp,lp);
  }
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
        pin=item(L"BUTTON",L"Siempre encima",17,437,220,20,BS_AUTOCHECKBOX,BTN_PIN);
        SendMessageW(pin,BM_SETCHECK,BST_CHECKED,0);
        EnableWindow(copy_button,FALSE);EnableWindow(copy_mdns,FALSE);EnableWindow(qr_toggle,FALSE);
    }
    ShowWindow(panel,SW_SHOWNORMAL);
    SetForegroundWindow(panel);
}
static void events(enum obs_frontend_event event,void *private_data){
    (void)private_data;
    switch(event){
      case OBS_FRONTEND_EVENT_EXIT:
        closed=true;
        if(running){running=false;clear_capture();tally_stop();}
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
    if(running){running=false;clear_capture();tally_stop();}
    if(panel){DestroyWindow(panel);panel=NULL;}
    DeleteCriticalSection(&capture_mutex);
    UnregisterClassW(CLASS_NAME,owner_hinstance);
    if(background_brush)DeleteObject(background_brush);
    if(field_brush)DeleteObject(field_brush);
    if(heading_font)DeleteObject(heading_font);
}
const char *obs_module_name(void){return "OBS Tally LAN";}
const char *obs_module_description(void){return "Read-only Program & Preview tally over local WebSocket";}
