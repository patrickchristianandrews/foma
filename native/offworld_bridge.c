#include <string.h>
/* SPDX-License-Identifier: GPL-3.0-only
 * Isolated proof-of-fit adapter for the original OFFWORLD DSP (MPL-2.0).
 * Not the original OFFWORLD UI; the complete engine is retained for measurement.
 */
#include "../platform/fm1.h"
#include "app.h"
#include "offworld/engine.h"
/* The pinned DSP has eight soundscapes; the visual quest has fifteen.
 * Reuse its existing soundscapes for new worlds, without DSP allocations. */
#define QUEST_WORLDS 15
#define ALL_WORLD_MASK ((1u<<QUEST_WORLDS)-1u)
static int soundscape(int world){return world%NWORLD;}
extern int lw_offworld_alloc(void);
extern unsigned lw_offworld_failed_bytes(void);
extern void lw_offworld_free(void);
extern int lw_radio_can_power_off(void);
extern void lw_offworld_echo_suspend(void);
extern void lw_offworld_echo_resume(void);
/* 0 normal; 1 transition/failed (silence); 2 OFFWORLD active.
 * Audio IRQ never allocates/frees; mode changes are serialized by plat_lock. */
static volatile int mode;
/* Diagnostic reason is main-loop owned: 1 network draining, 2 heap allocation. */
static int init_error;
static uint32_t retry_at;
static int preset,octave,drone,epic,memory,scene,tone,vib;
static uint8_t macros[4];
static uint32_t latched;
/* Main-loop-only encounter state; no framebuffer or audio allocations. */
static uint32_t event_at,event_next,event_count;
static int event_kind,event_x,event_origin;
static unsigned event_phase_mask;
static int event_earned,event_boss,success_boss;
static unsigned boss_count;
static uint32_t success_until,success_count;
static int success_active(uint32_t now){return success_until&&(int32_t)(success_until-now)>0;}
#define EVENT_MS 5200u
#define APPROACH_MS 1100u
#define LIFT_MS 3900u
#define FINISH_MS 4600u
static int ship_x(uint32_t now){int travel=(int)((now/38u)%320u);return 35+(travel>160?320-travel:travel);}
static unsigned world_hash(unsigned n);
/* Film control is independent of the synth and uses only scalar state. */
static uint32_t cut_at,cut_due,cut_count,film_seed;
static int world_page,world_level,logs_on,auto_cut,idle_events;
#ifdef PLAT_HOST
static unsigned rendered_worlds,rendered_events,completed_events,abducted_worlds,glitch_worlds,rapper_portraits,rapper_labels;
#endif
static unsigned seen_worlds;
extern void lw_neon_shift_row(int y,int x,int w,int d);
static void event_reset(uint32_t now);
static void film_cut(uint32_t now,int next){
 scene=next;cut_at=now;cut_count++;seen_worlds|=1u<<scene;
 film_seed=world_hash(film_seed+now+cut_count);cut_due=now+18000u+film_seed%17000u;
 event_reset(now);eng_world(soundscape(scene),world_level/100.0f);
}
static void film_auto(uint32_t now){
 if(!auto_cut||event_kind||success_active(now)||(int32_t)(now-cut_due)<0)return;
 /* Random order without repeats until all fifteen worlds have been visited. */
 unsigned choices=(~seen_worlds)&((1u<<QUEST_WORLDS)-1u);
 if(!choices){seen_worlds=1u<<scene;choices=(~seen_worlds)&((1u<<QUEST_WORLDS)-1u);}
 film_seed=world_hash(film_seed+now+1u);
 int next=(int)(film_seed%QUEST_WORLDS);
 for(int i=0;i<QUEST_WORLDS;i++,next=(next+1)%QUEST_WORLDS)if(choices&(1u<<next)){film_cut(now,next);break;}
}
static void event_reset(uint32_t now){event_kind=0;event_earned=event_boss=success_boss=0;success_until=0;event_at=now;event_phase_mask=0;event_next=now+6000u+world_hash(now+scene)%7000u;}
static void event_start(uint32_t now,int key){
 if(event_kind||success_active(now))return;
 event_earned=event_boss=success_boss=0;
 /* Free-play events are independent of learning; guided rewards are earned. */
 event_at=now;event_phase_mask=0;event_kind=1+scene;event_origin=ship_x(now);event_x=45+(int)(world_hash(now+(unsigned)key*37u)%150u);event_count++;
 event_next=now+EVENT_MS+6000u+world_hash(now+event_count)%7000u;
 /* Use the pinned engine's existing, queued environmental effects. */
 if(world_level){
  float pan=(event_x-120)/120.0f;
  if(scene==0||scene==2||scene==5||scene==7)eng_sfx(SFX_FLYBY,pan<0?-1.0f:1.0f,2.2f);
  else if(scene==4)eng_sfx(SFX_FLAME,0.0f,0.0f);
  else if(scene==6||scene==3)eng_sfx(SFX_ZAP,0.0f,0.0f);
  else eng_sfx(SFX_CLINK,0.0f,0.0f);
 }
}
static void earned_event(uint32_t now){
 event_start(now,scene);if(event_kind)event_earned=1;
}
/* Fifteen interactive music lessons. Pitch classes follow MIDI C=0.
 * Physical keyboard input is evaluated, never synthetic EPIC harmonies. */
#define PC(n) (1u<<(n))
#define TRI(r,a,b) (PC(r)|PC(a)|PC(b))
static const uint16_t lesson_steps[QUEST_WORLDS][16]={
 {PC(0),PC(2),PC(4),PC(7)},
 {PC(0),PC(2),PC(4),PC(5),PC(7),PC(9),PC(11),PC(0)},
 {PC(9),PC(11),PC(0),PC(2),PC(4),PC(5),PC(7),PC(9)},
 {TRI(0,4,7),TRI(5,9,0),TRI(7,11,2)},
 {PC(0),PC(0),PC(0),PC(0)},
 {PC(0),PC(7),PC(2),PC(9),PC(4),PC(11)},
 {TRI(9,0,4),TRI(5,9,0),TRI(0,4,7),TRI(7,11,2)},
 {PC(0),PC(0),PC(7),PC(7),PC(9),PC(9),PC(7),PC(4)},
 {PC(0),PC(3),PC(5),PC(7),PC(10),PC(7),PC(5),PC(3)},
 {PC(0),PC(1),PC(2),PC(3),PC(4),PC(5),PC(6),PC(7),PC(8),PC(9),PC(10),PC(11)},
 {TRI(2,5,9),TRI(7,11,2),TRI(0,4,7),TRI(9,0,4),TRI(5,9,0),TRI(7,11,2)},
 {PC(0),PC(2),PC(4),PC(7),TRI(0,4,7),PC(9),PC(7),PC(4),TRI(5,9,0),TRI(7,11,2)},
 {PC(2),PC(5),PC(9),PC(0),PC(4),PC(7),PC(11),PC(2),PC(6),PC(9)},
 {TRI(2,5,9),TRI(5,9,0),TRI(0,4,7),TRI(7,11,2),TRI(9,0,4),TRI(4,7,11),TRI(5,9,0),TRI(7,11,2)},
 {PC(0),PC(4),PC(7),TRI(0,4,7),PC(2),PC(5),PC(9),TRI(2,5,9),PC(11),PC(7),TRI(7,11,2),TRI(0,4,7)}
};
static const uint8_t lesson_lengths[QUEST_WORLDS]={4,8,8,3,4,6,4,8,8,12,6,10,10,8,12};
/* Guardian trials: every third world has a harder second sequence. Later worlds
 * demand tighter transitions, longer holds, chromatic fifths and triads.
 * All targets fit the existing physical keyboard and pitch-class grader. */
static const uint16_t boss_steps[QUEST_WORLDS][16]={
 {PC(0),PC(4),PC(7),PC(2),PC(0)},
 {PC(0),PC(11),PC(9),PC(7),PC(5),PC(4),PC(2),PC(0)},
 {PC(9),PC(7),PC(5),PC(4),PC(2),PC(0),PC(11),PC(9)},
 {TRI(5,9,0),TRI(7,11,2),TRI(0,4,7),TRI(7,11,2)},
 {PC(0),PC(2),PC(0),PC(4),PC(0),PC(7)},
 {PC(0),PC(7),PC(2),PC(9),PC(4),PC(11),PC(6),PC(1)},
 {TRI(9,0,4),TRI(7,11,2),TRI(5,9,0),TRI(0,4,7),TRI(9,0,4)},
 {PC(0),PC(4),PC(7),TRI(0,4,7),PC(9),PC(11),TRI(7,11,2),TRI(0,4,7)},
 {PC(0),PC(3),PC(5),PC(7),TRI(0,3,7),PC(10),PC(5),TRI(5,8,0),PC(7),TRI(7,11,2),TRI(0,3,7)},
 {0},
 {0},
 {TRI(0,4,7),PC(2),PC(4),TRI(5,9,0),PC(6),PC(7),TRI(7,11,2),PC(9),PC(11),TRI(9,0,4),TRI(5,9,0),TRI(0,4,7)},
 {0},
 {0},
 {PC(0),PC(4),PC(7),TRI(0,4,7),PC(1),PC(6),TRI(2,5,9),PC(9),TRI(5,9,0),PC(11),TRI(7,11,2),TRI(9,0,4),PC(8),PC(4),TRI(4,8,11),TRI(0,4,7)}
};
static const uint8_t boss_lengths[QUEST_WORLDS]={5,8,8,4,6,8,5,8,11,0,0,12,0,0,16};
static const char *const boss_names[QUEST_WORLDS]={"","","SNOOP DOGG","","","LIL WAYNE","","","MISSY ELLIOTT","","","EMINEM","","","RICK ROSS"};
/* Five complete chapters, exactly three worlds per boss. */
#define BOSS_WORLD_MASK ((1u<<2)|(1u<<5)|(1u<<8)|(1u<<11)|(1u<<14))
static int boss_stage,boss_rush,concert,mission_intro;
static uint32_t mission_intro_at;
static uint32_t concert_at;
#ifdef PLAT_HOST
static unsigned concert_dancers,concert_moves,concert_key_notes;
#endif
static int chapter_boss(void){return (BOSS_WORLD_MASK&(1u<<scene))!=0;}
static unsigned boss_done;
static unsigned lesson_chord_mask;

static const char *const lesson_names[QUEST_WORLDS]={"FIND THE NOTES","C MAJOR SCALE","A MINOR SCALE","MAJOR TRIADS","STEADY BEAT","PERFECT FIFTHS","CHORD JOURNEY","MELODY MISSION","BLUES ECHO","CHROMATIC RUN","MINOR CADENCE","MELODY + CHORD","ARPEGGIO RUN","CHORD CIRCUIT","FINAL RESONANCE"};
static const char *const pitch_names[12]={"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"};
static int lesson,lesson_step,lesson_wait,lesson_release,lesson_feedback,lesson_streak,learn_on;
static unsigned lesson_score,lesson_done;
static int lesson_length(void){return boss_stage?boss_lengths[scene]:lesson_lengths[scene];}
static unsigned lesson_target(void){return lesson_step<lesson_length()?(boss_stage?boss_steps[scene][lesson_step]:lesson_steps[scene][lesson_step]):0;}
static int lesson_is_chord(void){unsigned m=lesson_target();return m&&(m&(m-1u));}
static int lesson_chord_root(void){
 unsigned m=lesson_target();
 for(int r=0;r<12;r++)if(m==TRI(r,(r+4)%12,(r+7)%12)||m==TRI(r,(r+3)%12,(r+7)%12))return r;
 return 0;
}
static int lesson_chord_third(void){int r=lesson_chord_root();return (r+((lesson_target()&PC((r+3)%12))?3:4))%12;}
/* The boss is a musical puzzle, not a reaction-time test. No deadline. */
static unsigned boss_hold(int chord){return chord?450u:250u;}
static const char *const backing_names[]={"OFF","ORBIT PULSE","NEBULA DRIFT","ALIEN GROOVE","STAR ARPEGGIO"};
static const uint8_t backing_roots[4][4]={{9,5,0,7},{0,9,5,7},{9,7,5,7},{0,5,9,7}};
static const uint16_t backing_ms[]={600,600,720,480,420};
/* Original short motifs, voiced within a chord rather than jumping octaves.
 * One four-bar harmonic progression per world, plus a distinct boss motif.
 * Guided free play retains the original backing and teaching cues. */
