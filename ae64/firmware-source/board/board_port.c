/* Original experimental AE64 Pro v0.1.0.0 patch. SPDX-License-Identifier: MIT
 * Stock addresses/layouts are static RE evidence, not hardware validation.
 */
#include "board_port.h"
#include "default_profile.h"
#include "fn_storage.h"
#include "gp_storage.h"
#include "keyboard_policy.h"
#ifdef AE64_HOST_TEST
/* Pre-existing harnesses drive presses with synthetic travel; they opt in. */
#define INTENT_DEFAULT_ENABLED 0
#endif
#include "intent_trigger.h"
#include "glow_shape.h"

#define RECORD_BASE UINT32_C(0x82bb8)
#define PERFORMANCE_BASE UINT32_C(0x865cc)
#define STOCK_FLAGS UINT32_C(0x8d2d0)
#define MAIN_RGB_MATRIX UINT32_C(0x8cf1c)
#define STRIP_RGB_MATRIX UINT32_C(0x8cb1c)     /* Decorative1: the 38 side LEDs' override array (descriptor 0x8003C054 + 8) */
#define STRIP_LEDS 38u
#define SHARED_RGB_FLASH UINT32_C(0x800a2000)
#define KEYBOARD_REPORT_FLAGS UINT32_C(0x8081c)
#define GP UINT32_C(0x80b00)
#define XUSB_IN 0x85u
#define XUSB_OUT 0x05u
#define MS_VENDOR 0x20u
#define CONFIG_LENGTH 131u
#define USB_COMMAND 0x140u
#define USB_STATUS 0x144u
#define USB_INTERRUPTS 0x148u
#define USB_PRIME 0x1b0u
#define USB_FLUSH 0x1b4u
#define USB_ENDPOINT_STATUS 0x1b8u
#define USB_SOF (1u<<7)
#define USB_VENDOR_IN (1u<<19)
#define NATIVE_USB_STATE UINT32_C(0x80584)
static const uint8_t row_lengths[5]={14,14,13,14,9};
/* Physical-key order from pinned 03:05 layout table at payload 0x1A734.
 * The bottom three sensor rows contain holes; logical indices remain 0..63. */
static const uint8_t matrix_columns[5][14]={
    {0,1,2,3,4,5,6,7,8,9,10,11,12,13},
    {0,1,2,3,4,5,6,7,8,9,10,11,12,13},
    {0,1,2,3,4,5,6,7,8,9,10,11,13},
    {0,2,3,4,5,6,7,8,9,10,11,12,13,14},
    {0,1,2,6,9,10,12,13,14}
};
static const struct ae64_xusb_config usb_config={3,XUSB_IN,XUSB_OUT,1,1,MS_VENDOR};

struct board_state {
    struct gp_vendor_context vendor;
    struct gp_physical_config mapping;
    struct gp_physical_context physical;
    struct ae64_xusb xusb;
    struct gp_report report;
    uint16_t travel[64], maximum[64];
    uint64_t bound_keys,previous_suppression;
    struct stock_interface interface;
    struct stock_endpoint endpoint_in,endpoint_out;
    uint8_t configuration[CONFIG_LENGTH], other[CONFIG_LENGTH];
    uint8_t os_string[18],compatible[40];
    uint8_t device_descriptor[18];
    uint8_t reply[64];
    /* HPM endpoint storage remains live through asynchronous completion. */
    _Alignas(64) uint8_t out[64];
    uint32_t last_submit,last_keyboard_refresh,physical_generation;
    uintptr_t usb_base;
    uint32_t usb_revision,usb_requested_at,usb_phase_at,usb_interrupt_mask;
    uint8_t usb_phase;
    uint8_t usb_native_status;
    uint8_t profile;
    uint8_t key_context,fn_display_layer;
    uint8_t fn_origin[64];
    bool fn_tracking;
    bool profile_valid;
    bool usb_enabled,usb_target,usb_preference_enabled;
    bool initialized,suspended,out_armed;
    void (*original_event)(uint8_t,uint8_t);
};
static struct board_state state;
static struct fn_rgb_context fn_protocol;
static struct fn_storage fn_colors;
static bool fn_save_ok;
static uint8_t main_rgb_loaded_profile;
/* Intent Trigger state lives outside board_state: board_state is asserted
 * against the whole reservation and only ~144 B of it remain free. */
static struct intent_state intent;
static struct intent_ultra ultra;                   /* v0.45 Ultraclick */
/* Intent on lift (v0.21): 24 B in the 32 B the board state's alignment leaves
 * at the start of the reservation (memory.ld places .bss.front first). */
static struct intent_lift lift __attribute__((section(".bss.front")));
static struct { uint8_t v,bright; } glow;          /* v0.40 key press glow; set from the Intent record at load */
/* Last own press that reached the keyboard: where it fired and how fast the
 * key was moving, so the host can show real numbers while tuning. */
static struct { uint8_t seq,key,kind,age; uint16_t travel,speed; } intent_last;
/* Live lighting (v0.19, command 10 50 "LIV1"): the Intent app streams a frame
 * into the Main RGB matrix in RAM (B,G,R,FF per cell), never into flash. With
 * no frame for 2.5 s the profile's own matrix is reloaded and the keyboard's
 * own effect is back. 4 B: the patch reservation has only 12 B left. */
/* live: low 16 bits of the tick of the last row (0 = not live). The schedule
 * hook looks every tick, so a 16-bit clock (65 s) is plenty for 2.5 s. */
/* v0.34: native event trace for one key (read-only; the app's "Event trace" in Live Test). Each entry: when
 * (1/64 ms, wraps every second), what (1 scanner/processor state, 2 press call, 3 release call) and four bytes.
 * It changes nothing the keyboard does: it is how the native key pipeline gets measured before Intent takes
 * over the press decision. */
#define TRACE_N 16u                    /* v0.45: was 30; the app drains 9 per reply */
static struct { uint8_t key,head,len,last9,last8,lastf,lost,pad; struct { uint16_t t;uint8_t what,a,b,c; } e[TRACE_N]; } trace;
static uint16_t live_at;
#define LIVE_TIMEOUT_MS 2500u
#define LIVE_HOLD_MS 25u
#define GLOW_START_UM 300u
/* aw4no easter egg (v0.20): typing a-w-4-n-o plays a chrome AW4NO billboard
 * over black, drawn over whatever effect runs, then that effect carries on.
 * 16 bits (the reservation is full): bits 13-15 letters matched, bits 0-12
 * the tick the billboard started (0 = idle). The 8 s clock outlasts the 3 s
 * billboard; the schedule hook ends it in time even with the LEDs off. */
static uint16_t egg;
#define EGG_TICK 0x1fffu
#define EGG_SHIFT 13
static uint32_t cycle_now(void);
static bool intent_record_saved(uint8_t profile);
static void gp_load_current(void);
static void mapping_changed(void);
static void keyboard_policy_update(void);
static bool install(void *,const struct gp_physical_config *,uint8_t,const uint8_t[GP_WIRE_BYTES]);
static uint64_t keyboard_suppression(void);
static void fn_transition(void);
static void fn_reconcile(void);
static void live_stop(void);
static void egg_expire(void);
static bool save_profile(const uint8_t *,uint32_t,bool,uint32_t);
#ifndef AE64_HOST_TEST
_Static_assert(sizeof(struct stock_interface)==28,"Stock RV32 interface ABI");
_Static_assert(sizeof(struct stock_endpoint)==8,"Stock RV32 endpoint ABI");
_Static_assert(sizeof(struct board_state)<=4096,"Reserved state memory");
#endif

