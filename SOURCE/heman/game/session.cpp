// RGDS+ session control; volume curve and calibrated button handling follow PolluxPT's Timespinner and Chasm.
#include <SDL2/SDL.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>
#include <fcntl.h>
#include "app_exit.h"
static std::atomic<int> volume{3};
static std::atomic<bool> watcher{false};
static std::atomic<bool> exit_armed{false};
static const char* volume_path=nullptr;
static const char* exit_path=nullptr;
static const char* ready_path=nullptr;
static int clamp(int n){return n<0?0:n>10?10:n;}
extern "C" float heman_volume_curve(int level){float x=clamp(level)/10.f;return .35f*x*x;}
extern "C" float heman_volume_gain(){return heman_volume_curve(volume.load());}
extern "C" void heman_session_init(){
 volume_path=getenv("HEMAN_VOLUME_FILE");exit_path=getenv("HEMAN_EXIT_REQUEST");ready_path=getenv("HEMAN_INPUT_READY");
 fprintf(stderr,"Session volume 3/10; gain %.4f, independent from Stock mixer\n",heman_volume_gain());
}
extern "C" void heman_session_poll(){
 if(ready_path)watcher.store(access(ready_path,F_OK)==0);
 if(volume_path){int fd=open(volume_path,O_RDONLY|O_CLOEXEC);if(fd>=0){unsigned char n=3;if(read(fd,&n,1)==1&&n<=10){int old=volume.exchange(n);if(old!=n)fprintf(stderr,"Volume %d/10 gain %.4f\n",n,heman_volume_gain());}close(fd);}}
 if(exit_path&&access(exit_path,F_OK)==0)android_app_request_exit("evdev START+SELECT");
}
extern "C" void heman_volume_key(int delta){
 if(watcher.load())return; // do not count a physical key twice
 int n=clamp(volume.load()+delta);volume.store(n);
 if(volume_path){int fd=open(volume_path,O_WRONLY|O_CLOEXEC);if(fd>=0){unsigned char c=n;write(fd,&c,1);close(fd);}}
 fprintf(stderr,"SDL volume %d/10 gain %.4f\n",n,heman_volume_gain());
}
static int exit_deadline(void*){SDL_Delay(1500);fprintf(stderr,"Guest shutdown timed out; terminating game process. Launcher restores console.\n");fflush(stderr);_exit(0);}
extern "C" void heman_exit_deadline(){
 if(!exit_armed.exchange(true)){SDL_Thread*t=SDL_CreateThread(exit_deadline,"quit-deadline",nullptr);if(t)SDL_DetachThread(t);else _exit(0);}
}
extern "C" int heman_session_selftest(){
 if(heman_volume_curve(-1)!=0||heman_volume_curve(0)!=0||heman_volume_curve(10)<.3499f||heman_volume_curve(11)>.3501f||heman_volume_curve(3)<.03149f||heman_volume_curve(3)>.03151f)return 1;
 heman_volume_key(1);if(volume!=4)return 2;heman_volume_key(-4);if(volume!=0)return 3;heman_volume_key(30);if(volume!=10)return 4;
 fprintf(stderr,"SESSION SELFTEST: curve, mute, clamp and fallback volume keys pass\n");return 0;
}