static const uint8_t world_roots[15][4]={
 {0,9,5,7},{9,5,0,7},{9,7,5,7},{0,5,9,7},{0,0,5,7},
 {2,7,0,9},{9,5,2,7},{0,5,0,7},{0,5,0,7},{0,2,5,7},
 {2,9,5,7},{0,9,2,7},{2,5,9,7},{9,2,5,7},{0,9,5,7}};
static const uint8_t world_motif[15][4]={
 {0,1,2,1},{2,1,0,1},{0,2,1,2},{1,2,1,0},{0,0,2,1},
 {0,2,2,1},{2,1,2,0},{1,0,1,2},{0,1,2,0},{0,1,1,2},
 {2,0,1,2},{1,2,0,1},{0,2,1,0},{1,0,2,1},{2,1,0,2}};
static const uint8_t boss_motif[5][4]={{0,1,2,1},{2,0,1,2},{1,2,1,0},{0,2,1,2},{2,1,2,0}};
static int melody_pitch;
static int backing_style,backing_beat,backing_root,backing_minor,backing_running;
static int guide_step,guide_chord,guide_feedback,guide_played,guide_expected,guide_done;
static uint32_t guide_cut;
static uint32_t guide_errors;
static uint32_t hold_at;
static unsigned hold_ms,hold_mask,midi_held;
static void hold_reset(void){hold_ms=hold_mask=0;}
static void hold_begin(uint32_t now,unsigned mask,unsigned ms){hold_at=now;hold_mask=mask;hold_ms=ms;}
static unsigned hold_progress(uint32_t now){if(!hold_ms)return 0;uint32_t age=now-hold_at;return age>=hold_ms?100u:age*100u/hold_ms;}
static int guide_active(void){return learn_on&&backing_style&&!world_page&&!lesson;}
static int guide_pitch(void){return (backing_root+(guide_step==1?(backing_minor?3:4):guide_step==2?7:0))%12;}
static uint32_t backing_due,backing_hits,backing_flash,backing_notes;
static unsigned backing_mask(void){return PC(backing_root)|PC((backing_root+(backing_minor?3:4))%12)|PC((backing_root+7)%12);}
static unsigned backing_period(void){return lesson&&scene==4?(boss_stage?440u:600u):backing_ms[backing_style];}
static void backing_stop(void){if(backing_running){eng_note_off(300);eng_note_off(301);}backing_running=0;melody_pitch=0;}
static void guide_reset(void){guide_step=guide_chord=guide_feedback=guide_done=0;guide_cut=cut_count;hold_reset();}
static void backing_restart(uint32_t now){backing_stop();backing_beat=0;backing_due=now;guide_reset();}
static void backing_tick(uint32_t now){
 if(!backing_style){backing_stop();return;}
 if(guide_cut!=cut_count){guide_reset();backing_due=now;}
 if((int32_t)(now-backing_due)<0)return;
 int beat=backing_beat++%16,part=beat%4;
 backing_due=now+backing_period();
 /* A completed chord goes dark, including while its last key is held.
  * After a short musical break, start the next chord. The final chord
  * stays dark until a new world, track, or explicit learning restart. */
 if(guide_active()&&!guide_done&&guide_step>=3&&!event_kind&&!success_active(now)&&!keys()){
  if(guide_chord==3)guide_done=1;
  else {guide_step=0;guide_chord++;guide_feedback=0;part=0;}
 }
 int root=backing_roots[backing_style-1][guide_active()&&!guide_done?guide_chord:beat/4];
 if(lesson)root=world_roots[scene][beat/4];
 if(lesson&&!lesson_wait&&lesson_is_chord())root=lesson_chord_root();
 int minor=root==9||(lesson&&(root==2||scene==8&&root!=7));
 if(lesson&&!lesson_wait&&lesson_is_chord())minor=lesson_chord_third()==(root+3)%12;
 backing_root=root;backing_minor=minor;
 int bass=36+root;
 if(part==0||backing_style==3){eng_note_on(300,(float)(bass+(backing_style==3&&part%2?12:0)),concert?0.12f:0.25f);backing_notes++;}
 int interval=backing_style==4?(part==1?(minor?3:4):part==2?7:part==3?12:0):backing_style==2?(part%2?7:0):backing_style==3?(part%2?7:12):7;
 if(lesson){
  int degree=(boss_stage?boss_motif[scene/3]:world_motif[scene])[part];
  if(concert)degree=world_motif[0][(part+beat/4)%4];
  interval=degree==1?(minor?3:4):degree==2?7:0;
  int pitch=60+root+interval;
  /* Nearest inversion gives smooth voice leading across chord changes. */
  if(melody_pitch){while(pitch-melody_pitch>6)pitch-=12;while(melody_pitch-pitch>6)pitch+=12;}
  if(pitch<53)pitch+=12;if(pitch>77)pitch-=12;
  float vel=concert?0.09f:part==0?0.20f:0.15f;
  if(melody_pitch)eng_note_glide(301,(float)pitch,vel,(float)melody_pitch,0.045f);
  else eng_note_on(301,(float)pitch,vel);
  melody_pitch=pitch;
 }else eng_note_on(301,(float)(48+root+interval),backing_style==2?0.16f:0.21f);
 backing_notes++;
 backing_running=1;
}
static void backing_play(uint32_t now,unsigned fresh,unsigned held){
 if(!guide_active()||guide_done||guide_step>=3)return;
 unsigned target=PC(guide_pitch());
 if(hold_ms){
  if(!(held&hold_mask)||(fresh&~target)){
   hold_reset();guide_feedback=-2;guide_errors++;backing_flash=now;return;
  }
  if(hold_progress(now)<100)return;
  hold_reset();guide_feedback=1;guide_step++;backing_hits++;backing_flash=now;
  if(guide_step==3)earned_event(now);
  return;
 }
 if(!fresh)return;
 guide_expected=guide_pitch();backing_flash=now;
 if(fresh==target&&held==target){guide_feedback=0;hold_begin(now,target,guide_step==2?backing_period():backing_period()/2);return;}
 for(int p=0;p<12;p++)if(fresh&PC(p)){guide_played=p;if(p!=guide_expected)break;}
 guide_feedback=-1;guide_errors++;
}
static void backing_cycle(uint32_t now){backing_style=(backing_style+1)%5;backing_restart(now);}

static uint32_t lesson_feedback_at;
static int lesson_chord_pos,lesson_played,lesson_expected;
static uint32_t lesson_errors;
static unsigned lesson_pitch_mask(uint32_t held){
 unsigned mask=0;
 for(int k=0;k<KEY_COUNT;k++)if(held&(1u<<k))mask|=PC((KEY_FIRST_NOTE+k)%12);
 return mask;
}
static int lesson_next_pitch(void){
 if(lesson_is_chord()){int root=lesson_chord_root(),third=lesson_chord_third();if(!(lesson_chord_mask&PC(root)))return root;if(!(lesson_chord_mask&PC(third)))return third;return (root+7)%12;}
 unsigned target=lesson_target();for(int p=0;p<12;p++)if(target&PC(p))return p;return 0;
}
static void lesson_reset_step(void){lesson_step=lesson_wait=lesson_release=lesson_feedback=lesson_chord_pos=0;lesson_chord_mask=0;hold_reset();}
/* SAVE is a single press, globally available in Neon Tides. Switching
 * learning off never resets an encounter or silences the backing track. */
static void learning_set(uint32_t now,int enabled){
 learn_on=enabled;lesson=0;boss_stage=boss_rush=concert=mission_intro=0;world_page=0;lesson_reset_step();
 guide_reset();
 cut_due=now+18000u+film_seed%17000u;
}
static void lesson_toggle(uint32_t now){
 if(lesson){learning_set(now,0);return;}
 learn_on=1;lesson=1;world_page=0;lesson_reset_step();backing_restart(now);
 eng_all_off();latched=0;
 drone=epic=0;lesson_score=lesson_done=boss_done=0;boss_stage=boss_rush=0;lesson_streak=0;
 film_cut(now,0);mission_intro=1;mission_intro_at=now;lesson_release=1;
}
/* EDIT launches a fresh, separate five-boss run. In world settings
 * EDIT retains its original manual encounter function. */
