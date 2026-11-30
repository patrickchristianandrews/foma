/* SPDX-License-Identifier: GPL-3.0-only */
/* Uses the pinned upstream FM1 Radio decoder, not a simulated audio stream. */
#include "app.h"
#include "../src/weather.h"
extern int liquid_weather_room_active(void);
#include "../platform/fm1.h"
#include <string.h>
#define wifi_st plat_wifi_state()
#define WS_CONNECTED WIFI_CONNECTED
#define shim_log plat_log
#define RING_PUBLISH() __asm__ volatile("" ::: "memory")
static void w_cpy(char *d,const char *s,unsigned n){unsigned i=0;if(!n)return;while(i+1<n&&s&&s[i]){d[i]=s[i];i++;}d[i]=0;}
#include "reference/radio_core.c"
typedef struct {char id[12],title[32];} lw_station;
extern lw_station *rgn_list;
extern volatile uint32_t rgn_n;
extern volatile int rgn_state;
extern char rgn_why[32];
extern int rgn_start(const char *,const char *);
#ifdef PLAT_HOST
/* Host can replay an MP3 fixture through the real compressed ring/decoder/mixer. No live network. */
#include <stdio.h>
#include <stdlib.h>
extern volatile uint32_t radio_rd,radio_wr;
static FILE *fixture;
static uint8_t *fixture_ring;
static uint32_t fixture_size;
static void fixture_pump(void){
 if(!fixture)return;
 uint32_t free_bytes=fixture_size-(radio_wr-radio_rd);
 while(free_bytes){uint32_t at=radio_wr%fixture_size,chunk=fixture_size-at;if(chunk>free_bytes)chunk=free_bytes;
 size_t n=fread(fixture_ring+at,1,chunk,fixture);if(!n){rewind(fixture);n=fread(fixture_ring+at,1,chunk,fixture);if(!n)break;}
 radio_wr+=(uint32_t)n;free_bytes-=(uint32_t)n;}
}
volatile int radio_net_state,radio_net_aac;
volatile uint32_t radio_rd,radio_wr;
char radio_net_why[32],radio_net_name[48];
int radio_net_start(const char *u,uint8_t *p,uint32_t n){
 (void)u;const char *file=getenv("LW_RADIO_FIXTURE");if(!file||fixture)return -1;
 fixture=fopen(file,"rb");if(!fixture)return -1;
 fixture_ring=p;fixture_size=n;radio_rd=radio_wr=0;radio_net_aac=0;radio_net_state=RN_STREAMING;fixture_pump();return 0;
}
void radio_net_stop(void){if(fixture){fclose(fixture);fixture=0;}fixture_ring=0;fixture_size=0;radio_net_state=RN_IDLE;}
int radio_net_running(void){return fixture!=0;}
lw_station *rgn_list;
volatile uint32_t rgn_n;
volatile int rgn_state;
char rgn_why[32];
int rgn_start(const char *a,const char *b){(void)a;(void)b;return -1;}
#endif
static const struct {const char *city,*country;} cities[]={
 {"Richmond","United States"},{"Virginia Beach","United States"},{"New York","United States"},
 {"Los Angeles","United States"},{"London","United Kingdom"},{"Paris","France"},{"Amsterdam","Netherlands"},
 {"Berlin","Germany"},{"Tokyo","Japan"},{"Sydney","Australia"},{"Toronto","Canada"},
 {"Mexico City","Mexico"},{"Cape Town","South Africa"},{"Sao Paulo","Brazil"}};
