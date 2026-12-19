/* Ultraclick (v0.45); synthetic RAM only. SPDX-License-Identifier: MIT
 * Scanner and processor modelled as in test_socd_handback.c (v0.34 hardware trace): the scanner sets the latch and
 * the key's event (1 press, 2 held, 11 key-up, 0 idle, each change pending 0x80), the processor acts once per
 * pending event. Each key has its own actuation (the app's click point). The board's clock runs from
 * board_test_cycle at P scans per millisecond (4, 8 and 16), so speeds are timed exactly. */
#define AE64_ROLLOVER_ENTRY rollover_tests
#include "test_rollover.c"
#include "intent_trigger.h"

static unsigned ledger_count(void){uint32_t n;memcpy(&n,ram+0x8d1fc,4);return n;}
static void ledger_count_set(unsigned n){memcpy(ram+0x8d1fc,&n,4);}
static unsigned presses;
static void ledger_append(uint32_t usage,uint32_t owner) {
    unsigned n=ledger_count();presses++;
    for(unsigned i=0;i<n;i++)if(ram[0x80608+2*i]==usage&&ram[0x80609+2*i]==owner)return;
    CHECK(n<128);ram[0x80608+2*n]=(uint8_t)usage;ram[0x80609+2*n]=(uint8_t)owner;ledger_count_set(n+1);
}
static void ledger_remove(uint32_t usage,uint32_t owner) {
    unsigned n=ledger_count();
    for(unsigned i=0;i<n;i++)if(ram[0x80608+2*i]==usage&&ram[0x80609+2*i]==owner) {
        memmove(ram+0x80608+2*i,ram+0x80608+2*(i+1),2*(n-i-1));ledger_count_set(n-1);break;
    }
}
static unsigned holds(unsigned usage) { unsigned c=0;for(unsigned i=0;i<ledger_count();i++)c+=ram[0x80608+2*i]==usage;return c; }
static bool held(unsigned usage) { return holds(usage)!=0; }
enum { KA=29, KD=31, KW=16, KS=30, KE=17, KQ=15, KTAB=14, UA=4, UD=7, UW=26, US=22, UE=8, UQ=20, UTAB=43 };
static unsigned T[64],ACT[64],umap[64],P=4;
static uint32_t sub;                         /* cycles into the current millisecond: the clock always agrees with now */
uint32_t board_test_cycle(void) { return now*480000u+sub; }
static void valid(unsigned k) { ram[rec(k)]|=1;ram[perf(k)+8]=1;p16(perf(k)+2,3340); }
static void proc(void) {
    for(unsigned k=0;k<64;k++) {
        unsigned r=rec(k);if(!(ram[r]&0x80u))continue;ram[r]&=(uint8_t)~0x80u;
        board_key_context(r);
        if(ram[r+9]==1&&umap[k])board_keyboard_press_hook(umap[k],k);
        else if(ram[r+9]==11&&umap[k])board_keyboard_release_hook(umap[k],k);
        board_key_context(0);
    }
}
static void scanner(void) {
    for(unsigned k=0;k<64;k++) {
        unsigned r=rec(k);p16(r+0x1a,T[k]);bool down=T[k]>=ACT[k],was=(ram[r+8]&1u)!=0;
        uint8_t e=down?(was?2:1):(was?11:0);ram[r+8]=down?1:0;
        if(ram[r+9]!=e){ram[r+9]=e;ram[r]|=0x80u;}
    }
}
static void pass(void) { sub+=480000u/P;if(sub>=480000u){sub-=480000u;now++;}scanner();board_scan_hook();board_key_process_hook(); }
static void ms(unsigned n) { for(unsigned i=0;i<n*P;i++)pass(); }
static uint8_t *intent_cmd(uint8_t op) {
    uint8_t *q=ram+0x8115c;memset(q,0,64);q[0]=0x10;q[1]=op;q[2]=1;memcpy(q+4,"INT1",4);return q;
}
/* Intent on, speed line, deep point, Ultraclick point and keys (all), via 10 41 like the app */
static void configure(uint16_t speed,uint16_t deep,uint16_t point,uint64_t keys) {
    uint8_t *q=intent_cmd(0x41);q[8]=1;p16(0x8115c+10,deep);p16(0x8115c+12,speed);memset(q+14,0xff,8);
    p16(0x8115c+25,point);for(unsigned i=0;i<8;i++)q[27+i]=(uint8_t)(keys>>(8*i));
    board_dispatch_hook();
    CHECK(last_reply[8]==0&&last_reply[9]==25&&(last_reply[46]|last_reply[47]<<8)==point);
}
static void setup(unsigned passes_per_ms) {
    P=passes_per_ms;
    setup_wasd();scan_model=NULL;press_model=ledger_append;release_model=ledger_remove;process_model=proc;
    wasd_wire[5]=GP_OFF;CHECK(board_test_install(wasd_wire));
    memset(T,0,sizeof T);memset(umap,0,sizeof umap);
    for(unsigned k=0;k<64;k++){valid(k);ACT[k]=1200;ram[rec(k)+8]=0;ram[rec(k)+9]=0;p16(rec(k)+0x1a,0);}
    umap[KA]=UA;umap[KD]=UD;umap[KW]=UW;umap[KS]=US;umap[KE]=UE;umap[KQ]=UQ;umap[KTAB]=UTAB;
    sub=0;presses=0;
    ms(200);{ uint32_t c=board_test_intent()->cycles_per_ms;CHECK(c>=470400u&&c<=489600u); }   /* within 2 %: the window starts anywhere in a millisecond (up to 1/64 off), as on the keyboard */
    configure(80,1000,100,~UINT64_C(0));ms(4);
}
static uint8_t last_kind(void) { uint8_t kind,seq;uint16_t tr,sp;board_test_intent_last(&kind,&tr,&sp,&seq);return kind; }
/* press k at v um/ms (mm/s) from the top to `to`; returns the travel at which the PC first saw it (0 = never) */
static unsigned press_at(unsigned k,unsigned u,unsigned v,unsigned to) {
    unsigned fired=0;double t=0;
    while(t<to) { t+=(double)v/P;if(t>to)t=to;T[k]=(unsigned)t;pass();if(!fired&&held(u))fired=T[k]; }
    return fired;
}
static unsigned release_at(unsigned k,unsigned u,unsigned v) {   /* lift at v um/ms; the travel the PC let go at */
    double t=T[k];unsigned let=0;
    while(t>0) { t-=(double)v/P;if(t<0)t=0;T[k]=(unsigned)t;pass();if(!let&&!held(u))let=T[k]+1; }
    ms(2);return let?let-1:9999;
}
static void clean(void) { for(unsigned k=0;k<64;k++)T[k]=0;ms(50);CHECK(ledger_count()==0&&board_test_ultra()->early==0); }