static void boss_rush_toggle(uint32_t now){
 if(boss_rush){event_reset(now);learning_set(now,0);return;}
 if(lesson||world_page)return;
 learn_on=lesson=boss_stage=boss_rush=1;world_page=0;
 eng_all_off();latched=0;drone=epic=0;
 lesson_score=lesson_done=boss_done=0;lesson_streak=0;boss_count=0;
 film_cut(now,2);lesson_reset_step();lesson_release=1;backing_restart(now);mission_intro=1;mission_intro_at=now;
}
static void lesson_correct(uint32_t now){
 lesson_feedback=1;lesson_feedback_at=now;lesson_streak++;if(!boss_stage)lesson_score+=10u;
 lesson_step++;lesson_release=1;lesson_chord_pos=0;lesson_chord_mask=0;
 if(lesson_step>=lesson_length()){
  lesson_wait=1;
  if(!boss_stage)lesson_done|=1u<<scene;
  earned_event(now);
  if(boss_stage&&event_kind)event_boss=1;
 }
}
static void lesson_wrong(uint32_t now){
 /* Retry the current note or chord, never erase a completed boss step.
  * A failed chord restarts only that chord. Keep completed boss bits. */
 hold_reset();lesson_feedback=-1;lesson_feedback_at=now;lesson_streak=0;lesson_release=1;lesson_errors++;
}
static void sound(void);
static void select_preset(int p);
static void concert_start(uint32_t now){
 concert=1;concert_at=now;boss_stage=0;
 film_cut(now,0);lesson_wait=2;lesson_release=1;hold_reset();
 /* Return to Ring World and start the original alien groove backing.
  * Remain in the victory state so no key triggers another encounter. */
 /* A fast, bright live lead rather than the final reward's slow drone.
  * Keep every earned reward available via the preset encoder. */
 eng_all_off();latched=0;drone=epic=0;octave=tone=0;
 select_preset(3);macros[0]=0;macros[2]=28; sound();
 backing_style=3;backing_restart(now);
#ifdef PLAT_HOST
 concert_dancers=concert_moves=concert_key_notes=0;
#endif
}
static void lesson_input(uint32_t now,uint32_t pressed){
 if(!lesson)return;
 if(lesson_wait==2)return;
 if(lesson_wait){
  if(!event_kind&&!success_active(now)){
   if(!boss_stage&&chapter_boss()){boss_stage=1;lesson_reset_step();lesson_release=1;if(scene==11){macros[0]=0;macros[2]=28;sound();}backing_restart(now);return;}
   /* A chapter guardian is cleared only after its complete rendered encounter.
    * Ordinary worlds advance after their normal earned abduction. */
   if(boss_stage&&!(boss_done&(1u<<scene))){lesson_reset_step();lesson_release=1;return;}
   if(boss_rush){
    if(boss_done==BOSS_WORLD_MASK){concert_start(now);return;}
    film_cut(now,scene+3);lesson_reset_step();lesson_release=1;if(scene==11){macros[0]=0;macros[2]=28;sound();}backing_restart(now);return;
   }
   if(lesson_done==ALL_WORLD_MASK&&boss_done==BOSS_WORLD_MASK){concert_start(now);return;}
   boss_stage=0;film_cut(now,(scene+1)%QUEST_WORLDS);lesson_reset_step();lesson_release=1;backing_restart(now);
  }
  return;
 }
 if(lesson_release){if(!keys())lesson_release=0;return;}
 unsigned target=lesson_target(),held=lesson_pitch_mask(keys()),fresh=lesson_pitch_mask(pressed);
 int chord=lesson_is_chord(),expected=lesson_next_pitch();lesson_expected=expected;
 if(hold_ms){
  /* Chord tones may be tapped individually or held together. A valid final
   * tone always counts, including a short tap. Later melodies and bosses
   * also accept taps, while early lessons retain the original hold tutorial. */
  if(held!=hold_mask){
   if(chord||boss_stage||scene>=8){hold_reset();lesson_correct(now);return;}
   lesson_wrong(now);lesson_feedback=-3;return;
  }
  if(hold_progress(now)<100)return;
  hold_reset();lesson_correct(now);return;
 }
 if(!pressed)return;
 for(int pc=0;pc<12;pc++)if(fresh&PC(pc)){lesson_played=pc;if(pc!=expected)break;}
 if(chord){
  if(fresh&~target){lesson_wrong(now);return;}
  lesson_chord_mask|=fresh&target;
  lesson_chord_pos=0;
  for(int pc=0;pc<12;pc++)if(lesson_chord_mask&PC(pc))lesson_chord_pos++;
  if(lesson_chord_mask==target){lesson_feedback=0;hold_begin(now,held,boss_stage?boss_hold(1):600);return;}
  lesson_feedback=1;lesson_feedback_at=now;return;
 }
 if(!(fresh&target)||(fresh&~target)){lesson_wrong(now);return;}
 /* Rhythm world teaches the beat without resetting progress for timing. */
 lesson_feedback=0;hold_begin(now,held,boss_stage?boss_hold(0):scene==4?240:lesson_step==lesson_lengths[scene]-1?600:300);
}
static const uint8_t knobs[]={ENC_KNOB1,ENC_KNOB2,ENC_KNOB3,ENC_KNOB4};
static int bound(int x,int low,int high){return x<low?low:x>high?high:x;}
static void set_mode(int v){uint32_t flags=plat_lock();mode=v;plat_unlock(flags);}
static void sound(void){eng_sound(preset,macros,tone/64.0f,vib/127.0f,PRESS_FILTER,0.7f);}
static void select_preset(int p){preset=(p%NPRESETS+NPRESETS)%NPRESETS;for(int i=0;i<4;i++)macros[i]=PRESETS[preset].m[i];if(preset==4||concert){macros[0]=0;macros[2]=28;}else if(lesson&&macros[0]>45)macros[0]=45;sound();}
static const char *const names[NPRESETS]={"ALIEN BRASS","STAR CALL","ORBIT PAD","COSMIC DAWN","GRAVITY BASS","VOID DRONE","ACID SIGNAL"};
/* Every chapter capture awards a different existing alien synth patch.
 * The reward lasts into the next chapter, unless the player changes it.
 * No additional DSP voices, buffers, or persistent storage. */
static int reward_preset(void){
 static const uint8_t rewards[]={1,6,2,4,5};
 return rewards[scene/3];
}
void lw_offworld_enter(void){
 if(mode==2)return;
 set_mode(1);init_error=0;
 if(!lw_radio_can_power_off()){init_error=1;retry_at=millis()+500u;return;}
 lw_offworld_echo_suspend();
 if(!lw_offworld_alloc()){init_error=2;lw_offworld_echo_resume();return;}
 octave=drone=epic=memory=scene=tone=0;vib=38;latched=0;
 select_preset(0);event_count=0;success_count=boss_count=0;world_page=0;world_level=25;logs_on=1;auto_cut=1;idle_events=1;
 lesson=boss_stage=boss_rush=concert=mission_intro=0;learn_on=1;midi_held=0;lesson_reset_step();lesson_score=lesson_done=boss_done=0;lesson_streak=0;
 backing_style=1;backing_running=0;backing_notes=backing_hits=0;backing_flash=0;backing_root=9;backing_minor=1;guide_errors=lesson_errors=0;
 uint32_t now=millis();backing_restart(now);cut_count=0;film_seed=world_hash(now+123u);seen_worlds=1u;cut_at=now-400u;cut_due=now+18000u+film_seed%17000u;
#ifdef PLAT_HOST
 rendered_worlds=rendered_events=completed_events=abducted_worlds=glitch_worlds=rapper_portraits=rapper_labels=0;
#endif
 eng_world(0,world_level/100.0f);event_reset(now);
 set_mode(2);
}
void lw_offworld_leave(void){
 int was=mode;set_mode(1);
 if(was==2){lw_offworld_free();lw_offworld_echo_resume();}
 init_error=0;event_kind=0;set_mode(0);
}
int lw_offworld_render(int32_t *lr,uint32_t n,uint32_t gain){
 if(!mode)return 0;
 if(mode==2)eng_render(lr,n,(float)(gain>4096u?4096u:gain)*(8300000.0f/4096.0f));
 return 1;
}
void lw_offworld_input(void){
 if(mode!=2){
  if(button_pressed(BTN_PLAY)||(init_error==1&&(int32_t)(millis()-retry_at)>=0))lw_offworld_enter();
  for(int k=0;k<KEY_COUNT;k++)led_key(k,0);
  return;
 }
 uint32_t now=millis();
 if(button_pressed(BTN_SAVE))learning_set(now,!learn_on);
 if(button_pressed(BTN_ENV))lesson_toggle(now);
 if(!world_page&&button_pressed(BTN_EDIT))boss_rush_toggle(now);
 if(mission_intro&&(button_pressed(BTN_PLAY)||now-mission_intro_at>=12000u)){mission_intro=0;lesson_release=1;}
 if(button_pressed(BTN_LFO))backing_cycle(now);
 if(!lesson&&button_pressed(BTN_FX)){world_page=!world_page;hold_reset();}
 if(world_page&&button_pressed(BTN_SEL))film_cut(now,(scene+1)%QUEST_WORLDS);
 if(world_page&&button_pressed(BTN_GLO)){auto_cut=!auto_cut;cut_due=now+18000u+film_seed%17000u;}
 if(event_kind&&now-event_at>=EVENT_MS&&((event_phase_mask&15u)==15u||now-event_at>=EVENT_MS+1800u)){
  if(event_earned&&(event_phase_mask&15u)==15u){
   success_until=now+1600u;success_count++;success_boss=event_boss;
   if(event_boss){boss_count++;if(!(boss_done&(1u<<scene))){
    boss_done|=1u<<scene;lesson_score+=20u*boss_lengths[scene];
    select_preset(reward_preset());
    if(scene==11){octave=tone=0;macros[0]=0;macros[2]=28;sound();}
   }}
  }
  event_kind=0;event_earned=event_boss=0;
 }
 if(!lesson&&!hold_ms&&(!guide_active()||guide_done||(!guide_step&&!guide_chord)))film_auto(now);
 int d=encoder(ENC_PRESETS);
 if(d)select_preset(preset+d);
 for(int i=0;i<4;i++)if((d=encoder(knobs[i]))){
  if(!world_page){macros[i]=(uint8_t)bound((int)macros[i]+d,0,127);sound();}
  else if(i==0){world_level=bound(world_level+d,0,100);eng_world(soundscape(scene),world_level/100.0f);}
  else if(i==1){idle_events=d>0;event_next=now+12000u+world_hash(now+scene)%16000u;}
  else if(i==2)logs_on=d>0;
  else {int next=(scene+d%QUEST_WORLDS+QUEST_WORLDS)%QUEST_WORLDS;if(next!=scene)film_cut(now,next);}
 }
 if((d=encoder(ENC_SELECT))){tone=bound(tone+d,-64,64);sound();}
 if((d=encoder(ENC_ALGORITHM))){vib=bound(vib+d,0,127);sound();}
 if(button_pressed(BTN_OCT_DOWN))octave=bound(octave-1,-2,2);
 if(button_pressed(BTN_OCT_UP))octave=bound(octave+1,-2,2);
 if(!lesson&&button_pressed(BTN_PLAY)){drone=!drone;eng_all_off();latched=0;backing_restart(now);}
 if(!lesson&&button_pressed(BTN_ARP)){epic=!epic;eng_all_off();latched=0;backing_restart(now);}
 if(button_pressed(BTN_REC)){memory=!memory;eng_memory(memory);}


 if(!learn_on&&!lesson&&world_page&&button_pressed(BTN_EDIT))event_start(now,scene);
 if(!learn_on&&!lesson&&idle_events&&!event_kind&&(int32_t)(now-event_next)>=0)event_start(now,scene);
 backing_tick(now);
 uint32_t pressed=0;
 for(int k=0;k<KEY_COUNT;k++){
  if(key_pressed(k)){
   pressed|=1u<<k;if(!learn_on&&!lesson)event_start(now,k);
   if(drone&&!(keys()&~(1u<<k))){eng_all_off();latched=0;}
   int p=KEY_FIRST_NOTE+k+octave*12;
   eng_note_on(k,(float)p,concert?1.0f:0.8f);
#ifdef PLAT_HOST
   if(concert)concert_key_notes++;
#endif
   if(epic){eng_note_on(k+32,(float)(p+7),0.65f);eng_note_on(k+64,(float)(p+12),0.65f);}
   latched|=1u<<k;
  }
  if(key_released(k)&&!drone){eng_note_off(k);eng_note_off(k+32);eng_note_off(k+64);latched&=~(1u<<k);}
 }
 unsigned midi_fresh=0;uint8_t st,a,b;
 while(midi_read(&st,&a,&b)){
  if((st&0xf0)==0x90&&b){if(!learn_on&&!lesson)event_start(now,a);midi_held|=PC(a%12);midi_fresh|=PC(a%12);eng_note_on(128+a,(float)a,(float)b/127.0f);}
  else if((st&0xf0)==0x80||((st&0xf0)==0x90&&!b)){midi_held&=~PC(a%12);eng_note_off(128+a);}
 }
 if(lesson){if(!mission_intro)lesson_input(now,pressed);}
 else backing_play(now,lesson_pitch_mask(pressed)|midi_fresh,lesson_pitch_mask(keys())|midi_held);
 /* Keep only the current required key lit during its timed hold;
  * advance only when the scan completes. */
 int next=-1;
 if(learn_on&&lesson&&!mission_intro&&!lesson_wait&&(!lesson_is_chord()||!lesson_release))next=lesson_next_pitch();
 else if(guide_active()&&!guide_done&&guide_step<3)next=guide_pitch();
 int guided=!concert&&learn_on&&(lesson||guide_active());
 for(int k=0;k<KEY_COUNT;k++){
  int midi=KEY_FIRST_NOTE+k;
  led_key(k,guided?(next>=0&&midi==60+next&&(hold_ms||!key_held(k))):!!(latched&(1u<<k)));
 }
}
/* Alien horizons: procedural primitives only, no additional heap or assets. */
static unsigned world_hash(unsigned n){n^=n>>16;n*=0x7feb352du;n^=n>>15;return n;}
static const char *const worlds[QUEST_WORLDS]={"RING WORLD","SPORE FOREST","VOID NEBULA","CRYSTAL SEA","LAVA MOON","SIGNAL PLANET","ALIEN RUINS","ICE ORBIT","ECHO CANYON","NEON METROPOLIS","GRAVITY GARDEN","CHRONO STATION","QUANTUM REEF","OBSIDIAN TEMPLE","VOID THRONE"};
static void orb(int x,int y,int r,uint16_t color){
 int d=0;
 for(int j=r;j>=0;j--){
  while(d<r && (d+1)*(d+1)+j*j<=r*r)d++;
  rect(x-d,y-j,2*d+1,1,color);
  if(j)rect(x-d,y+j,2*d+1,1,color);
 }
}
/* Direct canvas rendering: no additional image buffers or audio allocations. */
static void skyline(int base,uint32_t now,uint16_t ink,int pulse){
 uint16_t dark=RGB(12,18,30),far=RGB(40,42,66);
 for(int i=0;i<15;i++){
  unsigned h=world_hash((unsigned)(i+23));int x=5+i*16-(int)((now/220u)%16u),ht=13+(int)(h%25u);
  rect(x,base-ht,15,ht,far);rect(x+4,base-ht-3,7,3,far);
 }
 for(int i=0;i<10;i++){
  unsigned h=world_hash((unsigned)(i+13));int x=8+i*25-(int)((now/95u)%25u),ht=23+(int)(h%33u),w=17+(int)((h>>8)%6u),y=base-ht;
  rect(x,y,w,ht,dark);rect(x+1,y,1,ht,far);rect(x,y,w,1,ink);
  if(i%3==0){rect(x+4,y-3,w-8,3,dark);line(x+w/2,y-8,x+w/2,y-3,ink);pixel(x+w/2,y-9,WHITE);}
  else if(i%3==1){rect(x+3,y-4,w-6,4,far);rect(x+6,y-7,w-12,3,dark);}
  for(int j=0;j<(ht-5)/7;j++)for(int k=0;k<2;k++){
   unsigned q=h+(unsigned)(j*13+k*37);
   if(q%5u)rect(x+4+k*7,y+4+j*7,3,3,((q+now/160u)%11u<2u||(pulse>3&&(j+k)%4==0))?ink:((q+now/420u)%7u==0?dark:RGB(150,130,75)));
  }
 }
}
static void saucer(int x,int y,uint32_t now,uint16_t ink,int pulse,int floor){
 uint16_t dark=RGB(12,18,30),far=RGB(45,55,80);
 if(pulse>0){
  int spread=9+pulse/2;
  line(x-6,y+10,x-spread,floor,RGB(80,150,160));line(x+6,y+10,x+spread,floor,RGB(80,150,160));
  for(int i=-4;i<=4;i+=2)line(x+i,y+10,x+i*spread/4,floor,far);
  line(x-spread,floor,x+spread,floor,ink);
 }
 orb(x,y-3,7,ink);orb(x-2,y-5,3,RGB(210,245,240));
 rect(x-18,y,37,3,far);rect(x-23,y+3,47,4,ink);
 rect(x-19,y+7,39,3,far);rect(x-12,y+10,25,2,ink);
 for(int i=0;i<6;i++)rect(x-17+i*7,y+4,3,2,((now/110u+i)%6u==0)?WHITE:dark);
}
static void stars(uint32_t now,int top,int span,int seed,uint16_t ink){
 for(int i=0;i<26;i++){unsigned h=world_hash((unsigned)(i+seed*31+7));
  pixel(8+(int)(h%222u),top+(int)((h>>12)%(unsigned)span),((now/300u+i)%5u==0)?ink:RGB(150,160,190));}
}
/* Small moving props remain inside the 240x240 screen. */
static void flying_car(int x,int y,uint16_t ink){
 rect(x-7,y,15,3,ink);rect(x-3,y-2,7,2,WHITE);
 pixel(x-6,y+3,WHITE);pixel(x+6,y+3,WHITE);
}
static void creature(int x,int y,uint32_t now,uint16_t ink){
 orb(x,y-4,4,ink);rect(x-3,y,7,6,ink);
 pixel(x-2,y-5,BLACK);pixel(x+2,y-5,BLACK);
 int step=(int)((now/140u)%2u);
 line(x-2,y+5,x-4+step*3,y+8,ink);line(x+2,y+5,x+4-step*3,y+8,ink);
}
/* Fictional musical cameo: original procedural pixel-art caricature,
 * not a photo, recorded voice or endorsement. Center is the portrait. */