static uint8_t load8(uintptr_t a) { return *(volatile uint8_t *)RAM(a); }
static uint16_t load16(uintptr_t a) { return *(volatile uint16_t *)RAM(a); }
static uint32_t load32(uintptr_t a) { return *(volatile uint32_t *)RAM(a); }
static void store16(uintptr_t a,uint16_t v) { *(volatile uint16_t *)RAM(a)=v; }
static void store8(uintptr_t a,uint8_t v) { *(volatile uint8_t *)RAM(a)=v; }
static void store32(uintptr_t a,uint32_t v) { *(volatile uint32_t *)RAM(a)=v; }
static void copy(void *dst,const void *src,size_t n) {
    uint8_t *d=dst;const uint8_t *s=src;while(n--)*d++=*s++;
}
static void clear(void *dst,size_t n) { uint8_t *d=dst;while(n--)*d++=0; }
static void reset_physical(void) {
    state.physical_generation++;
    gp_physical_reset(&state.physical);state.report=(struct gp_report){0};
}
static bool xbox_active(void) { return state.usb_enabled && state.usb_phase==0; }
static void usb_persona(bool enabled) {
    state.usb_enabled=enabled;
    state.previous_suppression=0;
    /* Keep stock VID/PID/strings and distinguish Windows OS-descriptor caches. */
    copy(state.device_descriptor,RAM(0x80374),18);
    state.device_descriptor[12]=enabled?13:14;state.device_descriptor[13]=1;
    ae64_xusb_ms_compatible_id(&usb_config,state.compatible);
    if(!enabled) { clear(state.compatible,40);state.compatible[0]=16;state.compatible[5]=1;state.compatible[6]=4; }
}
static void usb_switch_tick(uint32_t now) {
    if(state.usb_phase==1) {
        /* Replies are queued by stock_vendor_reply, then submitted asynchronously
         * on EP3. Never unplug the ACK while it is queued or owned by USB DMA. */
        if((uint32_t)(now-state.usb_requested_at)>1500) {
            state.usb_target=state.usb_enabled;state.usb_phase=0;return;
        }
        if((uint32_t)(now-state.usb_requested_at)<30 ||
           load8(0x8d2b0)!=load8(0x8d2b1) ||
           ((load32(state.usb_base+USB_PRIME)|load32(state.usb_base+USB_ENDPOINT_STATUS))&USB_VENDOR_IN))return;
        /* HPM DCD disconnect sequence: first bring the PHY to full speed.
         * SOF is checked on later scheduler passes, with a bounded fallback. */
        store32(state.usb_base+USB_COMMAND,load32(state.usb_base+USB_COMMAND)&~1u);
        store32(state.usb_base+USB_COMMAND,load32(state.usb_base+USB_COMMAND)|1u);
        store32(state.usb_base+USB_STATUS,USB_SOF);
        state.usb_phase=3;state.usb_phase_at=now;
    } else if(state.usb_phase==3) {
        if(!(load32(state.usb_base+USB_STATUS)&USB_SOF) && (uint32_t)(now-state.usb_phase_at)<20)return;
        state.usb_interrupt_mask=load32(state.usb_base+USB_INTERRUPTS);
        /* Native keyboard/vendor writers require state 3. Stop new priming
         * while all endpoints are being flushed, without invoking reset twice. */
        state.usb_native_status=load8(NATIVE_USB_STATE);store8(NATIVE_USB_STATE,1);
        store32(state.usb_base+USB_INTERRUPTS,0);
        store32(state.usb_base+USB_COMMAND,load32(state.usb_base+USB_COMMAND)&~1u);
        state.suspended=true;
        store32(state.usb_base+USB_FLUSH,UINT32_MAX);
        state.usb_phase=2;state.usb_phase_at=now;
        /* Do not clear/reuse asynchronous transfer buffers here. Native host
         * bus-reset cleanup quiesces endpoints before event() releases them. */
    } else if(state.usb_phase==2 && (uint32_t)(now-state.usb_phase_at)>=250) {
        /* EP0 can own the descriptor buffers too. Only mutate them after all
         * endpoint DMA is quiescent. Failed flushes retain the old persona. */
        uint32_t active=load32(state.usb_base+USB_FLUSH)|load32(state.usb_base+USB_PRIME)|load32(state.usb_base+USB_ENDPOINT_STATUS);
        if(active && (uint32_t)(now-state.usb_phase_at)<1000)return;
        if(active) { state.usb_target=state.usb_enabled;store8(NATIVE_USB_STATE,state.usb_native_status); }
        else usb_persona(state.usb_target);
        state.usb_phase=0;
        store32(state.usb_base+USB_INTERRUPTS,state.usb_interrupt_mask);
        store32(state.usb_base+USB_COMMAND,load32(state.usb_base+USB_COMMAND)|1u);
    }
}
static void usb_put32(uint8_t *p,uint32_t v) { for(unsigned i=0;i<4;i++)p[i]=(uint8_t)(v>>(8*i)); }
static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24; }
static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0]|p[1]<<8); }
static void put16(uint8_t *p,uint16_t v) { p[0]=(uint8_t)v;p[1]=(uint8_t)(v>>8); }
static bool usb_switch_request(const uint8_t *q,uint8_t *r,uint32_t now) {
    if(q[0]!=0x10 || (q[1]!=0x26 && q[1]!=0x27) ||
       q[4]!='A'||q[5]!='G'||q[6]!='P'||q[7]!='1')return false;
    clear(r,64);copy(r,q,8);uint8_t status=GP_VENDOR_OK;
    if(q[2]!=1||q[8]||q[9]!=(q[1]==0x26?0:10))status=GP_VENDOR_FORMAT;
    else if(q[1]==0x27) {
        if(get32(q+10)!=0x0030000au||q[14]>1||q[15])status=GP_VENDOR_FORMAT;
        else if(get32(q+16)!=state.usb_revision||state.usb_phase)status=GP_VENDOR_CONFLICT;
        else {
            if(state.vendor.staging_active && (uint32_t)(now-state.vendor.last_activity_ms)>GP_TRANSACTION_TIMEOUT_MS)state.vendor.staging_active=false;
            if(fn_protocol.active && (uint32_t)(now-fn_protocol.last_activity)>GP_TRANSACTION_TIMEOUT_MS)fn_protocol.active=false;
            if(state.vendor.staging_active||fn_protocol.active)status=GP_VENDOR_CONFLICT;
            else if(state.usb_enabled!=(bool)q[14] || state.usb_preference_enabled!=(bool)q[14]) {
                if(!state.initialized||!state.profile_valid||state.profile!=load8(0x82ba8))status=GP_VENDOR_CONFLICT;
                else if(!save_profile(state.vendor.active,state.vendor.revision,(bool)q[14],state.usb_revision+1u))status=GP_VENDOR_STORAGE;
                else {
                    state.usb_preference_enabled=state.usb_target=(bool)q[14];state.usb_revision++;
                    state.usb_requested_at=stock_tick();state.usb_phase=1;
                    reset_physical();
                }
            }
        }
    }
    r[8]=status;
    if(!status) {
        r[9]=12;usb_put32(r+10,0x0030000au);r[14]=1;r[15]=state.usb_enabled;
        r[16]=state.usb_target;r[17]=state.usb_phase==3?1:state.usb_phase;usb_put32(r+18,state.usb_revision);
    }
    return true;
}
/* 10 40 = read, 10 41 = write Intent Trigger settings (RAM only, magic INT1).
 * Write payload: [8] enabled 0/1, [9] 0, [10..11] deep point um,
 * [12..13] deliberate speed um/ms, [14..21] 64-bit key mask (bit = logical key).
 * Reply: [8] status, [9] 20, [10] enabled, [11] clock calibrated,
 * [12..13] deep, [14..15] speed, [16..23] mask, [24..27] cycles/ms, [28] pending,
 * [29] RAM settings match this profile's flash record, [30] profile,
 * [31] last-press sequence, [32] key, [33] kind, [34..35] fired at um, [36..37] speed um/ms.
 * 10 42 = save RAM settings to the active profile (skipped when already saved). */
static bool intent_request(const uint8_t *q,uint8_t *r) {
    if(q[0]!=0x10 || q[1]<0x40 || q[1]>0x42 ||
       q[4]!='I'||q[5]!='N'||q[6]!='T'||q[7]!='1')return false;
    clear(r,64);copy(r,q,8);uint8_t status=GP_VENDOR_OK;
    if(q[2]!=1||q[3])status=GP_VENDOR_FORMAT;
    else if(q[1]==0x41) {
        uint16_t deep=get16(q+10),speed=get16(q+12),lift_speed=get16(q+23),upoint=get16(q+25);
        uint64_t mask=(uint64_t)get32(q+14)|(uint64_t)get32(q+18)<<32;
        uint64_t umask=(uint64_t)get32(q+27)|(uint64_t)get32(q+31)<<32;     /* v0.45: Ultraclick point and its keys */
        if(q[9]||!intent_config_valid(q[8],deep,speed)||!intent_lift_valid(q[22],lift_speed)||!intent_ultra_valid(upoint))status=GP_VENDOR_FORMAT;
        else {
            uint32_t saved=irq_lock();
            intent.enabled=q[8];intent.deep_um=deep;intent.speed=speed;intent.key_mask=mask;
            lift.on=q[22];lift.speed=lift_speed;                 /* v0.21: [22] lift on, [23..24] lift speed (0 = press speed) */
            ultra.point=upoint;ultra.mask=umask;                 /* v0.45: an early key stays held until it lets go */
            irq_unlock(saved);
        }
    } else if(q[1]==0x42) {
        /* Same serialized path as the Xbox USB preference: native save of the
         * active profile, then every trailer including this record. */
        uint32_t now=stock_tick();
        if(state.vendor.staging_active && (uint32_t)(now-state.vendor.last_activity_ms)>GP_TRANSACTION_TIMEOUT_MS)state.vendor.staging_active=false;
        if(fn_protocol.active && (uint32_t)(now-fn_protocol.last_activity)>GP_TRANSACTION_TIMEOUT_MS)fn_protocol.active=false;
        if(!state.initialized||!state.profile_valid||state.profile!=load8(0x82ba8)||state.usb_phase||
           state.vendor.staging_active||fn_protocol.active)status=GP_VENDOR_CONFLICT;
        else if(!intent_record_saved(state.profile)) {
            /* v0.28: the answer is about the Intent record. One of the other trailers (controller, Fn colours,
             * per-profile RGB) failing its check made every Intent save report a failure even though the
             * Intent settings were written; that is reported only when the Intent record itself didn't stick. */
            save_profile(state.vendor.active,state.vendor.revision,state.usb_preference_enabled,state.usb_revision);
            if(!intent_record_saved(state.profile))status=GP_VENDOR_STORAGE;
        }
    }
    r[8]=status;
    if(!status) {
        unsigned pending=0;for(unsigned i=0;i<INTENT_SLOTS;i++)pending+=intent_slot_used(intent.slot[i]);
        r[9]=25;r[10]=intent.enabled;r[11]=intent.cycles_per_ms!=0;
        put16(r+12,intent.deep_um);put16(r+14,intent.speed);
        usb_put32(r+16,(uint32_t)intent.key_mask);usb_put32(r+20,(uint32_t)(intent.key_mask>>32));
        usb_put32(r+24,intent.cycles_per_ms);r[28]=(uint8_t)pending;
        r[29]=state.profile_valid&&intent_record_saved(state.profile);r[30]=state.profile;
        r[31]=intent_last.seq;r[32]=intent_last.key;r[33]=intent_last.kind;
        put16(r+34,intent_last.travel);put16(r+36,intent_last.speed);
        r[38]=lift.on;put16(r+39,lift.speed);put16(r+41,lift.last);r[43]=lift.seq;   /* v0.21: lift, last measured lift speed */
        unsigned parked=0;for(unsigned i=0;i<INTENT_LIFT_SLOTS;i++)parked+=lift.slot[i].key!=INTENT_NONE;r[44]=(uint8_t)parked;
        r[45]=intent_last.age;                                  /* v0.23: quarter-ms from the actuation point to firing (255 = n/a) */
        put16(r+46,ultra.point);                                /* v0.45 (r[9] 25): Ultraclick point (0 off), its keys, keys held early */
        usb_put32(r+48,(uint32_t)ultra.mask);usb_put32(r+52,(uint32_t)(ultra.mask>>32));
        { unsigned n=0;for(unsigned k=0;k<64;k++)n+=(unsigned)((ultra.early>>k)&1u);r[56]=(uint8_t)n; }
    }
    return true;
}
static const uint8_t *fn_image(uint8_t profile) { return RAM(fn_storage_address(profile)); }
static void fn_load_current(void) {
    uint8_t profile=load8(0x82ba8);
    if(profile<4)fn_storage_decode(&fn_colors,profile,fn_image(profile));
    else fn_colors.loaded=false;
}
static void fn_ensure_current(void) {
    if(!fn_colors.loaded||fn_colors.profile!=load8(0x82ba8))fn_load_current();
}
static const uint8_t *main_rgb_image(uint8_t profile) { return RAM(main_rgb_address(profile)); }
static void main_rgb_legacy(uint8_t *colors) {
    if(load32(SHARED_RGB_FLASH)==UINT32_C(0x20250508)&&load32(SHARED_RGB_FLASH+4)==UINT32_C(0x20260929))
        copy(colors,RAM(SHARED_RGB_FLASH+0x200u),MAIN_RGB_BYTES);
    else clear(colors,MAIN_RGB_BYTES);
}
static void main_rgb_load_current(void) {
    uint8_t profile=load8(0x82ba8);
    main_rgb_loaded_profile=profile;
    if(profile>=FN_RGB_PROFILES)return;
    uint8_t *matrix=RAM(MAIN_RGB_MATRIX);uint32_t revision;
    if(!main_rgb_read(main_rgb_image(profile),profile,matrix,&revision))main_rgb_legacy(matrix);
}
void board_rgb_save_shared(void) {
    live_stop();
    /* The native strip save erases and rewrites both areas. Save the original
     * shared Main colors there so unconfigured slots keep the same baseline. */
    uint8_t active[MAIN_RGB_BYTES],*matrix=RAM(MAIN_RGB_MATRIX);
    copy(active,matrix,sizeof(active));main_rgb_legacy(matrix);
    stock_rgb_save_original();
    copy(matrix,active,sizeof(active));
}
void board_fn_load_hook(void) {
    stock_fn_load_original();fn_load_current();main_rgb_load_current();
    /* A profile switch while Fn is held must still release its original
     * physical press, even if the newly loaded layer maps that key differently. */
    fn_reconcile();fn_transition();
    store32(0x8d260,0);
    if(state.initialized)gp_load_current();
}
_Static_assert(INTENT_RECORD_OFFSET>=MAIN_RGB_OFFSET+16u+MAIN_RGB_BYTES,"Intent record overlaps Main RGB");
_Static_assert(INTENT_RECORD_OFFSET+INTENT_RECORD_BYTES<=0x2000u,"Intent record exceeds profile allocation");
_Static_assert(!(INTENT_RECORD_OFFSET%4u)&&!(INTENT_RECORD_BYTES%4u),"Intent record word alignment");
static bool live_request(const uint8_t *q,uint8_t *r,uint32_t now) {
    if(q[0]!=0x10||(q[1]!=0x50&&q[1]!=0x51&&q[1]!=0x53)||q[4]!='L'||q[5]!='I'||q[6]!='V'||q[7]!='1')return false;
    if(q[1]==0x50) {                                   /* one 15-cell row: no reply, it would only queue up */
        unsigned row=q[2];
        if(row<6u) {
            uint8_t *m=RAM(MAIN_RGB_MATRIX)+row*15u*4u;const uint8_t *c=q+8;
            for(unsigned col=0;col<15u;col++,c+=3,m+=4) { m[0]=c[0];m[1]=c[1];m[2]=c[2];m[3]=0xffu; }
        } else if(row<9u) {                            /* v0.24: rows 6..8 = the side LEDs, 15 at a time */
            unsigned first=(row-6u)*15u,n=STRIP_LEDS-first<15u?STRIP_LEDS-first:15u;
            uint8_t *m=RAM(STRIP_RGB_MATRIX)+first*4u;const uint8_t *c=q+8;
            for(unsigned i=0;i<n;i++,c+=3,m+=4) { m[0]=c[0];m[1]=c[1];m[2]=c[2];m[3]=0xffu; }
        } else return true;
        live_at=(uint16_t)now?(uint16_t)now:1u;
        /* v0.27: the app marks the last row of each frame (byte 3 bit 0): the frame is drawn now.
         * v0.37: until that mark the keyboard's own redraws are held back (their deadlines, 0x8d260 keys and
         * 0x8d264/0x8d268 side LEDs, compared with the millisecond clock at 0xA9EE..0xAA20, are pushed
         * LIVE_HOLD_MS ahead), so its 10 ms frame never shows half of one studio frame and half of the next.
         * A lost mark only delays the frame by LIVE_HOLD_MS. No extra RAM (v0.36's back buffer moved the
         * native heap end and keys froze on the user's keyboard; this build keeps v0.35's memory layout). */
        if(q[3]&1u) { store32(0x8d260,0);store32(0x8d264,0);store32(0x8d268,0); }
        else { uint32_t hold=now+LIVE_HOLD_MS;store32(0x8d260,hold);store32(0x8d264,hold);store32(0x8d268,hold); }
        return true;
    }
    if(q[1]==0x53) {                                   /* v0.40: 10 53 [2]=1 set [8] glow [9] brightness; reply [8] status [9] glow [10] brightness [11] saved */
        clear(r,64);copy(r,q,8);
        if(q[2]==1u) { if(intent_glow_valid(q[8],q[9])) { glow.v=q[8];glow.bright=q[9];store32(0x8d260,0); } else r[8]=GP_VENDOR_FORMAT; }
        r[9]=glow.v;r[10]=glow.bright;r[11]=state.profile_valid&&intent_record_saved(state.profile);
        return true;
    }
    if(q[2]==1u)live_stop();                           /* 10 51 01: the app stopped, give the LEDs back now */
    clear(r,64);copy(r,q,8);r[8]=0;r[9]=8;r[10]=live_at!=0;             /* 10 51: version 6 (stop + egg + side LEDs + frame mark + whole frames), live */
    put16(r+12,(uint16_t)LIVE_TIMEOUT_MS);
    return true;
}
/* Back to the profile's own colors (also before any save, so a streamed frame
 * is never written to flash as the user's custom matrix). */
