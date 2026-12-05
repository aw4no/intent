/* SOCD hand-back with Intent Trigger on; synthetic RAM only. SPDX-License-Identifier: MIT
 *
 * Model of the native record during key processing, from hardware evidence:
 * - r+9 is the computed event: 1 press, 2 held, 11 key-up, 0 idle;
 * - the r+8 latch is set only AFTER the press dispatch (v0.13 gated on r+8
 *   at dispatch time and therefore never gated anything on hardware);
 * - SOCD's override release of A happens in A's own context (v0.12 hardware:
 *   override worked with no release fallback at all);
 * - SOCD's hand-back of A may run in D's context during D's key-up (11) or a
 *   later idle pass (0), with D anywhere between mid-travel and the top. */
#define AE64_ROLLOVER_ENTRY rollover_tests
#include "test_rollover.c"
#include "intent_trigger.h"

static unsigned ledger_count(void){uint32_t n;memcpy(&n,ram+0x8d1fc,4);return n;}
static void ledger_count_set(unsigned n){memcpy(ram+0x8d1fc,&n,4);}
static void ledger_append(uint32_t usage,uint32_t owner) {
    unsigned n=ledger_count();
    for(unsigned i=0;i<n;i++)if(ram[0x80608+2*i]==usage&&ram[0x80609+2*i]==owner)return;
    CHECK(n<128);ram[0x80608+2*n]=(uint8_t)usage;ram[0x80609+2*n]=(uint8_t)owner;ledger_count_set(n+1);
}
static void ledger_remove(uint32_t usage,uint32_t owner) {
    unsigned n=ledger_count();
    for(unsigned i=0;i<n;i++)if(ram[0x80608+2*i]==usage&&ram[0x80609+2*i]==owner) {
        memmove(ram+0x80608+2*i,ram+0x80608+2*(i+1),2*(n-i-1));ledger_count_set(n-1);break;
    }
}
static bool held(unsigned usage) {
    for(unsigned i=0;i<ledger_count();i++)if(ram[0x80608+2*i]==usage)return true;
    return false;
}
static unsigned taps;
static void count_press(uint32_t usage,uint32_t owner) { taps++;ledger_append(usage,owner); }
enum { KA=29, KD=31, KW=16, KTAB=14, UA=4, UD=7, UX=27, UTAB=43 };
static void valid(unsigned k) { ram[rec(k)]|=1;ram[perf(k)+8]=1;p16(perf(k)+2,3340); }
static void scan(unsigned n) { while(n--){now++;board_scan_hook();board_key_process_hook();} }
static void event(unsigned k,uint8_t e) { ram[rec(k)+9]=e; }
/* Travel only; the event follows the native latch, the latch is NOT touched. */
static void set(unsigned k,unsigned travel) {
    p16(rec(k)+0x1a,travel);bool down=travel>=100,was=(ram[rec(k)+8]&1u)!=0;
    event(k,down?(was?2:1):(was?11:0));
}
static void dispatch_press(unsigned ctx,unsigned usage) {
    board_key_context(rec(ctx));board_keyboard_press_hook(usage,ctx);board_key_context(0);
}
static void dispatch_release(unsigned ctx,unsigned usage) {
    board_key_context(rec(ctx));board_keyboard_release_hook(usage,ctx);board_key_context(0);
}
/* A key's own press/release: dispatch, then native sets/clears the latch. */
static void own_press(unsigned k,unsigned usage) { dispatch_press(k,usage);ram[rec(k)+8]=1; }
static void own_release(unsigned k,unsigned usage) { dispatch_release(k,usage);ram[rec(k)+8]=0; }
static void tap_down(unsigned k) { set(k,400);scan(1);set(k,1500);scan(1); }

static void setup(void) {
    setup_wasd();scan_model=NULL;press_model=ledger_append;release_model=ledger_remove;
    wasd_wire[5]=GP_OFF;CHECK(board_test_install(wasd_wire));
    for(unsigned k=0;k<64;k++){valid(k);set(k,0);ram[rec(k)+8]=0;event(k,0);}
    scan(100);
    struct intent_state *s=board_test_intent();
    CHECK(s->cycles_per_ms==480000u);
    s->enabled=1;s->deep_um=1000;s->speed=80;s->key_mask=~UINT64_C(0);
    scan(4);
}

