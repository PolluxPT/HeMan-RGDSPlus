/*
 * EGL over SDL.
 *
 * The game drives its own EGL: it asks for a display, picks a config, makes a
 * window surface out of the ANativeWindow it was handed, creates a GLES2
 * context and swaps it. There is no EGL on the R36S that will accept an
 * ANativeWindow, so these entry points sit on top of the one SDL window and
 * the one SDL GLES2 context the loader owns.
 *
 * Nothing here invents a result the host cannot back: eglMakeCurrent really
 * calls SDL_GL_MakeCurrent, eglSwapBuffers really swaps, eglQuerySurface
 * really reports the window size. Where the game asks something SDL cannot
 * answer (config attributes it never reads back), the call fails with a real
 * EGL error code rather than a plausible-looking zero.
 */
#include <SDL2/SDL.h>
#include <stdint.h>
#include <string.h>

#include <atomic>
#include <algorithm>
#include <cmath>

#include "fb_probe.h"

#include "so_util.h"
#include "trace.h"

extern DynLibFunction symtable_gles2[];
extern DynLibFunction symtable_glprobe[];
extern DynLibFunction symtable_gl_stubs[];


// Render to a smaller framebuffer on CPU renderers, then upscale once per swap.
static unsigned small_fb=0, small_color=0, small_depth=0;
// Logical game resolution stays 512x384, independent of the smaller
// raster target. The original game uses logical coordinates for layout.
static int render_w=0,render_h=0,backing_w=0,backing_h=0;
static bool draw_screen=false;
static bool direct_virtual=false;
extern "C" bool heman_direct_size(int*,int*);
static unsigned present_filter=0x2601;
static int logical_view[4]={},logical_scissor[4]={};
static void (*viewport_gl)(int,int,int,int)=nullptr;
static void (*scissor_gl)(int,int,int,int)=nullptr;
static void (*bind_fb)(unsigned,unsigned)=nullptr;
static void (*blit_fb)(int,int,int,int,int,int,int,int,unsigned,unsigned)=nullptr;
static void (*get_int)(unsigned,int*)=nullptr;
static void (*enable_gl)(unsigned)=nullptr;
static void (*disable_gl)(unsigned)=nullptr;
static unsigned char (*is_enabled_gl)(unsigned)=nullptr;
// Preallocate the three compatible targets, never resize the Android canvas.
struct RasterTarget { unsigned fb=0,c=0,d=0; int w=0,h=0; };
static RasterTarget targets[3];
static bool adaptive=false;
extern "C" bool heman_adaptive_enabled(){return adaptive;}
static int raster_level=1;
static int low_windows=0,high_windows=0;
static uint64_t policy_tick=0;
static unsigned policy_frames=0;
static uint64_t last_switch=0;
static int resolution_policy(int level,double fps,int &low,int &high){
 // Two-second windows. Quality drops quickly under load but returns slowly.
 const double floor_fps=level==2?24.0:19.0;
 const double ceiling_fps=level==0?25.0:31.0;
 low=(fps<floor_fps&&level>0)?low+1:0;
 high=(fps>=ceiling_fps&&level<2)?high+1:0;
 if(low>=1){low=high=0;return level-1;}
 if(high>=3){low=high=0;return level+1;}
 return level;
}
extern "C" unsigned heman_display_fb(){return small_fb;}
static bool reduced_backing(){return (small_fb||direct_virtual)&&(backing_w!=render_w||backing_h!=render_h);}
static void apply_rect(void(*fn)(int,int,int,int),const int*r){
 if(!fn)return;
 if(!reduced_backing()||!draw_screen){fn(r[0],r[1],r[2],r[3]);return;}
 int l=std::lround(double(r[0])*backing_w/render_w),t=std::lround(double(r[1])*backing_h/render_h);
 int rr=std::lround(double(r[0]+r[2])*backing_w/render_w),bb=std::lround(double(r[1]+r[3])*backing_h/render_h);
 fn(l,t,std::max(0,rr-l),std::max(0,bb-t));
}
extern "C" void heman_viewport(int x,int y,int w,int h){
 if(!viewport_gl)viewport_gl=(decltype(viewport_gl))SDL_GL_GetProcAddress("glViewport");
 if(w<0||h<0){if(viewport_gl)viewport_gl(x,y,w,h);return;}
 logical_view[0]=x;logical_view[1]=y;logical_view[2]=w;logical_view[3]=h;
 apply_rect(viewport_gl,logical_view);
}
extern "C" void heman_scissor(int x,int y,int w,int h){
 if(!scissor_gl)scissor_gl=(decltype(scissor_gl))SDL_GL_GetProcAddress("glScissor");
 if(w<0||h<0){if(scissor_gl)scissor_gl(x,y,w,h);return;}
 logical_scissor[0]=x;logical_scissor[1]=y;logical_scissor[2]=w;logical_scissor[3]=h;
 apply_rect(scissor_gl,logical_scissor);
}
extern "C" void heman_bind_framebuffer(unsigned target,unsigned id) {
    if(bind_fb){
        bind_fb(target,id?id:small_fb);
        if((small_fb||direct_virtual)&&(target==0x8D40||target==0x8CA9)){
            bool next=!id||id==small_fb;
            if(next!=draw_screen){draw_screen=next;apply_rect(viewport_gl,logical_view);apply_rect(scissor_gl,logical_scissor);}
        }
    }else {auto f=(void(*)(unsigned,unsigned))SDL_GL_GetProcAddress("glBindFramebufferOES");if(f)f(target,id);}
}
extern "C" void heman_get_integer(unsigned name,int *value) {
    static auto f=(void(*)(unsigned,int*))SDL_GL_GetProcAddress("glGetIntegerv");
    if(reduced_backing()&&(name==0x0BA2||name==0x0C10)){
       memcpy(value,name==0x0BA2?logical_view:logical_scissor,4*sizeof(int));return;
    }
    if(f){f(name,value);if(name==0x8CA6&&small_fb&&(unsigned)*value==small_fb)*value=0;}
}
extern "C" void heman_get_float(unsigned name,float *value){
    static auto f=(void(*)(unsigned,float*))SDL_GL_GetProcAddress("glGetFloatv");
    if(reduced_backing()&&(name==0x0BA2||name==0x0C10)){
      auto r=name==0x0BA2?logical_view:logical_scissor;
      for(int i=0;i<4;i++)value[i]=r[i];return;
    }
    if(f)f(name,value);
}
// Keep the virtual default buffer's logical identity (0). Offscreen guest
// targets are not resized. Copy old color/depth once at a transition so even
// scenes which do not fully clear the default framebuffer retain content.
static bool change_raster_level(int next){
 if(!adaptive||next<0||next>2||next==raster_level||!targets[next].fb)return false;
 const RasterTarget &old=targets[raster_level], &fresh=targets[next];
 int draw=0,read=0;
 get_int(0x8CA6,&draw);get_int(0x8CAA,&read);
 bool scissors=is_enabled_gl(0x0C11);
 if(scissors)disable_gl(0x0C11);
 bind_fb(0x8CA8,old.fb);bind_fb(0x8CA9,fresh.fb);
 blit_fb(0,0,old.w,old.h,0,0,fresh.w,fresh.h,0x4000,0x2601);
 blit_fb(0,0,old.w,old.h,0,0,fresh.w,fresh.h,0x0100,0x2600);
 small_fb=fresh.fb;small_color=fresh.c;small_depth=fresh.d;
 backing_w=fresh.w;backing_h=fresh.h;raster_level=next;
 bind_fb(0x8CA8,(unsigned)read==old.fb?fresh.fb:(unsigned)read);
 bind_fb(0x8CA9,(unsigned)draw==old.fb?fresh.fb:(unsigned)draw);
 draw_screen=(unsigned)draw==old.fb;
 if(draw_screen){apply_rect(viewport_gl,logical_view);apply_rect(scissor_gl,logical_scissor);}
 if(scissors)enable_gl(0x0C11);
 return true;
}
// Observed wall-clock pacing, not a simulation speed or a CPU utilization
// estimate. "present" includes upscale, cursor and SDL swap/wait.
static void report_frame(uint64_t start,uint64_t swap_start,uint64_t end){
 static uint64_t previous=0,window=0,total=0,present=0,worst=0,swap_total=0;
 static unsigned frames=0,slow=0;
 if(!previous){previous=end;window=end;return;}
 uint64_t delta=end-previous;previous=end;
 if(delta>4000){window=end;total=present=worst=swap_total=0;frames=slow=0;return;}
 total+=delta;present+=end-start;swap_total+=end-swap_start;worst=std::max(worst,delta);
 ++frames;if(delta>66)++slow;
 if(end-window>=5000&&frames){
   fprintf(stderr,"Frame pacing: %.1f FPS, mean %.1f ms, presentation %.1f ms (swap %.1f ms), max %llu ms, >66ms %u/%u, backing %dx%d\n",
       1000.0*frames/total,double(total)/frames,double(present)/frames,double(swap_total)/frames,
       (unsigned long long)worst,slow,frames,backing_w,backing_h);
   window=end;total=present=worst=swap_total=0;frames=slow=0;
 }
}
static void adaptive_frame(uint64_t now){
 if(!adaptive)return;
 if(!policy_tick){policy_tick=now;policy_frames=0;return;}
 ++policy_frames;
 uint64_t elapsed=now-policy_tick;
 if(elapsed<2000)return;
 double fps=1000.0*policy_frames/elapsed;
 policy_tick=now;policy_frames=0;
 // Do not make a decision using a suspend/resume or stalls longer than one window.
 if(elapsed>4000){low_windows=high_windows=0;return;}
 int next=resolution_policy(raster_level,fps,low_windows,high_windows);
 // Downshifts can occur promptly; upshifts require a long period of headroom.
 if(next!=raster_level&&(!last_switch||now-last_switch>=3000)){
    int previous=raster_level;
    if(change_raster_level(next)){
      last_switch=now;
      fprintf(stderr,"Adaptive raster: %d -> %d, %dx%d (%.1f FPS preceding window)\n",previous,next,backing_w,backing_h,fps);
    }
 }
}
extern "C" bool heman_render_direct_init(int *w,int *h){
 if(*w<320||*h<240||*w*3!=*h*4)return false;
 viewport_gl=(decltype(viewport_gl))SDL_GL_GetProcAddress("glViewport");
 scissor_gl=(decltype(scissor_gl))SDL_GL_GetProcAddress("glScissor");
 bind_fb=(decltype(bind_fb))SDL_GL_GetProcAddress("glBindFramebuffer");
 get_int=(decltype(get_int))SDL_GL_GetProcAddress("glGetIntegerv");
 enable_gl=(decltype(enable_gl))SDL_GL_GetProcAddress("glEnable");
 disable_gl=(decltype(disable_gl))SDL_GL_GetProcAddress("glDisable");
 is_enabled_gl=(decltype(is_enabled_gl))SDL_GL_GetProcAddress("glIsEnabled");
 if(!viewport_gl||!scissor_gl||!bind_fb||!get_int||!enable_gl||!disable_gl||!is_enabled_gl)return false;
 int depth=0;get_int(0x0D56,&depth);if(depth<16)return false;
 backing_w=*w;backing_h=*h;render_w=*w=512;render_h=*h=384;
 direct_virtual=true;draw_screen=true;bind_fb(0x8D40,0);
 heman_viewport(0,0,512,384);heman_scissor(0,0,512,384);
 fprintf(stderr,"Direct render target: %dx%d native, 512x384 logical, no intermediate FBO upscale, depth=%d\n",backing_w,backing_h,depth);
 return true;
}
extern "C" int heman_direct_selftest(){
 if(!direct_virtual||small_fb||render_w!=512||render_h!=384)return 120;
 auto clear_color=(void(*)(float,float,float,float))SDL_GL_GetProcAddress("glClearColor");
 auto clear=(void(*)(unsigned))SDL_GL_GetProcAddress("glClear");
 auto read=(void(*)(int,int,int,int,unsigned,unsigned,void*))SDL_GL_GetProcAddress("glReadPixels");
 auto gen=(void(*)(int,unsigned*))SDL_GL_GetProcAddress("glGenFramebuffers");
 auto del=(void(*)(int,const unsigned*))SDL_GL_GetProcAddress("glDeleteFramebuffers");
 auto err=(unsigned(*)())SDL_GL_GetProcAddress("glGetError");
 if(!clear_color||!clear||!read||!gen||!del||!err)return 121;
 heman_viewport(0,0,512,384);heman_scissor(0,0,256,192);
 int r[4]={};heman_get_integer(0x0BA2,r);if(r[2]!=512||r[3]!=384)return 122;
 get_int(0x0BA2,r);if(r[2]!=backing_w||r[3]!=backing_h)return 123;
 unsigned other=0;gen(1,&other);heman_bind_framebuffer(0x8D40,other);
 get_int(0x0BA2,r);if(r[2]!=512||r[3]!=384)return 124;
 heman_bind_framebuffer(0x8D40,0);del(1,&other);
 get_int(0x0BA2,r);if(r[2]!=backing_w||r[3]!=backing_h)return 125;
 enable_gl(0x0C11);
 const unsigned char colors[4][3]={{255,0,0},{0,255,0},{0,0,255},{255,255,0}};
 for(int i=0;i<4;i++){heman_scissor((i%2)*256,(i/2)*192,256,192);clear_color(colors[i][0]/255.f,colors[i][1]/255.f,colors[i][2]/255.f,1);clear(0x4000);}
 disable_gl(0x0C11);
 for(int i=0;i<4;i++){unsigned char px[4]={};read(i%2?backing_w-2:1,i/2?backing_h-2:1,1,1,0x1908,0x1401,px);for(int c=0;c<3;c++)if(abs(int(px[c])-colors[i][c])>3)return 126;}
 heman_viewport(0,0,512,384);heman_scissor(0,0,512,384);
 if(err())return 127;
 fprintf(stderr,"DIRECT SELFTEST: %dx%d physical, 512x384 logical, four fullscreen corners and independent FBO passed\n",backing_w,backing_h);
 return 0;
}
extern "C" void heman_render_init(int *w,int *h){
    render_w=*w;render_h=*h;
    const char *q=getenv("HEMAN_RENDER_WIDTH");
    int rw=q?atoi(q):512;
    // He-Man's UI bundle selection has a minimum 480px width (Vita source).
    // Known-working RGDS+ size is 512x384. Never expose a smaller buffer.
    if(rw<480&&rw>0){fprintf(stderr,"Render width %d too small for UI assets; using 512\n",rw);rw=512;}
    if(rw<=0||rw>*w)return;
    auto getstr=(const unsigned char*(*)(unsigned))SDL_GL_GetProcAddress("glGetString");
    const char *renderer=getstr?(const char*)getstr(0x1f01):nullptr;
    if(!renderer)return;
    const bool software=strstr(renderer,"llvmpipe")||strstr(renderer,"softpipe")||strstr(renderer,"Software")||strstr(renderer,"swrast");
    // On hardware retain the same logical coordinates but rasterize at full panel resolution.
    // On CPU keep the requested performance/quality backing.
    if(!software&&getenv("HEMAN_GPU_FULLRES")==nullptr)return;
    #define GLPROC(var,type,name) auto var=(type)SDL_GL_GetProcAddress(name);if(!var)return
    GLPROC(gen,void(*)(int,unsigned*),"glGenFramebuffers");
    bind_fb=(void(*)(unsigned,unsigned))SDL_GL_GetProcAddress("glBindFramebuffer");
    blit_fb=(void(*)(int,int,int,int,int,int,int,int,unsigned,unsigned))SDL_GL_GetProcAddress("glBlitFramebuffer");
    get_int=(void(*)(unsigned,int*))SDL_GL_GetProcAddress("glGetIntegerv");
    enable_gl=(void(*)(unsigned))SDL_GL_GetProcAddress("glEnable");
    disable_gl=(void(*)(unsigned))SDL_GL_GetProcAddress("glDisable");
    is_enabled_gl=(unsigned char(*)(unsigned))SDL_GL_GetProcAddress("glIsEnabled");
    GLPROC(gen_rb,void(*)(int,unsigned*),"glGenRenderbuffers");
    GLPROC(bind_rb,void(*)(unsigned,unsigned),"glBindRenderbuffer");
    GLPROC(storage,void(*)(unsigned,unsigned,int,int),"glRenderbufferStorage");
    GLPROC(attach,void(*)(unsigned,unsigned,unsigned,unsigned),"glFramebufferRenderbuffer");
    GLPROC(check,unsigned(*)(unsigned),"glCheckFramebufferStatus");
    if(!bind_fb||!blit_fb||!get_int||!enable_gl||!disable_gl||!is_enabled_gl)return;
    int rh=rw**h / *w; unsigned fb=0;
    int scale=100;
    if(const char* perf=getenv("HEMAN_RENDER_SCALE"))scale=std::max(50,std::min(100,atoi(perf)));
    const bool full_backing=!software||getenv("HEMAN_TEST_GPU_BACKING")!=nullptr;
    // Keep exact 4:3 raster dimensions for the balanced 87.5% setting.
    int bw=full_backing?*w:(scale==88?rw*7/8:rw*scale/100);
    int bh=full_backing?*h:(scale==88?rh*7/8:rh*scale/100);
    if(getenv("HEMAN_NEAREST_PRESENT"))present_filter=0x2600;
    if(bw==*w&&bh==*h)present_filter=0x2600;
    viewport_gl=(decltype(viewport_gl))SDL_GL_GetProcAddress("glViewport");
    scissor_gl=(decltype(scissor_gl))SDL_GL_GetProcAddress("glScissor");
    if(!viewport_gl||!scissor_gl)bw=rw,bh=rh;
    gen(1,&fb);bind_fb(0x8D40,fb);
    gen_rb(1,&small_color);bind_rb(0x8D41,small_color);storage(0x8D41,0x8058,bw,bh);
    attach(0x8D40,0x8CE0,0x8D41,small_color);
    gen_rb(1,&small_depth);bind_rb(0x8D41,small_depth);storage(0x8D41,0x81A5,bw,bh);
    attach(0x8D40,0x8D00,0x8D41,small_depth);
    bind_rb(0x8D41,0);
    if(check(0x8D40)!=0x8CD5&&(bw!=rw||bh!=rh)){
      // A failure in the performance backing must not prevent startup.
      bw=rw;bh=rh;bind_rb(0x8D41,small_color);storage(0x8D41,0x8058,bw,bh);
      bind_rb(0x8D41,small_depth);storage(0x8D41,0x81A5,bw,bh);bind_rb(0x8D41,0);
    }
    if(check(0x8D40)!=0x8CD5){bind_fb(0x8D40,0);fprintf(stderr,"Render scaling unavailable; retaining native resolution\n");return;}
    small_fb=fb;render_w=*w=rw;render_h=*h=rh;backing_w=bw;backing_h=bh;draw_screen=true;
    if(reduced_backing()){
      heman_viewport(0,0,rw,rh);heman_scissor(0,0,rw,rh);
    }
    // Allocate all sizes at startup; retain the balanced target on any failure.
    // This mode is used only with software GL and the validated compositor path.
    if(software&&getenv("HEMAN_ADAPTIVE_RASTER")&&rw==512&&rh==384&&bw==448&&bh==336){
      targets[1]={fb,small_color,small_depth,bw,bh};
      auto delete_fb=(void(*)(int,const unsigned*))SDL_GL_GetProcAddress("glDeleteFramebuffers");
      auto delete_rb=(void(*)(int,const unsigned*))SDL_GL_GetProcAddress("glDeleteRenderbuffers");
      bool ok=delete_fb&&delete_rb;
      for(int i: {0,2}){
        if(!ok)break;
        auto &t=targets[i];t.w=i==0?384:512;t.h=i==0?288:384;
        gen(1,&t.fb);bind_fb(0x8D40,t.fb);
        gen_rb(1,&t.c);bind_rb(0x8D41,t.c);storage(0x8D41,0x8058,t.w,t.h);
        attach(0x8D40,0x8CE0,0x8D41,t.c);
        gen_rb(1,&t.d);bind_rb(0x8D41,t.d);storage(0x8D41,0x81A5,t.w,t.h);
        attach(0x8D40,0x8D00,0x8D41,t.d);
        ok=t.fb&&t.c&&t.d&&check(0x8D40)==0x8CD5;
      }
      bind_rb(0x8D41,0);bind_fb(0x8D40,fb);
      if(ok){adaptive=true;raster_level=1;fprintf(stderr,"Adaptive raster enabled: 384x288 / 448x336 / 512x384; logical canvas fixed\n");}
      else{
        for(int i: {0,2}){auto &t=targets[i];if(delete_fb&&t.fb)delete_fb(1,&t.fb);if(delete_rb&&t.c)delete_rb(1,&t.c);if(delete_rb&&t.d)delete_rb(1,&t.d);t={};}
        fprintf(stderr,"Adaptive raster allocation unavailable; keeping fixed balanced target\n");
      }
    }
    fprintf(stderr,"%s render target: %dx%d backing, logical %dx%d (fullscreen, %s present)\n",software?"Software":"GPU",bw,bh,rw,rh,present_filter==0x2600?"nearest/copy":"linear");
    #undef GLPROC
}

