/* Host tests for board/intent_trigger.h. SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <stdlib.h>
#include "intent_trigger.h"

#define CPM 480000u /* nominal 480 MHz core */
static int failures;
#define CHECK(c) do { if(!(c)) { printf("FAIL %s:%d %s\n",__FILE__,__LINE__,#c);failures++; } } while(0)

static struct intent_state s;
static uint32_t tick,cycle;

static void boot(void) {
    intent_defaults(&s);tick=1000;cycle=12345;
    intent_calibrate(&s,tick,cycle);
    for(unsigned i=0;i<INTENT_CAL_TICKS;i++) { tick++;cycle+=CPM;intent_calibrate(&s,tick,cycle); }
}
/* Advance time by us microseconds and run one scan with key 0 at travel. */
static void scan(uint32_t us,uint16_t travel) {
    cycle+=us*(CPM/1000u);
    struct intent_scan sc=intent_scan_begin(&s,cycle);
    if(!sc.judge)return;
    for(unsigned k=0;k<INTENT_KEYS;k++)intent_scan_key(&s,&sc,k,k==0?travel:0,true);
    intent_scan_end(&s,&sc,cycle);
}
/* Move key 0 at a constant speed (um/ms) from `from` to `to`, 125 us scans. */
static uint16_t move(uint16_t from,uint16_t to,unsigned um_per_ms) {
    double t=from;const double step=um_per_ms*0.125;
    while(t+step<=to) { t+=step;scan(125,(uint16_t)t); }
    return (uint16_t)t;
}
static void rest(unsigned ms,uint16_t travel) { for(unsigned i=0;i<ms*8u;i++)scan(125,travel); }
static int slot_of(unsigned key) { for(unsigned i=0;i<INTENT_SLOTS;i++)if(s.slot[i].key==key)return (int)i; return -1; }

static void test_calibration(void) {
    intent_defaults(&s);
    CHECK(!intent_active(&s));
    CHECK(intent_allows(&s,0,100));                 /* uncalibrated: fail open */
    boot();
    CHECK(s.cycles_per_ms==CPM);
    CHECK(intent_active(&s));
    intent_defaults(&s);tick=0;cycle=7;intent_calibrate(&s,tick,cycle);
    for(unsigned i=0;i<200;i++)intent_calibrate(&s,++tick,cycle);
    CHECK(!intent_active(&s));
}

/* A real tap accelerates from rest: ~17.5 m/s^2 reaches 0.1 mm in ~3.4 ms. */
static uint16_t accelerate(double a_mm_s2,uint16_t until_um) {
    double t_ms=0;uint16_t travel=0;
    do { t_ms+=0.125;travel=(uint16_t)(0.5*a_mm_s2*1e-6*t_ms*t_ms*1000.0);scan(125,travel); } while(travel<until_um);
    return travel;
}
/* Key 0 crosses its actuation point at `t`: it must wait in a slot. */
static int held_at(uint16_t t) { CHECK(!intent_allows(&s,0,t));CHECK(intent_defer(&s,0,0x04,1,t));CHECK(intent_defer(&s,0,0x04,1,t));return slot_of(0); }
/* One pass of the held slot after a scan at travel t. */
static unsigned step(int k,uint16_t t,uint16_t *v) { return intent_slot_step(&s,&s.slot[k],t,v); }

static void test_tap_fires_just_past_actuation(void) {
    const unsigned act[3]={100,150,600};
    for(unsigned a=0;a<3;a++) {
        boot();rest(10,0);
        uint16_t t=accelerate(17500.0,act[a]);int k=held_at(t);CHECK(k>=0);
        uint16_t v=0;unsigned go=0;double tm=0;
        while(!go) { tm+=0.125;uint16_t n=(uint16_t)(t+ (unsigned)(tm*(60+tm*17.5)));scan(125,n);go=step(k,n,&v);
            if(go)CHECK(n<t+140u); }                    /* fires within ~0.1 mm of the actuation point */
        CHECK(go==1);CHECK(v>=40 && v<=400);CHECK(!(s.slot[k].flags&INTENT_SLOT_RESTARTED));
        intent_clear(&s);
    }
}