/* Original scalable pixel-art caricatures for fictional musical encounters.
 * Draw directly to the existing display. No photos, assets, extra framebuffer,
 * heap, recorded music, voice imitation or endorsement. 80 x 64 design grid. */
typedef struct {int x,y,w,h;} RapperArt;
static int rx(RapperArt a,int x){return a.x+x*a.w/80;}
static int ry(RapperArt a,int y){return a.y+y*a.h/64;}
static void rbox(RapperArt a,int x,int y,int w,int h,uint16_t color){
 int xx=rx(a,x),yy=ry(a,y),ww=rx(a,x+w)-xx,hh=ry(a,y+h)-yy;
 if(ww>0&&hh>0)rect(xx,yy,ww,hh,color);
}
static void rline(RapperArt a,int x,int y,int xx,int yy,uint16_t color){line(rx(a,x),ry(a,y),rx(a,xx),ry(a,yy),color);}
static void rellipse(RapperArt a,int x,int y,int w,int h,uint16_t color){
 int d=0;
 for(int j=h;j>=0;j--){
  while(d<w&&(d+1)*(d+1)*h*h+j*j*w*w<=w*w*h*h)d++;
  rbox(a,x-d,y-j,2*d+1,1,color);
  if(j)rbox(a,x-d,y+j,2*d+1,1,color);
 }
}
/* Classic Slim Shady era: a dedicated portrait instead of the shared
 * round-faced rapper template. Same scaled primitive renderer, no assets. */