extern "C" int heman_render_selftest(int w,int h){
 if(!small_fb||render_w!=512||render_h!=384)return 80;
 auto clear_color=(void(*)(float,float,float,float))SDL_GL_GetProcAddress("glClearColor");
 auto clear=(void(*)(unsigned))SDL_GL_GetProcAddress("glClear");
 auto read=(void(*)(int,int,int,int,unsigned,unsigned,void*))SDL_GL_GetProcAddress("glReadPixels");
 auto gen=(void(*)(int,unsigned*))SDL_GL_GetProcAddress("glGenFramebuffers");
 auto del=(void(*)(int,const unsigned*))SDL_GL_GetProcAddress("glDeleteFramebuffers");
 auto err=(unsigned(*)())SDL_GL_GetProcAddress("glGetError");
 if(!clear_color||!clear||!read||!gen||!del||!err)return 81;
 // Explicitly check logical viewport and physical rectangle, then guest FBO.
 heman_viewport(0,0,512,384);heman_scissor(0,0,256,192);
 int r[4]={};heman_get_integer(0x0BA2,r);if(r[2]!=512||r[3]!=384)return 82;
 get_int(0x0BA2,r);if(r[2]!=backing_w||r[3]!=backing_h)return 83;
 get_int(0x0C10,r);if(r[2]!=backing_w/2||r[3]!=backing_h/2)return 84;
 unsigned other=0;gen(1,&other);heman_bind_framebuffer(0x8D40,other);
 get_int(0x0BA2,r);if(r[2]!=512||r[3]!=384)return 85;
 get_int(0x0C10,r);if(r[2]!=256||r[3]!=192)return 86;
 heman_bind_framebuffer(0x8D40,0);del(1,&other);
 get_int(0x0BA2,r);if(r[2]!=backing_w||r[3]!=backing_h)return 87;
 enable_gl(0x0C11);
 const unsigned char colors[4][3]={{255,0,0},{0,255,0},{0,0,255},{255,255,0}};
 for(int i=0;i<4;i++){
    heman_scissor((i%2)*256,(i/2)*192,256,192);
    clear_color(colors[i][0]/255.f,colors[i][1]/255.f,colors[i][2]/255.f,1);clear(0x4000);
 }
 disable_gl(0x0C11);bind_fb(0x8CA8,small_fb);bind_fb(0x8CA9,0);
 blit_fb(0,0,backing_w,backing_h,0,0,w,h,0x4000,present_filter);
 bind_fb(0x8CA8,0);
 for(int i=0;i<4;i++){
   unsigned char px[4]={};
   read(i%2?w-2:1,i/2?h-2:1,1,1,0x1908,0x1401,px);
   for(int c=0;c<3;c++)if(abs(int(px[c])-colors[i][c])>3)return 88;
 }
 bind_fb(0x8D40,small_fb);
 if(err())return 89;
 fprintf(stderr,"RENDER SELFTEST: logical 512x384, %dx%d physical, %dx%d output, viewport/scissor/FBO switching and all four fullscreen corners passed\n",backing_w,backing_h,w,h);
 return 0;
}