static void test_slow_press_waits_for_deep(void) {
    const unsigned speeds[3]={2,5,10};               /* mm/s: super slow .. slow */
    for(unsigned i=0;i<3;i++) {
        boot();rest(10,0);
        uint16_t t=move(0,100,speeds[i]);int k=held_at(t);
        double x=t;unsigned go=0;
        while(x<990 && !go) { x+=speeds[i]*0.125;scan(125,(uint16_t)x);go=step(k,(uint16_t)x,0); }
        CHECK(go==0);                                 /* never "fast" */
        CHECK(step(k,s.deep_um,0)==2);
        CHECK(intent_release(&s,0,0x04));
    }
}

/* Slow touches with sensor jitter: no false "fast", no early release. */
static void test_noisy_slow_touch(void) {
    const int amplitude[3]={6,15,23};                /* +-um around the true travel */
    for(unsigned a=0;a<3;a++) {
        boot();rest(10,0);srand(7+a);
        double t=0;unsigned fast=0;int k=-1;
        for(int i=0;i<8*400;i++) {                   /* 400 ms at 2 mm/s */
            t+=0.25;
            int noisy=(int)t+(rand()%(2*amplitude[a]+1))-amplitude[a];if(noisy<0)noisy=0;
            scan(125,(uint16_t)noisy);
            if(k<0 && noisy>=100) { CHECK(!intent_allows(&s,0,(uint16_t)noisy));CHECK(intent_defer(&s,0,0x04,1,(uint16_t)noisy));k=slot_of(0); }
            if(k>=0 && noisy<(int)s.deep_um && step(k,(uint16_t)noisy,0)==1)fast++;
        }
        CHECK(fast==0);CHECK(k>=0);intent_clear(&s);
    }
    /* Resting finger at 0.12 mm with jitter: never fast. */
    boot();rest(10,0);uint16_t t=move(0,120,5);int k=held_at(t);srand(3);unsigned fast=0;
    for(int i=0;i<8*500;i++) { uint16_t n=(uint16_t)(120+(rand()%31)-15);scan(125,n);if(step(k,n,0)==1)fast++; }
    CHECK(fast==0);intent_clear(&s);
}

/* The AE64 reading near the top can sit still and then step: a slow touch
 * whose reading jumps 0 -> 0.2 mm in one pass must not count as a fast press. */
static void test_reading_step_is_not_a_press(void) {
    for(unsigned jump=80;jump<=400;jump+=80) {
        boot();rest(10,0);rest(30,20);              /* touching, reading barely moves */
        uint16_t t=(uint16_t)(20+jump);scan(125,t);int k=held_at(t);
        unsigned go=step(k,t,0);
        double x=t;for(int i=0;i<8*200 && !go;i++) { x+=0.6;scan(125,(uint16_t)x);go=step(k,(uint16_t)x,0); }   /* then 5 mm/s */
        CHECK(go==0||go==2);intent_clear(&s);
        /* a real fast press that steps and keeps going still fires, a pass later */
        boot();rest(10,0);t=(uint16_t)(jump);scan(125,t);k=held_at(t);uint16_t v=0;go=step(k,t,&v);
        for(int i=0;i<6 && !go;i++) { t=(uint16_t)(t+40);scan(125,t);go=step(k,t,&v); }
        CHECK(go==1);intent_clear(&s);
    }
}

/* Rest on the key, then press for real: fires as soon as it moves fast,
 * well before the deep point, reported as "caught up". */