static void handback(void) {
    for(unsigned back_in_d=0;back_in_d<2;back_in_d++)
    for(unsigned d_top=0;d_top<2;d_top++)
    for(unsigned idle=0;idle<2;idle++) {
        setup();
        set(KA,400);scan(1);set(KA,1500);own_press(KA,UA);scan(1);CHECK(held(UA));
        set(KA,1500);                                          /* held: event 2 */
        set(KD,400);scan(1);set(KD,1500);
        dispatch_release(KA,UA);CHECK(!held(UA));             /* override, A's context */
        own_press(KD,UD);CHECK(held(UD)&&!held(UA));
        scan(3);set(KD,1500);
        set(KD,d_top?0:300);event(KD,11);                      /* key-up (RT release when mid-travel) */
        scan(2);
        own_release(KD,UD);CHECK(!held(UD));
        if(idle)event(KD,0);                                   /* hand-back on a later idle pass */
        if(back_in_d)dispatch_press(KD,UA);else dispatch_press(KA,UA);
        scan(3);
        CHECK(held(UA));                                       /* A comes back */
        for(unsigned i=0;i<INTENT_SLOTS;i++)CHECK(board_test_intent()->slot[i].key==INTENT_NONE);
        set(KA,0);scan(2);own_release(KA,UA);
        CHECK(!held(UA)&&ledger_count()==0);                   /* nothing stuck */
    }
}

/* Intent Trigger gates every key's own first press (the v0.13 regression). */
static void intent_gates_own_presses(void) {
    const unsigned keys[3]={KA,KD,KTAB},usages[3]={UA,UD,UTAB};
    for(unsigned i=0;i<3;i++) {
        setup();unsigned k=keys[i],u=usages[i];
        unsigned t=0;for(;t<100;t+=10){set(k,t);scan(1);}     /* 10 um/ms creep */
        set(k,t);own_press(k,u);scan(1);CHECK(!held(u));       /* held back */
        for(;t<1000;t+=10){set(k,t);scan(1);CHECK(!held(u));}
        set(k,1000);scan(1);CHECK(held(u));                    /* fires at the deep point */
        { uint8_t kind,seq;uint16_t tr,sp;board_test_intent_last(&kind,&tr,&sp,&seq);
          CHECK(kind==3&&tr>=1000&&(sp==0xffffu||sp<40)); }     /* held, fired deep, slow */
        set(k,0);scan(1);own_release(k,u);CHECK(ledger_count()==0);
        scan(2);tap_down(k);own_press(k,u);CHECK(held(u));     /* fast tap: immediate */
        { uint8_t kind,seq;uint16_t tr,sp;board_test_intent_last(&kind,&tr,&sp,&seq);
          CHECK(kind==3&&tr==1500); }                            /* already past the deep point: fired at once */
        set(k,0);scan(1);own_release(k,u);CHECK(ledger_count()==0);
        scan(2);for(t=0;t<=600;t+=10){set(k,t);scan(1);}       /* slow, never deep */
        own_press(k,u);scan(1);set(k,0);scan(1);own_release(k,u);
        CHECK(!held(u)&&ledger_count()==0);                    /* dropped, nothing stuck */
        /* v0.33 A: a typed keystroke (fast from the top) let go before it was judged: a tap, released 2 ms later */
        taps=0;press_model=count_press;
        set(k,0);scan(3);set(k,300);scan(1);own_press(k,u);CHECK(!held(u)&&taps==0);
        set(k,0);own_release(k,u);CHECK(held(u)&&taps==1);
        { uint8_t kind,seq;uint16_t tr,sp;board_test_intent_last(&kind,&tr,&sp,&seq);CHECK(kind==7); }
        /* C: the release called again: nothing more */
        own_release(k,u);CHECK(taps==1&&ledger_count()==1);
        scan(1);CHECK(held(u));scan(2);CHECK(!held(u)&&ledger_count()==0);
        /* D: pressed again while the tap is pending, then held: stays down, one release lets it go */
        set(k,0);scan(3);set(k,300);scan(1);own_press(k,u);set(k,0);own_release(k,u);CHECK(held(u)&&taps==2);
        set(k,400);own_press(k,u);own_press(k,u);CHECK(held(u)&&ledger_count()==1&&taps==2);
        for(unsigned n=0;n<10;n++){set(k,400+n*100);scan(1);own_press(k,u);}CHECK(held(u)&&ledger_count()==1&&taps==2);
        set(k,0);own_release(k,u);CHECK(!held(u)&&ledger_count()==0);scan(3);CHECK(!held(u)&&ledger_count()==0);
        /* F: a held tap whose release edge is missed is let go when the key is up */
        set(k,0);scan(3);set(k,300);scan(1);own_press(k,u);set(k,0);own_release(k,u);own_press(k,u);CHECK(held(u));
        ram[rec(k)+8]=0;scan(1);CHECK(!held(u)&&ledger_count()==0);
        /* G: an ordinary judged press still works afterwards */
        set(k,0);scan(3);for(unsigned t2=50;t2<=1000;t2+=50){set(k,t2);scan(1);if(t2==300)own_press(k,u);}
        CHECK(held(u));set(k,0);scan(1);own_release(k,u);CHECK(!held(u)&&ledger_count()==0);
        press_model=ledger_append;
    }
}

