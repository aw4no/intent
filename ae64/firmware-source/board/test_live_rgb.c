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
    base_board_tests();
    uint8_t own[MAIN_RGB_BYTES];
    ram[0x82ba8]=0;board_fn_load_hook();memcpy(own,ram+0x8cf1c,MAIN_RGB_BYTES);
    memset(last_reply,0xee,64);now=1000;
    for(unsigned row=0;row<5;row++)live_row(row,10,20,(uint8_t)(30+row));
    CHECK(memcmp(ram+0x8cf1c,own,MAIN_RGB_BYTES)==0);                 /* v0.36: nothing shown before the frame mark */
    live_mark=1;live_row(5,10,20,35);live_mark=0;
    CHECK(last_reply[0]==0xee);                                       /* rows are never answered */
    for(unsigned row=0;row<6;row++)for(unsigned col=0;col<15;col++){
        const uint8_t *m=ram+0x8cf1c+(row*15+col)*4;CHECK(m[0]==10&&m[1]==20&&m[2]==30+row&&m[3]==0xff);
    }
    uint8_t after=ram[0x8cf1c+MAIN_RGB_BYTES];live_row(12,1,2,3);CHECK(ram[0x8cf1c+MAIN_RGB_BYTES]==after);   /* bad row: ignored */
    uint8_t *q=ram+0x8115c;memset(q,0,64);q[0]=0x10;q[1]=0x51;memcpy(q+4,"LIV1",4);board_dispatch_hook();
    CHECK(last_reply[0]==0x10&&last_reply[1]==0x51&&last_reply[8]==0&&last_reply[9]==6&&last_reply[10]==1);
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
    now=9000;for(unsigned row=0;row<6;row++){live_mark=row==5;live_row(row,7,7,7);}live_mark=0;CHECK(ram[0x8cf1c]==7);
    memset(q,0,64);q[0]=0x10;q[1]=0x51;q[2]=1;memcpy(q+4,"LIV1",4);board_dispatch_hook();
    CHECK(last_reply[10]==0&&memcmp(ram+0x8cf1c,own,MAIN_RGB_BYTES)==0);
    /* v0.24: side LEDs, rows 6..8 (15 + 15 + 8), restored from the native strip record */
    { uint8_t strip_own[38*4];for(unsigned i=0;i<sizeof strip_own;i++)strip_own[i]=(uint8_t)(i*7);
      memcpy(ram+0x8cb1c,strip_own,sizeof strip_own);uint8_t past=ram[0x8cb1c+38*4];
      memset(ram+0x8d260,0xaa,12);
      now=30000;for(unsigned row=6;row<9;row++)live_row(row,5,6,7);
      CHECK(memcmp(ram+0x8cb1c,strip_own,sizeof strip_own)==0);        /* v0.36: still the back buffer */
      { uint32_t d0,d2;memcpy(&d0,ram+0x8d260,4);memcpy(&d2,ram+0x8d268,4);CHECK(d0==0xaaaaaaaau&&d2==0xaaaaaaaau); }   /* v0.27: no frame per row */
      live_row(1,5,6,7);
      { uint32_t d0;memcpy(&d0,ram+0x8d260,4);CHECK(d0==0xaaaaaaaau); }
      live_mark=1;live_row(8,5,6,7);live_mark=0;                        /* the frame's last row */
      { uint32_t d0,d1,d2;memcpy(&d0,ram+0x8d260,4);memcpy(&d1,ram+0x8d264,4);memcpy(&d2,ram+0x8d268,4);CHECK(d0==0&&d1==0&&d2==0); }   /* now it is shown */
      for(unsigned i=0;i<38;i++){const uint8_t *m=ram+0x8cb1c+i*4;CHECK(m[0]==5&&m[1]==6&&m[2]==7&&m[3]==0xff);}
      CHECK(ram[0x8cf1c+15*4]==5&&ram[0x8cf1c]==own[0]);                 /* row 1 came along; row 0 kept what it showed */
      CHECK(ram[0x8cb1c+38*4]==past);                                   /* the 39th..45th cells of row 8 are not written */
      memset(q,0,64);q[0]=0x10;q[1]=0x51;q[2]=1;memcpy(q+4,"LIV1",4);board_dispatch_hook();
      uint8_t want[38*4];uint32_t m0,m1;memcpy(&m0,shared_rgb_flash,4);memcpy(&m1,shared_rgb_flash+4,4);
      if(m0==0x20250508u&&m1==0x20260929u)memcpy(want,shared_rgb_flash+0x400,sizeof want);else memset(want,0,sizeof want);
      CHECK(memcmp(ram+0x8cb1c,want,sizeof want)==0);                   /* the strip's own overrides are back */
      /* a native side-LED write while streaming: LEDs handed back first */
      now=31000;live_row(6,1,1,1);memset(q,0,64);q[0]=5;q[1]=4;q[2]=1;board_dispatch_hook();
      CHECK(memcmp(ram+0x8cb1c,want,sizeof want)==0); }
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