extern "C" int heman_adaptive_selftest(int w,int h){
 if(!adaptive)return 100;
 int l=0,hc=0;
 if(resolution_policy(1,12,l,hc)!=0)return 101;
 if(resolution_policy(0,26,l,hc)!=0||resolution_policy(0,26,l,hc)!=0||resolution_policy(0,26,l,hc)!=1)return 102;
 if(resolution_policy(1,20,l,hc)!=1||resolution_policy(1,32,l,hc)!=1||resolution_policy(1,32,l,hc)!=1||resolution_policy(1,32,l,hc)!=2)return 103;
 if(resolution_policy(2,20,l,hc)!=1)return 104;
 int result=heman_render_selftest(w,h);if(result)return result;
 auto read=(void(*)(int,int,int,int,unsigned,unsigned,void*))SDL_GL_GetProcAddress("glReadPixels");
 auto err=(unsigned(*)())SDL_GL_GetProcAddress("glGetError");
 auto gen=(void(*)(int,unsigned*))SDL_GL_GetProcAddress("glGenFramebuffers");
 auto del=(void(*)(int,const unsigned*))SDL_GL_GetProcAddress("glDeleteFramebuffers");
 auto clear_depth=(void(*)(double))SDL_GL_GetProcAddress("glClearDepth");
 auto depth_mask=(void(*)(unsigned char))SDL_GL_GetProcAddress("glDepthMask");
 auto clear=(void(*)(unsigned))SDL_GL_GetProcAddress("glClear");
 if(!clear_depth||!depth_mask||!clear)return 111;
 depth_mask(1);clear_depth(0.25);clear(0x0100);
 for(int n: {0,2,1,0,1}){
    if(!change_raster_level(n))return 105;
    // The four original corner colors must survive the old->new copy.
    const unsigned char colors[4][3]={{255,0,0},{0,255,0},{0,0,255},{255,255,0}};
    for(int i=0;i<4;i++){unsigned char px[4]={};read(i%2?backing_w-2:1,i/2?backing_h-2:1,1,1,0x1908,0x1401,px);
       for(int c=0;c<3;c++)if(abs(int(px[c])-colors[i][c])>3)return 106;}
    float depth=0;read(backing_w/2,backing_h/2,1,1,0x1902,0x1406,&depth);
    if(fabsf(depth-.25f)>.002f)return 112;
    int virtual_fb=-1;heman_get_integer(0x8CA6,&virtual_fb);if(virtual_fb!=0||err())return 107;
    result=heman_render_selftest(w,h);if(result)return result;
 }
 // Ensure guest-owned FBO stays bound when a resize occurs while it is active.
 unsigned other=0;gen(1,&other);heman_bind_framebuffer(0x8D40,other);
 heman_viewport(1,2,100,80);heman_scissor(3,4,50,40);
 if(!change_raster_level(0))return 108;
 int draw=0,rect[4]={};get_int(0x8CA6,&draw);get_int(0x0BA2,rect);
 if((unsigned)draw!=other||rect[0]!=1||rect[1]!=2||rect[2]!=100||rect[3]!=80)return 109;
 heman_bind_framebuffer(0x8D40,0);del(1,&other);
 if(!change_raster_level(1)||err())return 110;
 fprintf(stderr,"ADAPTIVE SELFTEST: low/high hysteresis, five real framebuffer transitions with color/depth copy, virtual binding and independent guest FBO passed\n");
 return heman_render_selftest(w,h);
}

