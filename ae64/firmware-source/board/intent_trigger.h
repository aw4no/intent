/* Intent Trigger for the AE64 Pro experimental firmware.
 * SPDX-License-Identifier: MIT
 *
 * Idea (after Finalmouse SLX "Intent Trigger"): a key that crosses its
 * configured (shallow) actuation point fires immediately only if it is moving
 * fast, i.e. a deliberate press. A slow press -- a finger resting on or
 * creeping into the key -- is held back until it reaches a deeper fallback
 * point. Releases and rapid-trigger release behaviour stay native.
 *
 * This header is pure logic: no stock RAM access, so it is host-testable.
 * The board port feeds it calibrated travel (micrometres) and a free-running
 * cycle counter, and asks it whether a native press may go through.
 *
 * RAM budget: the patch reservation has ~144 B free, so each key keeps one u8
 * timestamp and at most INTENT_SLOTS presses can be deferred at once.
 * When anything is unknown (uncalibrated clock, invalid sensor, slots full)
 * the logic fails open: the press goes through exactly as stock.
 */
#ifndef AE64_INTENT_TRIGGER_H
#define AE64_INTENT_TRIGGER_H
#include <stdbool.h>
#include <stdint.h>

#define INTENT_KEYS 64u
#define INTENT_SLOTS 4u
#define INTENT_CAL_TICKS 64u            /* ms used to measure cycles per ms */
#define INTENT_DEFAULT_DEEP_UM 1000u    /* slow presses fire here */
#define INTENT_DEFAULT_SPEED 25u        /* um per ms (= mm/s) counted as deliberate */
#define INTENT_MIN_DEEP_UM 100u
#define INTENT_MAX_DEEP_UM 2000u        /* stays inside u8 history range */
#define INTENT_MIN_SPEED 10u
#define INTENT_MAX_SPEED 1000u
#define INTENT_NONE 0xffu
#define INTENT_ARM_UM 40u               /* key counts as "at the top" here */
#ifndef INTENT_DEFAULT_ENABLED
#define INTENT_DEFAULT_ENABLED 1
#endif
/* Per-profile flash record, placed after the Main RGB record in the 8 KiB
 * profile allocation (board_port.c asserts the boundaries). */
#define INTENT_RECORD_OFFSET 0x1f00u
#define INTENT_RECORD_BYTES 32u

/* A held press. The owner is always key+1 (board_port gives each physical key
 * its own ledger identity), so the slot keeps instead where its speed window
 * started: travel in 8 um steps and the quarter-ms clock (v0.22). */
struct intent_slot { uint8_t key, usage, ref, at; };
#define intent_slot_used(sl) ((sl).key!=INTENT_NONE)

struct intent_state {
    uint64_t key_mask;      /* keys the gate applies to */
    uint64_t stale;         /* left the top more than INTENT_STALE_Q ago */
    uint64_t armed;         /* key has been at the top since its last output */
    uint32_t sample_cycle;  /* cycle of the last quarter-ms clock step */
    uint32_t cycles_per_ms; /* 0 until calibrated: gate disabled */
    uint32_t cal_cycle, cal_tick;
    uint16_t deep_um, speed;
    uint8_t enabled, cal_started, clock;   /* clock: free-running 0.25 ms units */
    uint8_t left[INTENT_KEYS];             /* clock when last seen at the top */
    struct intent_slot slot[INTENT_SLOTS];
};

static inline void intent_defaults(struct intent_state *s) {
    uint8_t *p=(uint8_t *)s;for(unsigned i=0;i<sizeof(*s);i++)p[i]=0;
    s->key_mask=~UINT64_C(0);
    s->deep_um=INTENT_DEFAULT_DEEP_UM;s->speed=INTENT_DEFAULT_SPEED;
    s->enabled=INTENT_DEFAULT_ENABLED;s->stale=~UINT64_C(0);
    for(unsigned i=0;i<INTENT_SLOTS;i++)s->slot[i].key=INTENT_NONE;
}

static inline bool intent_config_valid(uint8_t enabled,uint16_t deep_um,uint16_t speed) {
    return enabled<=1 && deep_um>=INTENT_MIN_DEEP_UM && deep_um<=INTENT_MAX_DEEP_UM &&
           speed>=INTENT_MIN_SPEED && speed<=INTENT_MAX_SPEED;
}

static inline bool intent_active(const struct intent_state *s) {
    return s->enabled && s->cycles_per_ms;
}