static void live_stop(void) {
    if(!live_at)return;
    live_at=0;main_rgb_load_current();
    /* the side LEDs' own overrides, as the stock loader (0xB1C8) reads them */
    if(load32(SHARED_RGB_FLASH)==UINT32_C(0x20250508)&&load32(SHARED_RGB_FLASH+4)==UINT32_C(0x20260929))
        copy(RAM(STRIP_RGB_MATRIX),RAM(SHARED_RGB_FLASH+0x400u),STRIP_LEDS*4u);
    else clear(RAM(STRIP_RGB_MATRIX),STRIP_LEDS*4u);
    store32(0x8d260,0);store32(0x8d264,0);store32(0x8d268,0);       /* the keyboard's own lighting, at once */
}
static uintptr_t intent_record_address(uint8_t profile) {
    return profile<4u?UINT32_C(0x800b2000)+(uintptr_t)profile*0x4000u+INTENT_RECORD_OFFSET:0;
}
static struct intent_config intent_config_now(void) {
    struct intent_config c=intent_current(&intent);c.lift_on=lift.on;c.lift_speed=lift.speed;c.glow=glow.v;c.glow_bright=glow.bright;
    c.ultra=ultra.point;c.ultra_mask=ultra.mask;return c;
}
static bool intent_record_saved(uint8_t profile) {
    struct intent_config c,ram=intent_config_now();uintptr_t a=intent_record_address(profile);
    return a&&intent_record_decode(RAM(a),profile,&c)&&c.enabled==ram.enabled&&
           c.deep_um==ram.deep_um&&c.speed==ram.speed&&c.key_mask==ram.key_mask&&
           c.lift_on==ram.lift_on&&c.lift_speed==ram.lift_speed&&c.glow==ram.glow&&c.glow_bright==ram.glow_bright&&
           c.ultra==ram.ultra&&c.ultra_mask==ram.ultra_mask;
}
/* Called after the native erase, like the other trailers. Programs the
 * current RAM settings and verifies the mapped flash afterwards. */