static void eminem_portrait(int x,int top,int h,uint16_t ink){
 RapperArt a={x-45*h/64,top,90*h/64,h};
 uint16_t edge=RGB(22,23,31),hood=RGB(46,48,57),fold=RGB(83,87,99);
 uint16_t skin=RGB(223,179,153),light=RGB(246,206,176),shadow=RGB(163,115,103);
 uint16_t hair=RGB(229,218,169),hairshadow=RGB(156,143,106),brow=RGB(100,81,65);
 uint16_t eye=RGB(210,225,231),iris=RGB(73,110,141),silver=RGB(184,195,207);
 /* Narrow shoulders, hood behind neck, white T-shirt and open charcoal jacket. */
 rellipse(a,40,52,32,11,ink);
 rellipse(a,40,54,31,10,edge);
 rellipse(a,40,44,22,11,hood);
 rbox(a,30,44,20,19,WHITE);
 rbox(a,18,48,13,15,hood);rbox(a,49,48,13,15,hood);
 rline(a,18,48,30,61,fold);rline(a,62,48,50,61,fold);
 rline(a,27,46,34,56,silver);rline(a,53,46,46,56,silver);
 rline(a,34,56,34,61,WHITE);rline(a,46,56,46,61,WHITE);
 /* Angular jaw, short sides and recognizable narrow facial proportions. */
 rellipse(a,26,25,4,6,shadow);rellipse(a,54,25,4,6,shadow);
 rbox(a,34,36,12,12,shadow);rbox(a,36,38,9,8,skin);
 rellipse(a,40,23,15,19,shadow);
 rellipse(a,39,21,13,17,skin);
 rbox(a,28,15,23,14,skin);
 rbox(a,30,11,19,7,light);
 rline(a,28,29,34,38,shadow);rline(a,52,29,46,38,shadow);
 rbox(a,35,38,10,3,skin);
 /* Bleached close-cropped buzz cut: flat crown, dark roots, square hairline. */
 rellipse(a,40,9,14,8,hairshadow);
 rbox(a,28,5,24,8,hair);rbox(a,31,3,18,3,hair);
 rbox(a,27,9,4,10,hairshadow);rbox(a,49,9,4,10,hairshadow);
 rline(a,30,13,49,13,hairshadow);
 for(int j=0;j<6;j++)rline(a,31+j*3,5,31+j*3,8,RGB(248,237,199));
 /* Low brows, narrowed blue eyes, straight nose and unsmiling mouth. */
 rline(a,29,18,37,20,brow);rline(a,43,20,51,18,brow);
 rbox(a,30,21,8,3,eye);rbox(a,43,21,8,3,eye);
 rbox(a,33,21,3,3,iris);rbox(a,46,21,3,3,iris);
 rbox(a,34,22,1,2,edge);rbox(a,47,22,1,2,edge);
 rline(a,30,20,37,20,edge);rline(a,43,20,50,20,edge);
 rline(a,40,23,38,29,shadow);rbox(a,39,29,5,2,shadow);rbox(a,40,27,2,2,light);
 rline(a,34,34,46,34,RGB(128,79,75));rbox(a,36,35,8,1,light);
 rbox(a,36,37,8,1,shadow);
 /* Small silver chain, no oversized gold pendant from the other portraits. */
 rline(a,33,44,40,48,silver);rline(a,40,48,47,44,silver);
}
static void rapper_boss(int scene_id,int x,int top,int h,uint16_t ink){
 if(scene_id==11){
  eminem_portrait(x,top,h,ink);
#ifdef PLAT_HOST
  rapper_portraits|=1u<<scene_id;
#endif
  return;
 }
 int w=(scene_id==14?112:90)*h/64;
 RapperArt a={x-w/2,top,w,h};
 uint16_t dark=RGB(26,23,34),black=RGB(17,16,24),gold=RGB(255,209,73),glint=RGB(255,242,165);
 uint16_t skin=RGB(159,104,73),shade=RGB(113,67,49),lit=RGB(200,142,101),shirt=RGB(54,65,95);
 int broad=scene_id==14,headw=broad?19:scene_id==2?11:15;
 if(scene_id==5){skin=RGB(164,109,73);shirt=RGB(227,226,235);}
 else if(scene_id==8){skin=RGB(133,82,61);shirt=RGB(142,58,184);}
 else if(broad){skin=RGB(135,83,56);shade=RGB(93,53,38);lit=RGB(181,124,82);shirt=RGB(35,33,49);}
 /* Silhouette and broad shoulders, with a colored rim light. */
 rellipse(a,40,51,broad?39:32,12,ink);
 rellipse(a,40,53,broad?37:30,10,shirt);
 rbox(a,33,36,15,14,shade);
 rbox(a,25,48,30,14,shirt);
 /* Long locks / braids silhouette behind face. */
 if(scene_id==2||scene_id==5){
  for(int j=0;j<7;j++){
   int xx=17+j*7;
   rline(a,xx,8,xx+(j<3?-5:5),46+j%3*3,dark);
   rline(a,xx+1,9,xx+(j<3?-4:6),46+j%3*3,scene_id==5?RGB(103,76,42):black);
   rline(a,xx+2,10,xx+(j<3?-3:7),44+j%3*3,dark);
  }
 }
 /* Ears, shaded jaw, face planes and highlights. */
 rellipse(a,40-headw,25,4,6,shade);rellipse(a,40+headw,25,4,6,shade);
 rellipse(a,40,23,headw,20,shade);rellipse(a,39,21,headw-2,18,skin);
 rbox(a,36-headw/2,10,headw,3,lit);
 rbox(a,38,23,4,9,shade);rbox(a,39,29,5,2,lit);
 if(scene_id==14){
  /* Ross: bald head, substantial full beard, wide dark shades, luxury jacket. */
  rellipse(a,40,33,headw,15,black);rellipse(a,40,29,headw-2,5,dark);
  rbox(a,30,31,20,2,RGB(65,47,43));
  rbox(a,35,35,10,2,shade);rbox(a,37,35,6,1,lit);
  for(int j=0;j<5;j++)rline(a,28+j*5,39,30+j*4,44,dark);
  rline(a,13,49,28,63,RGB(81,79,105));rline(a,67,49,52,63,RGB(81,79,105));
 }else if(scene_id==2){
  /* Snoop: long narrow face, braided hair, thin moustache and goatee. */
  rbox(a,33,32,14,2,dark);rbox(a,37,37,6,7,black);rbox(a,36,34,8,1,shade);
  rbox(a,24,5,32,7,dark);rline(a,24,9,56,9,RGB(60,44,39));
 }else if(scene_id==5){
  /* Wayne: flowing locks, face tattoo accents and metallic grill. */
  rbox(a,27,5,26,6,dark);rline(a,31,10,30,32,dark);rline(a,49,10,51,35,dark);
  rbox(a,28,29,2,2,dark);rbox(a,30,33,1,2,dark);rbox(a,49,28,2,2,dark);
  rbox(a,34,34,12,3,black);rbox(a,35,35,10,1,gold);rbox(a,37,39,6,2,dark);
 }else if(scene_id==8){
  /* Missy: graphic asymmetrical cap, hoop earrings, violet stage outfit. */
  rbox(a,22,5,37,8,dark);rbox(a,20,11,44,5,RGB(171,113,230));
  rbox(a,45,9,24,4,RGB(171,113,230));
  rellipse(a,23,34,4,6,gold);rellipse(a,23,34,2,4,dark);
  rellipse(a,57,34,4,6,gold);rellipse(a,57,34,2,4,dark);
  rbox(a,34,34,13,3,RGB(108,39,69));rbox(a,36,34,9,1,RGB(240,143,174));
  rline(a,14,49,27,61,RGB(216,154,255));rline(a,66,49,53,61,RGB(216,154,255));
 }
 /* Larger glasses with separated lenses and highlights. */
 {
  int lens=broad?16:12,left=40-lens-3,right=43;
  rbox(a,left-2,17,lens+4,10,gold);rbox(a,right-2,17,lens+4,10,gold);rbox(a,38,19,5,3,gold);
  rbox(a,left,18,lens,7,black);rbox(a,right,18,lens,7,black);
  rline(a,left+2,19,left+5,21,RGB(113,129,154));rline(a,right+2,19,right+5,21,RGB(113,129,154));
 }
 /* Heavy gold necklace, pendant, and double chain for the final boss. */
 for(int j=0;j<(broad?2:1);j++){
  int yy=43+j*5;
  rline(a,25-j*3,yy,39,yy+10,gold);rline(a,39,yy+10,55+j*3,yy,gold);
  rline(a,25-j*3,yy+1,39,yy+11,glint);rline(a,39,yy+11,55+j*3,yy+1,glint);
 }
 rbox(a,36,broad?57:52,9,7,gold);rbox(a,38,broad?59:54,5,3,glint);
#ifdef PLAT_HOST
 rapper_portraits|=1u<<scene_id;
#endif
}
static void encounter_draw(uint32_t now,int ship,int sy,uint16_t ink){
 if(!event_kind)return;
 uint32_t age=now-event_at;if(age>EVENT_MS)age=EVENT_MS;
 unsigned phase=age<APPROACH_MS?1u:age<LIFT_MS?2u:age<FINISH_MS?4u:8u;
 event_phase_mask|=phase;
 int x=event_x,base=event_kind==1?117:event_kind==2?116:119;
 int lift=age<APPROACH_MS?0:age>=LIFT_MS?1000:(int)((age-APPROACH_MS)*1000u/(LIFT_MS-APPROACH_MS));
 int y=base+(sy+8-base)*lift/1000;
 int lift_x=x;
#ifdef PLAT_HOST
 rendered_events|=1u<<(event_kind-1);
 if((event_phase_mask&15u)==15u)completed_events|=1u<<(event_kind-1);
 if(age>=LIFT_MS&&age<FINISH_MS)abducted_worlds|=1u<<(event_kind-1);
#endif
 if(event_boss){
  /* Full-size portrait is lifted and scaled down into the saucer. */
  if(age<LIFT_MS){
   int h=64-lift*50/1000,top=bound(y-h,63,130-h);
   rapper_boss(scene,x,top,h,ink);
  }else if(age<FINISH_MS){orb(ship,sy+10,8,ink);orb(ship,sy+10,4,WHITE);}
  return;
 }
 switch(event_kind){
 case 1: /* abduct a vehicle */
  if(age<LIFT_MS)flying_car(lift_x,y,WHITE);
  else if(age<FINISH_MS)orb(ship,sy+10,4,WHITE);
  break;
 case 2: /* abduct an alien from the forest */
  if(age<LIFT_MS)creature(lift_x,y-6,now,ink);
  else if(age<FINISH_MS)orb(ship,sy+10,4,WHITE);
  break;
 case 3: /* meteor shower */
  for(int i=0;i<4;i++){int mx=12+(int)((age/9u+i*51u)%205u),my=50+(int)((age/32u+i*9u)%35u);
   line(mx,my,mx-8,my+6,WHITE);line(mx-8,my+6,mx-16,my+12,ink);}
  break;
 case 4: /* levitating crystal */
  if(age<LIFT_MS){line(lift_x,y-7,lift_x-5,y,WHITE);line(lift_x-5,y,lift_x,y+7,ink);
   line(lift_x,y+7,lift_x+5,y,ink);line(lift_x+5,y,lift_x,y-7,WHITE);}
  else if(age<FINISH_MS)orb(ship,sy+10,4,WHITE);break;
 case 5: /* lightning over volcano */
  if((age/130u)%3u==0){int q=x>120?x-30:x+30;line(q,49,q-10,66,WHITE);line(q-10,66,q+5,76,ink);line(q+5,76,q-4,104,WHITE);}
  for(int i=0;i<5;i++)pixel(x-12+i*6,105-(int)((age/30u+i*5u)%25u),ink);
  break;
 case 6: /* passing spacecraft and signal pulse */
  flying_car(15+(int)(age*205u/EVENT_MS),87,WHITE);
  for(int i=0;i<3;i++){int r=3+(int)((age/65u+i*5u)%15u);
   line(x-r,91-r,x+r,91-r,ink);line(x-r,91+r,x+r,91+r,ink);}
  break;
 case 7: /* opening portal */
  {int r=age<1100u?4+(int)(age/90u):age<3900u?16:4+(int)((EVENT_MS-age)*12u/(EVENT_MS-3900u));
   if(age<FINISH_MS){orb(x,102,r,ink);orb(x,102,r>3?r-3:1,BLACK);}
   if(age>1000u)creature(bound(x+(int)((age-1000u)/70u),15,222),bound(103+(int)((age-1000u)/180u),103,120),now,WHITE);}
  break;
 case 8: /* ice comet and visitor */
  {int mx=210-(int)(age*180u/EVENT_MS),my=56+(int)(age*29u/EVENT_MS);
   line(mx,my,mx+18,my-5,ink);orb(mx,my,3,WHITE);}
  break;
 default: /* New worlds: distinct resonance colors and rising particles. */
  for(int i=0;i<6;i++){int xx=x-18+i*7,yy=110-(int)((age/40u+i*13u)%54u);orb(xx,yy,1+(scene+i)%3,ink);}
  break;
 }
 /* All worlds share a full capture sequence alongside their unique effect. */
 if(event_kind!=1&&event_kind!=2&&event_kind!=4){
  if(age<LIFT_MS){
   if(event_kind==3||event_kind==6)flying_car(x,y,WHITE);
   else if(event_kind==5){orb(x,y,5,RGB(255,160,60));pixel(x,y-2,WHITE);}
   else creature(x,y-6,now,ink);
  }else if(age<FINISH_MS)orb(ship,sy+10,4,WHITE);
 }
}
static void concert_draw(uint32_t now,int intro){
 static const uint8_t performers[]={2,5,8,11,14};
 static const char *const short_names[]={"SNOOP","WAYNE","MISSY","EMINEM","ROSS"};
 static const uint16_t colors[]={RGB(125,220,255),RGB(255,198,80),RGB(205,130,255),RGB(90,240,160),RGB(255,155,95)};
 uint32_t age=intro?now-mission_intro_at:now-concert_at;
 int beat=backing_beat%4;
 uint16_t sky=RGB(13,12,40),neon=RGB(125,220,255),floor=RGB(35,25,60);
 rect(4,46,232,91,sky);stars(now,48,34,0,neon);
 skyline(119,now,neon,bound((int)(eng_level()*25.0f),0,25));
 rect(4,116,232,21,floor);
 for(int j=0;j<5;j++){
  int x=24+j*47;
  int lx=x+((int)((now/200u+j*5)%17u)-8);
  line(lx,69,x-17,116,colors[j]);line(lx,69,x+17,116,colors[j]);
  rect(x-18,117,36,2,colors[j]);
 }
 for(int i=0;i<5;i++){
  int x=24+i*47;
  int start=intro?0:i*650;
  if(age<(uint32_t)start)continue;
  int progress=intro?1000:bound((int)(age-start),0,1000);
  int top=55+(12*progress)/1000;
  int sway=0,bob=0;
  if(progress<1000){
   saucer(x,55,now,colors[i],18,116);
  }else{
   int phase=(int)((now/120u+(intro?0:i*3))%8u);
   int wave=phase>4?8-phase:phase;
   sway=i==0?wave-2:i==1?(phase%2?3:-3):i==2?4-wave*2:i==3?wave*2-4:phase%2?1:-1;
   bob=i==1||i==3?wave:phase%2?2:0;
   if(intro){sway=(wave-2)*2;bob=wave*2;}
   else {sway*=2;bob*=2;}
   top-=bob;x+=sway;
#ifdef PLAT_HOST
   if(!intro){concert_dancers|=1u<<i;if(sway||bob)concert_moves|=1u<<i;}
#endif
  }
  /* Full-body dancers: original heads/torso, separate arms and legs. */
  int phase=(int)((now/150u+(intro?0:i*2))%8u);
  int swing=phase<4?phase:7-phase,arm=progress<1000?0:swing-1;
  int left=arm*4,right=(intro?-arm:((phase+2)%4-1))*4;
  int foot=progress<1000?0:(phase<4?4:-4);
  uint16_t shadow=RGB(22,19,39),shoe=RGB(237,230,250);
  rellipse((RapperArt){x-19,top+42,38,7},40,30,29,22,shadow);
  /* Thick articulated limbs, colored sleeves, hands, knees and sneakers. */
  for(int k=-1;k<=1;k++){
   line(x-10+k,top+21,x-15+k,top+26-left/2,shadow);
   line(x-15+k,top+26-left/2,x-18+k,top+23-left,colors[i]);
   line(x+10+k,top+21,x+15+k,top+26-right/2,shadow);
   line(x+15+k,top+26-right/2,x+18+k,top+23-right,colors[i]);
   line(x-5+k,top+30,x-8+k+foot/2,top+36,colors[i]);
   line(x-8+k+foot/2,top+36,x-9+k-foot,top+43,shadow);
   line(x+5+k,top+30,x+8+k-foot/2,top+36,colors[i]);
   line(x+8+k-foot/2,top+36,x+9+k+foot,top+43,shadow);
  }
  rect(x-20,top+21-left,4,5,RGB(200,142,101));
  rect(x+16,top+21-right,4,5,RGB(200,142,101));
  rect(x-13-foot,top+42,9,3,shoe);rect(x+5+foot,top+42,9,3,shoe);
  rect(x-13-foot,top+45,9,1,colors[i]);rect(x+5+foot,top+45,9,1,colors[i]);
  rapper_boss(performers[i],x,top,33,colors[i]);
 }
 /* All five stay on stage with a beat-reactive light strip and captions. */
 for(int j=0;j<12;j++){int h=2+(int)((now/90u+j*7)%9u);rect(5+j*19,135-h,16,h,colors[(j+beat)%5]);}
 for(int j=0;j<7;j++){int x=9+(int)((now/35u+j*37)%220u),y=48+(j*11)%18;rect(x,y,2,2,colors[(j+beat)%5]);}
 frame(3,45,234,93,neon);
 if(intro){
  text(8,25,boss_rush?"BOSS RUSH - YOUR MISSION":"ALIEN QUEST - YOUR MISSION",neon,FONT_SMALL);
  text(5,141,"ABDUCT EVERYONE FROM",WHITE,FONT_SMALL);
  text(5,156,"THEIR HOME PLANETS AND",WHITE,FONT_SMALL);
  text(5,171,"BRING THEM TO YOUR HOMEWORLD",WHITE,FONT_SMALL);
  text(5,186,"FOR THE ULTIMATE",WHITE,FONT_SMALL);
  text(5,201,"INTERGALACTIC CONCERT!",neon,FONT_SMALL);
  text(5,223,"PLAY: SKIP INTRO",WHITE,FONT_SMALL);
  return;
 }
 text(8,25,"RING WORLD CONCERT",neon,FONT_SMALL);
 text(5,143,"ALL FIVE BOSSES LIVE!",WHITE,FONT_SMALL);
 for(int i=0;i<5;i++){int x=24+i*47,w=text_width(short_names[i],FONT_SMALL);text(x-w/2,163,short_names[i],colors[i],FONT_SMALL);}
 text(5,184,age<3600u?"RETURNING TO HOME WORLD":keys()?"YOU ARE LIVE ON STAGE!":"PLAY ANY KEY - JOIN IN!",neon,FONT_SMALL);
 text(5,204,"ALL BOSSES CAPTURED",WHITE,FONT_SMALL);
 text(5,223,boss_rush?"EDIT: EXIT CONCERT":"ENV: EXIT CONCERT",WHITE,FONT_SMALL);
#ifdef PLAT_HOST
 rendered_worlds|=1u;
#endif
}
static void alien_draw(uint32_t now){
 static const uint16_t sky[QUEST_WORLDS]={RGB(12,14,48),RGB(12,42,25),RGB(30,9,48),RGB(6,32,55),RGB(52,14,10),RGB(15,22,43),RGB(34,11,36),RGB(10,28,50),RGB(38,17,35),RGB(18,12,49),RGB(14,42,38),RGB(38,24,12),RGB(12,27,54),RGB(37,12,24),RGB(17,8,36)};
 static const uint16_t glow[QUEST_WORLDS]={RGB(80,220,255),RGB(100,255,120),RGB(230,120,255),RGB(70,255,210),RGB(255,140,60),RGB(210,235,100),RGB(255,100,200),RGB(150,220,255),RGB(255,180,120),RGB(255,105,215),RGB(150,255,180),RGB(255,217,105),RGB(80,240,220),RGB(255,110,100),RGB(215,160,255)};
 uint16_t ink=glow[scene],dark=RGB(12,18,30),far=RGB(40,42,66);
 int pulse=bound((int)(eng_level()*30.0f),0,30);
 rect(4,46,232,91,sky[scene]);stars(now,50,38,scene,ink);rect(4,130,232,7,dark);
 switch(scene){
 case 0:
  orb(191,68,15,ink);orb(195,64,11,sky[scene]);line(167,76,215,60,ink);line(169,79,213,63,WHITE);
  skyline(130,now,ink,pulse);break;
 case 1:
  for(int i=0;i<7;i++){int x=20+i*33,h=25+(int)(world_hash(i+19u)%20u),y=130-h;
   rect(x-3,y+4,7,h-4,far);orb(x,y,12,ink);rect(x-12,y,25,5,dark);
   for(int k=-8;k<=8;k+=4)pixel(x+k,y-4,WHITE);
   pixel(x+7,62+(int)((now/100u+i*17u)%64u),ink);}
  break;
 case 2:
  for(int i=0;i<5;i++){int x=40+i*37,y=91+(int)((i%2)*10);
   orb(x,y,13,far);orb(x,y,8,sky[scene]);line(x-17,y+7,x+17,y-7,ink);}
  rect(26,105,188,3,ink);rect(99,92,42,26,dark);frame(99,92,42,26,ink);
  for(int i=0;i<5;i++)rect(103+i*7,100,4,4,((now/170u+i)%3u)?far:WHITE);
  break;
 case 3:
  rect(4,110,232,20,RGB(15,70,105));
  for(int i=0;i<6;i++){int x=20+i*39,h=20+(int)(world_hash(i+43u)%23u);
   line(x-12,111,x,111-h,ink);line(x,111-h,x+12,111,ink);line(x,111-h,x,111,WHITE);
   line(x-12,111,x+12,111,ink);line(x-9,114,x,124,far);line(x,124,x+9,114,far);}
  for(int i=0;i<4;i++)rect(9+(int)((now/45u+i*53u)%196u),114+i*4,25,1,ink);
  break;
 case 4:
  for(int i=0;i<3;i++){int x=42+i*77,y=85+(i%2)*8;
   for(int k=0;k<37;k++)rect(x-k,y+k,2*k+1,1,far);
   line(x,y+1,x-13,122,ink);line(x+3,y+4,x+16,121,RGB(255,220,100));
   pixel(x+(int)(now/95u%9u)-4,y-5,ink);}
  for(int i=0;i<8;i++)rect(6+i*28,125-(int)((now/160u+i)%3u),25,3,ink);
  break;
 case 5:
  for(int i=0;i<3;i++){int x=38+i*81,y=102-i%2*12;
   rect(x-3,y,7,130-y,far);line(x-20,y-12,x,y+4,ink);line(x,y+4,x+20,y-12,ink);
   line(x-20,y-12,x+20,y-12,far);line(x,y+4,x,y-19,WHITE);
   line(x,y-19,x+(int)((now/100u+i*9u)%21u)-10,52,ink);}
  rect(8,123,224,7,far);break;
 case 6:
  for(int i=0;i<3;i++){int x=44+i*76,h=34+(i%2)*8;
   for(int j=0;j<5;j++){int w=12+j*11;rect(x-w/2,130-h+j*h/5,w,h/5+1,far);line(x-w/2,130-h+j*h/5,x+w/2,130-h+j*h/5,ink);}
   rect(x-5,117,11,13,dark);frame(x-5,117,11,13,ink);}
  orb(120,78,10,ink);orb(120,78,7,sky[scene]);pixel(120+(int)(now/130u%11u)-5,78,WHITE);break;
 case 7:
  for(int i=0;i<9;i++){int x=15+i*26,h=15+(int)(world_hash(i+67u)%34u);
   line(x-10,130,x,130-h,ink);line(x,130-h,x+11,130,WHITE);line(x,130-h,x,130,far);}
  for(int x=8;x<229;x+=5){int y=63+((sine((uint32_t)x*0x03000000u+now*140000u)*7)>>15);rect(x,y,5,2,ink);}
  for(int i=0;i<12;i++){unsigned h=world_hash(i+7u);pixel(8+(int)(h%220u),53+(int)(((h>>12)+now/110u)%74u),WHITE);}break;
 case 8: /* echo canyon: layered rock and traveling resonance */
  for(int i=0;i<7;i++){int x=18+i*34,h=24+(int)(world_hash(i+81u)%42u);
   for(int j=0;j<h;j+=3){int w=7+j/2;rect(x-w/2,130-h+j,w,3,j%9?far:ink);}
  }for(int i=0;i<4;i++){int r=5+(int)((now/90u+i*10u)%32u);line(120-r,96-r/3,120+r,96-r/3,ink);}break;
 case 9: /* neon metropolis */
  skyline(130,now,ink,pulse);for(int i=0;i<5;i++){int x=12+(int)((now/24u+i*46u)%215u);flying_car(x,80+i%3*12,ink);}break;
 case 10: /* gravity garden: floating islands and roots */
  for(int i=0;i<5;i++){int x=24+i*48,y=87+(int)((now/190u+i*13u)%18u);
   rect(x-16,y,33,6,ink);line(x-16,y+6,x,y+20,far);line(x,y+20,x+16,y+6,far);
   line(x,y,x,y-17,ink);orb(x,y-18,7,ink);orb(x+5,y-23,4,WHITE);}break;
 case 11: /* chrono station: rotating clocklike orbital gates */
  for(int i=0;i<3;i++){int x=40+i*80;orb(x,95,24,ink);orb(x,95,21,sky[scene]);
   for(int j=0;j<8;j++){uint32_t p=(uint32_t)j*0x20000000u;int dx=(sine(p+0x40000000u)*19)>>15,dy=(sine(p)*19)>>15;pixel(x+dx,95+dy,WHITE);}
   uint32_t p=now*900000u+i*0x30000000u;line(x,95,x+((sine(p+0x40000000u)*17)>>15),95+((sine(p)*17)>>15),ink);}break;
 case 12: /* quantum reef: luminous coral and wave particles */
  for(int i=0;i<8;i++){int x=15+i*30,h=15+(int)(world_hash(i+119u)%35u);
   line(x,130,x,130-h,ink);for(int j=0;j<3;j++){int y=125-j*h/4;line(x,y,x-8,y-7,ink);line(x,y,x+9,y-9,WHITE);}}
  for(int i=0;i<8;i++){int x=8+(int)((now/65u+i*29u)%222u);orb(x,70+i%4*9,2,ink);}break;
 case 13: /* obsidian temple: dark stepped towers and red energy gates */
  for(int i=0;i<3;i++){int x=44+i*76;for(int j=0;j<6;j++){int w=10+j*10;rect(x-w/2,72+j*9,w,9,dark);line(x-w/2,72+j*9,x+w/2,72+j*9,ink);}frame(x-9,108,19,22,ink);}
  for(int i=0;i<8;i++)pixel(12+i*30,127-(int)((now/100u+i)%9u),WHITE);break;
 case 14: /* void throne: monumental palace, orbital crown */
  orb(120,79,28,ink);orb(120,79,24,sky[scene]);orb(120,79,13,far);
  for(int i=0;i<5;i++){int x=24+i*48,h=28+(i==2?34:0);rect(x-12,130-h,25,h,dark);frame(x-12,130-h,25,h,ink);line(x-12,130-h,x,120-h,ink);line(x,120-h,x+12,130-h,ink);}
  for(int i=0;i<9;i++){int x=12+i*27;int y=60+((sine(now*700000u+i*0x18000000u)*9)>>15);pixel(x,y,WHITE);}break;
 }
 int ship=ship_x(now);
 int bob=(int)((now/160u)%8u),sy=59+(bob>4?8-bob:bob);
 /* Ambient traffic and ground life animate even when no keys are held. */
 if(scene==0||scene==2||scene==5){
  int car=14+(int)((now/24u)%210u);flying_car(car,99-(int)((now/400u)%3u),ink);
  flying_car(224-(int)((now/33u)%210u),110,WHITE);
 }
 if(scene==1||scene==6||scene==7){int cx=14+(int)((now/70u)%210u);creature(cx,119,now,ink);}
 int abduct=event_kind!=0;
 uint32_t age=now-event_at;
 if(abduct){
  if(age<APPROACH_MS)ship=(event_origin*(int)(APPROACH_MS-age)+event_x*(int)age)/(int)APPROACH_MS;
  else if(age<FINISH_MS)ship=event_x;
  else {int u=bound((int)(age-FINISH_MS),0,(int)(EVENT_MS-FINISH_MS));ship=event_x+(ship-event_x)*u/(int)(EVENT_MS-FINISH_MS);}
 }
 int boosted=learn_on&&backing_style&&backing_hits&&guide_feedback>0&&now-backing_flash<350u;
 saucer(ship,sy,now,ink,abduct?(age>=APPROACH_MS&&age<LIFT_MS?(event_boss?58:boosted?46:30):0):((latched||pulse>3)?pulse+1:0),119);
 if(lesson&&boss_stage&&!abduct&&!success_active(now)){
  /* Portrait fills most of the scene height, with a separate health bar. */
  rapper_boss(scene,120,63,64,ink);
  int health=(lesson_length()-lesson_step)*136/lesson_length();
  rect(52,129,136,4,RGB(40,48,64));rect(52,129,health,4,RGB(255,170,100));
 }
 if(abduct&&age>=APPROACH_MS&&age<LIFT_MS)for(int i=0;i<7;i++){int yy=sy+14+(int)((age/25u+i*11u)%36u);pixel(ship+(i-3)*3,yy,WHITE);}
 encounter_draw(now,ship,sy,ink);
 for(int i=0;i<macros[3]/8;i++){unsigned q=world_hash((unsigned)i+scene*91u);
  int x=7+(int)((q+(now/35u)*2u)%222u),y=50+(int)(((q>>8)+now/13u)%38u);line(x,y,x-2,y+4,RGB(86,120,155));}
 /* Every world switch (manual, auto and quest) uses a visible signal
  * disruption followed by a progressively resolving incoming landscape.
  * Only the scene window is affected; no extra framebuffer or strobe. */
 uint32_t since=now-cut_at;
 if(cut_count&&since<1000u){
  int strength=since<250u?35:since<550u?23:since<800u?12:5;
  for(int i=0;i<9;i++){
   unsigned h=world_hash(film_seed+since/70u*37u+(unsigned)i*83u);
   int y=46+(int)(h%80u),d=(int)((h>>8)%(unsigned)(2*strength+1))-strength;
   for(int j=0;j<8&&y+j<137;j++)lw_neon_shift_row(y+j,4,232,d);
  }
  for(int i=0;i<7;i++){
   unsigned h=world_hash(film_seed+since/90u*17u+i*97u);
   int x=4+(int)(h%180u),y=47+(int)((h>>8)%88u),w=bound(8+(int)((h>>16)%52u),1,236-x);
   rect(x,y,w,1+(since<550u),i%2?RGB(125,49,105):RGB(45,105,125));
  }
  if(since<550u){rect(4,84,232,18,RGB(14,19,33));text(14,85,"SIGNAL SHIFT",ink,FONT_SMALL);}
#ifdef PLAT_HOST
  glitch_worlds|=1u<<scene;
#endif
 }
 if(!boss_stage&&!event_kind&&since<4000u&&(!cut_count||since>=1000u)){char tag[24];unsigned n=(cut_count?since-1000u:since)/80u,k=0;while(k<n&&k<sizeof(tag)-1&&worlds[scene][k]){tag[k]=worlds[scene][k];k++;}tag[k]=0;
  rect(6,48,140,13,BLACK);text(9,48,tag,ink,FONT_SMALL);}
 if(!boss_stage&&!event_kind&&logs_on&&since>=4000u&&since<7500u){
  static const char *const log[QUEST_WORLDS]={"CITY SIGNAL LOCKED","LIFEFORM DETECTED","ORBITAL LINK ONLINE","CRYSTAL RESONANCE","THERMAL ANOMALY","SIGNAL ACQUIRED","PORTAL ACTIVITY","ICE FIELD AHEAD","ECHO RETURNED","CITY GRID ONLINE","GRAVITY REVERSAL","TIME SIGNAL LOCK","REEF RESONANCE","TEMPLE AWAKENS","FINAL SIGNAL"};
  char msg[24];unsigned n=(since-4000u)/65u,k=0;while(k<n&&k<sizeof(msg)-1&&log[scene][k]){msg[k]=log[scene][k];k++;}msg[k]=0;
  rect(6,48,165,13,BLACK);text(9,48,msg,ink,FONT_SMALL);
 }

 /* The scene's scanning line now measures actual key hold time. */
 if(learn_on&&hold_ms){int x=5+(int)(229u*hold_progress(now)/100u);rect(x,46,2,91,ink);rect(5,133,x-4,3,ink);}
 /* Name stays visible throughout the encounter, even while scanning or glitching. */
 if(boss_stage){
  const char *name=boss_names[scene];int w=text_width(name,FONT_SMALL);
  rect(4,46,232,16,BLACK);text((240-w)/2,46,name,RGB(255,210,110),FONT_SMALL);
#ifdef PLAT_HOST
  rapper_labels|=1u<<scene;
#endif
 }
 rect(0,45,3,93,BLACK);rect(237,45,3,93,BLACK);
 frame(3,45,234,93,ink);
#ifdef PLAT_HOST
 rendered_worlds|=1u<<scene;
#endif
}
/* Boot renderer is independent of audio-engine allocation. */
void lw_neon_boot_draw(uint32_t elapsed,uint32_t duration){
 uint16_t ink=RGB(95,210,255),night=RGB(12,14,48);
 clear(night);stars(elapsed,5,90,0,ink);orb(190,42,18,ink);orb(195,37,14,night);
 skyline(170,elapsed,ink,0);rect(0,170,240,70,RGB(10,42,65));
 int front=(int)(elapsed*290u/duration)-25;
 for(int x=0;x<240;x+=3){int y=183+((sine((uint32_t)x*0x05000000u-elapsed*2100000u)*8)>>15);
  rect(x,y,3,4,RGB(60,140,210));
  if(x<=front&&x>front-65){rect(x,y-3,3,3,ink);rect(x,y+4,3,2,RGB(220,125,235));}}
 saucer(front,72,elapsed,ink,0,0);
 text(32,10,"LIQUID WAVE",WHITE,FONT_BIG);text(78,211,"NEON TIDES",ink,FONT_SMALL);
}
static void backing_guide(uint32_t now,uint16_t neon,uint16_t pink,int y){
 char chord[24],score[12];int n=0;
 const char *p=pitch_names[backing_root];while(*p)chord[n++]=*p++;
 if(backing_minor)chord[n++]='m';
 chord[n++]=':';chord[n++]=' ';
 unsigned mask=backing_mask();
 for(int pc=0;pc<12;pc++)if(mask&PC(pc)){p=pitch_names[pc];while(*p)chord[n++]=*p++;chord[n++]=' ';}
 chord[n]=0;
 text(5,y,chord,neon,FONT_SMALL);
 rect(183,y+4,50,4,RGB(40,48,64));rect(183,y+4,50*hold_progress(now)/100,4,neon);
 char cue[24];
 if(hold_ms){strcpy(cue,"HOLD: ");strcat(cue,pitch_names[guide_pitch()]);text(5,y+16,cue,neon,FONT_SMALL);}
 else if(guide_feedback==-2&&now-backing_flash<1400u)text(5,y+16,"HOLD LONGER - RETRY",RGB(255,110,110),FONT_SMALL);
 else if(guide_feedback<0&&now-backing_flash<1400u){strcpy(cue,"WRONG: ");strcat(cue,pitch_names[guide_played]);strcat(cue," TRY ");strcat(cue,pitch_names[guide_expected]);text(5,y+16,cue,RGB(255,110,110),FONT_SMALL);}
 else if(guide_done)text(5,y+16,"SEQUENCE COMPLETE",neon,FONT_SMALL);
 else if(guide_step>=3)text(5,y+16,event_kind?"ABDUCTION IN PROGRESS":"CHORD COMPLETE!",neon,FONT_SMALL);
 else {strcpy(cue,guide_feedback>0&&now-backing_flash<600u?"GOOD! NEXT: ":"PLAY: ");strcat(cue,pitch_names[guide_pitch()]);text(5,y+16,cue,neon,FONT_SMALL);}
 format_int(score,(int)backing_hits);text(235-text_width(score,FONT_SMALL),y+16,score,pink,FONT_SMALL);
}
 /* Instruction panel replaces only the synth controls during a lesson. */