/* Measure the cycle counter against the 1 ms stock tick once after boot.
 * A counter that does not advance leaves the gate permanently disabled. */
static inline void intent_calibrate(struct intent_state *s,uint32_t tick,uint32_t cycle) {
    if(s->cycles_per_ms)return;
    if(!s->cal_started) { s->cal_started=1;s->cal_tick=tick;s->cal_cycle=cycle;s->sample_cycle=cycle;return; }
    uint32_t ticks=tick-s->cal_tick;
    if(ticks<INTENT_CAL_TICKS)return;
    uint32_t cpm=(cycle-s->cal_cycle)/ticks;
    /* Plausible core clocks 10 MHz .. 1 GHz; otherwise stay disabled. */
    if(cpm>=10000u && cpm<=1000000u) { s->cycles_per_ms=cpm;s->sample_cycle=cycle; }
    else { s->cal_tick=tick;s->cal_cycle=cycle; }
}

/* Transit timing (v0.16).
 * Each key remembers when it was last at the top (<= INTENT_ARM_UM). When it
 * reaches its actuation point, the average speed over that transit is
 *     (travel - INTENT_ARM_UM) / (time since it left the top).
 * A deliberate tap covers 0.04 -> 0.10 mm in ~1.2 ms (~48 mm/s); a resting
 * finger creeping at 10 mm/s needs ~6 ms, a super-slow touch tens of ms.
 * Sensor jitter can only move the start point by its own amplitude, so it
 * cannot make a creep look like a tap. v0.11-v0.15 instead measured speed
 * over 0.5..1.5 ms windows, where a few um of jitter read as tens of mm/s.
 * The clock advances in 0.25 ms steps; ages beyond INTENT_STALE_Q are "very
 * slow" (stale bit) so the 8-bit clock can wrap safely. */
#define INTENT_Q_PER_MS 4u
#define INTENT_STALE_Q 200u             /* 50 ms */
#define INTENT_MIN_DIST_UM 20u          /* below: actuation too close to the top to judge */
struct intent_scan { bool judge; };

static inline struct intent_scan intent_scan_begin(struct intent_state *s,uint32_t cycle) {
    struct intent_scan scan={false};
    if(!s->cycles_per_ms)return scan;
    uint32_t q=s->cycles_per_ms/INTENT_Q_PER_MS,steps=(cycle-s->sample_cycle)/q;
    if(!steps)return scan;
    if(steps>INTENT_STALE_Q)steps=INTENT_STALE_Q;    /* long gap: everything above the top is stale */
    s->sample_cycle=steps==INTENT_STALE_Q?cycle:s->sample_cycle+steps*q;
    s->clock=(uint8_t)(s->clock+steps);
    scan.judge=true;
    return scan;
}

static inline void intent_scan_key(struct intent_state *s,const struct intent_scan *scan,
                                   unsigned key,uint16_t travel_um,bool valid) {
    if(key>=INTENT_KEYS||!scan->judge)return;
    const uint64_t bit=UINT64_C(1)<<key;
    if(!valid) {                                    /* uncalibrated/faulty: not judged, presses pass */
        s->armed&=~bit;s->left[key]=s->clock;s->stale|=bit;
        return;
    }
    if(travel_um<=INTENT_ARM_UM) { s->left[key]=s->clock;s->stale&=~bit;s->armed|=bit;return; }
    if(!(s->stale&bit) && (uint8_t)(s->clock-s->left[key])>=INTENT_STALE_Q)s->stale|=bit;
}

static inline void intent_scan_end(struct intent_state *s,const struct intent_scan *scan,uint32_t cycle) {
    (void)s;(void)scan;(void)cycle;
}

/* Average speed since the key left the top, um/ms (= mm/s). 0 when stale,
 * 0xffff when the actuation point is too close to the top to judge. */
static inline uint16_t intent_transit_speed(const struct intent_state *s,unsigned key,uint16_t travel_um) {
    if(key>=INTENT_KEYS)return 0xffffu;
    if(s->stale&(UINT64_C(1)<<key))return 0;
    uint32_t dist=travel_um>INTENT_ARM_UM?travel_um-INTENT_ARM_UM:0u;
    if(dist<INTENT_MIN_DIST_UM)return 0xffffu;
    uint32_t age_us=((uint32_t)(uint8_t)(s->clock-s->left[key])+1u)*(1000u/INTENT_Q_PER_MS);
    uint32_t v=dist*1000u/age_us;return (uint16_t)(v>65534u?65534u:v);
}