// Compare complete render + presentation paths on the actual device. A
// generated checker texture and translucent quads approximate the original
// fixed-function sprite workload without using any game content.
extern "C" int heman_present_benchmark(SDL_Window* window,int outw,int outh){
 const char* path=getenv("HEMAN_BENCH_FILE");if(!path)return 0;
 if(adaptive&&raster_level!=0&&!change_raster_level(0))return 133;
 #define BENCH(var,type,name) auto var=(type)SDL_GL_GetProcAddress(name);if(!var)return 130
 BENCH(clear_color,void(*)(float,float,float,float),"glClearColor");
 BENCH(clear,void(*)(unsigned),"glClear");
 BENCH(matrix,void(*)(unsigned),"glMatrixMode");
 BENCH(identity,void(*)(),"glLoadIdentity");
 BENCH(gen_tex,void(*)(int,unsigned*),"glGenTextures");
 BENCH(bind_tex,void(*)(unsigned,unsigned),"glBindTexture");
 BENCH(tex_image,void(*)(unsigned,int,int,int,int,int,unsigned,unsigned,const void*),"glTexImage2D");
 BENCH(tex_param,void(*)(unsigned,unsigned,int),"glTexParameteri");
 BENCH(blend,void(*)(unsigned,unsigned),"glBlendFunc");
 BENCH(client,void(*)(unsigned),"glEnableClientState");
 BENCH(vertex,void(*)(int,unsigned,int,const void*),"glVertexPointer");
 BENCH(texcoord,void(*)(int,unsigned,int,const void*),"glTexCoordPointer");
 BENCH(color,void(*)(float,float,float,float),"glColor4f");
 BENCH(draw,void(*)(unsigned,int,int),"glDrawArrays");
 BENCH(finish,void(*)(),"glFinish");
 BENCH(error,unsigned(*)(),"glGetError");
 if(!bind_fb||!viewport_gl||!enable_gl||!disable_gl)return 130;
 unsigned texture=0;gen_tex(1,&texture);bind_tex(0x0DE1,texture);
 unsigned char pixels[64*64*4];for(int y=0;y<64;y++)for(int x=0;x<64;x++){
   auto p=&pixels[(y*64+x)*4];p[0]=((x/8+y/8)&1)?230:90;p[1]=130+x;p[2]=100+y;p[3]=190;
 }
 tex_image(0x0DE1,0,0x1908,64,64,0,0x1908,0x1401,pixels);
 tex_param(0x0DE1,0x2801,0x2601);tex_param(0x0DE1,0x2800,0x2601);
 const float xy[8]={-.96f,-.96f,.96f,-.96f,-.96f,.96f,.96f,.96f};
 const float uv[8]={0,0,1,0,0,1,1,1};
 matrix(0x1701);identity();matrix(0x1700);identity();matrix(0x1702);identity();matrix(0x1700);
 client(0x8074);client(0x8078);vertex(2,0x1406,0,xy);texcoord(2,0x1406,0,uv);
 enable_gl(0x0DE1);enable_gl(0x0BE2);disable_gl(0x0B71);disable_gl(0x0C11);blend(0x0302,0x0303);
 uint64_t start=0;const int warm=3,n=12;
 for(int f=0;f<warm+n;f++){
   if(f==warm)start=SDL_GetPerformanceCounter();
   bind_fb(0x8D40,small_fb);viewport_gl(0,0,backing_w,backing_h);
   clear_color(.1f,.2f,.3f,1);clear(0x4000);
   for(int i=0;i<8;i++){color((i+3)/10.f,.8f,.9f,.6f);draw(0x0005,0,4);}
   if(small_fb){bind_fb(0x8CA8,small_fb);bind_fb(0x8CA9,0);
      blit_fb(0,0,backing_w,backing_h,0,0,outw,outh,0x4000,0x2601);}
   finish();SDL_GL_SwapWindow(window);
 }
 uint64_t duration=SDL_GetPerformanceCounter()-start;
 unsigned long long us=(unsigned long long)(1000000.0*duration/SDL_GetPerformanceFrequency()/n);
 if(error()||!us)return 131;
 FILE* file=fopen(path,"w");if(!file)return 132;fprintf(file,"%llu\n",us);fclose(file);
 fprintf(stderr,"PRESENT BENCH: %llu us/frame, %dx%d raster -> %dx%d EGL (12 completed frames)\n",us,backing_w,backing_h,outw,outh);
 return 0;
 #undef BENCH
}

