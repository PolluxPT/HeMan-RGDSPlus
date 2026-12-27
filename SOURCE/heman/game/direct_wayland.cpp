// Optional Wayland EGL presentation optimization. SDL retains window, mode,
// surface, event and input ownership. Only the native EGL buffer dimensions
// change. Probe in an isolated process before any guest game code is loaded.
#include <SDL2/SDL.h>
// X11 is not used in this translation unit; its development headers are
// intentionally absent from the private ARMhf sysroot.
#undef SDL_VIDEO_DRIVER_X11
#include <SDL2/SDL_syswm.h>
#include <dlfcn.h>
#include <cstdio>
#include <cstring>

static void* display=nullptr;
static void* native_window=nullptr;
static void (*resize_window)(void*,int,int,int,int)=nullptr;
static int (*roundtrip)(void*)=nullptr;
static int (*display_error)(void*)=nullptr;
static void* (*egl_display)()=nullptr;
static void* (*egl_surface)(unsigned)=nullptr;
static unsigned (*egl_query)(void*,void*,int,int*)=nullptr;
static bool active=false;
static int desired_w=0,desired_h=0;
extern "C" bool heman_direct_size(int* w,int* h){
 if(!active)return false;
 auto d=egl_display(),s=egl_surface(0x3059);
 return d&&s&&egl_query(d,s,0x3057,w)&&egl_query(d,s,0x3056,h)&&*w>0&&*h>0;
}
extern "C" bool heman_direct_prepare(SDL_Window* window,int w,int h,bool quiet){
 const char* video=SDL_GetCurrentVideoDriver();
 if(!video||strcmp(video,"wayland"))return false;
 SDL_SysWMinfo info{};SDL_VERSION(&info.version);
 if(!SDL_GetWindowWMInfo(window,&info)||info.subsystem!=SDL_SYSWM_WAYLAND||!info.info.wl.display||!info.info.wl.egl_window)return false;
 void* wl=dlopen("libwayland-client.so.0",RTLD_NOW|RTLD_LOCAL);
 void* we=dlopen("libwayland-egl.so.1",RTLD_NOW|RTLD_LOCAL);
 void* egl=dlopen("libEGL.so.1",RTLD_NOW|RTLD_LOCAL);
 if(!wl||!we||!egl)return false;
 resize_window=(decltype(resize_window))dlsym(we,"wl_egl_window_resize");
 roundtrip=(decltype(roundtrip))dlsym(wl,"wl_display_roundtrip");
 display_error=(decltype(display_error))dlsym(wl,"wl_display_get_error");
 egl_display=(decltype(egl_display))dlsym(egl,"eglGetCurrentDisplay");
 egl_surface=(decltype(egl_surface))dlsym(egl,"eglGetCurrentSurface");
 egl_query=(decltype(egl_query))dlsym(egl,"eglQuerySurface");
 if(!resize_window||!roundtrip||!display_error||!egl_display||!egl_surface||!egl_query)return false;
 display=info.info.wl.display;native_window=info.info.wl.egl_window;
 desired_w=w;desired_h=h;active=true;
 int initial_w=0,initial_h=0;
 if(quiet){
   // SDL negotiated this exact mode. Inspect it without drawing or swapping a
   // test image. A lazily initialized EGL surface may need one black frame;
   // this is a normal blank transition, not a synthetic test screen.
   if(roundtrip(display)<0||display_error(display))return false;
   SDL_PumpEvents();
   if(heman_direct_size(&initial_w,&initial_h)&&initial_w==w&&initial_h==h){
     fprintf(stderr,"Direct Wayland EGL validated without a test frame: %dx%d\n",w,h);return true;
   }
   auto clear=(void(*)(unsigned))SDL_GL_GetProcAddress("glClear");
   auto color=(void(*)(float,float,float,float))SDL_GL_GetProcAddress("glClearColor");
   if(!clear||!color)return false;
   color(0,0,0,1);clear(0x4000);SDL_GL_SwapWindow(window);
   if(roundtrip(display)<0||display_error(display))return false;
   SDL_PumpEvents();
   if(!heman_direct_size(&initial_w,&initial_h)||initial_w!=w||initial_h!=h)return false;
   fprintf(stderr,"Direct Wayland EGL validated after blank initialization: %dx%d\n",w,h);return true;
 }
 if(!heman_direct_size(&initial_w,&initial_h)||initial_w!=w||initial_h!=h)resize_window(native_window,w,h,0,0);
 auto clear=(void(*)(unsigned))SDL_GL_GetProcAddress("glClear");
 auto color=(void(*)(float,float,float,float))SDL_GL_GetProcAddress("glClearColor");
 if(!clear||!color)return false;
 // Two actual EGL swaps, Wayland roundtrip and SDL event dispatch check that
 // the compositor accepts the smaller buffer with SDL's existing viewport.
 for(int i=0;i<2;++i){
   color(0,0,0,1);clear(0x4000);SDL_GL_SwapWindow(window);
   if(roundtrip(display)<0||display_error(display))return false;
   SDL_PumpEvents();
   int x=0,y=0;
   if(!heman_direct_size(&x,&y)||x!=w||y!=h){
     fprintf(stderr,"Direct EGL buffer request %dx%d not retained (%dx%d)\n",w,h,x,y);return false;
   }
 }
 fprintf(stderr,"Direct Wayland EGL verified: %dx%d native buffer, compositor handles fullscreen scaling\n",w,h);
 return true;
}
extern "C" bool heman_direct_validate(SDL_Window* window){
 if(!active)return false;
 if(roundtrip(display)<0||display_error(display))return false;
 SDL_PumpEvents();int w=0,h=0;
 return heman_direct_size(&w,&h)&&w==desired_w&&h==desired_h;
}