/* v0.16 hardware bug: after recalibration the status byte is 2 ("New").
 * Every key read as invalid, looked like a fresh tap and fired at once,
 * reporting a constant 2*(travel-40) mm/s (122 at 0.1 mm). */
static void calibration_status_new(void) {
    for(unsigned status=1;status<=2;status++) {
        setup();ram[perf(KA)+8]=(uint8_t)status;scan(2);
        unsigned t=0;for(;t<101;t+=1){set(KA,t);scan(1);}        /* 1 mm/s super-slow touch */
        own_press(KA,UA);scan(1);CHECK(!held(UA));                /* held, not fired at once */
        uint8_t kind,seq0,seq1;uint16_t tr,sp;board_test_intent_last(&kind,&tr,&sp,&seq0);
        for(;t<1000;t+=10){set(KA,t);scan(1);}
        set(KA,1000);scan(1);CHECK(held(UA));
        board_test_intent_last(&kind,&tr,&sp,&seq1);
        CHECK(seq1!=seq0 && kind==3 && sp<20 && sp!=122);         /* reports slow */
        set(KA,0);scan(1);own_release(KA,UA);CHECK(ledger_count()==0);
        scan(2);tap_down(KA);own_press(KA,UA);CHECK(held(UA));    /* a tap still fires at once */
        board_test_intent_last(&kind,&tr,&sp,&seq1);CHECK(kind==3);
        set(KA,0);scan(1);own_release(KA,UA);
    }
    /* Uncalibrated (0): not judged, passes, reported as kind 4. */
    setup();ram[perf(KA)+8]=0;scan(2);
    for(unsigned t=0;t<101;t+=1){set(KA,t);scan(1);}
    own_press(KA,UA);CHECK(held(UA));
    uint8_t kind,seq;uint16_t tr,sp;board_test_intent_last(&kind,&tr,&sp,&seq);CHECK(kind==4);
    set(KA,0);scan(1);own_release(KA,UA);CHECK(ledger_count()==0);
}

/* Model of the stock SOCD handler at 0x4EBA (mode 0, last override), run in
 * each key's own context in matrix order, with native owner tokens
 * (row+1)*(col+1). The partner release uses the partner's token. */