/* May this held press fire now? (v0.22)
 * A press judged slow at the actuation point is re-judged on every pass while
 * it is held: it fires as soon as it is moving fast -- INTENT_HOLD_DIST_UM
 * covered at the press speed or faster inside a window of up to
 * INTENT_HOLD_WINDOW_Q -- or when it reaches the deep point. A real press that
 * starts gently (the finger only meets the cap) then speeds up fires a moment
 * after the actuation point instead of waiting for the deep point; a resting
 * or creeping finger never moves that fast and still waits.
 * Returns 0 = keep holding, 1 = fast now (*speed = window speed), 2 = deep or
 * not judged any more. */
#define INTENT_HOLD_DIST_UM 64u           /* > sensor jitter peak-to-peak (+-23 um) + the 8 um step */
#define INTENT_HOLD_WINDOW_Q 8u           /* 2 ms */
static inline unsigned intent_slot_step(const struct intent_state *s,struct intent_slot *slot,uint16_t travel_um,uint16_t *speed) {
    if(!intent_active(s) || travel_um>=s->deep_um || slot->key>=INTENT_KEYS || !(s->key_mask&(UINT64_C(1)<<slot->key)))return 2;
    uint16_t ref=(uint16_t)slot->ref*8u+4u;                 /* middle of its 8 um step */uint8_t q=(uint8_t)(s->clock-slot->at);
    if(travel_um<ref) { slot->ref=(uint8_t)(travel_um/8u);slot->at=s->clock;return 0; }  /* eased off: start over */
    uint32_t down=(uint32_t)travel_um-ref;
    if(down>=INTENT_HOLD_DIST_UM) {
        uint32_t v=down*1000u/(((uint32_t)q+1u)*(1000u/INTENT_Q_PER_MS));
        if(v>=s->speed) { if(speed)*speed=(uint16_t)(v>65534u?65534u:v);return 1; }
    }
    if(q>=INTENT_HOLD_WINDOW_Q) { slot->ref=(uint8_t)(travel_um/8u);slot->at=s->clock; }   /* slow so far: look again */
    return 0;
}
static inline bool intent_slot_ready(const struct intent_state *s,struct intent_slot *slot,uint16_t travel_um) {
    return intent_slot_step(s,slot,travel_um,0)!=0;
}
/* Time since the key left the top, quarter-ms steps; 255 = very slow / unknown. */
static inline uint8_t intent_age(const struct intent_state *s,unsigned key) {
    if(key>=INTENT_KEYS||(s->stale&(UINT64_C(1)<<key)))return 255u;
    uint8_t a=(uint8_t)(s->clock-s->left[key]);return a>=255u?254u:a;
}

/* May this press reach the keyboard ledger now?
 * Only a press that starts from the top is judged. Re-presses of a key that is
 * still physically down -- rapid-trigger re-actuation, SOCD handing a held key
 * back after its opposite is released, DKS stages -- always pass. */
static inline bool intent_allows(const struct intent_state *s,unsigned key,uint16_t travel_um) {
    if(!intent_active(s) || key>=INTENT_KEYS || !(s->key_mask&(UINT64_C(1)<<key)))return true;
    if(!(s->armed&(UINT64_C(1)<<key)))return true;
    if(travel_um>=s->deep_um)return true;
    uint16_t v=intent_transit_speed(s,key,travel_um);
    return v!=0xffffu ? v>=s->speed : true;          /* too close to the top: cannot judge, pass */
}

static inline int intent_find(const struct intent_state *s,unsigned key,uint8_t usage) {
    for(unsigned i=0;i<INTENT_SLOTS;i++)
        if(s->slot[i].key==key && key!=INTENT_NONE && s->slot[i].usage==usage)return (int)i;
    return -1;
}

/* Native press hook. Returns true when the press was deferred (swallowed). */
static inline void intent_disarm(struct intent_state *s,unsigned key) {
    if(key<INTENT_KEYS)s->armed&=~(UINT64_C(1)<<key);
}
static inline bool intent_defer(struct intent_state *s,unsigned key,uint8_t usage,uint8_t owner,uint16_t travel_um) {
    if(intent_allows(s,key,travel_um)) { intent_disarm(s,key);return false; }
    if(intent_find(s,key,usage)>=0)return true;        /* repeated held call */
    (void)owner;                                        /* always key+1 */
    for(unsigned i=0;i<INTENT_SLOTS;i++)if(s->slot[i].key==INTENT_NONE) {
        s->slot[i]=(struct intent_slot){(uint8_t)key,usage,(uint8_t)(travel_um>2040u?255u:travel_um/8u),s->clock};
        return true;
    }
    return false;                                       /* no room: fail open */
}