extern "C" {

typedef unsigned int EGLBoolean;
typedef unsigned int EGLenum;
typedef int32_t      EGLint;
typedef void        *EGLDisplay;
typedef void        *EGLConfig;
typedef void        *EGLSurface;
typedef void        *EGLContext;
typedef void        *EGLNativeWindowType;
typedef void       (*__eglMustCastToProperFunctionPointerType)(void);

#define EGL_FALSE               0
#define EGL_TRUE                1
#define EGL_NO_DISPLAY          ((EGLDisplay)0)
#define EGL_NO_SURFACE          ((EGLSurface)0)
#define EGL_NO_CONTEXT          ((EGLContext)0)

#define EGL_SUCCESS             0x3000
#define EGL_NOT_INITIALIZED     0x3001
#define EGL_BAD_ATTRIBUTE       0x3004
#define EGL_BAD_PARAMETER       0x300C

#define EGL_BUFFER_SIZE         0x3020
#define EGL_ALPHA_SIZE          0x3021
#define EGL_BLUE_SIZE           0x3022
#define EGL_GREEN_SIZE          0x3023
#define EGL_RED_SIZE            0x3024
#define EGL_DEPTH_SIZE          0x3025
#define EGL_STENCIL_SIZE        0x3026
#define EGL_SAMPLES             0x3031
#define EGL_SURFACE_TYPE        0x3033
#define EGL_NATIVE_VISUAL_ID    0x302E
#define EGL_RENDERABLE_TYPE     0x3040
#define EGL_HEIGHT              0x3056
#define EGL_WIDTH               0x3057
#define EGL_VENDOR              0x3053
#define EGL_VERSION             0x3054
#define EGL_EXTENSIONS          0x3055
#define EGL_CLIENT_APIS         0x308D
#define EGL_DRAW                0x3059
#define EGL_READ                0x305A
#define EGL_OPENGL_ES_API       0x30A0

/* Opaque non-null cookies. The game only ever passes them back to us. */
#define THE_DISPLAY ((EGLDisplay)(uintptr_t)0xE61D1591)
#define THE_CONFIG  ((EGLConfig )(uintptr_t)0xE61CF6C0)
#define THE_SURFACE ((EGLSurface)(uintptr_t)0xE6157FAC)
#define THE_CONTEXT ((EGLContext)(uintptr_t)0xE61C07E1)

static SDL_Window    *g_window = NULL;
static SDL_GLContext  g_gl     = NULL;
static EGLint         g_error  = EGL_SUCCESS;
static bool           g_current = false;

/*
 * Frames the game has presented.
 *
 * eglSwapBuffers is the only place a frame can be counted honestly: it is the
 * game's own statement that it finished drawing one, as opposed to the loader
 * guessing from a timer. It is written on the game's thread and read on the
 * loader's, hence the atomic — a plain long would be a data race, and on a
 * weakly ordered ARM the reader could sit on a stale value forever.
 */
static std::atomic<long> g_frames{0};

static EGLBoolean fail(EGLint err)
{
    g_error = err;
    return EGL_FALSE;
}

/* Called by the loader once the real window and context exist. */
void android_egl_init(SDL_Window *window, SDL_GLContext gl)
{
    g_window = window;
    g_gl     = gl;
}

EGLint eglGetError(void)
{
    EGLint e = g_error;
    g_error = EGL_SUCCESS;
    return e;
}

EGLDisplay eglGetDisplay(void *display_id)
{
    (void)display_id;
    return g_window ? THE_DISPLAY : EGL_NO_DISPLAY;
}

EGLBoolean eglInitialize(EGLDisplay dpy, EGLint *major, EGLint *minor)
{
    if (dpy != THE_DISPLAY)
        return fail(EGL_NOT_INITIALIZED);
    if (major) *major = 1;
    if (minor) *minor = 4;
    return EGL_TRUE;
}

EGLBoolean eglTerminate(EGLDisplay dpy)
{
    return dpy == THE_DISPLAY ? EGL_TRUE : fail(EGL_NOT_INITIALIZED);
}

EGLBoolean eglBindAPI(EGLenum api)
{
    return api == EGL_OPENGL_ES_API ? EGL_TRUE : fail(EGL_BAD_PARAMETER);
}

/*
 * There is one config: the one SDL already gave us. Reporting a single choice
 * is honest - the caller cannot pick a pixel format we are able to change
 * after the fact, because the context is already alive.
 */
EGLBoolean eglChooseConfig(EGLDisplay dpy, const EGLint *attrib_list,
                           EGLConfig *configs, EGLint config_size,
                           EGLint *num_config)
{
    (void)attrib_list;
    if (dpy != THE_DISPLAY)
        return fail(EGL_NOT_INITIALIZED);

    if (configs && config_size > 0)
        configs[0] = THE_CONFIG;
    if (num_config)
        *num_config = (configs && config_size <= 0) ? 0 : 1;
    return EGL_TRUE;
}

EGLBoolean eglGetConfigAttrib(EGLDisplay dpy, EGLConfig config,
                              EGLint attribute, EGLint *value)
{
    if (dpy != THE_DISPLAY || config != THE_CONFIG || !value)
        return fail(EGL_BAD_PARAMETER);

    SDL_GLattr want;
    switch (attribute) {
    case EGL_RED_SIZE:     want = SDL_GL_RED_SIZE;     break;
    case EGL_GREEN_SIZE:   want = SDL_GL_GREEN_SIZE;   break;
    case EGL_BLUE_SIZE:    want = SDL_GL_BLUE_SIZE;    break;
    case EGL_ALPHA_SIZE:   want = SDL_GL_ALPHA_SIZE;   break;
    case EGL_DEPTH_SIZE:   want = SDL_GL_DEPTH_SIZE;   break;
    case EGL_STENCIL_SIZE: want = SDL_GL_STENCIL_SIZE; break;
    case EGL_SAMPLES:      want = SDL_GL_MULTISAMPLESAMPLES; break;
    case EGL_BUFFER_SIZE: {
        int r = 0, g = 0, b = 0, a = 0;
        SDL_GL_GetAttribute(SDL_GL_RED_SIZE, &r);
        SDL_GL_GetAttribute(SDL_GL_GREEN_SIZE, &g);
        SDL_GL_GetAttribute(SDL_GL_BLUE_SIZE, &b);
        SDL_GL_GetAttribute(SDL_GL_ALPHA_SIZE, &a);
        *value = r + g + b + a;
        return EGL_TRUE;
    }
    /* The game passes this straight to ANativeWindow_setBuffersGeometry,
     * where the format is ignored: SDL owns the surface format. */
    case EGL_NATIVE_VISUAL_ID:
        *value = 0;
        return EGL_TRUE;
    default:
        return fail(EGL_BAD_ATTRIBUTE);
    }

    int v = 0;
    if (SDL_GL_GetAttribute(want, &v) != 0)
        return fail(EGL_BAD_ATTRIBUTE);
    *value = v;
    return EGL_TRUE;
}

EGLSurface eglCreateWindowSurface(EGLDisplay dpy, EGLConfig config,
                                  EGLNativeWindowType win, const EGLint *attrib_list)
{
    (void)win; (void)attrib_list;
    if (dpy != THE_DISPLAY || config != THE_CONFIG) {
        fail(EGL_BAD_PARAMETER);
        return EGL_NO_SURFACE;
    }
    return THE_SURFACE;
}

EGLBoolean eglDestroySurface(EGLDisplay dpy, EGLSurface surface)
{
    (void)surface;
    return dpy == THE_DISPLAY ? EGL_TRUE : fail(EGL_BAD_PARAMETER);
}

EGLContext eglCreateContext(EGLDisplay dpy, EGLConfig config,
                            EGLContext share_context, const EGLint *attrib_list)
{
    (void)share_context; (void)attrib_list;
    if (dpy != THE_DISPLAY || config != THE_CONFIG || !g_gl) {
        fail(EGL_BAD_PARAMETER);
        return EGL_NO_CONTEXT;
    }
    return THE_CONTEXT;
}

EGLBoolean eglDestroyContext(EGLDisplay dpy, EGLContext ctx)
{
    (void)ctx;
    return dpy == THE_DISPLAY ? EGL_TRUE : fail(EGL_BAD_PARAMETER);
}

EGLBoolean eglMakeCurrent(EGLDisplay dpy, EGLSurface draw, EGLSurface read,
                          EGLContext ctx)
{
    (void)read;
    if (dpy != THE_DISPLAY)
        return fail(EGL_NOT_INITIALIZED);

    if (ctx == EGL_NO_CONTEXT || draw == EGL_NO_SURFACE) {
        SDL_GL_MakeCurrent(g_window, NULL);
        g_current = false;
        return EGL_TRUE;
    }

    if (SDL_GL_MakeCurrent(g_window, g_gl) != 0) {
        SDL_Log("eglMakeCurrent: SDL_GL_MakeCurrent failed: %s", SDL_GetError());
        return fail(EGL_BAD_PARAMETER);
    }
    if(small_fb)heman_bind_framebuffer(0x8D40,0);
    g_current = true;
    return EGL_TRUE;
}

EGLContext eglGetCurrentContext(void)
{
    return g_current ? THE_CONTEXT : EGL_NO_CONTEXT;
}

/*
 * Not part of EGL: the loader asks whether the game has actually taken the
 * context. The game brings GL up on its own thread, so this is the only way
 * the loader's thread can tell the difference between "still loading assets"
 * and "never got a context".
 */
bool android_egl_is_current(void)
{
    return g_current;
}

EGLSurface eglGetCurrentSurface(EGLint readdraw)
{
    (void)readdraw;
    return g_current ? THE_SURFACE : EGL_NO_SURFACE;
}

const char *eglQueryString(EGLDisplay dpy, EGLint name)
{
    if (dpy != THE_DISPLAY)
        return NULL;

    switch (name) {
    case EGL_VENDOR:      return "PortMaster SDL EGL shim";
    case EGL_VERSION:     return "1.4";
    case EGL_EXTENSIONS:  return "";
    case EGL_CLIENT_APIS: return "OpenGL_ES";
    default:              fail(EGL_BAD_PARAMETER); return NULL;
    }
}

EGLBoolean eglQuerySurface(EGLDisplay dpy, EGLSurface surface,
                           EGLint attribute, EGLint *value)
{
    if (dpy != THE_DISPLAY || surface != THE_SURFACE || !value)
        return fail(EGL_BAD_PARAMETER);

    int w = 0, h = 0;
    SDL_GL_GetDrawableSize(g_window, &w, &h);
    switch (attribute) {
    case EGL_WIDTH:  *value = render_w?render_w:w; return EGL_TRUE;
    case EGL_HEIGHT: *value = render_h?render_h:h; return EGL_TRUE;
    default:         return fail(EGL_BAD_ATTRIBUTE);
    }
}

EGLBoolean eglSwapBuffers(EGLDisplay dpy, EGLSurface surface)
{
    if (dpy != THE_DISPLAY || surface != THE_SURFACE)
        return fail(EGL_BAD_PARAMETER);

    /*
     * Read the pixels back before presenting them. This is the game's thread,
     * the only one holding the context, and the back buffer still holds the
     * frame it just drew - after SDL_GL_SwapWindow it does not. The probe
     * turns itself off as soon as it has seen a drawn frame, so the cost is
     * paid only while the answer is still "black".
     */
    uint64_t present_start=SDL_GetTicks64();
    int w = 0, h = 0;
    if(direct_virtual){
       // Fixed RGDS+ fullscreen native size; avoid redundant driver queries
       // on every frame. Recheck periodically to handle a display change.
       static uint64_t checked_at=0;
       int nw=backing_w,nh=backing_h;
       bool check=!checked_at||present_start-checked_at>=250;
       if(check)checked_at=present_start;
       if(check&&heman_direct_size(&nw,&nh)&&nw>0&&nh>0&&(nw!=backing_w||nh!=backing_h)){
          fprintf(stderr,"Direct native surface changed to %dx%d; preserving logical coordinates\n",nw,nh);
          backing_w=nw;backing_h=nh;
          if(draw_screen){apply_rect(viewport_gl,logical_view);apply_rect(scissor_gl,logical_scissor);}
       }
       w=backing_w;h=backing_h;
    }else SDL_GL_GetDrawableSize(g_window, &w, &h);
    if(small_fb){
        int previous=0;get_int(0x8CA6,&previous);
        bool scissors=is_enabled_gl(0x0C11);disable_gl(0x0C11);
        bind_fb(0x8CA8,small_fb);bind_fb(0x8CA9,0);
        blit_fb(0,0,backing_w,backing_h,0,0,w,h,0x4000,present_filter);
        static bool checked=false;
        if(!checked&&getenv("HEMAN_VERIFY_UPSCALE")){
            auto read=(void(*)(int,int,int,int,unsigned,unsigned,void*))SDL_GL_GetProcAddress("glReadPixels");
            if(read){
                unsigned char pixels[4]={},source[4]={};
                bind_fb(0x8CA8,0);read(w/2,h/2,1,1,0x1908,0x1401,pixels);
                bind_fb(0x8CA8,small_fb);read(backing_w/2,backing_h/2,1,1,0x1908,0x1401,source);
                if(source[0]||source[1]||source[2]){
                    fprintf(stderr,"UPSCALE TEST: source RGB=%u,%u,%u output RGB=%u,%u,%u\n",source[0],source[1],source[2],pixels[0],pixels[1],pixels[2]);
                    checked=true;
                }
            }
        }
        bind_fb(0x8D40,previous);if(scissors)enable_gl(0x0C11);
    }
    android_fb_probe(g_frames.load(std::memory_order_relaxed) + 1, backing_w?backing_w:w, backing_h?backing_h:h);

    if(const char* path=getenv("HEMAN_CAPTURE_PPM")){
        static bool captured=false;
        if(!captured&&small_fb&&g_frames.load(std::memory_order_relaxed)==(getenv("HEMAN_CAPTURE_FRAME")?atoi(getenv("HEMAN_CAPTURE_FRAME"))-1:5)){
            auto read=(void(*)(int,int,int,int,unsigned,unsigned,void*))SDL_GL_GetProcAddress("glReadPixels");
            auto pixels=(unsigned char*)malloc(size_t(w)*h*4);
            if(read&&pixels){
                int previous=0;get_int(0x8CA6,&previous);bind_fb(0x8CA8,0);
                read(0,0,w,h,0x1908,0x1401,pixels);bind_fb(0x8CA8,previous);
                FILE* f=fopen(path,"wb");if(f){fprintf(f,"P6\n%d %d\n255\n",w,h);
                    for(int y=h-1;y>=0;y--)for(int x=0;x<w;x++)fwrite(pixels+(size_t(y)*w+x)*4,1,3,f);
                    fclose(f);fprintf(stderr,"Captured full display frame %ld\n",g_frames.load(std::memory_order_relaxed)+1);}
            }
            free(pixels);captured=true;
        }
    }
    extern void heman_cursor_draw_bridge(int,int);
    heman_cursor_draw_bridge(w,h);
    // Offscreen test swap can be a no-op; force completion only in benchmarks
    // so the count represents actual raster work, never use this in release.
    static bool test_sync=getenv("HEMAN_TEST_SYNC")!=nullptr;
    if(test_sync){static auto finish=(void(*)())SDL_GL_GetProcAddress("glFinish");if(finish)finish();}
    uint64_t swap_start=SDL_GetTicks64();
    SDL_GL_SwapWindow(g_window);
    uint64_t now=SDL_GetTicks64();
    report_frame(present_start,swap_start,now);
    adaptive_frame(now);
    /* Counted after the swap, not before: a frame the driver refused to present
     * is not a frame. */
    trace("frame %ld", g_frames.fetch_add(1, std::memory_order_relaxed) + 1);
    return EGL_TRUE;
}

/*
 * Not part of EGL: how many frames the game has presented so far. The loader's
 * thread polls this to decide when a bounded run has seen enough.
 */
long android_egl_frames(void)
{
    return g_frames.load(std::memory_order_relaxed);
}

/*
 * The game resolves GL extensions through here. It has to come out of the
 * same table the loader binds into the module, otherwise the game would get a
 * hardfp host pointer for a softfp call and corrupt its float arguments.
 */
__eglMustCastToProperFunctionPointerType eglGetProcAddress(const char *procname)
{
    if (!procname)
        return NULL;
    /* The probes shadow two entries of symtable_gles2; resolving them here
     * first keeps a runtime lookup from bypassing the instrumentation. */
    for (int i = 0; symtable_glprobe[i].symbol; i++) {
        if (strcmp(symtable_glprobe[i].symbol, procname) == 0)
            return (__eglMustCastToProperFunctionPointerType)symtable_glprobe[i].func;
    }
    /* Optional GLES3/vendor calls are deliberately provided as safe no-ops
     * by symtab_gl_stubs. Runtime lookups must see the same compatibility
     * functions as ELF imports; otherwise RR3 stores NULL and jumps to it in
     * mtRenderGL::discardFramebuffer(). */
    for (int i = 0; symtable_gl_stubs[i].symbol; i++) {
        if (strcmp(symtable_gl_stubs[i].symbol, procname) == 0)
            return (__eglMustCastToProperFunctionPointerType)symtable_gl_stubs[i].func;
    }
    for (int i = 0; symtable_gles2[i].symbol; i++) {
        if (strcmp(symtable_gles2[i].symbol, procname) == 0)
            return (__eglMustCastToProperFunctionPointerType)symtable_gles2[i].func;
    }
    return NULL;
}

} /* extern "C" */

