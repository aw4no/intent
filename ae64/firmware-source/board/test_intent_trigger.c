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
    double t_ms=0,x;uint16_t travel=0;
    (void)x;
    do { t_ms+=0.125;travel=(uint16_t)(0.5*a_mm_s2*1e-6*t_ms*t_ms*1000.0);scan(125,travel); } while(travel<until_um);
    return travel;
}
static void test_tap_fires_at_actuation(void) {
    boot();rest(10,0);
    uint16_t t=accelerate(17500.0,100);              /* typical deliberate tap */
    CHECK(intent_allows(&s,0,t));
    CHECK(!intent_defer(&s,0,0x1a,1,t));
    boot();rest(10,0);
    t=accelerate(8000.0,100);                        /* gentle but deliberate */
    CHECK(intent_allows(&s,0,t));
}

static void test_slow_press_waits_for_deep(void) {
    const unsigned speeds[3]={2,5,10};               /* mm/s: super slow .. slow */
    for(unsigned i=0;i<3;i++) {
        boot();rest(10,0);
        uint16_t t=move(0,100,speeds[i]);
        CHECK(!intent_allows(&s,0,t));
        CHECK(intent_defer(&s,0,0x1a,1,t));
        CHECK(intent_defer(&s,0,0x1a,1,t));         /* held repeat: same slot */
        t=move(t,990,speeds[i]);
        int k=slot_of(0);CHECK(k>=0);
        CHECK(!intent_slot_ready(&s,&s.slot[k],t)); /* never "sped up" */
        CHECK(intent_slot_ready(&s,&s.slot[k],s.deep_um));
        CHECK(intent_release(&s,0,0x1a));
    }
}

/* Slow touches with sensor jitter: no false "fast", no early release. */
static void test_noisy_slow_touch(void) {
    const int amplitude[3]={6,15,23};                /* +-um around the true travel */
    for(unsigned a=0;a<3;a++) {
        boot();rest(10,0);srand(7+a);
        double t=0;unsigned fast=0;bool deferred=false;
        for(int i=0;i<8*400;i++) {                   /* 400 ms at 2 mm/s */
            t+=0.25;
            int noisy=(int)t+(rand()%(2*amplitude[a]+1))-amplitude[a];if(noisy<0)noisy=0;
            scan(125,(uint16_t)noisy);
            if(noisy>=100 && intent_allows(&s,0,(uint16_t)noisy))fast++;   /* past actuation */
            if(!deferred && noisy>=100) { CHECK(intent_defer(&s,0,0x04,1,(uint16_t)noisy));deferred=true; }
            int k=slot_of(0);
            if(deferred && noisy<(int)s.deep_um) CHECK(k>=0 && !intent_slot_ready(&s,&s.slot[k],(uint16_t)noisy));
        }
        CHECK(fast==0);
        CHECK(deferred);
    }
    /* Resting finger at 0.12 mm with jitter: never fast. */
    boot();rest(10,0);move(0,120,5);srand(3);unsigned fast=0;
    for(int i=0;i<8*500;i++) { uint16_t n=(uint16_t)(120+(rand()%31)-15);scan(125,n);if(n>=100&&intent_allows(&s,0,n))fast++; }
    CHECK(fast==0);
}

/* Rest on the key, then press for real (v0.22): fires as soon as it moves
 * fast, well before the deep point, and the reported speed is that speed. */
static void test_slow_then_fast(void) {
    boot();rest(10,0);
    uint16_t t=move(0,120,5);
    CHECK(intent_defer(&s,0,0x04,1,t));
    int k=slot_of(0);
    t=move(t,150,3);                                 /* still resting */
    CHECK(!intent_slot_ready(&s,&s.slot[k],t));
    uint16_t v=0;unsigned go=0;
    while(!go && t<s.deep_um) { t=move(t,(uint16_t)(t+30),300);go=intent_slot_step(&s,&s.slot[k],t,&v); }
    CHECK(go==1);CHECK(t<400);CHECK(v>=150 && v<=600);
    intent_clear(&s);
    /* gentle start, then a real press: same */
    boot();rest(10,0);t=move(0,100,12);CHECK(!intent_allows(&s,0,t));CHECK(intent_defer(&s,0,0x04,1,t));k=slot_of(0);
    go=0;while(!go && t<s.deep_um) { t=move(t,(uint16_t)(t+20),120);go=intent_slot_step(&s,&s.slot[k],t,&v); }
    CHECK(go==1);CHECK(t<350);
    intent_clear(&s);
}