/* Native release hook. Returns true when the release belongs to a press that
 * never reached the ledger, so the native removal can be skipped. */
static inline bool intent_release(struct intent_state *s,unsigned key,uint8_t usage) {
    int i=intent_find(s,key,usage);
    if(i<0)return false;
    s->slot[i].key=INTENT_NONE;return true;
}


/* ---------- Intent on lift (v0.21) ----------
 * The same idea for letting go. A fast lift (a deliberate release) lets go at
 * the native release point. A slow lift -- a relaxing finger -- keeps the key
 * held until it is really up (INTENT_LIFT_TOP_UM), so you don't stop moving
 * by accident. The native release is parked in a lift slot; each key pass
 * measures how fast the key rises from there:
 *   - back at the top               -> release now
 *   - rose >= INTENT_LIFT_DIST_UM at >= the lift speed -> release now (fast lift,
 *     about half a millisecond after the native point)
 *   - slow                          -> keep holding; the window restarts every
 *     INTENT_LIFT_WINDOW_Q so a lift that speeds up later is still seen
 *   - pressed back down             -> stays held; the native re-press is
 *     swallowed (the PC never saw the key go up)
 * Lift speed 0 = the press speed. Only the key's own key-up is judged. */
#define INTENT_LIFT_SLOTS 3u
#define INTENT_LIFT_TOP_UM 300u
#define INTENT_LIFT_DIST_UM 40u
#define INTENT_LIFT_WINDOW_Q 8u          /* 2 ms */
#define INTENT_MAX_LIFT_SPEED 1000u
struct intent_lift_slot { uint16_t travel; uint8_t key, usage, owner, clock; };
struct intent_lift {
    uint16_t speed;                       /* 0 = same as press */
    uint8_t on, seq;                      /* seq/last: the last lift speed measured, for the app */
    uint16_t last;
    struct intent_lift_slot slot[INTENT_LIFT_SLOTS];
};
static inline bool intent_lift_valid(uint8_t on,uint16_t speed) { return on<=1 && speed<=INTENT_MAX_LIFT_SPEED; }
static inline void intent_lift_defaults(struct intent_lift *l) {
    uint8_t *p=(uint8_t *)l;for(unsigned i=0;i<sizeof(*l);i++)p[i]=0;
    for(unsigned i=0;i<INTENT_LIFT_SLOTS;i++)l->slot[i].key=INTENT_NONE;
}
static inline uint16_t intent_lift_threshold(const struct intent_state *s,const struct intent_lift *l) { return l->speed?l->speed:s->speed; }
static inline int intent_lift_find(const struct intent_lift *l,unsigned key,uint8_t usage) {
    for(unsigned i=0;i<INTENT_LIFT_SLOTS;i++)if(l->slot[i].key==key&&l->slot[i].usage==usage)return (int)i;
    return -1;
}
/* Native release of the key's own key-up. true = parked (do not release now). */
static inline bool intent_lift_park(struct intent_state *s,struct intent_lift *l,unsigned key,uint8_t usage,uint8_t owner,uint16_t travel_um) {
    if(!l->on||!intent_active(s)||key>=INTENT_KEYS||!(s->key_mask&(UINT64_C(1)<<key)))return false;
    if(travel_um<=INTENT_LIFT_TOP_UM)return false;
    if(intent_lift_find(l,key,usage)>=0)return true;
    for(unsigned i=0;i<INTENT_LIFT_SLOTS;i++)if(l->slot[i].key==INTENT_NONE) {
        l->slot[i]=(struct intent_lift_slot){travel_um,(uint8_t)key,usage,owner,s->clock};
        return true;
    }
    return false;                                       /* no room: release as stock */
}
/* A native press of a key whose release is parked: the PC still holds it, so
 * the press is swallowed and the slot dropped. true = swallow. */