static unsigned city,station,search_city;
static int station_valid;
static int browsing,requested,lookup,active,search_started;
static uint32_t lookup_due,search_since;
static volatile int volume=100;
static char url[96],title[32]="Groove Salad",fav_id[12],fav_title[32];
static const char *notice="";
static const char fallback[]="http://ice4.somafm.com/groovesalad-128-mp3";
static uint8_t loaded;
static volatile int mix_on;
static void fav_load(void){
 if(loaded)return;loaded=1;
 struct {uint32_t magic;char id[12],title[32];} f;
 if(plat_store_load(OBJ_FAV,&f,sizeof f)==sizeof f&&f.magic==0x4c575246u){
  f.id[11]=0;f.title[31]=0;w_cpy(fav_id,f.id,sizeof fav_id);w_cpy(fav_title,f.title,sizeof fav_title);
 }
}
static void fav_save(void){
 if(!station_valid||!rgn_list||station>=rgn_n||rgn_state!=2||search_city!=city)return;
 struct {uint32_t magic;char id[12],title[32];} f={0x4c575246u,{0},{0}};
 w_cpy(f.id,rgn_list[station].id,sizeof f.id);w_cpy(f.title,rgn_list[station].title,sizeof f.title);
 if(plat_store_save(OBJ_FAV,&f,sizeof f)==0){w_cpy(fav_id,f.id,sizeof fav_id);w_cpy(fav_title,f.title,sizeof fav_title);notice="FAVORITE SAVED";}else notice="SAVE FAILED";
}
static void station_url(const char *id,const char *name){
 if(!id||!id[0]){notice="INVALID STATION";return;}
 const char *p="https://radio.garden/api/ara/content/listen/",*suffix="/channel.mp3";unsigned n=0;
 while(*p)url[n++]=*p++;
 for(unsigned i=0;id[i]&&i<11;i++){char c=id[i];if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_'||c=='-')){notice="INVALID STATION";return;}url[n++]=c;}
 while(*suffix)url[n++]=*suffix++;url[n]=0;
 w_cpy(title,name,sizeof title);radio_url=url;requested=1;
}
/* Main-loop owned scheduling, worker publishes a single completed reading.
 * Never start a second TLS session while radio search or streaming is active. */
static volatile int weather_job;
static int weather_place=-2;
static uint32_t weather_next;
static LiquidWeather weather_result;
static int weather_clock_result=-1;
static char weather_error[32];
#ifndef PLAT_HOST
extern int lw_net_json(char *,unsigned,char *,unsigned,char *,int *);
static void weather_worker(void *arg){
 (void)arg;
 char urlbuf[200]="https://api.open-meteo.com";
 unsigned prefix=(unsigned)strlen(urlbuf);
 char *json=malloc(2048);
 int ok=0;
 if(json&&liquid_weather_request((unsigned)weather_place,urlbuf+prefix,sizeof urlbuf-prefix)){
  int utc=-1;
  int n=lw_net_json(urlbuf,sizeof urlbuf,json,2048,weather_error,&utc);
  weather_clock_result=-1;
  if(n>0){ok=liquid_weather_parse(json,(unsigned)n,&weather_result);weather_clock_result=liquid_weather_clock(json,(unsigned)n,utc);}
 }
 free(json);
 RING_PUBLISH();
 weather_job=ok?2:3;
}
#endif
const char *lw_weather_status(void){
 if(plat_wifi_state()!=WIFI_CONNECTED)return "OFFLINE";
 if(weather_job==1)return "FETCH";
 if(weather_job==3)return "RETRY";
 return "WAIT";
}
void lw_weather_service(void){
 uint32_t now=plat_ms();
 if(weather_job==2||weather_job==3){
  int ok=weather_job==2;
  RING_PUBLISH();
  if(ok)liquid_weather_accept_clock((unsigned)weather_place,&weather_result,weather_clock_result);
  weather_next=now+(ok?600000u:30000u);
  weather_job=0;
 }
 if(weather_job||!liquid_weather_room_active()||plat_wifi_state()!=WIFI_CONNECTED||active||radio_net_running()||rgn_state==1)return;
 int dest=liquid_weather_destination();
 if(dest<0)return;
 if(dest!=weather_place)weather_next=now;
 if((int32_t)(now-weather_next)<0)return;
 weather_place=dest;
 #ifndef PLAT_HOST
 weather_job=1;
 if(plat_net_task(weather_worker,0,"lwweather")){weather_job=0;weather_next=now+30000u;}
 #else
 weather_next=now+30000u;
 #endif
}
int lw_radio_can_power_off(void){return !radio_net_running()&&rgn_state!=1&&weather_job!=1;}
static void release_buffers(void){
 if(radio_net_running()||!net_buf)return;
 uint32_t flags=plat_lock();
 mix_on=0;uint8_t *net=net_buf,*lin=lin_buf;int16_t *pcm=pcm_buf;
 net_buf=0;lin_buf=0;pcm_buf=0;pcm_r=pcm_w=0;radio_frac=0;
 plat_unlock(flags);
 free(net);free(lin);free(pcm);
}
void lw_radio_service(void){
 if(!active){
  if(radio_st==RS_OFF)release_buffers();
  return;
 }
 if(plat_wifi_state()!=WIFI_CONNECTED){mix_on=0;if(radio_st!=RS_OFF)radio_stop();release_buffers();notice="CONNECT WI-FI FIRST";return;}
 if(search_started&&rgn_state!=1){
  search_started=0;
  if(rgn_state==2&&search_city==city&&!lookup&&rgn_n){station_valid=1;notice="";}
  else if(!lookup){station_valid=0;notice=rgn_state==3?rgn_why:"NO STATIONS - PLAY DIRECT";}
 }
 if(search_started&&plat_ms()-search_since>35000u)notice="SEARCH SLOW - WAIT / RETRY";
 if(lookup&&weather_job!=1&&(int32_t)(plat_ms()-lookup_due)>=0&&!radio_net_running()&&rgn_state!=1){
  lookup=0;station_valid=0;search_city=city;
  if(rgn_start(cities[city].city,cities[city].country)!=0){notice="SEARCH FAILED - PLAY DIRECT";}else {notice="";search_started=1;search_since=plat_ms();}
 }
 if(requested&&weather_job!=1&&!lookup&&rgn_state!=1&&!radio_net_running()){
  requested=0;radio_frac=0;radio_play(0);mix_on=radio_st!=RS_ERROR;
 }
 #ifdef PLAT_HOST
 fixture_pump();
 #endif
 radio_poll();
 if(radio_st==RS_ERROR){mix_on=0;radio_net_stop();if(!radio_net_running()){dec_drop();release_buffers();}}
}
void lw_radio_leave(void){active=0;requested=lookup=0;mix_on=0;radio_stop();}
int lw_radio_ui(void){
 fav_load();
 if(!active){active=1;browsing=0;lookup=1;lookup_due=plat_ms();notice="";}
 int d=encoder(ENC_SELECT),v=encoder(ENC_KNOB1);
 if(v){volume+=v*3;if(volume<0)volume=0;if(volume>100)volume=100;}
 if(button_pressed(BTN_SEL)){browsing=!browsing;}
 if(d){if(browsing){int n=(int)(sizeof cities/sizeof cities[0]);city=(unsigned)(((int)city+d%n+n)%n);station=0;station_valid=0;notice="EDIT TO SEARCH CITY";}else if(station_valid&&rgn_state==2&&rgn_n){int n=(int)rgn_n;station=(unsigned)(((int)station+d%n+n)%n);}}
 if(button_pressed(BTN_EDIT)){mix_on=0;radio_stop();requested=0;lookup=1;lookup_due=plat_ms();browsing=0;station=0;station_valid=0;notice="";}
 if(button_pressed(BTN_PLAY)){
  if(radio_st!=RS_OFF&&radio_st!=RS_ERROR){mix_on=0;radio_stop();requested=0;}
  else if(station_valid&&search_city==city&&rgn_state==2&&rgn_list&&station<rgn_n)station_url(rgn_list[station].id,rgn_list[station].title);
  else if(browsing){browsing=0;lookup=1;lookup_due=plat_ms();notice="";}
  else if(lookup||rgn_state==1){notice="SEARCHING - EDIT TO RETRY";}
  else {radio_url=fallback;w_cpy(title,"Groove Salad",sizeof title);requested=1;notice="";}
 }
 if(button_pressed(BTN_GLO)&&rgn_state!=1&&weather_job!=1){mix_on=0;radio_stop();lookup=0;browsing=0;radio_url=fallback;w_cpy(title,"Groove Salad",sizeof title);requested=1;notice="";}
 if(button_pressed(BTN_SAVE)&&radio_st==RS_OFF)fav_save();
 if(button_pressed(BTN_SEQ)&&fav_id[0]){mix_on=0;radio_stop();station_url(fav_id,fav_title);}
 static uint32_t last_draw;
 uint32_t now=plat_ms();
 if(d||v||button_pressed(BTN_SEL)||button_pressed(BTN_EDIT)||button_pressed(BTN_PLAY)||button_pressed(BTN_SAVE)||button_pressed(BTN_SEQ)||button_pressed(BTN_GLO)||now-last_draw>=250u){last_draw=now;return 1;}
 return 0;
}
static void label_at(int y,const char *s,uint16_t c){char b[28];w_cpy(b,s,sizeof b);text(8,y,b,c,FONT_SMALL);}
void lw_radio_draw(void){
 uint16_t cyan=RGB(103,212,250);
 rect(0,0,240,240,BLACK);
 label_at(5,"4 / INTERNET RADIO",cyan);
 label_at(32,cities[city].city,WHITE);
 label_at(50,cities[city].country,WHITE);
 label_at(72,browsing?"SELECT CITY / EDIT SEARCH":rgn_state==1?"SEARCHING STATIONS":rgn_state==3?rgn_why:station_valid?"SELECT STATION":"GLO DIRECT RADIO",cyan);
 if(station_valid&&search_city==city&&rgn_state==2&&rgn_list&&station<rgn_n)label_at(91,rgn_list[station].title,WHITE);
 label_at(115,title,WHITE);
 static const char *const states[]={"OFF","CONNECTING","BUFFERING","PLAYING","ERROR"};
 label_at(135,radio_st==RS_ERROR?radio_why:*notice?notice:states[radio_st<5?radio_st:0],cyan);
 char vol[12];format_int(vol,volume);label_at(155,"K1 RADIO VOLUME",WHITE);text(184,155,vol,WHITE,FONT_SMALL);
 label_at(175,"SEL CITY / EDIT SEARCH",WHITE);
 label_at(193,"PLAY / GLO DIRECT / SAVE",WHITE);
 label_at(216,"ARP WIFI / HOME NEXT",cyan);
}
void lw_radio_mix(int32_t *lr,uint32_t n,uint32_t gain){
 if(!mix_on||radio_st!=RS_PLAYING||!pcm_buf)return;
 uint32_t r=pcm_r,w=pcm_w,step=radio_step;
 int g=volume;
 for(uint32_t i=0;i<n&&r!=w;i++){
  const int16_t *a=&pcm_buf[(r%PCM_FRAMES)*2u],*b=r+1u!=w?&pcm_buf[((r+1u)%PCM_FRAMES)*2u]:a;
  for(unsigned ch=0;ch<2;ch++){
   int32_t sample=(int32_t)a[ch]+((int32_t)(b[ch]-a[ch])*(int32_t)(radio_frac>>1)>>15);
   /* +6 dB radio makeup, soft knee before the independent volume control. */
   int32_t a=sample<0?-sample:sample;
   if(a>24000)a=24000+(a-24000)/4;
   if(a>28000)a=28000;
   sample=sample<0?-a:a;
   int32_t s=lr[i*2u+ch]/2+(sample*g/100*(int32_t)gain/4096)*128;
   lr[i*2u+ch]=s>8388607?8388607:s<-8388608?-8388608:s;
  }
  radio_frac+=step;uint32_t adv=radio_frac>>16;radio_frac&=65535u;r+=adv<w-r?adv:w-r;
 }
 pcm_r=r;
}

#ifdef PLAT_HOST
int lw_radio_expect(const char *name,int *v){
 if(!strcmp(name,"radio_state"))*v=radio_st;
 else if(!strcmp(name,"radio_buffers"))*v=net_buf!=0||pcm_buf!=0||lin_buf!=0;
 else if(!strcmp(name,"radio_active"))*v=active;
 else if(!strcmp(name,"radio_volume"))*v=volume;
 else return 0;
 return 1;
}
#endif