static bool intent_record_append(uint8_t profile) {
    uintptr_t a=intent_record_address(profile);if(!a)return false;
    _Alignas(4) uint8_t record[INTENT_RECORD_BYTES];
    intent_record_encode(intent_config_now(),profile,record);
    stock_flash_program(a,INTENT_RECORD_BYTES,record);
    return intent_record_saved(profile);
}
static void intent_load_current(void) {
    uint8_t profile=load8(0x82ba8);uintptr_t a=intent_record_address(profile);
    struct intent_config c;
    if(!a||!intent_record_decode(RAM(a),profile,&c))c=intent_default_config();
    uint32_t saved=irq_lock();intent_apply(&intent,c);lift.on=c.lift_on;lift.speed=c.lift_speed;glow.v=c.glow;glow.bright=c.glow_bright;
    ultra.point=c.ultra;ultra.mask=c.ultra_mask;irq_unlock(saved);
}
static bool save_active_trailers(const uint8_t *wire,uint32_t revision,bool enabled,uint32_t usb_revision,
                                 const uint8_t *new_rgb,uint32_t rgb_revision) {
    fn_ensure_current();
    const uint8_t profile=load8(0x82ba8);
    if(!fn_colors.loaded||fn_colors.profile!=profile)return false;
    _Alignas(4) uint8_t previous_rgb[MAIN_RGB_BYTES];
    if(!new_rgb&&main_rgb_read(main_rgb_image(profile),profile,previous_rgb,&rgb_revision))new_rgb=previous_rgb;
    stock_fn_save_original();
    /* Verify each trailer independently. An earlier failure must not skip
     * the other records after the native erase. */
    bool fn_ok=fn_storage_append(&fn_colors,stock_flash_program,fn_image(profile));
    bool gp_ok=!wire||gp_storage_append(profile,wire,enabled,revision,stock_flash_program,RAM(gp_storage_address(profile)));
    bool usb_ok=!wire||gp_usb_storage_append(profile,enabled,usb_revision,stock_flash_program,RAM(gp_usb_storage_address(profile)));
    bool rgb_ok=!new_rgb||main_rgb_append(profile,new_rgb,rgb_revision,stock_flash_program,main_rgb_image(profile));
    /* Every native keymap save erases the profile tail; always restore it. */
    bool intent_ok=intent_record_append(profile);
    return fn_ok&&gp_ok&&usb_ok&&rgb_ok&&intent_ok;
}
void board_fn_save_hook(void) {
    live_stop();
    if(state.initialized && state.profile!=load8(0x82ba8))gp_load_current();
    const uint8_t *wire=state.initialized&&state.profile_valid?state.vendor.active:0;
    fn_save_ok=save_active_trailers(wire,state.vendor.revision,state.usb_preference_enabled,state.usb_revision,0,0);
}
static bool save_profile(const uint8_t *wire,uint32_t revision,bool enabled,uint32_t usb_revision) {
    return state.profile_valid&&state.profile==load8(0x82ba8)&&
        save_active_trailers(wire,revision,enabled,usb_revision,0,0);
}
static void gp_load_current(void) {
    const uint8_t profile=load8(0x82ba8);
    _Alignas(4) uint8_t wire[GP_WIRE_BYTES];
    uint32_t disk_revision=1;bool reserved_usb_default;
    bool restored=profile<4 && gp_storage_read(RAM(gp_storage_address(profile)),profile,wire,&reserved_usb_default,&disk_revision);
    if(!restored)copy(wire,default_profile,GP_WIRE_BYTES);
    uint16_t ceiling[GP_KEY_COUNT];for(unsigned i=0;i<GP_KEY_COUNT;i++)ceiling[i]=10000;
    uint32_t revision=state.vendor.initialized?state.vendor.revision+1u:disk_revision;
    struct gp_physical_config mapping;uint8_t transport;
    if(!gp_wire_decode(wire,revision,ceiling,&mapping,&transport) || (transport!=GP_CAP_XINPUT&&mapping.mode!=GP_OFF)) {
        copy(wire,default_profile,GP_WIRE_BYTES);
        gp_wire_decode(wire,revision,ceiling,&mapping,&transport);
    }
    uint32_t saved=irq_lock();
    state.mapping=mapping;mapping_changed();state.profile=profile;state.profile_valid=profile<4;
    gp_vendor_init(&state.vendor,wire,revision,GP_CAP_XINPUT|GP_CAP_USB_SWITCH|GP_CAP_USB_PERSISTENT|GP_CAP_PERSISTENT|GP_CAP_CURVE_POINTS,ceiling,install,0);
    reset_physical();
    irq_unlock(saved);
    intent_load_current(); /* boot and every profile switch */
}
static bool fn_read(void *user,uint8_t profile,uint8_t layer,uint8_t *colors,bool *enabled,uint32_t *revision) {
    (void)user;
    if(layer==0&&profile<FN_RGB_PROFILES) {
        *enabled=true;
        if(!main_rgb_read(main_rgb_image(profile),profile,colors,revision)) {
            main_rgb_legacy(colors);*revision=0;
            for(unsigned i=3;i<MAIN_RGB_BYTES;i+=4)colors[i]=colors[i]==255?255:0;
        }
        return true;
    }
    return fn_storage_read_image(fn_image(profile),profile,layer,colors,enabled,revision);
}
static bool fn_install(void *user,uint8_t profile,uint8_t layer,const uint8_t *colors,bool enabled,uint32_t revision) {
    (void)user;
    /* The native save serializes the active keymap. Never change this index
     * merely to save another profile, which would overwrite its keymap. */
    if(profile!=load8(0x82ba8)||profile>=4||layer>3)return false;
    if(layer==0) {
        if(!enabled||main_rgb_loaded_profile!=profile||!state.profile_valid||state.profile!=profile)return false;
        for(unsigned i=3;i<MAIN_RGB_BYTES;i+=4)if(colors[i]&&colors[i]!=255)return false;
        if(!save_active_trailers(state.vendor.active,state.vendor.revision,state.usb_preference_enabled,state.usb_revision,colors,revision+1u))return false;
        copy(RAM(MAIN_RGB_MATRIX),colors,MAIN_RGB_BYTES);
        store32(0x8d260,0);
        return true;
    }
    fn_ensure_current();
    if(!fn_colors.loaded||fn_colors.revision!=revision)return false;
    copy(fn_colors.data+(layer-1u)*FN_RGB_BYTES,colors,FN_RGB_BYTES);
    uint8_t bit=(uint8_t)(1u<<(layer-1u));
    if(enabled)fn_colors.data[FN_STORAGE_COLORS]|=bit;
    else fn_colors.data[FN_STORAGE_COLORS]&=(uint8_t)~bit;
    fn_colors.revision++;
    /* Native flash helpers manage interrupts themselves. Keep this outside
     * irq_lock: one native helper unconditionally reenables interrupts. */
    board_fn_save_hook();
    if(!fn_save_ok)fn_load_current();
    store32(0x8d260,0);
    return fn_save_ok;
}
static const uint8_t EGG_USAGE[5]={0x04,0x1a,0x21,0x11,0x12};      /* a w 4 n o */
/* AW4NO in the 5-row pixel font, one byte per column, bit 0 = top row; 0 = gap */
static const uint8_t EGG_COLS[22]={0x1e,0x05,0x1e,0, 0x1f,0x08,0x04,0x08,0x1f,0, 0x07,0x04,0x1f,0, 0x1f,0x02,0x04,0x1f,0, 0x0e,0x11,0x0e};
#define EGG_STEP_MS 75u
#define EGG_STEPS (22u+15u+2u)
static void egg_feed(uint8_t usage) {
    unsigned n=egg>>EGG_SHIFT,t=egg&EGG_TICK;
    if(n<5u&&usage==EGG_USAGE[n]) { if(++n==5u) { t=stock_tick()&EGG_TICK;if(!t)t=1u;n=0; } }
    else if(n&&usage==EGG_USAGE[n-1u]) { }               /* the same press seen twice */
    else n=usage==EGG_USAGE[0]?1u:0u;
    egg=(uint16_t)(n<<EGG_SHIFT|t);
}
static uint32_t egg_step(void) { unsigned t=egg&EGG_TICK;return t?((stock_tick()-t)&EGG_TICK)/EGG_STEP_MS:0xffffffffu; }
static void egg_expire(void) { uint32_t s=egg_step();if(s!=0xffffffffu&&s>=EGG_STEPS)egg&=(uint16_t)~EGG_TICK; }
static void egg_draw(void) {
    uint32_t step=egg_step();
    if(step==0xffffffffu)return;
    if(step>=EGG_STEPS) { egg&=(uint16_t)~EGG_TICK;return; }
    /* chrome: bright white top, steel middle, cold blue-silver bottom, like brushed metal lettering */
    static const uint32_t shade[5]={0xffffffffu,0xffd8dde4u,0xff9aa3aeu,0xffc4ccd6u,0xff7f93a8u};
    for(unsigned row=0;row<6u;row++)for(unsigned col=0;col<15u;col++) {
        uint32_t c=0xff000000u;
        if(row>=1u) {
            int x=(int)col-15+(int)step;                       /* text enters from the right */
            if(x>=0&&x<22&&(EGG_COLS[x]>>(row-1u)&1u))c=shade[row-1u];
        }
        store32(0x8d084u+(row*15u+col)*4u,c);
    }
}
static void glow_draw(void);
/* v0.43: while the app streams, its frame is what the keys show, whatever the keyboard's own effect is. The live
 * rows sit in the Main RGB matrix as overrides, but some of the keyboard's own effects (and its own brightness)
 * still showed through them; the studio's colours are now written straight into the rendered frame, rows 1..5,
 * after the keyboard's effect and before the Fn colours, the billboard and the press glow. */
static void live_draw(void) {
    if(!live_at)return;
    /* v0.44: row 0 isn't streamed: dark while streaming, so none of the keyboard's own effect shows anywhere */
    for(unsigned n=0;n<15;n++)store32(0x8d084u+n*4u,UINT32_C(0xff000000));
    for(unsigned n=15;n<90;n++)store32(0x8d084u+n*4u,load32(MAIN_RGB_MATRIX+n*4u)|UINT32_C(0xff000000));
}
void board_fn_render_hook(void) {
    stock_fn_render();live_draw();fn_ensure_current();
    uint8_t layer=load8(0x82b9d);
    if(!fn_colors.loaded||!(load32(STOCK_FLAGS)&0x20u)||layer<1||layer>3||
       !(fn_colors.data[FN_STORAGE_COLORS]&(1u<<(layer-1u)))) { egg_draw();glow_draw();return; }
    const uint8_t *colors=fn_colors.data+(layer-1u)*FN_RGB_BYTES;
    for(unsigned row=0;row<6;row++)for(unsigned col=0;col<15;col++) {
        const uint8_t *c=colors+(row*21u+col)*3u;
        store32(0x8d084u+(row*15u+col)*4u,UINT32_C(0xff000000)|(uint32_t)c[0]<<16|(uint32_t)c[1]<<8|c[2]);
    }
    egg_draw();glow_draw();
}
static uintptr_t record(unsigned row,unsigned column) { return RECORD_BASE+row*0x5e8u+column*0x48u; }
/* Per-key calibration status (performance record +8, driver field "calibrate"):
 * 0 uncalibrated, 1 calibrated, 2 calibrated in this session ("New"). Changing
 * the switch profile clears it; recalibrating sets 2. Earlier builds accepted
 * only 1, so every key read as invalid after a recalibration. */
static bool calibrated(uintptr_t performance_record) { uint8_t c=load8(performance_record+8);return c==1u||c==2u; }
static uintptr_t performance(unsigned row,unsigned column) { return PERFORMANCE_BASE+row*0xd2u+column*10u; }
/* v0.40: the key press glow, drawn by the keyboard on every frame it renders (its own effects and the app's
 * studio alike), over everything else: travel 0.3 mm .. 2.5 mm = none .. 85 % white, times the brightness. */
static void glow_draw(void) {
    if(!(glow.v&1u)||!state.initialized)return;
    uint8_t acc[90];bool any=false;clear(acc,sizeof acc);
    for(int row=1;row<=5;row++)for(int col=0;col<15;col++) {
        const int n=row*15+col;
        if(glow_x[n]==GLOW_NONE||glow_k[n]!=col)continue;        /* one cell per key (the spacebar's own column) */
        const uintptr_t r=record((unsigned)row,(unsigned)col);const uint16_t f=load16(r);
        if(!(f&1u)||(f&8u)||!calibrated(performance((unsigned)row,(unsigned)col)))continue;
        /* from 0.3 mm: some keys read a little deep untouched, and lit every key a faint white over the studio */
        uint32_t t=load16(r+0x1a);if(t<GLOW_START_UM||t>6000u)continue;if(t>2500u)t=2500u;   /* over 6 mm: not a reading (the app ignores those too) */
        const unsigned dd=(unsigned)((t-GLOW_START_UM)*217u/(2500u-GLOW_START_UM)*glow.bright/255u);
        if(dd){glow_shape(acc,(glow.v>>1)&7u,row,n,dd);any=true;}
    }
    if(!any)return;
    for(unsigned n=15;n<90;n++)if(acc[n]) {
        const uintptr_t a=0x8d084u+n*4u;uint32_t c=load32(a),o=c&UINT32_C(0xff000000);
        for(unsigned sh=0;sh<24;sh+=8){uint32_t x=(c>>sh)&255u;x+=(255u-x)*acc[n]/255u;o|=x<<sh;}
        store32(a,o);
    }
}
static uint8_t record_key(uintptr_t address) {
    if(address<RECORD_BASE || address>=RECORD_BASE+6u*0x5e8u)return GP_NONE;
    unsigned delta=(unsigned)(address-RECORD_BASE),row=delta/0x5e8u,col=(delta%0x5e8u)/0x48u;
    if(row<1 || row>5 || delta%0x48u)return GP_NONE;
    unsigned key=0;for(unsigned i=1;i<row;i++)key+=row_lengths[i-1];
    for(unsigned slot=0;slot<row_lengths[row-1];slot++)
        if(matrix_columns[row-1][slot]==col)return (uint8_t)(key+slot);
    return GP_NONE;
}
static uintptr_t key_record(unsigned key) {
    unsigned row=1;while(key>=row_lengths[row-1])key-=row_lengths[row++-1];
    return record(row,matrix_columns[row-1][key]);
}
void board_key_context(uintptr_t address) { state.key_context=record_key(address); }
/* SOCD (and other native logic) can press one key's output while processing
 * a different physical record, so that entry carries the other key's owner.
 * When a release finds no exact (usage, owner) pair, release the single held
 * entry with this usage that belongs to a physical source. Ambiguous cases
 * (several physical holders), a holder whose own key is still pressing,
 * idle (non key-up) releases and macro/native owners keep native behaviour.
 * Controller-suppressed sources never take this path (caller checks), so a
 * suppressed release still cannot remove an unbound alias. */
