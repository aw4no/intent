/* Intent on lift (v0.21); synthetic RAM only. SPDX-License-Identifier: MIT
 * A key's own key-up while still deep is parked: a fast lift lets go within a
 * pass, a slow one stays held until the top, a re-press keeps it held without
 * a second press, and nothing is ever left stuck. Same record model as
 * test_socd_handback.c. */
#define AE64_ROLLOVER_ENTRY rollover_tests
#include "test_rollover.c"
#include "intent_trigger.h"

static unsigned ledger_count(void){uint32_t n;memcpy(&n,ram+0x8d1fc,4);return n;}
static void ledger_count_set(unsigned n){memcpy(ram+0x8d1fc,&n,4);}
static unsigned appends;
static void ledger_append(uint32_t usage,uint32_t owner) {
    unsigned n=ledger_count();appends++;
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
enum { KW=16, UW=26, KA=29, UA=4 };
static void valid(unsigned k) { ram[rec(k)]|=1;ram[perf(k)+8]=1;p16(perf(k)+2,3340); }
static void scan(unsigned n) { while(n--){now++;board_scan_hook();board_key_process_hook();} }
static void set(unsigned k,unsigned travel,uint8_t e) { p16(rec(k)+0x1a,travel);ram[rec(k)+9]=e; }
static void own_press(unsigned k,unsigned u) { board_key_context(rec(k));board_keyboard_press_hook(u,k);board_key_context(0);ram[rec(k)+8]=1; }
static void own_release(unsigned k,unsigned u) { board_key_context(rec(k));board_keyboard_release_hook(u,k);board_key_context(0);ram[rec(k)+8]=0; }
static uint8_t *intent_cmd(uint8_t op) {
    uint8_t *q=ram+0x8115c;memset(q,0,64);q[0]=0x10;q[1]=op;q[2]=1;memcpy(q+4,"INT1",4);return q;
}
static void lift_set(uint8_t on,uint16_t speed) {
    uint8_t *q=intent_cmd(0x41);q[8]=1;p16(0x8115c+10,1000);p16(0x8115c+12,80);memset(q+14,0xff,8);
    q[22]=on;p16(0x8115c+23,speed);board_dispatch_hook();
    CHECK(last_reply[8]==0&&last_reply[9]==25&&last_reply[38]==on&&(last_reply[39]|last_reply[40]<<8)==speed);
}
static void setup(uint8_t lift_on) {
    setup_wasd();scan_model=NULL;press_model=ledger_append;release_model=ledger_remove;
    wasd_wire[5]=GP_OFF;CHECK(board_test_install(wasd_wire));
    for(unsigned k=0;k<64;k++){valid(k);set(k,0,0);ram[rec(k)+8]=0;}
    scan(100);CHECK(board_test_intent()->cycles_per_ms==480000u);
    lift_set(lift_on,0);scan(4);
}
/* A fast tap down to 1.5 mm, held, then the native key-up fires at 1.4 mm (a deep release / RT). */
static void down(unsigned k,unsigned u) { set(k,400,1);scan(1);set(k,1500,1);own_press(k,u);CHECK(held(u));set(k,1500,2);scan(3); }
static unsigned parked(void) { uint8_t *q=intent_cmd(0x40);(void)q;board_dispatch_hook();return last_reply[44]; }

static void fast_lift(void) {
    setup(1);down(KW,UW);
    set(KW,1400,11);own_release(KW,UW);CHECK(held(UW)&&parked()==1);        /* parked, still held */
    set(KW,1300,0);scan(1);CHECK(!held(UW)&&parked()==0);                    /* 100 mm/s: let go at once */
    CHECK(ledger_count()==0);
}
static void slow_lift(void) {
    setup(1);down(KW,UW);
    set(KW,1400,11);own_release(KW,UW);
    unsigned t=1400;
    for(;t>310;t-=10){set(KW,t,0);scan(1);CHECK(held(UW));}                  /* 10 mm/s: a relaxing finger */
    set(KW,300,0);scan(1);CHECK(!held(UW)&&ledger_count()==0&&parked()==0);  /* let go at the top */
}
static void slow_then_fast(void) {
    setup(1);down(KW,UW);
    set(KW,1400,11);own_release(KW,UW);
    unsigned t=1400;for(unsigned i=0;i<20;i++){t-=5;set(KW,t,0);scan(1);CHECK(held(UW));}
    t-=120;set(KW,t,0);scan(1);CHECK(!held(UW));                             /* speeds up: let go */
}
static void repress(void) {
    setup(1);down(KW,UW);
    set(KW,1400,11);own_release(KW,UW);
    for(unsigned t=1400;t>1200;t-=10){set(KW,t,0);scan(1);}
    unsigned before=appends;
    set(KW,1500,1);own_press(KW,UW);scan(1);CHECK(held(UW)&&ledger_count()==1&&parked()==0&&appends==before);   /* still the same hold */
    set(KW,1500,2);scan(2);
    set(KW,1400,11);own_release(KW,UW);set(KW,1250,0);scan(1);CHECK(!held(UW)&&ledger_count()==0);
}
static void lift_off_or_shallow(void) {
    setup(0);down(KW,UW);
    set(KW,1400,11);own_release(KW,UW);CHECK(!held(UW));                     /* lift off: native */
    setup(1);down(KW,UW);
    set(KW,250,11);own_release(KW,UW);CHECK(!held(UW));                      /* already near the top */
}
static void gate_off_releases(void) {
    setup(1);down(KW,UW);
    set(KW,1400,11);own_release(KW,UW);CHECK(held(UW));
    lift_set(0,0);set(KW,1395,0);scan(1);CHECK(!held(UW)&&ledger_count()==0); /* turning it off never strands a key */
    setup(1);down(KA,UA);
    set(KA,1400,11);own_release(KA,UA);CHECK(held(UA));
    ram[perf(KA)+8]=0;scan(1);CHECK(!held(UA));                              /* uncalibrated: let go */
}
static void slots_full(void) {
    setup(1);const unsigned k[4]={16,17,18,19},u[4]={26,8,21,23};
    for(unsigned i=0;i<4;i++)down(k[i],u[i]);
    for(unsigned i=0;i<4;i++){set(k[i],1400,11);own_release(k[i],u[i]);}
    CHECK(held(u[0])&&held(u[1])&&held(u[2])&&!held(u[3]));                  /* three parked, the fourth native */
    for(unsigned i=0;i<3;i++)set(k[i],0,0);
    scan(1);CHECK(ledger_count()==0);
}
static void record(void) {
    struct intent_config c=intent_default_config(),d;c.lift_on=1;c.lift_speed=55;
    uint8_t r[INTENT_RECORD_BYTES];intent_record_encode(c,2,r);
    CHECK(r[4]==4&&intent_record_decode(r,2,&d)&&d.lift_on==1&&d.lift_speed==55&&d.glow==1&&d.glow_bright==200);
    { struct intent_config g=c;g.glow=1|(6<<1);g.glow_bright=90;uint8_t q[INTENT_RECORD_BYTES];intent_record_encode(g,2,q);
      CHECK(intent_record_decode(q,2,&d)&&d.glow==(1|(6<<1))&&d.glow_bright==90);
      q[23]=1|(7<<1);intent_put(q+44,intent_crc32(q,44),4);CHECK(!intent_record_decode(q,2,&d));          /* no shape 7 (v4: CRC at 44) */
      intent_record_encode(g,2,q);q[4]=2;q[23]=q[24]=0;intent_put(q+28,intent_crc32(q,28),4);             /* a v0.21..v0.39 record */
      CHECK(intent_record_decode(q,2,&d)&&d.lift_on==1&&d.glow==1&&d.glow_bright==200); }
    r[4]=1;r[20]=r[21]=r[22]=r[23]=r[24]=0;intent_put(r+28,intent_crc32(r,28),4);       /* a v0.20 record */
    CHECK(intent_record_decode(r,2,&d)&&d.lift_on==0&&d.lift_speed==0);
    r[20]=1;intent_put(r+28,intent_crc32(r,28),4);CHECK(!intent_record_decode(r,2,&d));
    /* saved through 10 42 and read back after a profile reload */
    setup(1);lift_set(1,42);intent_cmd(0x42);board_dispatch_hook();CHECK(last_reply[8]==0&&last_reply[29]==1);
    lift_set(0,0);intent_cmd(0x40);board_dispatch_hook();CHECK(last_reply[29]==0);
}
int main(void) {
    fast_lift();slow_lift();slow_then_fast();repress();lift_off_or_shallow();gate_off_releases();slots_full();record();
    printf("PASS: Intent on lift: fast and slow lifts, speed-ups, re-press, gate off, uncalibrated, full slots, v1/v2 records; %u checks.\n",checks);
    return 0;
}