/* Note diagram follows the physical C4-B4 guide octave, not a stylized
 * sequence of equal-width semitones. Keep every label within its own row. */
static void lesson_keyboard(int target,unsigned held,uint16_t neon){
 static const uint8_t white[7]={0,2,4,5,7,9,11};
 static const uint8_t black[5]={1,3,6,8,10},after[5]={0,1,3,4,5};
 for(int i=0;i<7;i++){
  int pc=white[i],x=6+i*21;
  uint16_t fill=pc==target?neon:(held&PC(pc))?RGB(130,190,160):RGB(222,231,245);
  rect(x,178,20,30,fill);
  int w=text_width(pitch_names[pc],FONT_SMALL);
  text(x+(20-w)/2,208-text_height(FONT_SMALL),pitch_names[pc],BLACK,FONT_SMALL);
 }
 for(int i=0;i<5;i++){
  int pc=black[i],x=21+after[i]*21;
  rect(x,178,12,17,pc==target?neon:(held&PC(pc))?RGB(130,190,160):RGB(25,30,48));
  frame(x,178,12,17,BLACK);
 }
}
static void lesson_draw(uint32_t now,uint16_t neon,uint16_t pink){
 char num[12],msg[30];
 uint16_t ink=neon;
 int h=text_height(FONT_SMALL),footer=240-h;
 /* A dedicated title row, progress strip, keyboard and feedback row. */
 const char *title=boss_stage?boss_names[scene]:lesson_names[scene];
 text(5,156,title,boss_stage?RGB(255,180,100):neon,FONT_SMALL);
 format_int(num,(int)lesson_score);
 int score_x=235-text_width(num,FONT_SMALL);
 if(score_x>text_width(title,FONT_SMALL)+12)text(score_x,156,num,pink,FONT_SMALL);
 int len=lesson_length(),cell=228/len;
 for(int i=0;i<len;i++)rect(6+i*cell,173,cell-3,3,i<lesson_step?neon:RGB(40,48,64));
 if(lesson_wait==2){text(5,180,boss_rush?"ALL 5 BOSSES CAPTURED":"ALL WORLDS MASTERED",WHITE,FONT_SMALL);text(5,199,boss_rush?"EDIT: EXIT RUSH":"ENV: FREE PLAY",neon,FONT_SMALL);}
 else if(lesson_wait){text(5,176,boss_stage?"BOSS BEAM LOCKED!":"SEQUENCE COMPLETE!",WHITE,FONT_SMALL);text(5,196,boss_stage?"GUARDIAN CAPTURE":"KEYS OFF - ENCOUNTER",neon,FONT_SMALL);}
 else {
  int next=lesson_next_pitch();
  lesson_keyboard(hold_ms||!(lesson_pitch_mask(keys())&PC(next))?next:-1,lesson_chord_mask,neon);
  text(160,178,lesson_is_chord()?"ADD:":"NEXT:",WHITE,FONT_SMALL);
  text(160,194,pitch_names[next],neon,FONT_SMALL);
  if(hold_ms){strcpy(msg,"HOLD UNTIL SCAN ENDS");}
  else if(lesson_feedback<0&&now-lesson_feedback_at<1400u){
   ink=RGB(255,110,110);
   if(lesson_feedback==-3)strcpy(msg,"HOLD LONGER - RETRY");
   else if(lesson_feedback==-2)strcpy(msg,"OFF BEAT - RETRY");
   else if(lesson_feedback==-4)strcpy(msg,"TOO SLOW - RETRY");
   else {strcpy(msg,"WRONG ");strcat(msg,pitch_names[lesson_played]);strcat(msg," TRY ");strcat(msg,pitch_names[lesson_expected]);}
  }else if(scene==4){
   strcpy(msg,lesson_step?"PLAY ON THE BEAT":"START WITH C");
  }else if(lesson_feedback>0&&now-lesson_feedback_at<700u)strcpy(msg,"CORRECT! NEXT KEY");
  else strcpy(msg,lesson_is_chord()?"TAP OR HOLD CHORD NOTES":boss_stage?"BOSS: TAKE YOUR TIME":"FOLLOW LIT KEY");
  text(5,208,msg,ink,FONT_SMALL);
 }
 rect(0,footer,240,h,BLACK);
 text(5,footer,boss_rush?"EDIT: EXIT BOSS RUSH":"SAVE: LEARN OFF",WHITE,FONT_SMALL);
}
void lw_offworld_draw(void){
 uint16_t neon=RGB(70,220,255),pink=RGB(255,90,180);
 clear(BLACK);text(8,4,"NEON TIDES",neon,FONT_SMALL);
 if(mode!=2){
  if(init_error==1){text(8,65,"WAITING FOR NETWORK",pink,FONT_SMALL);text(8,92,"AUTO RETRY",WHITE,FONT_SMALL);}
  else if(init_error==2){char bytes[12];format_int(bytes,(int)lw_offworld_failed_bytes());text(8,65,"AUDIO RAM ALLOCATION FAILED",pink,FONT_SMALL);text(8,92,"FAILED BLOCK BYTES",WHITE,FONT_SMALL);text(8,112,bytes,neon,FONT_SMALL);}
  else text(8,65,"INITIALIZING",pink,FONT_SMALL);
  text(8,212,"PLAY RETRY / HOME EXIT",WHITE,FONT_SMALL);return;
 }
 /* Shared instrument names are also used by boss reward banners. */
 static const char *const labels[4]={"K1 SWELL","K2 DRIFT","K3 SPACE","K4 RAIN"};
 static const char *const world_labels[4]={"K1 AMBI","K2 EVENT","K3 LOGS","K4 WORLD"};
 uint32_t now=millis();
 if(mission_intro){concert_draw(now,1);return;}
 if(concert){concert_draw(now,0);return;}
 text(8,25,world_page?"WORLD SETTINGS":boss_rush?"BOSS RUSH":lesson?"ALIEN MUSIC QUEST":backing_style?backing_names[backing_style]:names[preset],pink,FONT_SMALL);
 if(lesson){char level[12];format_int(level,boss_rush?(scene+1)/3:scene+1);text(207,25,level,neon,FONT_SMALL);}
 alien_draw(now);
 if(success_active(now)){
  char named[36];const char *msg="ABDUCTION SUCCESSFUL";
  if(success_boss){strcpy(named,boss_names[scene]);strcat(named," ABDUCTED!");msg=text_width(named,FONT_SMALL)<=226?named:"BOSS ABDUCTED!";}
  int w=text_width(msg,FONT_SMALL);
  if(success_boss){
   rect(4,80,232,52,RGB(10,45,30));frame(4,80,232,52,RGB(110,255,165));
   text((240-w)/2,82,msg,RGB(140,255,180),FONT_SMALL);
   const char *label="INSTRUMENT REWARD";text((240-text_width(label,FONT_SMALL))/2,98,label,WHITE,FONT_SMALL);
   const char *reward=names[reward_preset()];text((240-text_width(reward,FONT_SMALL))/2,114,reward,RGB(255,210,110),FONT_SMALL);
  }else{
   rect(4,98,232,22,RGB(10,45,30));frame(4,98,232,22,RGB(110,255,165));
   text((240-w)/2,101,msg,RGB(140,255,180),FONT_SMALL);
  }
 }
 text(8,140,worlds[scene],neon,FONT_SMALL);
 const char *status=auto_cut?"AUTO":"HOLD";
 if(event_kind){uint32_t age=now-event_at;int abduct=event_kind!=0;
  status=age<APPROACH_MS?(abduct?"LOCK":"CONTACT"):age<LIFT_MS?(abduct?"BEAM":"EVENT"):age<FINISH_MS?"CAPTURE":"DONE";}
 text(240-text_width(status,FONT_SMALL)-5,140,status,event_kind?pink:WHITE,FONT_SMALL);
 if(lesson){lesson_draw(now,neon,pink);return;}
 if(backing_style&&!world_page){
  text(5,156,learn_on?"GUIDED PLAY: ON":"FREE PLAY: LEARN OFF",neon,FONT_SMALL);
  if(learn_on)backing_guide(now,neon,pink,174);
  else {text(5,174,"PLAY ANY NOTE",WHITE,FONT_SMALL);text(5,190,"MUSIC + ENCOUNTERS ON",neon,FONT_SMALL);}
  text(5,207,learn_on?"SAVE: LEARN OFF":"SAVE: LEARN ON",WHITE,FONT_SMALL);
  text(5,223,"ENV QUEST / EDIT BOSS RUSH",WHITE,FONT_SMALL);return;
 }
 for(int i=0;i<4;i++){
  int x=5+i*59;char val[12];int v=macros[i];
  if(world_page){
   if(i==0){v=world_level*127/100;format_int(val,world_level);}
   else if(i==1||i==2){int on=i==1?idle_events:logs_on;v=on?127:0;strcpy(val,on?"ON":"OFF");}
   else {v=scene*127/(QUEST_WORLDS-1);format_int(val,scene+1);}
  }else format_int(val,v);
  text(x,156,world_page?world_labels[i]:labels[i],WHITE,FONT_SMALL);
  rect(x,170,52,5,RGB(40,48,64));rect(x,170,52*v/127,5,neon);
  text(x,177,val,neon,FONT_SMALL);
 }
 text(5,194,drone?"PLAY HOLD:ON":"PLAY HOLD:OFF",drone?neon:WHITE,FONT_SMALL);
 text(125,194,epic?"ARP CHORD:ON":"ARP CHORD:OFF",epic?neon:WHITE,FONT_SMALL);
 text(5,207,memory?"REC FREEZE:ON":"REC FREEZE:OFF",memory?neon:WHITE,FONT_SMALL);
 text(125,207,"PRESET: SOUND",WHITE,FONT_SMALL);
 if(world_page){text(5,221,"SEL NEXT / GLO AUTO / EDIT EVENT",WHITE,FONT_SMALL);}

 else text(5,221,"ENV QUEST / EDIT BOSS RUSH",WHITE,FONT_SMALL);
}
#ifdef PLAT_HOST
int lw_offworld_expect(const char *name,int *v){
 if(!strcmp(name,"offworld_active"))*v=mode==2;
 else if(!strcmp(name,"offworld_notes"))*v=mode==2?(int)eng_notes():0;
 else if(!strcmp(name,"offworld_error"))*v=init_error;
 else if(!strcmp(name,"offworld_scene"))*v=scene;
 else if(!strcmp(name,"offworld_preset"))*v=preset;
 else if(!strcmp(name,"offworld_drone"))*v=drone;
 else if(!strcmp(name,"offworld_event"))*v=event_kind;
 else if(!strcmp(name,"offworld_events"))*v=(int)event_count;
 else if(!strcmp(name,"offworld_worldpage"))*v=world_page;
 else if(!strcmp(name,"offworld_cuts"))*v=(int)cut_count;
 else if(!strcmp(name,"offworld_auto"))*v=auto_cut;
 else if(!strcmp(name,"offworld_idle_events"))*v=idle_events;
 else if(!strcmp(name,"offworld_rendered_worlds"))*v=(int)rendered_worlds;
 else if(!strcmp(name,"offworld_rendered_events"))*v=(int)rendered_events;
 else if(!strcmp(name,"offworld_completed_events"))*v=(int)completed_events;
 else if(!strcmp(name,"offworld_event_phase"))*v=(int)event_phase_mask;
 else if(!strcmp(name,"offworld_lesson"))*v=lesson;
 else if(!strcmp(name,"offworld_lesson_step"))*v=lesson_step;
 else if(!strcmp(name,"offworld_boss"))*v=boss_stage;
 else if(!strcmp(name,"offworld_boss_rush"))*v=boss_rush;
 else if(!strcmp(name,"offworld_concert"))*v=concert;
 else if(!strcmp(name,"offworld_mission_intro"))*v=mission_intro;
 else if(!strcmp(name,"offworld_concert_dancers"))*v=(int)concert_dancers;
 else if(!strcmp(name,"offworld_concert_moves"))*v=(int)concert_moves;
 else if(!strcmp(name,"offworld_concert_key_notes"))*v=(int)concert_key_notes;
 else if(!strcmp(name,"offworld_attack_macro"))*v=macros[0];
 else if(!strcmp(name,"offworld_rapper_portraits"))*v=(int)rapper_portraits;
 else if(!strcmp(name,"offworld_rapper_labels"))*v=(int)rapper_labels;
 else if(!strcmp(name,"offworld_boss_event"))*v=event_boss;
 else if(!strcmp(name,"offworld_boss_done"))*v=(int)boss_done;
 else if(!strcmp(name,"offworld_boss_count"))*v=(int)boss_count;
 else if(!strcmp(name,"offworld_boss_success"))*v=success_active(millis())&&success_boss;
 else if(!strcmp(name,"offworld_lesson_done"))*v=(int)lesson_done;
 else if(!strcmp(name,"offworld_lesson_score"))*v=(int)lesson_score;
 else if(!strcmp(name,"offworld_lesson_wait"))*v=lesson_wait;
 else if(!strcmp(name,"offworld_backing"))*v=backing_style;
 else if(!strcmp(name,"offworld_backing_notes"))*v=(int)backing_notes;
 else if(!strcmp(name,"offworld_backing_hits"))*v=(int)backing_hits;
 else if(!strcmp(name,"offworld_abductions"))*v=(int)abducted_worlds;
 else if(!strcmp(name,"offworld_guide_step"))*v=guide_step;
 else if(!strcmp(name,"offworld_guide_errors"))*v=(int)guide_errors;
 else if(!strcmp(name,"offworld_guide_feedback"))*v=guide_feedback;
 else if(!strcmp(name,"offworld_lesson_errors"))*v=(int)lesson_errors;
 else if(!strcmp(name,"offworld_lesson_chord_pos"))*v=lesson_chord_pos;
 else if(!strcmp(name,"offworld_learn_on"))*v=learn_on;
 else if(!strcmp(name,"offworld_guide_done"))*v=guide_done;
 else if(!strcmp(name,"offworld_success"))*v=success_active(millis());
 else if(!strcmp(name,"offworld_success_count"))*v=(int)success_count;
 else if(!strcmp(name,"offworld_glitch_worlds"))*v=(int)glitch_worlds;
 else if(!strcmp(name,"offworld_hold_progress"))*v=(int)hold_progress(millis());
 else if(!strcmp(name,"offworld_hold_ms"))*v=(int)hold_ms;
 else return 0;return 1;
}
#endif
