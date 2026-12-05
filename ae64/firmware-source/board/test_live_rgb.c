/* Live lighting frames (10 50 / 10 51 "LIV1"): RAM only, no replies per row,
 * the profile's own matrix comes back after 2.5 s or before any save. */
#define main base_board_tests
#include "test_board.c"
#undef main
#include "fn_storage.h"
static uint32_t word32(unsigned a){uint32_t v;memcpy(&v,ram+a,4);return v;}

static uint8_t live_mark;
static void live_row(unsigned row,uint8_t b,uint8_t g,uint8_t r) {
    uint8_t *q=ram+0x8115c;memset(q,0,64);q[0]=0x10;q[1]=0x50;q[2]=(uint8_t)row;q[3]=live_mark;memcpy(q+4,"LIV1",4);
    for(unsigned c=0;c<15;c++){q[8+c*3]=b;q[9+c*3]=g;q[10+c*3]=r;}
    board_dispatch_hook();
}
int main(void) {
    base_board_tests();for(unsigned k=0;k<64;k++){ram[rec(k)+0x1a]=0;ram[rec(k)+0x1b]=0;}   /* keys at rest */
    uint8_t own[MAIN_RGB_BYTES];
    ram[0x82ba8]=0;board_fn_load_hook();memcpy(own,ram+0x8cf1c,MAIN_RGB_BYTES);
    memset(last_reply,0xee,64);now=1000;
    for(unsigned row=0;row<6;row++)live_row(row,10,20,(uint8_t)(30+row));
    CHECK(last_reply[0]==0xee);                                       /* rows are never answered */
    for(unsigned row=0;row<6;row++)for(unsigned col=0;col<15;col++){
        const uint8_t *m=ram+0x8cf1c+(row*15+col)*4;CHECK(m[0]==10&&m[1]==20&&m[2]==30+row&&m[3]==0xff);
    }
    /* v0.43: streaming, the rendered frame is the studio's whatever the keyboard's own effect drew (the fixture: 5a) */
    board_fn_render_hook();
    for(unsigned row=1;row<6;row++)for(unsigned col=0;col<15;col++)CHECK(word32(0x8d084+(row*15+col)*4)==(0xff000000u|(uint32_t)(30+row)<<16|20u<<8|10u));
    for(unsigned col=0;col<15;col++)CHECK(word32(0x8d084+col*4)==0xff000000u);   /* v0.44: row 0 isn't streamed: dark, not the keyboard's own */
    uint8_t after=ram[0x8cf1c+MAIN_RGB_BYTES];live_row(12,1,2,3);CHECK(ram[0x8cf1c+MAIN_RGB_BYTES]==after);   /* bad row: ignored */
    uint8_t *q=ram+0x8115c;memset(q,0,64);q[0]=0x10;q[1]=0x51;memcpy(q+4,"LIV1",4);board_dispatch_hook();
    CHECK(last_reply[0]==0x10&&last_reply[1]==0x51&&last_reply[8]==0&&last_reply[9]==7&&last_reply[10]==1);
    now=1000+2400;board_schedule_hook();
    CHECK(ram[0x8cf1c]==10);                                          /* still live at 2.4 s */
    now=1000+2600;board_schedule_hook();
    CHECK(memcmp(ram+0x8cf1c,own,MAIN_RGB_BYTES)==0);                 /* own colors back */
    board_dispatch_hook();CHECK(last_reply[10]==0);
    /* a save while streaming writes the profile's own colors, not the frame */
    now=5000;for(unsigned row=0;row<6;row++)live_row(row,99,99,99);
    board_fn_save_hook();
    CHECK(memcmp(ram+0x8cf1c,own,MAIN_RGB_BYTES)==0);
    /* 10 51 01: the app says it stopped, own colors come back at once */
    now=9000;for(unsigned row=0;row<6;row++)live_row(row,7,7,7);CHECK(ram[0x8cf1c]==7);
    memset(q,0,64);q[0]=0x10;q[1]=0x51;q[2]=1;memcpy(q+4,"LIV1",4);board_dispatch_hook();
    CHECK(last_reply[10]==0&&memcmp(ram+0x8cf1c,own,MAIN_RGB_BYTES)==0);
    /* v0.24: side LEDs, rows 6..8 (15 + 15 + 8), restored from the native strip record */
    { uint8_t strip_own[38*4];for(unsigned i=0;i<sizeof strip_own;i++)strip_own[i]=(uint8_t)(i*7);
      memcpy(ram+0x8cb1c,strip_own,sizeof strip_own);uint8_t past=ram[0x8cb1c+38*4];
      memset(ram+0x8d260,0xaa,12);
      now=30000;for(unsigned row=6;row<9;row++)live_row(row,5,6,7);
      for(unsigned i=0;i<38;i++){const uint8_t *m=ram+0x8cb1c+i*4;CHECK(m[0]==5&&m[1]==6&&m[2]==7&&m[3]==0xff);}
      { uint32_t d0,d1,d2;memcpy(&d0,ram+0x8d260,4);memcpy(&d1,ram+0x8d264,4);memcpy(&d2,ram+0x8d268,4);
        CHECK(d0==30000u+25u&&d1==30000u+25u&&d2==30000u+25u); }       /* v0.37: the redraw waits for the frame's mark */
      now=30004;live_row(1,5,6,7);
      { uint32_t d0;memcpy(&d0,ram+0x8d260,4);CHECK(d0==30004u+25u); }
      live_mark=1;live_row(8,5,6,7);live_mark=0;                        /* the frame's last row */
      { uint32_t d0,d1,d2;memcpy(&d0,ram+0x8d260,4);memcpy(&d1,ram+0x8d264,4);memcpy(&d2,ram+0x8d268,4);CHECK(d0==0&&d1==0&&d2==0); }   /* now it is shown */
      CHECK(ram[0x8cb1c+38*4]==past);                                   /* the 39th..45th cells of row 8 are not written */
      memset(q,0,64);q[0]=0x10;q[1]=0x51;q[2]=1;memcpy(q+4,"LIV1",4);board_dispatch_hook();
      uint8_t want[38*4];uint32_t m0,m1;memcpy(&m0,shared_rgb_flash,4);memcpy(&m1,shared_rgb_flash+4,4);
      if(m0==0x20250508u&&m1==0x20260929u)memcpy(want,shared_rgb_flash+0x400,sizeof want);else memset(want,0,sizeof want);
      CHECK(memcmp(ram+0x8cb1c,want,sizeof want)==0);                   /* the strip's own overrides are back */
      /* a native side-LED write while streaming: LEDs handed back first */
      now=31000;live_row(6,1,1,1);memset(q,0,64);q[0]=5;q[1]=4;q[2]=1;board_dispatch_hook();
      CHECK(memcmp(ram+0x8cb1c,want,sizeof want)==0); }
    /* v0.40 key press glow, drawn by the keyboard: A at 2.5 mm, shape X = Shift, X, Ctrl (and Esc, 4, Tab, W, space) */
    { unsigned ka=29,r=rec(ka);                                     /* A: row 3, column 1 */
      ram[r]=(uint8_t)((ram[r]|1u)&~8u);ram[0x865cc+3*0xd2+1*10+8]=1;
      ram[r+0x1a]=(uint8_t)2500;ram[r+0x1b]=(uint8_t)(2500>>8);
      uint8_t *g=ram+0x8115c;memset(g,0,64);g[0]=0x10;g[1]=0x53;g[2]=1;memcpy(g+4,"LIV1",4);g[8]=1|(4<<1);g[9]=255;board_dispatch_hook();
      CHECK(last_reply[8]==0&&last_reply[9]==(1|(4<<1))&&last_reply[10]==255);
      ram[0x82b9d]=0;memset(ram+0x8d2d0,0,4);board_fn_render_hook();
      const unsigned lit[]={3*15+1,4*15+0,4*15+3,5*15+0,5*15+4,2*15+2,2*15+0,1*15+3},dark[]={4*15+2,2*15+1,3*15+2,3*15+0,1*15+0};
      for(unsigned i=0;i<sizeof lit/sizeof *lit;i++)CHECK((word32(0x8d084+lit[i]*4)&0xffu)>0x80u);   /* the fixture's effect is 5a */
      for(unsigned i=0;i<sizeof dark/sizeof *dark;i++)CHECK(word32(0x8d084+dark[i]*4)==0x5a5a5a5au);
      CHECK((word32(0x8d084+(3*15+1)*4)&0xffu)>=200u);              /* the key itself: 85 % white */
      /* off: nothing drawn; a bad shape is refused */
      memset(g,0,64);g[0]=0x10;g[1]=0x53;g[2]=1;memcpy(g+4,"LIV1",4);g[8]=0;g[9]=200;board_dispatch_hook();
      board_fn_render_hook();CHECK(word32(0x8d084+(3*15+1)*4)==0x5a5a5a5au);
      memset(g,0,64);g[0]=0x10;g[1]=0x53;g[2]=1;memcpy(g+4,"LIV1",4);g[8]=1|(7<<1);g[9]=200;board_dispatch_hook();CHECK(last_reply[8]!=0);
      ram[r+0x1a]=0;ram[r+0x1b]=0;
      /* big plus from Q goes down the stagger: A, Z, Alt (not Shift); up: 1 */
      unsigned q=15,rq=rec(q);ram[rq]=(uint8_t)((ram[rq]|1u)&~8u);ram[0x865cc+2*0xd2+1*10+8]=1;ram[rq+0x1a]=(uint8_t)2500;ram[rq+0x1b]=(uint8_t)(2500>>8);
      memset(g,0,64);g[0]=0x10;g[1]=0x53;g[2]=1;memcpy(g+4,"LIV1",4);g[8]=1|(2<<1);g[9]=255;board_dispatch_hook();CHECK(last_reply[8]==0);
      board_fn_render_hook();
      const unsigned qlit[]={2*15+1,3*15+1,4*15+2,1*15+1,2*15+0,2*15+2},qdark[]={4*15+0,5*15+1,3*15+0,3*15+2};
      for(unsigned i=0;i<sizeof qlit/sizeof *qlit;i++)CHECK((word32(0x8d084+qlit[i]*4)&0xffu)>0x80u);
      for(unsigned i=0;i<sizeof qdark/sizeof *qdark;i++)CHECK(word32(0x8d084+qdark[i]*4)==0x5a5a5a5au);
      ram[rq+0x1a]=0;ram[rq+0x1b]=0;
      /* a key reading 0.25 mm untouched draws nothing */
      ram[rq+0x1a]=250;ram[rq+0x1b]=0;board_fn_render_hook();for(unsigned n=15;n<90;n++)CHECK(word32(0x8d084+n*4)==0x5a5a5a5au);
      ram[rq+0x1a]=0x71;ram[rq+0x1b]=0x17;board_fn_render_hook();for(unsigned n=15;n<90;n++)CHECK(word32(0x8d084+n*4)==0x5a5a5a5au);   /* 6000+: no reading */
      ram[rq+0x1a]=0;ram[rq+0x1b]=0; }
    /* aw4no egg: a w 4 n o (a repeated report of the same press is fine) */
    const uint8_t word[]={0x04,0x04,0x1a,0x21,0x11,0x12};
    now=20000;for(unsigned i=0;i<sizeof word;i++)board_keyboard_press_hook(word[i],0);
    now=20000+75*15;board_fn_render_hook();                       /* step 15: the A sits at columns 0..2 */
    CHECK(word32(0x8d084)==0xff000000u);                            /* row 0 stays black */
    CHECK(word32(0x8d084+(1*15+0)*4)==0xff000000u);                  /* A column 0, top row: off */
    CHECK(word32(0x8d084+(2*15+0)*4)!=0xff000000u);                  /* A column 0, row 2: lit */
    CHECK(word32(0x8d084+(1*15+1)*4)==0xffffffffu);                  /* A middle top: chrome white */
    CHECK(word32(0x8d084+(5*15+3)*4)==0xff000000u);                  /* gap after A */
    now=20000+75*40;board_fn_render_hook();
    CHECK(word32(0x8d084)==0x5a5a5a5au);                            /* over: the effect is back */
    /* a wrong letter resets it */
    const uint8_t miss[]={0x04,0x1a,0x05,0x21,0x11,0x12};
    for(unsigned i=0;i<sizeof miss;i++)board_keyboard_press_hook(miss[i],0);
    now+=200;board_fn_render_hook();
    CHECK(word32(0x8d084)==0x5a5a5a5au&&word32(0x8d084+(2*15)*4)==0x5a5a5a5au);
    /* v0.34 event trace: off by default, follows one key's record, drains through 10 52 */
    { uint8_t *t=ram+0x8115c;
      memset(t,0,64);t[0]=0x10;t[1]=0x52;t[2]=0xfe;board_dispatch_hook();CHECK(last_reply[1]==0x52&&last_reply[8]==0xff&&last_reply[7]==0);
      memset(t,0,64);t[0]=0x10;t[1]=0x52;t[2]=3;board_dispatch_hook();CHECK(last_reply[8]==3);
      unsigned r=rec(3);ram[r+9]=5;ram[r+8]=1;board_scan_hook();ram[r+9]=2;board_key_process_hook();ram[r+9]=11;ram[r+8]=0;board_scan_hook();
      memset(t,0,64);t[0]=0x10;t[1]=0x52;t[2]=0xfe;board_dispatch_hook();
      CHECK(last_reply[7]>=3);
      bool saw5=false,saw11=false;for(unsigned n=0;n<last_reply[7];n++){const uint8_t *o=last_reply+10+n*6;if(o[2]==1&&o[3]==5)saw5=true;if(o[2]==1&&o[3]==11)saw11=true;}
      CHECK(saw5&&saw11);
      memset(t,0,64);t[0]=0x10;t[1]=0x52;t[2]=0xfe;board_dispatch_hook();CHECK(last_reply[7]==0);     /* drained */
      memset(t,0,64);t[0]=0x10;t[1]=0x52;t[2]=0xff;board_dispatch_hook();CHECK(last_reply[8]==0xff); }
    printf("live rgb tests passed (%u checks)\n",checks);
    return 0;
}
