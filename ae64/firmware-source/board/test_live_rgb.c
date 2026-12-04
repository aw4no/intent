/* Live lighting frames (10 50 / 10 51 "LIV1"): RAM only, no replies per row,
 * the profile's own matrix comes back after 2.5 s or before any save. */
#define main base_board_tests
#include "test_board.c"
#undef main
#include "fn_storage.h"
static uint32_t word32(unsigned a){uint32_t v;memcpy(&v,ram+a,4);return v;}

static void live_row(unsigned row,uint8_t b,uint8_t g,uint8_t r) {
    uint8_t *q=ram+0x8115c;memset(q,0,64);q[0]=0x10;q[1]=0x50;q[2]=(uint8_t)row;memcpy(q+4,"LIV1",4);
    for(unsigned c=0;c<15;c++){q[8+c*3]=b;q[9+c*3]=g;q[10+c*3]=r;}
    board_dispatch_hook();
}
int main(void) {
    base_board_tests();
    uint8_t own[MAIN_RGB_BYTES];
    ram[0x82ba8]=0;board_fn_load_hook();memcpy(own,ram+0x8cf1c,MAIN_RGB_BYTES);
    memset(last_reply,0xee,64);now=1000;
    for(unsigned row=0;row<6;row++)live_row(row,10,20,(uint8_t)(30+row));
    CHECK(last_reply[0]==0xee);                                       /* rows are never answered */
    for(unsigned row=0;row<6;row++)for(unsigned col=0;col<15;col++){
        const uint8_t *m=ram+0x8cf1c+(row*15+col)*4;CHECK(m[0]==10&&m[1]==20&&m[2]==30+row&&m[3]==0xff);
    }
    uint8_t after=ram[0x8cf1c+MAIN_RGB_BYTES];live_row(9,1,2,3);CHECK(ram[0x8cf1c+MAIN_RGB_BYTES]==after);   /* bad row: ignored */
    uint8_t *q=ram+0x8115c;memset(q,0,64);q[0]=0x10;q[1]=0x51;memcpy(q+4,"LIV1",4);board_dispatch_hook();
    CHECK(last_reply[0]==0x10&&last_reply[1]==0x51&&last_reply[8]==0&&last_reply[9]==2&&last_reply[10]==1);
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
    printf("live rgb tests passed (%u checks)\n",checks);
    return 0;
}