static void test_slow_then_fast(void) {
    boot();rest(10,0);
    uint16_t t=move(0,120,5);int k=held_at(t);
    for(int i=0;i<8*40;i++) { scan(125,t);CHECK(step(k,t,0)==0); }      /* resting 40 ms */
    uint16_t v=0;unsigned go=0;
    while(!go && t<s.deep_um) { t=(uint16_t)(t+25);scan(125,t);go=step(k,t,&v); }   /* 200 mm/s */
    CHECK(go==1);CHECK(t<260);CHECK(v>=120 && v<=300);CHECK(s.slot[k].flags&INTENT_SLOT_RESTARTED);
    intent_clear(&s);
}

/* Reported speeds are plausible for the speed actually moved. */
static void test_reported_speed(void) {
    const unsigned speeds[4]={30,60,120,250};
    for(unsigned i=0;i<4;i++) {
        boot();rest(10,0);uint16_t t=move(0,200,speeds[i]);int k=held_at(t);uint16_t v=0;unsigned go=0;double x=t;
        while(!go) { x+=speeds[i]*0.125;scan(125,(uint16_t)x);go=step(k,(uint16_t)x,&v); }
        CHECK(go==1);CHECK(v*10u>=speeds[i]*7u && v*10u<=speeds[i]*14u);       /* within -30 % .. +40 % (125 us passes) */
        intent_clear(&s);
    }
    boot();rest(10,0);uint16_t t=move(0,100,5);int k=held_at(t);
    for(int i=0;i<80;i++){ t=(uint16_t)(t+1);scan(125,t);step(k,t,0); }
    CHECK(intent_slot_average(&s,&s.slot[k],t)<=10);intent_clear(&s);
}

/* The speed finder raises the line to the top so nothing fires fast: every
 * press then reports its own fastest window, slow or fast, fired or dropped. */
static void test_peak_for_the_finder(void) {
    const unsigned speeds[5]={4,12,40,120,300};
    for(unsigned i=0;i<5;i++) {
        boot();rest(10,0);s.speed=1000;
        uint16_t t=move(0,150,speeds[i]);int k=held_at(t);double x=t;
        while(x<700) { x+=speeds[i]*0.125;scan(125,(uint16_t)x);CHECK(step(k,(uint16_t)x,0)==0); }
        uint16_t pk=0,at=0;CHECK(intent_drop(&s,0,0x04,&pk,&at));CHECK(at>=690);
        if(speeds[i]<10)CHECK(pk==0);                     /* never covered 64 um inside a window */
        else { if(!(pk*10u>=speeds[i]*7u && pk*10u<=speeds[i]*14u))printf("speed %u peak %u\n",speeds[i],pk); CHECK(pk*10u>=speeds[i]*7u && pk*10u<=speeds[i]*14u); }
    }
}

static void test_options(void) {
    boot();rest(20,0);
    s.key_mask=~UINT64_C(1);
    CHECK(intent_allows(&s,0,100));
    s.key_mask=~UINT64_C(0);s.enabled=0;
    CHECK(intent_allows(&s,0,100));
    s.enabled=1;uint16_t t=move(0,100,5);int k=held_at(t);s.enabled=0;
    CHECK(intent_slot_ready(&s,&s.slot[k],100));    /* gate off releases held presses */
    intent_clear(&s);s.enabled=1;
    CHECK(intent_allows(&s,0,s.deep_um));           /* already at the deep point: passes */
    CHECK(intent_config_valid(1,1000,80));
    CHECK(!intent_config_valid(2,1000,80));
    CHECK(!intent_config_valid(1,50,80));
    CHECK(!intent_config_valid(1,2500,80));
    CHECK(!intent_config_valid(1,1000,5));
}

static void test_slots_fail_open(void) {
    boot();rest(20,0);
    s.armed|=UINT64_C(0x7fe);
    for(unsigned k=0;k<INTENT_SLOTS;k++)CHECK(intent_defer(&s,k+1,0x04+k,1,150));
    CHECK(!intent_defer(&s,10,0x20,1,150));
    CHECK(!intent_defer(&s,1,0x04,1,s.deep_um));
    intent_clear(&s);
}