/*
 * The table the loader binds into the guest library for its libEGL.so imports.
 */
#include "thunk_gen.h"

DynLibFunction symtable_egl[] = {
    THUNK_DIRECT(eglBindAPI),
    THUNK_DIRECT(eglChooseConfig),
    THUNK_DIRECT(eglCreateContext),
    THUNK_DIRECT(eglCreateWindowSurface),
    THUNK_DIRECT(eglDestroyContext),
    THUNK_DIRECT(eglDestroySurface),
    THUNK_DIRECT(eglGetConfigAttrib),
    THUNK_DIRECT(eglGetCurrentContext),
    THUNK_DIRECT(eglGetCurrentSurface),
    THUNK_DIRECT(eglGetDisplay),
    THUNK_DIRECT(eglGetError),
    THUNK_DIRECT(eglGetProcAddress),
    THUNK_DIRECT(eglInitialize),
    THUNK_DIRECT(eglMakeCurrent),
    THUNK_DIRECT(eglQuerySurface),
    THUNK_DIRECT(eglQueryString),
    THUNK_DIRECT(eglSwapBuffers),
    THUNK_DIRECT(eglTerminate),
    { NULL, 0 },
};

extern "C" void android_cursor_draw(int,int);
extern "C" void heman_cursor_draw_bridge(int w,int h){android_cursor_draw(w,h);}