static inline bool intent_lift_repress(struct intent_lift *l,unsigned key,uint8_t usage) {
    int i=intent_lift_find(l,key,usage);
    if(i<0)return false;
    l->slot[i].key=INTENT_NONE;return true;
}
/* One parked release, one key pass: 1 = release it now, 0 = keep holding. */
static inline int intent_lift_step(struct intent_state *s,struct intent_lift *l,unsigned i,uint16_t travel_um,bool valid) {
    struct intent_lift_slot *t=&l->slot[i];
    if(t->key==INTENT_NONE)return 0;
    if(!valid||!l->on||!intent_active(s)||!(s->key_mask&(UINT64_C(1)<<t->key))||travel_um<=INTENT_LIFT_TOP_UM)return 1;
    if(travel_um>t->travel) { t->travel=travel_um;t->clock=s->clock;return 0; }      /* going back down: new reference */
    uint8_t q=(uint8_t)(s->clock-t->clock);
    uint32_t rose=(uint32_t)t->travel-travel_um;
    if(rose>=INTENT_LIFT_DIST_UM) {
        uint32_t v=rose*1000u/(((uint32_t)q+1u)*(1000u/INTENT_Q_PER_MS));
        l->last=(uint16_t)(v>65534u?65534u:v);l->seq++;
        if(v>=intent_lift_threshold(s,l))return 1;
    }
    if(q>=INTENT_LIFT_WINDOW_Q) { t->travel=travel_um;t->clock=s->clock; }          /* slow so far: look again */
    return 0;
}
/* ---------- persistent record ---------- */
struct intent_config { uint8_t enabled; uint16_t deep_um,speed; uint64_t key_mask; uint8_t lift_on; uint16_t lift_speed; };

static inline uint32_t intent_crc32(const uint8_t *p,unsigned n) {
    uint32_t c=0xffffffffu;
    while(n--) { c^=*p++;for(unsigned b=0;b<8;b++)c=(c>>1)^(0xedb88320u&(0u-(c&1u))); }
    return ~c;
}
static inline void intent_put(uint8_t *p,uint64_t v,unsigned n) { for(unsigned i=0;i<n;i++)p[i]=(uint8_t)(v>>(8*i)); }
static inline uint64_t intent_get(const uint8_t *p,unsigned n) { uint64_t v=0;for(unsigned i=0;i<n;i++)v|=(uint64_t)p[i]<<(8*i);return v; }

static inline struct intent_config intent_current(const struct intent_state *s) {
    return (struct intent_config){s->enabled,s->deep_um,s->speed,s->key_mask,0,0};
}
static inline struct intent_config intent_default_config(void) {
    return (struct intent_config){INTENT_DEFAULT_ENABLED,INTENT_DEFAULT_DEEP_UM,INTENT_DEFAULT_SPEED,~UINT64_C(0),0,0};
}
static inline void intent_apply(struct intent_state *s,struct intent_config c) {
    s->enabled=c.enabled;s->deep_um=c.deep_um;s->speed=c.speed;s->key_mask=c.key_mask;
}
static inline void intent_record_encode(struct intent_config c,uint8_t profile,uint8_t out[INTENT_RECORD_BYTES]) {
    for(unsigned i=0;i<INTENT_RECORD_BYTES;i++)out[i]=0;
    out[0]='I';out[1]='N';out[2]='T';out[3]='1';out[4]=2;out[5]=profile;out[6]=c.enabled;
    intent_put(out+8,c.deep_um,2);intent_put(out+10,c.speed,2);intent_put(out+12,c.key_mask,8);
    out[20]=c.lift_on;intent_put(out+21,c.lift_speed,2);           /* v2 (v0.21): Intent on lift */
    intent_put(out+28,intent_crc32(out,28),4);
}
/* Erased flash (all 0xff), a different profile, bad CRC or out-of-range
 * values are rejected; the caller then uses defaults. */
static inline bool intent_record_decode(const uint8_t *in,uint8_t profile,struct intent_config *c) {
    if(!in||in[0]!='I'||in[1]!='N'||in[2]!='T'||in[3]!='1'||(in[4]!=1&&in[4]!=2)||in[5]!=profile||in[7])return false;
    for(unsigned i=in[4]==2?23u:20u;i<28;i++)if(in[i])return false;      /* v1 records: lift off */
    if((uint32_t)intent_get(in+28,4)!=intent_crc32(in,28))return false;
    struct intent_config v={in[6],(uint16_t)intent_get(in+8,2),(uint16_t)intent_get(in+10,2),intent_get(in+12,8),
                            in[4]==2?in[20]:0u,in[4]==2?(uint16_t)intent_get(in+21,2):0u};
    if(!intent_config_valid(v.enabled,v.deep_um,v.speed)||!intent_lift_valid(v.lift_on,v.lift_speed))return false;
    *c=v;return true;
}

static inline void intent_clear(struct intent_state *s) {
    for(unsigned i=0;i<INTENT_SLOTS;i++)s->slot[i].key=INTENT_NONE;
}
#endif