static uint32_t release_owner(uint8_t usage,uint8_t owner) {
    uint32_t count=load32(0x8d1fc);
    if(count>KEYBOARD_POLICY_CAPACITY)return owner;
    const volatile uint8_t *ledger=RAM(0x80608);
    uint8_t candidate=0;unsigned matches=0;
    for(uint32_t i=0;i<count;i++) {
        uint8_t u=ledger[i*2u],o=ledger[i*2u+1u];
        if(u!=usage)continue;
        if(o==owner)return owner;                  /* exact pair: native path */
        /* Only take over an entry whose own key is not processing a press of
         * its own (an alias held by another physical key keeps its output). */
        if(o>=1u&&o<=64u) {
            uint8_t e=load8(key_record(o-1u)+9);
            if(e==11u||e==0u) { candidate=o;matches++; } else return owner;
        }
    }
    return matches==1u?candidate:owner;
}
/* kind: 1 fast (just past the actuation point), 2 held then fired when fast, 6 let go before it fired (v0.24),
 * 3 held then fired at the deep point, 4 not judged (re-press / gate off).
 * speed: average since leaving the top; 0 = very slow (>50 ms), 0xffff = n/a. */
/* speed: mm/s (0 = very slow, 0xffff = not measured); age: quarter-ms from the actuation point (255 = n/a). */
static void intent_note(unsigned key,uint16_t travel,uint8_t kind,uint16_t speed,uint8_t age) {
    intent_last.key=(uint8_t)key;intent_last.travel=travel;intent_last.speed=speed;
    intent_last.age=age;intent_last.kind=kind;intent_last.seq++;
}
static uint16_t trace_now(void) {
    uint32_t c=cycle_now(),per=intent.cycles_per_ms/64u;
    return per?(uint16_t)(c/per):(uint16_t)(stock_tick()*64u);
}
static void trace_add(uint8_t what,uint8_t a,uint8_t b,uint8_t c) {
    if(trace.len>=TRACE_N) { trace.lost++;return; }
    unsigned i=(trace.head+trace.len)%TRACE_N;
    trace.e[i].t=trace_now();trace.e[i].what=what;trace.e[i].a=a;trace.e[i].b=b;trace.e[i].c=c;trace.len++;
}
/* state of the traced key's record: event (r+9), latch (r+8), flags low byte; logged when any of them changes */
static void trace_state(void) {
    if(trace.key>=64)return;
    uintptr_t r=key_record(trace.key);uint8_t e=load8(r+9),l=load8(r+8),f=(uint8_t)load16(r);
    if(e==trace.last9&&l==trace.last8&&f==trace.lastf)return;
    trace.last9=e;trace.last8=l;trace.lastf=f;trace_add(1,e,l,f);
}
void board_keyboard_press_hook(uint32_t usage,uint32_t owner) {
    if(trace.key<64 && state.key_context==trace.key) { trace_state();trace_add(2,(uint8_t)usage,(uint8_t)owner,load8(key_record(trace.key)+9)); }
    /* Native owner bytes collide between physical positions. Only the exact
     * record context can distinguish a mapped A from an unbound A alias. */
    if(state.initialized && state.key_context<64 &&
       (keyboard_suppression()&(UINT64_C(1)<<state.key_context)))return;
    if(state.initialized && state.key_context<64)owner=state.key_context+1u;
    /* Pressed again while its lift was held: the PC still has it down. */
    if(state.initialized && state.key_context<64 && intent_lift_repress(&lift,state.key_context,(uint8_t)usage))return;
    egg_feed((uint8_t)usage);
    /* v0.35: Intent decides on the key's own event before the native processor sees it (intent_gate in the
     * scan hook), so by the time a press reaches here it is already decided: nothing is held back here. */
    stock_keyboard_press_original(usage,owner);
}
/* Native owner token of a physical key: (row+1)*(col+1), as computed by the
 * stock action processor (0x571E/0x5894) and by its SOCD/RS handlers for the
 * partner key (0x4F0E, 0x505A). */
static uint8_t native_token(unsigned key) {
    unsigned row=1;while(key>=row_lengths[row-1])key-=row_lengths[row++-1];
    return (uint8_t)((row+1u)*((unsigned)matrix_columns[row-1][key]+1u));
}
static bool ledger_holds(uint8_t usage,uint8_t owner) {
    uint32_t count=load32(0x8d1fc);if(count>KEYBOARD_POLICY_CAPACITY)return false;
    const volatile uint8_t *ledger=RAM(0x80608);
    for(uint32_t i=0;i<count;i++)if(ledger[i*2u]==usage&&ledger[i*2u+1u]==owner)return true;
    return false;
}
/* SOCD/RS release the partner's output from the *current* key's record, with
 * the partner's native token (0x4F0E-0x4F1E). v0.7+ rewrote every owner to the
 * current key, so that release never matched: A stayed held under D (both
 * keys down; in a text box it looks like "A doesn't come back"). Resolve the
 * token to the one other physical key that holds this usage. */
