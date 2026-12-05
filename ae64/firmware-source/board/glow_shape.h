/* Key press glow drawn by the keyboard (v0.40), like the MG75's: white over whatever the LEDs show, brighter the
 * deeper the key, in one of seven shapes. Worked out on the keys' real positions (the rows are staggered), the
 * same geometry and weights as the Intent app's preview. SPDX-License-Identifier: MIT */
#ifndef AE64_GLOW_SHAPE_H
#define AE64_GLOW_SHAPE_H
#include <stdint.h>
/* LED cell n = row*15+col (rows 1..5): centre and width in 1/8 key units, the record column of its key
 * (the spacebar's five cells all belong to column 6) and that key's centre. Same geometry as the app. */
static const uint8_t glow_x[90]={255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,4,12,20,28,36,44,52,60,68,76,84,92,100,112,255,6,16,24,32,40,48,56,64,72,80,88,96,104,114,255,7,18,26,34,42,50,58,66,74,82,90,98,255,111,255,8,255,20,28,36,44,52,60,68,76,84,92,100,108,116,5,15,25,255,35,45,55,65,75,84,92,255,100,108,116};
static const uint8_t glow_w[90]={0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,8,8,8,8,8,8,8,8,8,8,8,8,8,16,0,12,8,8,8,8,8,8,8,8,8,8,8,8,12,0,14,8,8,8,8,8,8,8,8,8,8,8,0,18,0,16,0,8,8,8,8,8,8,8,8,8,8,8,8,8,10,10,10,0,10,10,10,10,10,8,8,0,8,8,8};
static const uint8_t glow_k[90]={255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,0,1,2,3,4,5,6,7,8,9,10,11,12,13,255,0,1,2,3,4,5,6,7,8,9,10,11,12,13,255,0,1,2,3,4,5,6,7,8,9,10,11,255,13,255,0,255,2,3,4,5,6,7,8,9,10,11,12,13,14,0,1,2,255,6,6,6,6,6,9,10,255,12,13,14};
static const uint8_t glow_kx[90]={0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,4,12,20,28,36,44,52,60,68,76,84,92,100,112,0,6,16,24,32,40,48,56,64,72,80,88,96,104,114,0,7,18,26,34,42,50,58,66,74,82,90,98,0,111,0,8,0,20,28,36,44,52,60,68,76,84,92,100,108,116,5,15,25,0,55,55,55,55,55,84,92,0,100,108,116};
#define GLOW_NONE 255u
#define GLOW_TOL8 1u                           /* a line picks a cell it passes within ~0.15 key of */
/* weights out of 256: beams fade 10 % a key, never below half; diagonals 1.4 keys a step */
static const uint8_t glow_fade_h[16]={255,230,207,186,168,151,136,128,128,128,128,128,128,128,128,128};
static const uint8_t glow_fade_d[5]={255,221,190,165,142};
static inline void glow_put(uint8_t *acc,int n,unsigned v) { if(n>=0&&v>acc[n])acc[n]=(uint8_t)(v>255u?255u:v); }
/* the cell of that row under x (1/8 key), or -1 */
static inline int glow_at(int row,int x) {
    if(row<1||row>5)return -1;
    int best=-1,bd=1<<30;
    for(int c=0;c<15;c++) {
        int n=row*15+c;if(glow_x[n]==GLOW_NONE)continue;
        int d=2*(glow_x[n]>x?glow_x[n]-x:x-glow_x[n])-glow_w[n];         /* twice the distance past the edge */
        if(d<bd){bd=d;best=n;}
    }
    return bd<=2*(int)GLOW_TOL8?best:-1;
}
/* own row, walking out from the key: dir -1 left, +1 right; i-th cell gets w[i] (or the beam fade) */
static inline void glow_side(uint8_t *acc,int row,int own,int dir,unsigned reach,const uint8_t *w,unsigned dd) {
    const int kx=glow_kx[own],kc=glow_k[own];unsigned i=0;
    /* nearest first: from the key's own cells outwards */
    int start=-1;
    for(int c=0;c<15;c++){int n=row*15+c;if(glow_x[n]!=GLOW_NONE&&glow_k[n]==kc){start=c;if(dir<0)break;}}
    for(int c=start+dir;c>=0&&c<15&&i<reach;c+=dir) {
        int n=row*15+c;if(glow_x[n]==GLOW_NONE||glow_k[n]==kc)continue;
        if(dir<0?glow_x[n]>=kx:glow_x[n]<=kx)continue;
        glow_put(acc,n,dd*(w?w[i]:glow_fade_h[i+1<16?i+1:15])>>8);i++;
    }
}
static inline void glow_column(uint8_t *acc,int row,int kx,unsigned reach,const uint8_t *w,unsigned dd) {
    for(unsigned d=1;d<=reach;d++) {
        unsigned v=dd*(w?w[d-1]:glow_fade_h[d])>>8;
        /* the column follows the keys' stagger, a quarter key to the right per row down (Q, A, Z, Alt) */
        glow_put(acc,glow_at(row-(int)d,kx-2*(int)d),v);glow_put(acc,glow_at(row+(int)d,kx+2*(int)d),v);
    }
}
static inline void glow_diag(uint8_t *acc,int row,int kx,unsigned dd) {
    for(int d=1;d<=4;d++) {
        unsigned v=dd*glow_fade_d[d]>>8;
        for(int s=-1;s<=1;s+=2) { glow_put(acc,glow_at(row-d,kx+s*d*8-2*d),v);glow_put(acc,glow_at(row+d,kx+s*d*8+2*d),v); }
    }
}
/* one pressed key: own = any of its cells, dd = its glow (0..255) */
static inline void glow_shape(uint8_t *acc,unsigned shape,int row,int own,unsigned dd) {
    static const uint8_t plus1[1]={218},plus2[2]={218,166};
    const int kx=glow_kx[own],kc=glow_k[own];
    for(int c=0;c<15;c++){int n=row*15+c;if(glow_x[n]!=GLOW_NONE&&glow_k[n]==kc)glow_put(acc,n,dd);}
    switch(shape) {
    case 1: glow_side(acc,row,own,-1,1,plus1,dd);glow_side(acc,row,own,1,1,plus1,dd);glow_column(acc,row,kx,1,plus1,dd);break;
    case 2: glow_side(acc,row,own,-1,2,plus2,dd);glow_side(acc,row,own,1,2,plus2,dd);glow_column(acc,row,kx,2,plus2,dd);break;
    case 3: case 5:
        glow_side(acc,row,own,-1,15,0,dd);glow_side(acc,row,own,1,15,0,dd);glow_column(acc,row,kx,4,0,dd);
        if(shape==5)glow_diag(acc,row,kx,dd);
        break;
    case 4: glow_diag(acc,row,kx,dd);break;
    case 6: {                                   /* four beams to the board's corners */
        static const int8_t cy[4]={1,1,5,5};static const uint8_t cx[4]={0,120,0,120};
        for(unsigned i=0;i<4;i++) {
            if(cy[i]==row) { glow_side(acc,row,own,cx[i]<kx?-1:1,15,0,dd);continue; }
            int step=cy[i]>row?1:-1,d=1;
            for(int r=row+step;step>0?r<=cy[i]:r>=cy[i];r+=step,d++) {
                int x=kx+((int)cx[i]-kx)*(r-row)/(cy[i]-row);
                glow_put(acc,glow_at(r,x),dd*glow_fade_d[d<5?d:4]>>8);
            }
        }
        break; }
    default: break;
    }
}
#endif
