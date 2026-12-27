#include <SDL2/SDL.h>
#include <zip.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unistd.h>
#include <sys/stat.h>
#include "so_util.h"
#include "android_api.h"
#include "jni.h"
#include "jni_internals.h"
#include "fix_path.h"
#include "crash.h"
#include "app_exit.h"
#include "khronos/gles2.h"
#include "port_env.h"
#include "input_bridge.h"
extern "C" void heman_session_init();
extern "C" void heman_session_poll();
extern "C" void heman_exit_deadline();
extern "C" int heman_session_selftest();
extern "C" void heman_install_game_input(so_module*);
extern "C" int heman_input_selftest();
extern "C" int heman_chance_selftest();
extern "C" int heman_gesture_selftest();
extern "C" void heman_render_init(int*,int*);
extern "C" int heman_render_selftest(int,int);
extern "C" int heman_adaptive_selftest(int,int);
extern "C" bool heman_adaptive_enabled();
extern "C" bool heman_direct_prepare(SDL_Window*,int,int,bool);
extern "C" bool heman_direct_validate(SDL_Window*);
extern "C" bool heman_render_direct_init(int*,int*);
extern "C" int heman_direct_selftest();
extern "C" int heman_present_benchmark(SDL_Window*,int,int);
extern "C" void android_platform_init(SDL_Window*, int,int);
extern "C" void android_platform_open_controllers();
extern "C" ANativeWindow *android_platform_window();
extern "C" AInputQueue *android_platform_queue();
extern "C" void android_assets_init(zip_t*);
extern "C" AAssetManager *android_assets_manager();
extern "C" void android_egl_init(SDL_Window*,SDL_GLContext);
extern "C" long android_egl_frames();
static so_module *guest;
static const char* game_root;
so_module *port_guest_module(){return guest;}
extern "C" jobject heman_activity_object();
extern "C" int so_after_relocate(so_module *mod){
 guest=mod; crash_report_init(mod,"libnative-activity.so");
 int missing=0; for(int i=0;i<mod->num_dynsym;i++){auto &s=mod->dynsym[i]; if(s.st_shndx!=SHN_UNDEF || ELF32_ST_BIND(s.st_info)==STB_WEAK)continue; const char *n=mod->dynstr+s.st_name; if(*n&&!so_resolve_link(mod,n)){fprintf(stderr,"UNRESOLVED: %s\n",n);missing++;}}
 fprintf(stderr,"IMPORT CHECK: %d unresolved\n",missing);
 // Fix the undersized native scratch allocation as documented in the MIT Vita wrapper.
 const unsigned char expected[]={0x4f,0xf4,0x00,0x61}, replacement[]={0x4f,0xf4,0x00,0x51};
 for(uintptr_t off: {0x434616u,0x434636u}){if(off+4<mod->text_size && !memcmp((void*)(mod->text_base+off),expected,4)){memcpy((void*)(mod->text_base+off),replacement,4);__builtin___clear_cache((char*)(mod->text_base+off),(char*)(mod->text_base+off+4));fprintf(stderr,"Scratch buffer fix at %lx\n", (unsigned long)off);}}
 if(!missing&&!port_getenv_bool("NO_DIRECT_INPUT",false))heman_install_game_input(mod);
 return missing?1:0;
}
extern "C" const char* port_fix_path(const char *orig,char *buf,size_t n){
 const char *prefix="/data/data/com.chillingo.heman.android.rowgplay/";
 if(!strncmp(orig,prefix,strlen(prefix))){snprintf(buf,n,"%s/%s",game_root,orig+strlen(prefix));return buf;} return nullptr;
}
extern "C" const char* port_system_font(){return nullptr;}
int main(int argc,char **argv){
 setvbuf(stdout,nullptr,_IOLBF,0);setvbuf(stderr,nullptr,_IOLBF,0);
 if(argc>1&&!strcmp(argv[1],"--session-selftest"))return heman_session_selftest();
 if(argc>1&&!strcmp(argv[1],"--exit-selftest")){SDL_Init(SDL_INIT_TIMER);heman_exit_deadline();SDL_Delay(5000);return 1;}
 if(argc>1&&!strcmp(argv[1],"--input-selftest")){android_platform_init(nullptr,512,384);return heman_input_selftest();}
 if(argc<2){fprintf(stderr,"Usage: heman GAME_DIRECTORY [--imports-only]\n");return 2;}
 char *root=realpath(argv[1],nullptr);if(!root)return 2; io_set_game_dir(root); game_root=root;
 std::string libdir=std::string(root)+"/lib/armeabi-v7a",apkpath=std::string(root)+"/game.apk";
 bool gpu_probe=argc>2&&!strcmp(argv[2],"--gpu-probe");
 bool compositor_probe=argc>2&&!strcmp(argv[2],"--compositor-probe");
 bool direct_probe=argc>2&&!strcmp(argv[2],"--direct-probe");
 bool direct_test=argc>2&&!strcmp(argv[2],"--direct-selftest");
 bool direct=direct_probe||port_getenv_bool("DIRECT_PRESENT",false);
 bool direct_sim=port_getenv_bool("TEST_DIRECT",false);
 bool quiet=port_getenv_bool("QUIET_STARTUP",false)&&!direct_probe&&!direct_test;
 bool graphics_probe=gpu_probe||compositor_probe||direct_probe;
 bool compositor=compositor_probe||direct||port_getenv_bool("COMPOSITOR_SCALE",false);
 if(compositor)SDL_SetHintWithPriority(SDL_HINT_VIDEO_WAYLAND_MODE_EMULATION,"1",SDL_HINT_OVERRIDE);
 bool chance_test=argc>2&&!strcmp(argv[2],"--chance-selftest");
 bool gesture_test=argc>2&&!strcmp(argv[2],"--gesture-selftest");
 bool imports=gesture_test||chance_test||(argc>2&&!strcmp(argv[2],"--imports-only"));
 int err=0;zip_t* apk=zip_open(apkpath.c_str(),ZIP_RDONLY,&err);if(!apk){fprintf(stderr,"Cannot open APK (%d)\n",err);return 2;}android_assets_init(apk);
 mkdir((std::string(root)+"/SaveData").c_str(),0755);
 SDL_Window* window=nullptr;SDL_GLContext context=nullptr;
 int w=1024,h=768;
 if(port_getenv_bool("WINDOWED",false)){w=port_getenv_long("TEST_WIDTH",1024);h=port_getenv_long("TEST_HEIGHT",768);}
 if(SDL_Init(SDL_INIT_VIDEO|SDL_INIT_GAMECONTROLLER)!=0){fprintf(stderr,"SDL init: %s\n",SDL_GetError()); if(!imports)return 3;}
 if(!imports){
   if(!graphics_probe)heman_session_init();
   const char* audio=getenv("SDL_AUDIODRIVER"); 
   if(!graphics_probe&&SDL_InitSubSystem(SDL_INIT_AUDIO)!=0){
      fprintf(stderr,"Audio init %s: %s\n",audio?audio:"auto",SDL_GetError());
      SDL_QuitSubSystem(SDL_INIT_AUDIO);unsetenv("SDL_AUDIODRIVER");
      if(SDL_InitSubSystem(SDL_INIT_AUDIO)!=0)fprintf(stderr,"Automatic audio init failed: %s\n",SDL_GetError());
   }
   fprintf(stderr,"SDL audio backend: %s\n",SDL_GetCurrentAudioDriver()?SDL_GetCurrentAudioDriver():"none");
   const bool desktop=port_getenv_bool("DESKTOP_GL",false);
   SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, desktop?SDL_GL_CONTEXT_PROFILE_COMPATIBILITY:SDL_GL_CONTEXT_PROFILE_ES);
   SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION,desktop?2:1);SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION,1);
   SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER,1);SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE,16);
   Uint32 flags=SDL_WINDOW_OPENGL|SDL_WINDOW_SHOWN;
   SDL_DisplayMode emulated{};
   if(compositor){
     SDL_DisplayMode desktop_mode{};
     const char* video=SDL_GetCurrentVideoDriver();
     // SDL's Wayland emulation uses the compositor's viewport scaling.
     // Only enable it for an exact 4:3 mode on the known 4:3 panel.
     if(!video||strcmp(video,"wayland")||SDL_GetDesktopDisplayMode(0,&desktop_mode)!=0||desktop_mode.w!=1024||desktop_mode.h!=768){
       fprintf(stderr,"COMPOSITOR: expected Wayland 1024x768 desktop unavailable\n");return 4;
     }
     // RC2: SDL's private mode list includes these exact 4:3 native EGL
     // sizes. Let SDL negotiate the window and viewport together rather
     // than resizing its EGL window behind its back.
     int preferred=port_getenv_long("EMULATED_WIDTH",0);
     if(preferred!=384&&preferred!=448&&preferred!=512&&preferred!=640)preferred=0;
     for(int i=0;i<SDL_GetNumDisplayModes(0);i++){
       SDL_DisplayMode m{};
       if(SDL_GetDisplayMode(0,i,&m)!=0)continue;
       bool match=preferred?(m.w==preferred&&m.h==preferred*3/4):((m.w==512&&m.h==384)||(m.w==640&&m.h==480));
       if(match){
          if(!emulated.w||m.w<emulated.w||(m.w==emulated.w&&m.refresh_rate>=emulated.refresh_rate))emulated=m;
       }
     }
     if(!emulated.w){fprintf(stderr,"COMPOSITOR: requested 4:3 emulated mode %d unavailable\n",preferred);return 4;}
     w=emulated.w;h=emulated.h;
   }else if(!port_getenv_bool("WINDOWED",false))flags|=SDL_WINDOW_FULLSCREEN_DESKTOP;
   window=SDL_CreateWindow("He-Man",SDL_WINDOWPOS_CENTERED_DISPLAY(0),SDL_WINDOWPOS_CENTERED_DISPLAY(0),w,h,flags);
   if(window&&compositor){
     if(SDL_SetWindowDisplayMode(window,&emulated)!=0||SDL_SetWindowFullscreen(window,SDL_WINDOW_FULLSCREEN)!=0){
       fprintf(stderr,"COMPOSITOR: mode request failed: %s\n",SDL_GetError());SDL_DestroyWindow(window);return 4;
     }
   }
   if(window)context=SDL_GL_CreateContext(window);
   if(!context){fprintf(stderr,"GL context: %s\n",SDL_GetError());return 4;}
   SDL_GL_GetDrawableSize(window,&w,&h);
   int swap_status=SDL_GL_SetSwapInterval(0);
   fprintf(stderr,"Swap interval requested 0: status=%d actual=%d\n",swap_status,SDL_GL_GetSwapInterval());
   if(compositor){
     int ww=0,wh=0;
     for(int i=0;i<20;i++){SDL_PumpEvents();SDL_GetWindowSize(window,&ww,&wh);SDL_GL_GetDrawableSize(window,&w,&h);if(w==emulated.w&&h==emulated.h&&ww==emulated.w&&wh==emulated.h)break;SDL_Delay(20);}
     SDL_DisplayMode actual{};
     if(w!=emulated.w||h!=emulated.h||ww!=emulated.w||wh!=emulated.h||SDL_GetWindowDisplayMode(window,&actual)!=0||actual.w!=emulated.w||actual.h!=emulated.h||(SDL_GetWindowFlags(window)&SDL_WINDOW_FULLSCREEN_DESKTOP)!=SDL_WINDOW_FULLSCREEN){
       fprintf(stderr,"COMPOSITOR: fullscreen verification failed; drawable %dx%d, window %dx%d\n",w,h,ww,wh);
       SDL_GL_DeleteContext(context);SDL_DestroyWindow(window);SDL_Quit();return 4;
     }
     fprintf(stderr,"COMPOSITOR: verified %dx%d fullscreen emulated surface on 1024x768 panel\n",w,h);
   }
   auto getstr=(const unsigned char*(*)(unsigned))SDL_GL_GetProcAddress("glGetString");
   const char* renderer=getstr?(const char*)getstr(0x1f01):nullptr;
   fprintf(stderr,"Display %dx%d GL=%s renderer=%s\n",w,h,getstr?getstr(0x1f02):nullptr,renderer?renderer:"unknown");
   if(gpu_probe){
     if(!renderer||strstr(renderer,"llvmpipe")||strstr(renderer,"softpipe")||strstr(renderer,"Software")||strstr(renderer,"swrast")){
       fprintf(stderr,"GPU PROBE: software or unknown renderer; rejecting override\n");return 90;
     }
     auto matrix=(void(*)(unsigned))SDL_GL_GetProcAddress("glMatrixMode");
     auto identity=(void(*)())SDL_GL_GetProcAddress("glLoadIdentity");
     auto error=(unsigned(*)())SDL_GL_GetProcAddress("glGetError");
     if(!matrix||!identity||!error)return 90;
     matrix(0x1700);identity();if(error())return 90;
   }
 }
 if(!imports){
   int outw=w,outh=h;
   if(direct||direct_sim){
      if(direct){
         int dw=port_getenv_long("DIRECT_WIDTH",448);
         if(dw!=384&&dw!=448&&dw!=512&&dw!=640)dw=448;
         int dh=dw*3/4;
         if(!heman_direct_prepare(window,dw,dh,quiet)){fprintf(stderr,"Direct Wayland buffer rejected; use standard compositor\n");return 4;}
         w=outw=dw;h=outh=dh;
      }
      if(!heman_render_direct_init(&w,&h)){fprintf(stderr,"Direct rendering initialization failed\n");return 4;}
      // Synthetic corner colors and swap tests are for explicit development
      // probes only. Normal launch uses the previously device-verified mode.
      if(!quiet){
        int r=heman_direct_selftest();
        if(r){fprintf(stderr,"Direct rendering test failed: %d\n",r);return 4;}
        if(direct){SDL_GL_SwapWindow(window);if(!heman_direct_validate(window)){fprintf(stderr,"Direct compositor validation failed\n");return 4;}}
      }else fprintf(stderr,"Quiet direct startup: synthetic render tests skipped\n");
      if(direct_probe||direct_test){
         int result=heman_present_benchmark(window,outw,outh);
         if(!result&&direct&&!heman_direct_validate(window))result=4;
         SDL_GL_DeleteContext(context);SDL_DestroyWindow(window);SDL_Quit();return result;
      }
   }else heman_render_init(&w,&h);
   if(graphics_probe||(argc>2&&(!strcmp(argv[2],"--render-selftest")||!strcmp(argv[2],"--adaptive-selftest")))){
     bool adaptive_test=(argc>2&&!strcmp(argv[2],"--adaptive-selftest"))||(compositor_probe&&heman_adaptive_enabled());
     int result=adaptive_test?heman_adaptive_selftest(outw,outh):heman_render_selftest(outw,outh);
     if(!result&&graphics_probe){
       SDL_GL_SwapWindow(window);SDL_Delay(50);
       if(compositor_probe){int b=heman_present_benchmark(window,outw,outh);if(b)fprintf(stderr,"Presentation benchmark unavailable (%d); retaining validated compositor\n",b);}
     }
     if(!result&&!graphics_probe)result=heman_present_benchmark(window,outw,outh);
     SDL_GL_DeleteContext(context);SDL_DestroyWindow(window);SDL_Quit();return result;
   }
   // Refuse to start the guest if its logical canvas cannot be retained in the new mode.
   if((compositor||port_getenv_bool("GPU_FULLRES",false))&&(w!=512||h!=384)){fprintf(stderr,"New graphics path: logical canvas verification failed\n");return 4;}
 }
 // This marker is written only after renderer preflight succeeds and before
 // loading any original game code. The launcher can recover from even a
 // Wayland protocol abort during preflight without restarting real gameplay.
 if(!imports){if(const char* marker=getenv("HEMAN_GUEST_STARTED")){
   FILE* f=fopen(marker,"w");if(f){fputs("ready\n",f);fclose(f);}
 }}
 load_gles1_funcs();
 JavaVM* vm=nullptr;JNIEnv* env=nullptr;JNI_CreateJavaVM(&vm,&env,nullptr);
 so_set_options(nullptr,libdir.c_str());
 auto mod=so_load_module("libnative-activity.so",nullptr,nullptr);
 if(!mod){fprintf(stderr,"Guest loading failed\n");return 5;}
 fprintf(stderr,"Guest constructors complete\n");
 if(gesture_test)return heman_gesture_selftest();
 if(chance_test)return heman_chance_selftest();
 if(imports)return 0;
 android_platform_init(window,w,h);android_platform_open_controllers();android_egl_init(window,context);
 SDL_GL_MakeCurrent(window,nullptr);
 ANativeActivityCallbacks cb{}; ANativeActivity activity{};
 activity.callbacks=&cb;activity.vm=vm;activity.env=env;activity.clazz=heman_activity_object();activity.internalDataPath=root;activity.externalDataPath=root;activity.sdkVersion=19;activity.assetManager=android_assets_manager();activity.obbPath=root;
 auto create=(ANativeActivity_createFunc*)so_symbol(mod,"ANativeActivity_onCreate");
 if(!create){fprintf(stderr,"Guest activity entry missing\n");return 6;}
 fprintf(stderr,"Starting native activity\n");create(&activity,nullptr,0);
 if(cb.onStart)cb.onStart(&activity);
 if(cb.onResume)cb.onResume(&activity);
 if(cb.onInputQueueCreated)cb.onInputQueueCreated(&activity,android_platform_queue());
 if(cb.onNativeWindowCreated)cb.onNativeWindowCreated(&activity,android_platform_window());
 if(cb.onWindowFocusChanged)cb.onWindowFocusChanged(&activity,1);
 fprintf(stderr,"Native activity callbacks complete\n");
 uint64_t begin=SDL_GetTicks64(),next_heartbeat=5000;
 while(!android_app_exit_requested()){
   SDL_Delay(50);heman_session_poll();
   uint64_t elapsed=SDL_GetTicks64()-begin;
   if(elapsed>=next_heartbeat){long frames=android_egl_frames();fprintf(stderr,"Heartbeat: %llu s, presented frames=%ld\n",(unsigned long long)(elapsed/1000),frames);next_heartbeat=(elapsed/5000+1)*5000;}
   if(port_getenv_long("TEST_SECONDS",0)>0 && elapsed>=1000*port_getenv_long("TEST_SECONDS",0)){long frames=android_egl_frames();fprintf(stderr,"Bounded test finished (frames=%ld)\n",frames);_exit(frames>0?0:7);}
 }
 fprintf(stderr,"Exit requested; bounded guest shutdown\n");
 heman_exit_deadline();
 if(cb.onWindowFocusChanged)cb.onWindowFocusChanged(&activity,0);
 if(cb.onPause)cb.onPause(&activity);if(cb.onStop)cb.onStop(&activity);
 fprintf(stderr,"Guest shutdown complete\n");fflush(stderr);_exit(0);
}