static uint8_t partner_holder(uint8_t usage,uint8_t token) {
    uint8_t found=GP_NONE;unsigned n=0;
    for(unsigned k=0;k<64;k++)
        if(k!=state.key_context && native_token(k)==token && ledger_holds(usage,(uint8_t)(k+1u))) { found=(uint8_t)k;n++; }
    return n==1u?found:GP_NONE;
}
void board_keyboard_release_hook(uint32_t usage,uint32_t owner) {
    if(trace.key<64 && state.key_context==trace.key) { trace_state();trace_add(3,(uint8_t)usage,(uint8_t)owner,load8(key_record(trace.key)+9)); }
    const uint8_t native=(uint8_t)owner;
    if(state.initialized && state.key_context<64 &&
       !(keyboard_suppression()&(UINT64_C(1)<<state.key_context)) &&
       native!=native_token(state.key_context) &&
       !ledger_holds((uint8_t)usage,(uint8_t)(state.key_context+1u))) {
        uint8_t partner=partner_holder((uint8_t)usage,native);
        if(partner<64 && !(keyboard_suppression()&(UINT64_C(1)<<partner))) {
            stock_keyboard_release_original(usage,partner+1u);
            return;
        }
    }
    /* Give each physical source its own ledger identity on both edges.
     * Suppressed releases then cannot remove an unbound alias with the same
     * usage and a colliding native row/column product token. */
    if(state.initialized && state.key_context<64)owner=state.key_context+1u;
    if(state.initialized && state.key_context<64 && load8(key_record(state.key_context)+9)==11u &&
       !(keyboard_suppression()&(UINT64_C(1)<<state.key_context)))
        owner=release_owner((uint8_t)usage,(uint8_t)owner);
    /* Intent on lift: the key's own key-up, still deep and rising slowly, stays held. */
    if(state.initialized && state.key_context<64 && load8(key_record(state.key_context)+9)==11u &&
       !(keyboard_suppression()&(UINT64_C(1)<<state.key_context)) &&
       intent_lift_park(&intent,&lift,state.key_context,(uint8_t)usage,(uint8_t)owner,load16(key_record(state.key_context)+0x1a)))return;
    stock_keyboard_release_original(usage,owner);
}
void board_advanced_key_hook(uintptr_t address,uintptr_t settings,uint32_t owner) {
    uint8_t previous=state.key_context;board_key_context(address);
    if(!state.initialized || state.key_context>=64 ||
       !(keyboard_suppression()&(UINT64_C(1)<<state.key_context)))
        stock_advanced_key_original(address,settings,owner);
    state.key_context=previous;
}
uint32_t board_key_action(uintptr_t address,uint32_t action) {
    if(!state.initialized)return action;
    uint64_t blocked=keyboard_suppression();
    if(!blocked && !state.fn_tracking && (action<0xf100u || action>0xf103u))return action;
    uint8_t key=record_key(address);if(key>=64)return action;
    /* Leave scanner history intact, but do not dispatch a controller-only
     * source's packed Fn/media/mouse/macro action through the generic path. */
    if(blocked&(UINT64_C(1)<<key)) { state.fn_origin[key]=0;return 0; }
    uint8_t event=load8(address+9),origin=state.fn_origin[key];
    if(origin) {
        /* Resolve release against the Fn action that was actually pressed,
         * even if the active layer now assigns this same key another action.
         * Native Fn release consumes idle 0, unlike ordinary key-up 11. */
        if(!(load8(address+8)&1u) || event==11 || event==0) {
            store8(address+9,0);state.fn_origin[key]=0;
        }
        return 0xf100u+origin;
    }
    if(action>=0xf100u && action<=0xf103u) {
        if(keyboard_suppression()&(UINT64_C(1)<<key))return 0;
        if(event==1) {
            state.fn_tracking=true;
            if(action==0xf100u)clear(state.fn_origin,sizeof(state.fn_origin));
            else state.fn_origin[key]=(uint8_t)(action&3u);
        }
    }
    return action;
}
static void fn_reconcile(void) {
    if(!state.fn_tracking)return;
    uint8_t held=0;uint64_t blocked=keyboard_suppression();
    for(unsigned key=0;key<64;key++)if(state.fn_origin[key]) {
        if(!(load8(key_record(key)+8)&1u) || (blocked&(UINT64_C(1)<<key)))state.fn_origin[key]=0;
        else held|=(uint8_t)(1u<<state.fn_origin[key]);
    }
    uint8_t layer=load8(0x82b9d);
    if(layer<1 || layer>3 || !(held&(1u<<layer))) {
        layer=0;for(unsigned i=1;i<=3;i++)if(held&(1u<<i)){layer=(uint8_t)i;break;}
    }
    for(unsigned i=0;i<=3;i++)store8(0x82b9e + i,(held&(1u<<i))?1:0);
    store8(0x82b9d,layer);
    uint32_t flags=load32(STOCK_FLAGS);
    store32(STOCK_FLAGS,held?(flags|0x20u):(flags&~0x20u));
    state.fn_tracking=held!=0;
}
static void fn_transition(void) {
    uint8_t layer=(load32(STOCK_FLAGS)&0x20u)?load8(0x82b9d):0;
    if(layer!=state.fn_display_layer) {
        state.fn_display_layer=layer;
        /* Let the existing RGB task compose/send in its own DMA context. */
        store32(0x8d260,0);
    }
}
static void lift_flush(uint64_t blocked) {
    for(unsigned i=0;i<INTENT_LIFT_SLOTS;i++) {
        struct intent_lift_slot t=lift.slot[i];
        if(t.key==INTENT_NONE)continue;
        uintptr_t r=key_record(t.key);unsigned row=1,k=t.key;
        while(k>=row_lengths[row-1])k-=row_lengths[row++-1];
        uint16_t flags=load16(r);
        bool valid=(flags&1u)&&!(flags&8u)&&calibrated(performance(row,matrix_columns[row-1][k]))&&!(blocked&(UINT64_C(1)<<t.key));
        if(intent_lift_step(&intent,&lift,i,load16(r+0x1a),valid)) {
            lift.slot[i].key=INTENT_NONE;
            stock_keyboard_release_original(t.usage,t.owner);
        }
    }
}
static void intent_flush(void) { lift_flush(keyboard_suppression()); }
void board_key_process_hook(void) {
    state.key_context=GP_NONE;stock_key_process();state.key_context=GP_NONE;
    if(state.initialized){trace_state();intent_flush();fn_reconcile();fn_transition();}
}
static void mapping_changed(void) {
    /* Reconcile once after every install, including a round trip through mixed
     * mode between scans. A normal press may have reached the ledger meanwhile. */
    state.previous_suppression=0;
    uint64_t mask=0;
    for(unsigned s=0;s<2;s++) {
        const struct gp_physical_axis *axes[2]={&state.mapping.stick[s].x,&state.mapping.stick[s].y};
        for(unsigned a=0;a<2;a++) {
            uint8_t n=axes[a]->negative.key,p=axes[a]->positive.key;
            if(n<64)mask|=UINT64_C(1)<<n;
            if(p<64)mask|=UINT64_C(1)<<p;
        }
        uint8_t key=state.mapping.trigger[s].key;if(key<64)mask|=UINT64_C(1)<<key;
    }
    for(unsigned i=0;i<GP_BUTTON_COUNT;i++)if(state.mapping.button[i]<64)mask|=UINT64_C(1)<<state.mapping.button[i];
    for(unsigned i=0;i<4;i++)if(state.mapping.dpad[i]<64)mask|=UINT64_C(1)<<state.mapping.dpad[i];
    state.bound_keys=mask;
}
static uint64_t keyboard_suppression(void) {
    /* Policy uses the installed mapping, even during sensor faults/USB ACK. */
    uint32_t saved=irq_lock();
    uint64_t blocked=state.usb_enabled && state.mapping.mode==GP_CONTROLLER_ONLY ? state.bound_keys : 0;
    irq_unlock(saved);return blocked;
}
static void keyboard_policy_update(void) {
    const uint64_t blocked=keyboard_suppression();
    if(blocked==state.previous_suppression)return;
    const uint64_t added=blocked&~state.previous_suppression;
    state.previous_suppression=blocked;
    if(!added)return;
    /* Native working ledger is usage/owner pairs; cached HID images, rings
     * and DMA-owned buffers are separate. Drain a newly suppressed source
     * once, regardless of its current layer/usage/event byte. */
    uint32_t saved=irq_lock();
    uint32_t count=load32(0x8d1fc);
    uint32_t remaining=keyboard_policy_compact(RAM(0x80608),count,added);
    if(remaining!=count) {
        store32(0x8d1fc,remaining);store8(0x8d1f4,1);
    }
    irq_unlock(saved);
    fn_reconcile();fn_transition();
}
static bool usb_start(void *user,uint8_t endpoint,const uint8_t *data,size_t length) {
    (void)user;return stock_write(0,endpoint,data,(uint32_t)length)==0;
}
static void read_maxima(uint16_t *maximums) {
    unsigned key=0;
    for(unsigned row=1;row<=5;row++)for(unsigned slot=0;slot<row_lengths[row-1];slot++,key++) {
        unsigned col=matrix_columns[row-1][slot];
        uint16_t maximum=load16(performance(row,col)+2u);
        maximums[key]=(maximum>=10 && maximum<=10000)?maximum:0;
    }
}
static bool install(void *user,const struct gp_physical_config *mapping,uint8_t transport,const uint8_t wire[GP_WIRE_BYTES]) {
    (void)user;
    if(transport!=GP_CAP_XINPUT && mapping->mode!=GP_OFF)return false;
    if(!state.profile_valid||state.profile!=load8(0x82ba8)||state.usb_phase)return false;
    /* Save the native keymap once, preserving both independent trailers.
     * Install only after mapped flash readback confirms the complete record. */
    if(!save_profile(wire,mapping->revision,state.usb_preference_enabled,state.usb_revision))return false;
    uint32_t saved=irq_lock();state.mapping=*mapping;mapping_changed();
    reset_physical();irq_unlock(saved);
    return true;
}
static void arm_out(void) {
    if(xbox_active() && state.xusb.configured && !state.suspended && !state.out_armed) {
        state.out_armed=true;
        if(stock_read(0,XUSB_OUT,state.out,32)!=0)state.out_armed=false;
    }
}
static void in_complete(uint8_t bus,uint8_t endpoint,uint32_t count) {
    (void)bus;(void)count;ae64_xusb_in_complete(&state.xusb,endpoint);
}
static void out_complete(uint8_t bus,uint8_t endpoint,uint32_t count) {
    (void)bus;state.out_armed=false;
    if(count<=sizeof(state.out))ae64_xusb_out(&state.xusb,endpoint,state.out,count);
    arm_out();
}
static void event(uint8_t bus,uint8_t value) {
    /* Reset/disconnect arrive after the native core cancels/closes endpoints.
     * Suspend retains transfer ownership. Resume does not overwrite in-flight IN.
     */
    if(value==1 || value==4 || value==12) {
        state.suspended=false;state.out_armed=false;ae64_xusb_configured(&state.xusb,false);
        reset_physical();
    } else if(value==5) {
        state.suspended=true;reset_physical();
    } else if(value==6) {
        state.suspended=false;arm_out();
    } else if(value==7) {
        state.suspended=false;
        /* Replayed SET_CONFIGURATION does not prove old DMA was cancelled. */
        if(!state.xusb.configured && state.usb_enabled) {
            ae64_xusb_configured(&state.xusb,true);
            reset_physical();
        }
        arm_out();
    }
    if(state.original_event)state.original_event(bus,value);
}
static void make_configuration(uint8_t *bytes,uint8_t type) {
    /* Preserve the stock interval bytes adjusted by its settings callback. */
    copy(bytes,RAM(0x80318),91);
    bytes[1]=type;bytes[2]=state.usb_enabled?CONFIG_LENGTH:91;bytes[3]=0;bytes[4]=state.usb_enabled?4:3;
    if(state.usb_enabled)ae64_xusb_interface_descriptor(&usb_config,bytes+91);
    else clear(bytes+91,CONFIG_LENGTH-91);
}
const uint8_t *board_device_descriptor(uint8_t speed) { (void)speed;return state.device_descriptor; }
const uint8_t *board_configuration(uint8_t speed) {
    (void)speed;make_configuration(state.configuration,2);return state.configuration;
}
const uint8_t *board_other_speed(uint8_t speed) {
    (void)speed;make_configuration(state.other,7);return state.other;
}
int board_usb_initialize(uint8_t bus,uintptr_t base,void (*original_event)(uint8_t,uint8_t)) {
    clear(&state,sizeof(state));state.original_event=original_event;state.usb_base=base;
    intent_defaults(&intent);intent_lift_defaults(&lift);intent_ultra_defaults(&ultra);
    live_at=0;egg=0;clear(&intent_last,sizeof(intent_last));   /* the reserved heap is not zeroed at boot */
    state.key_context=GP_NONE;
    state.usb_preference_enabled=true;
    bool preference_found=false;
    for(uint8_t profile=0;profile<GP_STORAGE_PROFILES;profile++) {
        bool enabled;uint32_t revision;
        if(gp_usb_storage_read(RAM(gp_usb_storage_address(profile)),profile,&enabled,&revision)&&
           (!preference_found||(revision!=state.usb_revision&&(uint32_t)(revision-state.usb_revision)<UINT32_C(0x80000000)))) {
            state.usb_preference_enabled=enabled;state.usb_revision=revision;preference_found=true;
        }
    }
    state.usb_target=state.usb_preference_enabled;usb_persona(state.usb_target);
    /* 10000 is a temporary protocol-validation ceiling, not sensor calibration.
     * Scan frames use each native calibrated maximum; missing calibration is neutral.
     */
    for(unsigned i=0;i<64;i++)state.maximum[i]=10000;
    gp_load_current();
    fn_rgb_init(&fn_protocol,fn_read,fn_install,0,true);
    fn_protocol.main_per_profile=true;
    fn_load_current();main_rgb_load_current();
    const struct ae64_xusb_io io={usb_start,0,0,0};
    ae64_xusb_init(&state.xusb,&usb_config,&io);
    ae64_xusb_ms_string(&usb_config,state.os_string);
    state.endpoint_in=(struct stock_endpoint){XUSB_IN,in_complete};
    state.endpoint_out=(struct stock_endpoint){XUSB_OUT,out_complete};
    stock_add_interface(bus,&state.interface);
    stock_add_endpoint(bus,&state.endpoint_in);stock_add_endpoint(bus,&state.endpoint_out);
    trace.key=0xffu;state.initialized=true;
    return stock_usb_initialize(bus,base,event);
}
bool board_ep0_hook(uint8_t bus,const struct ae64_usb_setup *setup,uint8_t **data,uint32_t *length) {
    if(state.initialized && setup && data && length) {
        if(setup->request_type==0x80 && setup->request==6 && setup->value==0x03ee &&
           (setup->index==0 || setup->index==0x0409)) {
            *data=state.os_string;*length=setup->length<18?setup->length:18;return true;
        }
        if((setup->request_type & 0x60u)==0x40u && setup->request==MS_VENDOR) {
            if(setup->request_type==0xc0 && setup->value==0 && setup->index==4) {
                uint32_t size=state.usb_enabled?40:16;
                *data=state.compatible;*length=setup->length<size?setup->length:size;return true;
            }
            /* No unchecked indexing through the stock MS properties handler. */
            return false;
        }
    }
    return stock_ep0_original(bus,setup,data,length);
}
static uint32_t cycle_now(void) {
#ifdef AE64_HOST_TEST
    return board_test_cycle ? board_test_cycle() : stock_tick()*UINT32_C(480000);
#else
    uint32_t value;__asm__ volatile("csrr %0, mcycle" : "=r"(value));return value;
#endif
}
static void intent_update(void) {
    uint32_t cycle=cycle_now();
    intent_calibrate(&intent,stock_tick(),cycle);
    if(!intent_active(&intent))return;
    struct intent_scan scan=intent_scan_begin(&intent,cycle);
    if(!scan.judge)return; /* sweep at most every 0.25 ms */
    unsigned key=0;
    for(unsigned row=1;row<=5;row++)for(unsigned slot=0;slot<row_lengths[row-1];slot++,key++) {
        unsigned col=matrix_columns[row-1][slot];
        uintptr_t r=record(row,col),p=performance(row,col);
        uint16_t flags=load16(r);
        bool valid=(flags&1u) && !(flags&8u) && calibrated(p);
        intent_scan_key(&intent,&scan,key,load16(r+0x1a),valid);
    }
    intent_scan_end(&intent,&scan,cycle);
}
/* ---------- v0.35: Intent owns the press decision, on the key's own event ----------
 * Measured on the keyboard (v0.34 trace): the scanner writes the key's event (r+9: 1 press, 2 held, 11 release,
 * 0 idle) and sets the record's pending bit (0x80); the native processor then acts on it once (press/SOCD/layers
 * on 1, release on 11, nothing on 2 and 0). Intent sits between the two:
 *  - a judged press (event 1) is hidden (pending cleared) while Intent waits; the scanner's own history is
 *    never touched, so it carries on as usual;
 *  - when Intent fires, event 1 is shown again (r+9 = 1, pending): the native processor presses it exactly
 *    as it would have, with remaps, Fn layers and SOCD;
 *  - let go before it was judged: a keystroke (approach at the speed line) is shown as event 1 now and its
 *    event 11 2 ms later (the PC sees both); a creep is let go with nothing sent;
 *  - pressed again before that release: the native press is hidden (the PC already holds it) and its own
 *    release later lets it go. One native press always pairs with one native release. */