/* The 8-bit clock wraps every 64 ms: an old departure is stale, never "fast". */
static void test_clock_wrap_and_gaps(void) {
    boot();rest(10,0);
    move(0,60,5);                                    /* leaves the top */
    for(unsigned i=0;i<4;i++)rest(60,60);            /* 240 ms parked at 0.06 mm */
    uint16_t t=move(60,100,500);                     /* then a fast flick to 0.1 */
    CHECK(intent_transit_speed(&s,0,t)==0);          /* stale: very slow */
    CHECK(!intent_allows(&s,0,t));
    boot();rest(10,0);
    cycle+=CPM*1000u;                                /* 1 s without scans */
    uint16_t u=accelerate(17500.0,100);
    CHECK(intent_allows(&s,0,u));                    /* recovers on the next press */
    boot();rest(10,0);
    for(unsigned i=0;i<300;i++){ move(0,30,50);rest(1,0); }   /* hovering at the top */
    u=accelerate(17500.0,100);
    CHECK(intent_allows(&s,0,u));
}

/* Speeds reported for diagnostics are plausible. */
static void test_reported_speed(void) {
    boot();rest(10,0);
    uint16_t t=accelerate(17500.0,100);
    uint16_t v=intent_transit_speed(&s,0,t);
    CHECK(v>=30 && v<=90);                           /* ~48 mm/s */
    boot();rest(10,0);t=move(0,100,5);
    v=intent_transit_speed(&s,0,t);
    CHECK(v<=8);                                     /* ~5 mm/s */
    CHECK(intent_transit_speed(&s,0,45)==0xffffu);   /* too close to the top */
}

static void test_options(void) {
    boot();rest(20,0);
    s.key_mask=~UINT64_C(1);
    CHECK(intent_allows(&s,0,100));
    s.key_mask=~UINT64_C(0);s.enabled=0;
    CHECK(intent_allows(&s,0,100));
    int k;s.enabled=1;uint16_t t=move(0,100,5);CHECK(intent_defer(&s,0,4,1,t));k=slot_of(0);s.enabled=0;
    CHECK(intent_slot_ready(&s,&s.slot[k],100));    /* gate off releases held presses */
    intent_clear(&s);
    CHECK(intent_config_valid(1,1000,80));
    CHECK(!intent_config_valid(2,1000,80));
    CHECK(!intent_config_valid(1,50,80));
    CHECK(!intent_config_valid(1,2500,80));
    CHECK(!intent_config_valid(1,1000,5));
}

static void test_slots_fail_open(void) {
    boot();rest(20,0);
    s.stale|=UINT64_C(0x7fe);s.armed|=UINT64_C(0x7fe);   /* keys 1..10 left the top long ago */
    for(unsigned k=0;k<INTENT_SLOTS;k++)CHECK(intent_defer(&s,k+1,0x04+k,1,150));
    CHECK(!intent_defer(&s,10,0x20,1,150));
    CHECK(!intent_allows(&s,1,150));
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
    CHECK(intent_transit_speed(&s,5,150)==0);       /* never reported as a fast tap */
}

static void test_wraparound(void) {
    boot();
    cycle=UINT32_C(0xffffffff)-3*CPM;s.sample_cycle=cycle;
    rest(10,0);uint16_t t=accelerate(17500.0,100);
    CHECK(intent_allows(&s,0,t));
}

static void test_held_repress_passes(void) {
    boot();rest(10,0);
    uint16_t t=accelerate(17500.0,320);
    CHECK(!intent_defer(&s,0,0x04,1,t));            /* fires, disarms */
    rest(40,t);
    CHECK(!intent_release(&s,0,0x04));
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
    test_tap_fires_at_actuation();
    test_slow_press_waits_for_deep();
    test_noisy_slow_touch();
    test_slow_then_fast();
    test_clock_wrap_and_gaps();
    test_reported_speed();
    test_options();
    test_slots_fail_open();
    test_invalid_sensor_fails_open();
    test_wraparound();
    test_held_repress_passes();
    test_record();
    printf("intent_trigger: %s (state %u bytes)\n",failures?"FAILED":"all passed",(unsigned)sizeof(struct intent_state));
    return failures!=0;
}