static unsigned tok(unsigned k) { return (fixture_positions[k][0]+1u)*(fixture_positions[k][1]+1u); }
static void socd_record(unsigned k,unsigned partner,unsigned kc,unsigned partner_kc) {
    unsigned e=ram[rec(k)+9],ep=ram[rec(partner)+9];
    board_key_context(rec(k));
    if(e==1){board_keyboard_press_hook(kc,tok(k));board_keyboard_release_hook(partner_kc,tok(partner));}
    else if(e==2&&ep==11)board_keyboard_press_hook(kc,tok(k));          /* hand-back */
    else if(e==11)board_keyboard_release_hook(kc,tok(k));
    board_key_context(0);
    if(e==1)ram[rec(k)+8]=1; else if(e==11)ram[rec(k)+8]=0;
}
static void socd_pass(void) {
    now++;board_scan_hook();
    socd_record(KA,KD,UA,UD);socd_record(KD,KA,UD,UA);                 /* A precedes D */
    board_key_process_hook();
}
/* Event model: 1 on the press pass, then 2; 11 on the key-up pass, then 0. */
static void socd_move(unsigned k,unsigned travel) {
    p16(rec(k)+0x1a,travel);bool down=travel>=100,was=(ram[rec(k)+8]&1u)!=0;
    event(k,down?(was?2:1):(was?11:0));
}
static void native_socd(void) {
    for(unsigned intent_on=0;intent_on<2;intent_on++)
    for(unsigned slow_d=0;slow_d<2;slow_d++) {
        setup();board_test_intent()->enabled=(uint8_t)intent_on;
        CHECK(tok(KA)==8&&tok(KD)==16);
        socd_move(KA,400);socd_pass();socd_move(KA,1500);socd_pass();     /* fast A */
        socd_move(KA,1500);socd_pass();CHECK(held(UA)&&!held(UD));
        if(slow_d){ for(unsigned t=0;t<100;t+=2){socd_move(KD,t);socd_pass();CHECK(held(UA));} }
        socd_move(KD,slow_d?100:400);socd_pass();                          /* D actuates: override */
        CHECK(held(UD)&&!held(UA));                                       /* no overlap, no gap */
        socd_move(KD,1500);socd_pass();socd_pass();CHECK(held(UD)&&!held(UA));
        socd_move(KD,0);socd_pass();                                       /* D key-up: hand-back */
        CHECK(held(UA)&&!held(UD));
        socd_move(KD,0);socd_pass();socd_pass();CHECK(held(UA)&&!held(UD));
        socd_move(KA,0);socd_pass();socd_pass();                           /* A key-up */
        CHECK(!held(UA)&&!held(UD)&&ledger_count()==0);
        /* Repeat the other way round: hold D, press A. */
        socd_move(KD,400);socd_pass();socd_move(KD,1500);socd_pass();socd_pass();
        socd_move(KA,400);socd_pass();CHECK(held(UA)&&!held(UD));
        socd_move(KA,0);socd_pass();CHECK(held(UD)&&!held(UA));
        socd_move(KD,0);socd_pass();socd_pass();CHECK(ledger_count()==0);
    }
    /* Intent Trigger still holds a slow press when the partner is NOT held. */
    setup();
    for(unsigned t=0;t<100;t+=2){socd_move(KD,t);socd_pass();}
    socd_move(KD,100);socd_pass();CHECK(!held(UD));
    for(unsigned t=100;t<1000;t+=20){socd_move(KD,t);socd_pass();CHECK(!held(UD));}
    socd_move(KD,1000);socd_pass();CHECK(held(UD));
    socd_move(KD,0);socd_pass();socd_pass();CHECK(ledger_count()==0);
}

/* The release fallback stays narrow. */
static void fallback_bounds(void) {
    setup();
    /* Two physical holders of one usage: never guess. */
    set(KW,1500);own_press(KW,UX);set(KA,1500);own_press(KA,UX);CHECK(ledger_count()==2);
    set(KD,0);event(KD,11);dispatch_release(KD,UX);CHECK(ledger_count()==2);
    own_release(KA,UX);own_release(KW,UX);CHECK(ledger_count()==0);
    /* Holder still pressing its own key keeps its output. */
    set(KW,1500);own_press(KW,UX);set(KW,1500);
    event(KA,11);dispatch_release(KA,UX);CHECK(held(UX));
    own_release(KW,UX);CHECK(!held(UX));
    /* Idle (non key-up) releases never take over another entry. */
    event(KD,0);dispatch_press(KD,UX);event(KA,0);dispatch_release(KA,UX);CHECK(held(UX));
    event(KA,11);dispatch_release(KA,UX);CHECK(!held(UX));
    /* Native/macro owners are untouched. */
    board_key_context(0);board_keyboard_press_hook(UX,240);
    event(KD,11);dispatch_release(KD,UX);CHECK(ledger_count()==1);
    board_keyboard_release_hook(UX,240);CHECK(ledger_count()==0);
}

/* Controller-only keys keep the v0.7 alias guarantee. */
static void suppressed_keeps_alias(void) {
    setup();
    wasd_wire[5]=GP_CONTROLLER_ONLY;CHECK(board_test_install(wasd_wire));
    tap_down(KW+1);own_press(KW+1,UA);CHECK(held(UA));        /* unbound Q outputs A */
    event(KA,11);dispatch_release(KA,UA);CHECK(held(UA));
}

int main(void) {
    handback();intent_gates_own_presses();calibration_status_new();native_socd();fallback_bounds();suppressed_keeps_alias();
    printf("PASS: SOCD hand-back with Intent Trigger (post-dispatch latch, key-up/idle contexts), own-press gating incl. Tab, calibration status 1/2/0, stock SOCD handler with native tokens (Intent on/off, slow override), release fallback bounds and controller-only alias; %u checks.\n",checks);
    return 0;
}