#define REC_PENDING 0x80u
static void gate_show(uintptr_t r,uint8_t event) {
    store8(r+9,event);store16(r,(uint16_t)(load16(r)|REC_PENDING));store32(STOCK_FLAGS,load32(STOCK_FLAGS)|1u);
}
static void gate_hide(uintptr_t r) { uint16_t f=load16(r);if(f&REC_PENDING)store16(r,(uint16_t)(f&~REC_PENDING)); }
static void intent_gate(void) {
    const bool on=intent_active(&intent);
    const uint64_t blocked=keyboard_suppression();
    uint64_t shown=0;                                   /* events this pass put back: not new presses */
    for(unsigned i=0;i<INTENT_SLOTS;i++) {
        struct intent_slot *sl=&intent.slot[i];
        if(!intent_slot_used(*sl))continue;
        const unsigned k=sl->key;const uintptr_t r=key_record(k);
        const uint8_t e=load8(r+9);const bool pend=(load16(r)&REC_PENDING)!=0;
        if(sl->flags&INTENT_SLOT_TAP) {
            if(pend&&e==1u) { gate_hide(r);sl->key=INTENT_NONE;continue; }       /* pressed again: it stays down */
            gate_hide(r);
            if(!on||(uint8_t)(intent.clock-sl->tq)>=INTENT_TAP_HOLD_Q) { sl->key=INTENT_NONE;gate_show(r,11u);shown|=UINT64_C(1)<<k; }
            continue;
        }
        if(blocked&(UINT64_C(1)<<k)) { sl->key=INTENT_NONE;continue; }          /* the controller has it now */
        const bool up=pend&&(e==11u||e==0u);
        if(!on) { sl->key=INTENT_NONE;if(!up&&(e==1u||e==2u)){gate_show(r,1u);shown|=UINT64_C(1)<<k;}continue; }   /* gate off: pass it on */
        if(up) {                                                                /* let go before it was judged */
            unsigned tap=intent_tap(&intent,(int)i);
            if(tap==1u) {
                intent_note(k,sl->last,7u,sl->approach==255u?0xffffu:(uint16_t)sl->approach*4u,255u);
                gate_show(r,1u);shown|=UINT64_C(1)<<k;                          /* press now, release 2 ms later */
            } else {
                intent_note(k,sl->at,6u,(uint16_t)sl->peak*4u,255u);
                sl->key=INTENT_NONE;                                            /* its event 11 releases nothing */
            }
            continue;
        }
        gate_hide(r);
        uint16_t travel=load16(r+0x1a),v=0;
        unsigned go=intent_slot_step(&intent,sl,travel,&v);
        if(go) {
            uint8_t took=(uint8_t)(intent.fine-sl->tf),age=(uint8_t)((intent.clock-sl->tq)>=63u?255u:(uint8_t)(took/4u));
            if(go==1u)intent_note(k,travel,(sl->flags&INTENT_SLOT_RESTARTED)?2u:1u,v,age);
            else intent_note(k,travel,travel>=intent.deep_um?3u:4u,(uint16_t)sl->peak*4u,255u);
            sl->key=INTENT_NONE;intent_disarm(&intent,k);gate_show(r,1u);shown|=UINT64_C(1)<<k;
        }
    }
    if(!on)return;
    /* new presses: the scanner's event 1, still pending, on a key Intent judges */
    const uint64_t mask=intent.key_mask&~blocked&~shown&~ultra.early;    /* v0.45: Ultraclick's own presses are decided */
    if(!mask)return;
    for(unsigned k=0;k<64;k++) {
        if(!(mask&(UINT64_C(1)<<k)))continue;
        const uintptr_t r=key_record(k);
        if(!(load16(r)&REC_PENDING)||load8(r+9)!=1u)continue;
        if(!(intent.armed&(UINT64_C(1)<<k))) {                                   /* re-press / uncalibrated: not judged */
            if(intent_find(&intent,k,0)<0)intent_note(k,load16(r+0x1a),4u,0xffffu,255u);
            continue;
        }
        if(intent_find(&intent,k,0)>=0)continue;
        const uint16_t t=load16(r+0x1a);
        /* v0.38, as on the MG75: a press that came down from the top at the speed line or faster is a keystroke
         * and goes out now, at the actuation point. Only a slow approach (a resting finger) waits to be judged.
         * Holding every press cost typing: light, quick keystrokes were held, then dropped or late. */
        { const uint8_t ap=intent_approach(&intent,k,t);
          if(ap==255u||(uint32_t)ap*4u>=intent.speed) {   /* 255: it left the top this very pass (or too many keys are down to time it) */ intent_note(k,t,1u,(uint16_t)ap*4u,0u);intent_disarm(&intent,k);continue; } }
        if(intent_defer(&intent,k,0,0,t))gate_hide(r);                          /* Intent waits: the processor doesn't see it */
        else intent_note(k,t,t>=intent.deep_um?3u:4u,0xffffu,255u);              /* past the deep point / no room: now */
    }
}
/* ---------- v0.45 Ultraclick (see intent_trigger.h) ----------
 * Runs every scan, before intent_gate. Keys it fired early are handled whatever the settings now are, so turning
 * Ultraclick off, a profile switch or a recalibration never strands one. */
static void ultra_pass(void) {
    const bool on=intent_ultra_on(&intent,&ultra);
    if(!on&&!ultra.early)return;
    const uint64_t blocked=keyboard_suppression();
    unsigned key=0;
    for(unsigned row=1;row<=5;row++)for(unsigned slot=0;slot<row_lengths[row-1];slot++,key++) {
        const uint64_t bit=UINT64_C(1)<<key;
        const unsigned col=matrix_columns[row-1][slot];
        const uintptr_t r=record(row,col);
        const uint16_t flags=load16(r),travel=load16(r+0x1a);
        const bool valid=(flags&1u)&&!(flags&8u)&&calibrated(performance(row,col)),pend=(flags&REC_PENDING)!=0;
        const uint8_t e=load8(r+9);
        if(ultra.early&bit) {
            if(pend&&e==1u) { gate_hide(r);ultra.early&=~bit;continue; }        /* its own press: the PC already has it */
            if((load8(r+8)&1u)||(pend&&e==11u)) { ultra.early&=~bit;continue; }  /* the native side owns it now */
            if((blocked&bit)||intent_ultra_letgo(&ultra,travel,valid)) { ultra.early&=~bit;gate_show(r,11u); }   /* let go */
            continue;
        }
        if(!on||!(intent.key_mask&ultra.mask&bit)||(blocked&bit)||!valid||!(intent.armed&bit))continue;
        if(pend||(load8(r+8)&1u)) { intent_ultra_forget(&ultra,key);continue; }    /* its own press got there first */
        uint16_t v=0;
        if(intent_ultra_step(&intent,&ultra,key,travel,&v)) {
            intent_disarm(&intent,key);ultra.early|=bit;
            gate_show(r,1u);intent_note(key,travel,8u,v,0u);                     /* kind 8: Ultraclick, fired early */
        }
    }
}
/* v0.38 stuck-key guard. Whatever the cause (an event the native processor never acted on, a lift that never
 * saw the key come up, a judged press left waiting), a key that has been physically up (scanner latch r+8 bit 0
 * clear, no event pending) for STUCK_UP_MS must not still be held on the PC. Its own entries in the keyboard
 * ledger (owner = key+1, the identity the press hook gives every physical key) are released, and any Intent or
 * lift slot of it is cleared. Keys the controller owns and Fn keys are left alone; a lift gets STUCK_LIFT_MS. */