static void test_invalid_sensor_fails_open(void) {
    boot();
    for(int i=0;i<80;i++) {
        cycle+=125u*(CPM/1000u);
        struct intent_scan sc=intent_scan_begin(&s,cycle);
        if(!sc.judge)continue;
        intent_scan_key(&s,&sc,5,150,false);
        intent_scan_end(&s,&sc,cycle);
    }
    CHECK(intent_allows(&s,5,150));
    CHECK(!(s.armed&(UINT64_C(1)<<5)));            /* not judged */
}

static void test_wraparound(void) {
    boot();
    cycle=UINT32_C(0xffffffff)-3*CPM;s.sample_cycle=cycle;s.fine_cycle=cycle;
    rest(10,0);uint16_t t=accelerate(17500.0,100);int k=held_at(t);unsigned go=0;
    for(int i=0;i<40 && !go;i++){ t=(uint16_t)(t+20);scan(125,t);go=step(k,t,0); }
    CHECK(go==1);intent_clear(&s);
}

static void test_held_repress_passes(void) {
    boot();rest(10,0);
    uint16_t t=accelerate(17500.0,320);int k=held_at(t);unsigned go=0;
    for(int i=0;i<40 && !go;i++){ t=(uint16_t)(t+20);scan(125,t);go=step(k,t,0); }
    CHECK(go==1);intent_release(&s,0,0x04);intent_disarm(&s,0);   /* fired */
    rest(40,t);
    CHECK(intent_allows(&s,0,t));
    CHECK(!intent_defer(&s,0,0x04,1,t));            /* SOCD hand-back / RT: passes */
    t=(uint16_t)(t-120);rest(5,t);t=move(t,(uint16_t)(t+60),10);
    CHECK(!intent_defer(&s,0,0x04,1,t));            /* slow RT re-press still passes */
    rest(10,0);
    t=move(0,120,5);
    CHECK(intent_defer(&s,0,0x04,1,t));             /* from the top: judged again */
    intent_release(&s,0,0x04);
}

static void test_record(void) {
    uint8_t r[INTENT_RECORD_BYTES];struct intent_config c,in={1,650,45,UINT64_C(0x00000000000f000e)};
    intent_record_encode(in,2,r);
    CHECK(intent_record_decode(r,2,&c) && c.enabled==1 && c.deep_um==650 && c.speed==45 && c.key_mask==in.key_mask);
    CHECK(!intent_record_decode(r,1,&c));
    r[9]^=1;CHECK(!intent_record_decode(r,2,&c));r[9]^=1;
    CHECK(intent_record_decode(r,2,&c));
    uint8_t erased[INTENT_RECORD_BYTES];for(unsigned i=0;i<sizeof(erased);i++)erased[i]=0xff;
    CHECK(!intent_record_decode(erased,2,&c));
    struct intent_config bad={1,50,45,0};intent_record_encode(bad,0,r);
    CHECK(!intent_record_decode(r,0,&c));
    CHECK(intent_crc32((const uint8_t *)"123456789",9)==0xcbf43926u);
    struct intent_config d=intent_default_config();
    CHECK(d.enabled==1 && d.deep_um==1000 && d.speed==25 && d.key_mask==~UINT64_C(0));
}

int main(void) {
    CHECK(sizeof(struct intent_state)<=128);
    test_calibration();
    test_tap_fires_just_past_actuation();
    test_slow_press_waits_for_deep();
    test_noisy_slow_touch();
    test_reading_step_is_not_a_press();
    test_slow_then_fast();
    test_reported_speed();
    test_peak_for_the_finder();
    test_options();
    test_slots_fail_open();
    test_invalid_sensor_fails_open();
    test_wraparound();
    test_held_repress_passes();
    test_record();
    printf("intent_trigger: %s (state %u bytes)\n",failures?"FAILED":"all passed",(unsigned)sizeof(struct intent_state));
    return failures!=0;
}