/* deliberate presses fire just past 0.10 mm, once, and are released when let go */
static void fast_presses(void) {
    static const unsigned speeds[]={120,200,400,600,1000,1500};
    for(unsigned p=4;p<=16;p*=2)for(unsigned i=0;i<sizeof speeds/sizeof *speeds;i++) {
        setup(p);
        unsigned f=press_at(KW,UW,speeds[i],1500);
        unsigned bound=speeds[i]>=400?100u+2u*speeds[i]/p+20u:180u;      /* within two scans of the point when very fast */
        CHECK(f>=100&&f<=bound);CHECK(last_kind()==8||presses>=1);
        CHECK(presses==1&&holds(UW)==1);
        ms(30);CHECK(presses==1&&holds(UW)==1&&board_test_ultra()->early==0);   /* handed over at the click point */
        unsigned let=release_at(KW,UW,200);CHECK(let<1200&&!held(UW)&&ledger_count()==0);
        clean();
    }
}
/* slow presses and resting fingers never fire early: they fire at the key's own actuation (the click point) */
static void slow_presses(void) {
    static const unsigned speeds[]={10,30,60};
    for(unsigned p=4;p<=16;p*=2)for(unsigned i=0;i<3;i++) {
        setup(p);
        unsigned f=press_at(KA,UA,speeds[i],1500);
        CHECK(f>=1200&&presses==1);                                     /* at the click point (deep 1.00 is above... below it) */
        release_at(KA,UA,50);CHECK(ledger_count()==0);clean();
    }
    /* resting finger with jitter (±23 um) for 2 s at 0.3 mm, then let go */
    for(unsigned p=4;p<=16;p*=2) {
        setup(p);uint32_t seed=7;
        for(unsigned t=0;t<=300;t+=2){T[KD]=t;pass();}
        for(unsigned i=0;i<2000*p;i++){seed=seed*1103515245u+12345u;T[KD]=300+(seed>>16)%47-23;pass();CHECK(!held(UD));}
        T[KD]=0;ms(5);CHECK(presses==0&&ledger_count()==0);clean();
    }
    /* the AE64's reading steps: a slow touch that sits still, then jumps 80..400 um in one pass, then creeps */
    static const unsigned steps[]={80,130,250,400};
    for(unsigned p=4;p<=16;p*=2)for(unsigned i=0;i<4;i++) {
        setup(p);
        T[KE]=20;ms(5);T[KE]=20+steps[i];pass();
        for(unsigned j=0;j<300&&T[KE]<1100;j++){T[KE]+=1;pass();if(j%(p*2)==0){T[KE]+=0;}}
        CHECK(!held(UE)||T[KE]>=1200);
        /* two separate reading steps (130 um in one pass: over 500 mm/s at every scan rate) with a still pass
         * between: still not a finger */
        T[KE]=20;ms(20);T[KE]=150;pass();pass();T[KE]=280;pass();for(unsigned j=0;j<50;j++){T[KE]+=1;pass();}
        CHECK(!held(UE));
        T[KE]=0;ms(5);CHECK(ledger_count()==0);clean();
    }
}
/* a quick tap that never reaches the click point: pressed early, released when it comes back up */
static void quick_taps(void) {
    for(unsigned p=4;p<=16;p*=2) {
        setup(p);
        unsigned f=press_at(KS,US,250,700);CHECK(f>0&&f<=180&&holds(US)==1);
        ms(3);CHECK(held(US));
        unsigned let=release_at(KS,US,250);CHECK(let<67&&!held(US)&&ledger_count()==0);
        /* typed twice quickly */
        press_at(KS,US,300,500);release_at(KS,US,300);press_at(KS,US,300,500);CHECK(holds(US)==1);release_at(KS,US,300);
        CHECK(presses==3&&ledger_count()==0);clean();
    }
}
/* held half way for a long time (wobbling): stays down, the stuck guard leaves it alone; then let go */
static void half_held(void) {
    for(unsigned p=4;p<=16;p*=2) {
        setup(p);uint32_t seed=3;
        press_at(KQ,UQ,300,450);CHECK(held(UQ));
        for(unsigned i=0;i<1000*p;i++){seed=seed*1103515245u+12345u;T[KQ]=450+(seed>>16)%47-23;pass();CHECK(holds(UQ)==1);}
        release_at(KQ,UQ,100);CHECK(!held(UQ)&&ledger_count()==0);
        /* the reading drifts back to 80 um instead of the top: let go after 40 ms below the point */
        press_at(KQ,UQ,300,450);CHECK(held(UQ));
        for(unsigned t=450;t>80;t-=10){T[KQ]=t;pass();}
        ms(30);CHECK(held(UQ));ms(15);CHECK(!held(UQ)&&ledger_count()==0&&board_test_ultra()->early==0);
        clean();
    }
}
/* off, keys it doesn't use, keys already pressed, settings changed while a key is held early */
static void off_and_edges(void) {
    setup(8);configure(80,1000,0,~UINT64_C(0));
    CHECK(press_at(KW,UW,300,1500)>=1200);release_at(KW,UW,300);clean();                  /* off: the click point */
    configure(80,1000,100,~UINT64_C(0)&~(UINT64_C(1)<<KW));
    CHECK(press_at(KW,UW,300,1500)>=1200);release_at(KW,UW,300);clean();                  /* not one of its keys */
    CHECK(press_at(KA,UA,300,1500)<=180);release_at(KA,UA,300);clean();                  /* the others still are */
    board_test_intent()->enabled=0;CHECK(press_at(KA,UA,300,1500)>=1200);release_at(KA,UA,300);clean();   /* Intent off */
    board_test_intent()->enabled=1;
    /* a key whose own actuation is shallower than the point: its own press, nothing early */
    ACT[KD]=80;presses=0;{ unsigned f=press_at(KD,UD,300,1500);CHECK(f>=80&&f<=80+300/8&&presses==1&&last_kind()!=8); }   /* the first scan past 0.08 mm */ms(10);CHECK(presses==1);release_at(KD,UD,300);clean();ACT[KD]=1200;
    /* switched off while held early: still let go when the key comes up */
    press_at(KS,US,300,500);CHECK(held(US));configure(80,1000,0,~UINT64_C(0));ms(5);CHECK(held(US));
    release_at(KS,US,300);CHECK(ledger_count()==0);configure(80,1000,100,~UINT64_C(0));clean();
    /* recalibrated (invalid) while held early: let go */
    press_at(KS,US,300,500);CHECK(held(US));ram[perf(KS)+8]=0;ms(1);CHECK(!held(US));ram[perf(KS)+8]=1;T[KS]=0;clean();
    /* a speed line of 1000 (the speed finder): nothing is fast enough, everything at the click point */
    configure(1000,1000,100,~UINT64_C(0));CHECK(press_at(KA,UA,600,1500)>=1200);release_at(KA,UA,300);clean();
}
/* six keys at once (five tracking slots): each one pressed exactly once, early or at its click point, none stuck */
static void rollover(void) {
    for(unsigned p=4;p<=16;p*=2) {
        setup(p);const unsigned k[6]={KQ,KW,KE,KA,KS,KD},u[6]={UQ,UW,UE,UA,US,UD};
        for(unsigned t=0;t<1500;t+=300/p){for(unsigned i=0;i<6;i++)T[k[i]]=t;pass();}
        ms(5);for(unsigned i=0;i<6;i++)CHECK(holds(u[i])==1);CHECK(presses==6);
        for(unsigned i=0;i<6;i++)T[k[i]]=0;ms(5);CHECK(ledger_count()==0);clean();
    }
}
static void record(void) {
    struct intent_config c=intent_default_config(),d;c.ultra=100;c.ultra_mask=UINT64_C(0x00ff00ff00ff00ff);c.lift_on=1;c.lift_speed=40;
    uint8_t r[INTENT_RECORD_BYTES];intent_record_encode(c,1,r);
    CHECK(r[4]==4&&intent_record_decode(r,1,&d)&&d.ultra==100&&d.ultra_mask==c.ultra_mask&&d.lift_on==1&&d.lift_speed==40);
    uint8_t q[INTENT_RECORD_BYTES];memcpy(q,r,sizeof q);q[25]=30;intent_put(q+44,intent_crc32(q,44),4);CHECK(!intent_record_decode(q,1,&d));   /* 0.03 mm: refused */
    memcpy(q,r,sizeof q);q[40]=1;intent_put(q+44,intent_crc32(q,44),4);CHECK(!intent_record_decode(q,1,&d));              /* reserved bytes */
    /* a v0.40..v0.44 record (v3, 32 bytes, the rest erased flash) still loads, Ultraclick off */
    memset(q,0xff,sizeof q);memcpy(q,r,25);q[4]=3;q[25]=q[26]=q[27]=0;intent_put(q+28,intent_crc32(q,28),4);
    CHECK(intent_record_decode(q,1,&d)&&d.ultra==0&&d.ultra_mask==0&&d.lift_on==1&&d.glow==c.glow);
    /* saved through 10 42 and read back */
    setup(4);configure(80,1000,150,UINT64_C(0x1234));intent_cmd(0x42);board_dispatch_hook();CHECK(last_reply[8]==0&&last_reply[29]==1);
    configure(80,1000,100,UINT64_C(0x1234));intent_cmd(0x40);board_dispatch_hook();CHECK(last_reply[29]==0);
    /* out of range points are refused */
    uint8_t *x=intent_cmd(0x41);x[8]=1;p16(0x8115c+10,1000);p16(0x8115c+12,80);memset(x+14,0xff,8);p16(0x8115c+25,40);board_dispatch_hook();CHECK(last_reply[8]!=0);
    x=intent_cmd(0x41);x[8]=1;p16(0x8115c+10,1000);p16(0x8115c+12,80);memset(x+14,0xff,8);p16(0x8115c+25,1100);board_dispatch_hook();CHECK(last_reply[8]!=0);
}
int main(void) {
    fast_presses();slow_presses();quick_taps();half_held();off_and_edges();rollover();record();
    printf("PASS: Ultraclick: 120-1500 mm/s presses early and once, slow/resting/jitter/reading steps at the click point, quick taps, half-held, drift, off/unused keys/shallow keys/settings changes/recalibration, 6-key rollover, v4/v3 records; %u checks.\n",checks);
    return 0;
}