#define STUCK_UP_MS 40u
#define STUCK_LIFT_MS 200u
static uint8_t stuck_down_at[64];                      /* low byte of the ms clock, the age held at 200 */
static uint8_t stuck_count;                            /* releases the guard had to make (app: 10 40 status) */
static uint8_t stuck_last_ms;
static void stuck_guard(void) {
    const uint8_t now=(uint8_t)stock_tick();
    if(now==stuck_last_ms)return;                      /* once a millisecond is plenty */
    stuck_last_ms=now;
    const uint64_t blocked=keyboard_suppression();
    const uint32_t count=load32(0x8d1fc);
    if(count>KEYBOARD_POLICY_CAPACITY)return;
    const volatile uint8_t *ledger=RAM(0x80608);
    for(unsigned k=0;k<64;k++) {
        const uintptr_t r=key_record(k);
        const bool pend=(load16(r)&REC_PENDING)!=0;
        if((load8(r+8)&1u)||pend) { stuck_down_at[k]=now;continue; }
        if((ultra.early&(UINT64_C(1)<<k))&&load16(r+0x1a)>=ultra.point) { stuck_down_at[k]=now;continue; }   /* v0.45: held early */
        if(blocked&(UINT64_C(1)<<k)||state.fn_origin[k])continue;
        uint8_t up=(uint8_t)(now-stuck_down_at[k]);
        if(up>=STUCK_LIFT_MS) { up=STUCK_LIFT_MS;stuck_down_at[k]=(uint8_t)(now-STUCK_LIFT_MS); }   /* keep the age from wrapping round */
        if(up<STUCK_UP_MS)continue;
        bool parked=false;
        for(unsigned i=0;i<INTENT_LIFT_SLOTS;i++)if(lift.slot[i].key==k)parked=true;
        if(parked&&up<STUCK_LIFT_MS)continue;
        for(unsigned i=0;i<INTENT_LIFT_SLOTS;i++)if(lift.slot[i].key==k)lift.slot[i].key=INTENT_NONE;
        for(unsigned i=0;i<INTENT_SLOTS;i++)if(intent.slot[i].key==k)intent.slot[i].key=INTENT_NONE;
        ultra.early&=~(UINT64_C(1)<<k);
        for(uint32_t i=load32(0x8d1fc);i-->0;) {
            if(i>=KEYBOARD_POLICY_CAPACITY)break;
            if(ledger[i*2u+1u]==(uint8_t)(k+1u)) { uint8_t u=ledger[i*2u];stock_keyboard_release_original(u,k+1u);stuck_count++; }
        }
    }
}
void board_scan_hook(void) {
    stock_scan();
    if(!state.initialized)return;
    trace_state();
    intent_update();
    ultra_pass();
    intent_gate();
    stuck_guard();
    trace_state();
    if(state.profile!=load8(0x82ba8))gp_load_current();
    keyboard_policy_update();
    /* Empty/off/hidden controller mappings do not need a second sensor sweep. */
    uint32_t saved=irq_lock(),generation=state.physical_generation;
    if(!xbox_active() || state.mapping.mode==GP_OFF || !state.bound_keys) { irq_unlock(saved);return; }
    const uint64_t bound=state.bound_keys;
    struct gp_physical_config mapping=state.mapping;
    struct gp_physical_context next=state.physical;
    irq_unlock(saved);
    uint64_t valid=0,pressed=0;
    unsigned key=0;
    for(unsigned row=1;row<=5;row++)for(unsigned slot=0;slot<row_lengths[row-1];slot++,key++) {
        uint64_t bit=UINT64_C(1)<<key;
        if(!(bound&bit))continue;
        unsigned col=matrix_columns[row-1][slot];
        uintptr_t r=record(row,col),p=performance(row,col);
        uint16_t flags=load16(r),maximum=load16(p+2u);
        state.maximum[key]=(maximum>=10 && maximum<=10000)?maximum:0;
        state.travel[key]=load16(r+0x1a);
        if((flags&1u) && !(flags&8u) && calibrated(p) && state.maximum[key])valid|=bit;
        if(load8(r+8)&1u)pressed|=bit;
    }
    struct gp_physical_frame frame={state.travel,state.maximum,valid,pressed,true,stock_tick()};
    /* USB interrupts may neutralize/reset the shared state. Evaluate a local
     * snapshot with interrupts enabled, then publish only if no reset occurred.
     * The mapping snapshot also isolates a concurrent vendor settings commit. */
    struct gp_report report;
    gp_physical_update_cached(&next,&mapping,&frame,&report);
#ifdef AE64_HOST_TEST
    board_test_evaluation_hook();
#endif
    saved=irq_lock();
    if(generation==state.physical_generation) { state.physical=next;state.report=report; }
    irq_unlock(saved);
}
void board_schedule_hook(void) {
    /* Native ring push 0x12962..0x129a8 has no full-queue rejection. Re-send
     * the active keyboard format at most every 50ms so a lost release can
     * recover without another keypress. Keep all cached unbound keys,
     * and leave consumer/mouse bits and DMA-owned packet storage untouched. */
    uint32_t now=stock_tick();
    if(state.initialized)fn_transition();
    if(state.initialized && !state.suspended && !state.usb_phase &&
       load8(NATIVE_USB_STATE)==3 && keyboard_suppression() &&
       (uint32_t)(now-state.last_keyboard_refresh)>=50) {
        bool boot=(load32(0x8d2d4)&0x100u)!=0;
        /* Only the selected format has current held keys. Native 0x54f8..
         * 0x5514 otherwise suppresses an identical NKRO retry against its
         * last queued image, even if that image never reached the host. */
        if(!boot)store8(0x8d200,0);
        store8(KEYBOARD_REPORT_FLAGS,load8(KEYBOARD_REPORT_FLAGS)|(boot?1u:2u));
        state.last_keyboard_refresh=now;
    }
    stock_schedule();
    if(!state.initialized)return;
    now=stock_tick();
    if(live_at&&(uint16_t)((uint16_t)now-live_at)>=LIVE_TIMEOUT_MS)live_stop();
    egg_expire();
    usb_switch_tick(now);
    uint32_t saved=irq_lock();
    gp_physical_watchdog(&state.physical,now,50,&state.report);
    if(xbox_active() && !state.suspended && (uint32_t)(now-state.last_submit)>=1)
        if(ae64_xusb_submit(&state.xusb,&state.report))state.last_submit=now;
    irq_unlock(saved);
}
void board_dispatch_hook(void) {
    if(state.initialized) {
        /* Vendor validation must not overwrite an input frame's maxima while
         * that frame is being evaluated with interrupts enabled. */
        read_maxima(state.vendor.max_travel_um);
        const uint8_t *request=RAM(GP+0x65c);
        /* Reject legacy Main writes on this build. Strip writes and all
         * native lighting reads remain available. */
        if(request[0]==0x05&&request[1]==0x04&&request[2]==0) {
            clear(state.reply,64);state.reply[0]=0x05;state.reply[1]=0x04;state.reply[2]=0xff;
            stock_vendor_reply(state.reply);return;
        }
        /* A side-LED colour write while the app streams: hand the LEDs back first, so the
         * native save that follows stores the user's colours, not a streamed frame. */
        if(request[0]==0x05&&request[1]==0x04&&request[2]==1)live_stop();
        if(live_request(request,state.reply,stock_tick())) { if(request[1]==0x51||request[1]==0x53)stock_vendor_reply(state.reply);return; }
        if(usb_switch_request(request,state.reply,stock_tick())) { stock_vendor_reply(state.reply);return; }
        if(request[0]==0x10&&request[1]==0x52) {          /* v0.34 event trace: [2] key (0xff off, 0xfe keep), [3] 1 = clear */
            uint32_t saved=irq_lock();
            if(request[2]!=0xfeu) { trace.key=request[2]<64?request[2]:0xffu;trace.len=0;trace.lost=0;trace.last9=trace.last8=trace.lastf=0xffu; }
            if(request[3]&1u) { trace.len=0;trace.lost=0; }
            clear(state.reply,64);state.reply[0]=0x10;state.reply[1]=0x52;state.reply[8]=trace.key;state.reply[9]=trace.lost;
            unsigned n=0;
            while(trace.len&&n<9u) {
                const unsigned i=trace.head;uint8_t *o=state.reply+10u+n*6u;
                o[0]=(uint8_t)trace.e[i].t;o[1]=(uint8_t)(trace.e[i].t>>8);o[2]=trace.e[i].what;o[3]=trace.e[i].a;o[4]=trace.e[i].b;o[5]=trace.e[i].c;
                trace.head=(uint8_t)((trace.head+1u)%TRACE_N);trace.len--;n++;
            }
            state.reply[7]=(uint8_t)n;trace.lost=0;
            irq_unlock(saved);
            stock_vendor_reply(state.reply);return;
        }
        if(intent_request(request,state.reply)) { stock_vendor_reply(state.reply);return; }
        if(state.usb_phase && request[0]==0x10 && (request[1]>=0x21 && request[1]<=0x35)) {
            clear(state.reply,64);copy(state.reply,request,8);state.reply[8]=GP_VENDOR_CONFLICT;
            stock_vendor_reply(state.reply);return;
        }
        if(fn_rgb_handle(&fn_protocol,request,state.reply,stock_tick())) {
            stock_vendor_reply(state.reply);return;
        }
        if(gp_vendor_handle(&state.vendor,request,state.reply,stock_tick())) {
            /* Native reply function copies into its persistent vendor-report queue. */
            stock_vendor_reply(state.reply);return;
        }
    }
    stock_dispatch_original();
}
void board_device_info(void) {
    /* Native 01:02 uses bytes 0–44 of its cleared 64-byte reply.
     * Keep the factory version and UID, then add a versioned tail marker. */
    static const uint8_t identity[]={'A','E','6','4',1,0,45,0,0};
    stock_device_info();
    copy(RAM(GP+0x61c+48),identity,sizeof(identity));
}
#ifdef AE64_HOST_TEST
struct intent_state *board_test_intent(void) { return &intent; }
struct intent_ultra *board_test_ultra(void) { return &ultra; }
void board_test_intent_last(uint8_t *kind,uint16_t *travel,uint16_t *speed,uint8_t *seq) { *kind=intent_last.kind;*travel=intent_last.travel;*speed=intent_last.speed;*seq=intent_last.seq; }
const struct gp_report *board_test_report(void) { return &state.report; }
bool board_test_install(const uint8_t *wire) {
    struct gp_physical_config c;uint8_t t;read_maxima(state.maximum);
    if(!gp_wire_decode(wire,state.mapping.revision+1,state.maximum,&c,&t) || (t!=GP_CAP_XINPUT&&c.mode!=GP_OFF))return false;
    state.mapping=c;mapping_changed();reset_physical();return true;
}
#endif
