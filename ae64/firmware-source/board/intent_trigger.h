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
#define INTENT_RECORD_BYTES 48u           /* v4 (v0.45): 48; v1..v3 records are 32 */

/* A press being judged (v0.23). The owner is always key+1 (board_port gives
 * each physical key its own ledger identity), so it is not stored.
 *   ref/t0  start of the speed window (travel um, 1/16 ms clock)
 *   last/tl the previous pass (to spot a sudden step in the reading)
 *   tm      when it last moved down: still for a millisecond = start the window again
 *   at/tq   travel and quarter-ms clock when it crossed the actuation point */
struct intent_slot { uint8_t key, usage, flags, t0, tl, tq, tf, tm; uint16_t ref, last, at; uint8_t peak, approach; };   /* tm: when it last moved down; peak: fastest window, mm/s / 4; approach: top to actuation, mm/s / 4 (255 = not known) */
#define intent_slot_used(sl) ((sl).key!=INTENT_NONE)
#define INTENT_SLOT_RESTARTED 1u        /* judged slow at first: a later speed-up is "caught up" */
#define INTENT_SLOT_LONG 2u             /* held for over 50 ms: very slow */
/* v0.33: a press let go before it was judged ("let go", v0.24) is a real keystroke when it came down from the
 * top at the speed line or faster; it is then sent as a tap. States, all in the slot (so one press always
 * pairs with one release):
 *   TAP_PENDING  pressed on the PC, released by intent_flush INTENT_TAP_HOLD_Q later (so the PC sees it)
 *   TAP_HELD     pressed again while pending: stays down on the PC, released by the next native release */
#define INTENT_SLOT_TAP 4u
#define INTENT_SLOT_HELD 8u
#define INTENT_TAP_HOLD_Q 8u            /* 2 ms: two reports even at 1000 Hz polling */
#define INTENT_TOPS 6u                  /* keys tracked from the moment they leave the top */

struct intent_state {
    uint64_t key_mask;      /* keys the gate applies to */
    uint64_t armed;         /* key has been at the top since its last output */
    uint32_t sample_cycle;  /* cycle of the last quarter-ms clock step */
    uint32_t fine_cycle;    /* cycle of the last 1/16 ms step */
    uint32_t cycles_per_ms; /* 0 until calibrated: gate disabled */
    uint32_t cal_cycle, cal_tick;
    uint16_t deep_um, speed;
    uint8_t enabled, cal_started, clock, fine;   /* clock: 0.25 ms units, fine: 1/16 ms units, both free-running */
    struct intent_slot slot[INTENT_SLOTS];
    struct { uint8_t key, q; } top[INTENT_TOPS];   /* v0.33: when a key left the top (clock), for its approach speed */
};

static inline void intent_defaults(struct intent_state *s) {
    uint8_t *p=(uint8_t *)s;for(unsigned i=0;i<sizeof(*s);i++)p[i]=0;
    s->key_mask=~UINT64_C(0);
    s->deep_um=INTENT_DEFAULT_DEEP_UM;s->speed=INTENT_DEFAULT_SPEED;
    s->enabled=INTENT_DEFAULT_ENABLED;
    for(unsigned i=0;i<INTENT_SLOTS;i++)s->slot[i].key=INTENT_NONE;
    for(unsigned i=0;i<INTENT_TOPS;i++)s->top[i].key=INTENT_NONE;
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
    if(cpm>=10000u && cpm<=1000000u) { s->cycles_per_ms=cpm;s->sample_cycle=cycle;s->fine_cycle=cycle; }
    else { s->cal_tick=tick;s->cal_cycle=cycle; }
}

/* How a press is judged (v0.23).
 * v0.16-v0.22 timed the transit from the top (0.04 mm) to the actuation
 * point. On the AE64 Pro the reading near the top is not a faithful position:
 * a slow touch can sit at 0 and then step past a shallow actuation point in
 * one pass, which read as hundreds of mm/s. v0.23 judges the movement *after*
 * the actuation point instead, where the reading follows the key:
 *   - every press that starts from the top waits in a slot at its actuation
 *     point (a held press costs nothing: nothing has been sent yet);
 *   - it fires as soon as it has gone INTENT_HOLD_DIST_UM further at the speed
 *     line or faster. A deliberate press does that within a few tenths of a
 *     millisecond (64 um at 200 mm/s = 0.32 ms);
 *   - a single pass that jumps by more than any finger moves (INTENT_JUMP_*)
 *     is thrown away and the window starts after it;
 *   - slow or stopped: the window restarts (so a later speed-up is still
 *     caught), and the deep point fires it anyway; let go first: nothing sent.
 * Jitter cannot fake it: 64 um is above the sensor's peak-to-peak noise. */
#define INTENT_Q_PER_MS 4u
#define INTENT_FINE_PER_MS 16u
#define INTENT_HOLD_DIST_UM 64u
#define INTENT_JUMP_UM 48u                /* a step this big ... */
#define INTENT_JUMP_SPEED 500u            /* ... and this fast (mm/s, in one pass) is a reading step, not a finger */
struct intent_scan { bool judge; };

static inline struct intent_scan intent_scan_begin(struct intent_state *s,uint32_t cycle) {
    struct intent_scan scan={false};
    if(!s->cycles_per_ms)return scan;
    uint32_t f=s->cycles_per_ms/INTENT_FINE_PER_MS,fs=(cycle-s->fine_cycle)/f;
    if(fs) { if(fs>200u)fs=200u;s->fine_cycle=fs==200u?cycle:s->fine_cycle+fs*f;s->fine=(uint8_t)(s->fine+fs); }
    uint32_t q=s->cycles_per_ms/INTENT_Q_PER_MS,steps=(cycle-s->sample_cycle)/q;
    if(!steps)return scan;
    if(steps>200u)steps=200u;
    s->sample_cycle=steps==200u?cycle:s->sample_cycle+steps*q;
    s->clock=(uint8_t)(s->clock+steps);
    scan.judge=true;
    return scan;
}

static inline void intent_scan_key(struct intent_state *s,const struct intent_scan *scan,
                                   unsigned key,uint16_t travel_um,bool valid) {
    if(key>=INTENT_KEYS||!scan->judge)return;
    const uint64_t bit=UINT64_C(1)<<key;
    if(!valid) { s->armed&=~bit;return; }           /* uncalibrated/faulty: not judged, presses pass */
    if(travel_um<=INTENT_ARM_UM) {
        s->armed|=bit;
        for(unsigned i=0;i<INTENT_TOPS;i++)if(s->top[i].key==key)s->top[i].key=INTENT_NONE;
        return;
    }
    if(!(s->armed&bit))return;
    /* down from the top and not sent yet: remember when it left (the age saturates at 50 ms) */
    int free=-1,old=0;uint8_t oldest=0;
    for(unsigned i=0;i<INTENT_TOPS;i++) {
        if(s->top[i].key==key) { if((uint8_t)(s->clock-s->top[i].q)>=200u)s->top[i].q=(uint8_t)(s->clock-200u);return; }
        if(s->top[i].key==INTENT_NONE) { if(free<0)free=(int)i; }
        else if((uint8_t)(s->clock-s->top[i].q)>=oldest) { oldest=(uint8_t)(s->clock-s->top[i].q);old=(int)i; }
    }
    int i=free>=0?free:old;s->top[i].key=(uint8_t)key;s->top[i].q=s->clock;
}
/* Approach speed from leaving the top to now at travel_um, mm/s / 4; 255 = not known (fail open). */
static inline uint8_t intent_approach(const struct intent_state *s,unsigned key,uint16_t travel_um) {
    for(unsigned i=0;i<INTENT_TOPS;i++)if(s->top[i].key==key) {
        uint8_t q=(uint8_t)(s->clock-s->top[i].q);
        if(q>=200u)return 0;                                          /* over 50 ms: a creep */
        uint32_t v=(uint32_t)travel_um*INTENT_Q_PER_MS/(q?q:1u)/4u;
        return (uint8_t)(v>254u?254u:v);
    }
    return 255u;
}

static inline void intent_scan_end(struct intent_state *s,const struct intent_scan *scan,uint32_t cycle) {
    (void)s;(void)scan;(void)cycle;
}

/* One held press, one pass. 0 = keep holding, 1 = fast now (*speed = the
 * window's speed), 2 = deep point reached or no longer judged. */
static inline unsigned intent_slot_step(const struct intent_state *s,struct intent_slot *sl,uint16_t travel_um,uint16_t *speed) {
    if(!intent_active(s) || travel_um>=s->deep_um || sl->key>=INTENT_KEYS || !(s->key_mask&(UINT64_C(1)<<sl->key)))return 2;
    uint8_t now=s->fine,dts=(uint8_t)(now-sl->tl);unsigned go=0;
    if((uint8_t)(s->clock-sl->tq)>=200u)sl->flags|=INTENT_SLOT_LONG;
    if(travel_um>sl->last)sl->tm=now;
    if(travel_um<sl->ref || (uint8_t)(now-sl->tm)>=INTENT_FINE_PER_MS) { sl->ref=travel_um;sl->t0=now;sl->tm=now;sl->flags|=INTENT_SLOT_RESTARTED; }   /* eased off or stopped: start over from here */
    else if(travel_um>=sl->last+INTENT_JUMP_UM &&
            (uint32_t)(travel_um-sl->last)*INTENT_FINE_PER_MS>=(uint32_t)INTENT_JUMP_SPEED*(dts?dts:1u)) {
        sl->ref=travel_um;sl->t0=now;                                         /* a reading step: judge what follows */
    } else {
        uint32_t down=(uint32_t)travel_um-sl->ref,dt=(uint8_t)(now-sl->t0);
        const uint32_t window=INTENT_HOLD_DIST_UM*INTENT_FINE_PER_MS/INTENT_MIN_SPEED+8u;   /* 6.9 ms: long enough to measure any speed the line can be set to */
        if(down>=INTENT_HOLD_DIST_UM) {
            uint32_t v=down*INTENT_FINE_PER_MS/(dt?dt:1u);
            if(v/4u>sl->peak)sl->peak=(uint8_t)(v/4u>255u?255u:v/4u);   /* the press's speed whatever the line: for the speed finder */
            if(v>=s->speed) { if(speed)*speed=(uint16_t)(v>65534u?65534u:v);go=1; }
        }
        if(!go && dt>=window) { sl->ref=travel_um;sl->t0=now;sl->flags|=INTENT_SLOT_RESTARTED; }   /* slow so far: look again */
    }
    sl->last=travel_um;sl->tl=now;
    return go;
}
static inline bool intent_slot_ready(const struct intent_state *s,struct intent_slot *sl,uint16_t travel_um) {
    return intent_slot_step(s,sl,travel_um,0)!=0;
}
/* Average speed from the actuation point to now (um/ms = mm/s); 0 = very slow. */
static inline uint16_t intent_slot_average(const struct intent_state *s,const struct intent_slot *sl,uint16_t travel_um) {
    uint8_t q=(uint8_t)(s->clock-sl->tq);
    if((sl->flags&INTENT_SLOT_LONG)||q>=200u||travel_um<=sl->at)return 0;
    uint32_t v=(uint32_t)(travel_um-sl->at)*INTENT_Q_PER_MS/(q?q:1u);return (uint16_t)(v>65534u?65534u:v);
}

/* May this press reach the keyboard ledger now?
 * Only a press that starts from the top is judged (it waits in a slot).
 * Re-presses of a key that is still physically down -- rapid-trigger
 * re-actuation, SOCD handing a held key back after its opposite is released,
 * DKS stages -- always pass, and so does a press already at the deep point. */
static inline bool intent_allows(const struct intent_state *s,unsigned key,uint16_t travel_um) {
    if(!intent_active(s) || key>=INTENT_KEYS || !(s->key_mask&(UINT64_C(1)<<key)))return true;
    if(!(s->armed&(UINT64_C(1)<<key)))return true;
    return travel_um>=s->deep_um;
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
        s->slot[i]=(struct intent_slot){(uint8_t)key,usage,0,s->fine,s->fine,s->clock,s->fine,s->fine,travel_um,travel_um,travel_um,0,intent_approach(s,key,travel_um)};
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
/* v0.33, at the native release of a press that is still waiting: 0 = drop it (a slow creep let go again),
 * 1 = a keystroke: the caller presses it now and the slot keeps the release (TAP_PENDING),
 * 2 = the slot is already a tap: TAP_PENDING -> nothing more; TAP_HELD -> the caller releases it now. */
static inline unsigned intent_tap(struct intent_state *s,int i) {
    struct intent_slot *sl=&s->slot[i];
    if(sl->flags&INTENT_SLOT_HELD) { sl->key=INTENT_NONE;return 3; }
    if(sl->flags&INTENT_SLOT_TAP)return 2;
    uint32_t a=sl->approach==255u?0xffffu:(uint32_t)sl->approach*4u;
    if(a<s->speed && (uint32_t)sl->peak*4u<s->speed)return 0;
    sl->flags|=INTENT_SLOT_TAP;sl->tq=s->clock;
    return 1;
}
/* At a native press of the key: a tap still pending its release is pressed again, so it simply stays down
 * (TAP_HELD) and the native release that follows lets it go. true = swallow the press. */
static inline bool intent_tap_repress(struct intent_state *s,unsigned key,uint8_t usage) {
    int i=intent_find(s,key,usage);
    if(i<0||!(s->slot[i].flags&(INTENT_SLOT_TAP|INTENT_SLOT_HELD)))return false;
    s->slot[i].flags=(uint8_t)((s->slot[i].flags&~INTENT_SLOT_TAP)|INTENT_SLOT_HELD);return true;
}
/* Same, and hands back what the dropped press measured (fastest window, mm/s; deepest travel). */
static inline bool intent_drop(struct intent_state *s,unsigned key,uint8_t usage,uint16_t *peak,uint16_t *at) {
    int i=intent_find(s,key,usage);
    if(i<0)return false;
    *peak=(uint16_t)s->slot[i].peak*4u;*at=s->slot[i].last;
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
/* ---------- Ultraclick (v0.45) ----------
 * Intent's second action, as on the MG75 (firmware build 58): a press that is proven deliberate fires as soon as it
 * passes the Ultraclick point (0.10 mm), before the key's own actuation. The key's own actuation (the app sets it to
 * a click point, 1.20 mm by default) is where everything else fires: a slow press, a resting finger, sensor noise
 * and every key Ultraclick doesn't use. So nothing can fire at 0.10 mm unless a finger really moved it there.
 *   proven deliberate: from the top (armed), the key went INTENT_HOLD_DIST_UM down at the speed line or faster,
 *     in a window where it never stopped (1 ms) or eased off. A single reading step of the kind the AE64 makes
 *     near the top (INTENT_JUMP_*: big and sudden, from a key that was nearly still) starts the window after it,
 *     so a resting finger that "steps" past 0.10 mm is not a press. Two big steps in a row are a fast finger,
 *     not a reading step: the window then counts from before the first one (v0.23's rule restarted the window on
 *     every big step, so a really fast press, over ~400 mm/s, could never be proven).
 *   fired early: the board shows the key's press to the native processor (remaps, Fn layers, SOCD as usual) and
 *     remembers it (early). Its own press later, at the click point, is then hidden (the PC already has it) and
 *     its own release lets it go. A key let go before the click point is released by the board when it is back
 *     within a third of the Ultraclick point from the top (no own release ever comes for it).
 * Slots track the keys moving from the top (a key that stops for a long time gives its slot to a moving one). */
#define ULTRA_SLOTS 5u
#define ULTRA_MIN_UM 50u
#define ULTRA_MAX_UM 1000u
/* ref/t0: start of the window; last/tl: the previous pass; tm: when it last moved down;
 * pre/tp: where the window started before a big step (kept in case the next pass proves it real); big: the
 * previous pass was a big step */
struct ultra_slot { uint8_t key, t0, tm, tl, tp, big; uint16_t ref, last, pre; };
struct intent_ultra {
    uint64_t mask;                          /* keys Ultraclick may use (the app leaves out advanced keys and Fn) */
    uint64_t early;                         /* fired early, not yet handed over to the key's own press */
    uint16_t point;                         /* um; 0 = off */
    struct ultra_slot slot[ULTRA_SLOTS];
};
static inline bool intent_ultra_valid(uint16_t point) { return point==0u||(point>=ULTRA_MIN_UM&&point<=ULTRA_MAX_UM); }
static inline void intent_ultra_defaults(struct intent_ultra *u) {
    uint8_t *p=(uint8_t *)u;for(unsigned i=0;i<sizeof(*u);i++)p[i]=0;
    for(unsigned i=0;i<ULTRA_SLOTS;i++)u->slot[i].key=INTENT_NONE;
}
static inline bool intent_ultra_on(const struct intent_state *s,const struct intent_ultra *u) { return u->point&&intent_active(s); }
static inline void intent_ultra_forget(struct intent_ultra *u,unsigned key) {
    for(unsigned i=0;i<ULTRA_SLOTS;i++)if(u->slot[i].key==key)u->slot[i].key=INTENT_NONE;
}
/* One pass of a key that is armed, not pressed (no event pending, latch clear) and not early.
 * true = fire it now; *speed = the speed it proved (mm/s). */
static inline bool intent_ultra_step(const struct intent_state *s,struct intent_ultra *u,unsigned key,uint16_t travel,uint16_t *speed) {
    const uint8_t now=s->fine;
    int i=-1,free=-1,old=0;uint8_t oldest=0;
    for(unsigned j=0;j<ULTRA_SLOTS;j++) {
        if(u->slot[j].key==key) { i=(int)j;break; }
        if(u->slot[j].key==INTENT_NONE) { if(free<0)free=(int)j; }
        else if((uint8_t)(now-u->slot[j].tm)>=oldest) { oldest=(uint8_t)(now-u->slot[j].tm);old=(int)j; }
    }
    if(travel<=INTENT_ARM_UM) { if(i>=0)u->slot[i].key=INTENT_NONE;return false; }   /* at the top: a new press starts afresh */
    if(i<0) {
        i=free>=0?free:old;                                    /* all in use: the one that moved longest ago */
        /* the window starts where the key left the top; the first reading past it is its first step */
        u->slot[i]=(struct ultra_slot){(uint8_t)key,now,now,now,now,0,INTENT_ARM_UM,INTENT_ARM_UM,INTENT_ARM_UM};
    }
    struct ultra_slot *sl=&u->slot[i];
    const uint8_t dts=(uint8_t)(now-sl->tl);
    if(travel>sl->last)sl->tm=now;
    if(travel<sl->ref||(uint8_t)(now-sl->tm)>=INTENT_FINE_PER_MS) {          /* eased off, or still for 1 ms: start over */
        sl->ref=travel;sl->t0=now;sl->tm=now;sl->big=0;
    } else if(travel>=sl->last+INTENT_JUMP_UM &&
              (uint32_t)(travel-sl->last)*INTENT_FINE_PER_MS>=(uint32_t)INTENT_JUMP_SPEED*(dts?dts:1u)) {
        if(sl->big) { sl->ref=sl->pre;sl->t0=sl->tp; }                        /* a second big step: a fast finger */
        else { sl->pre=sl->ref;sl->tp=sl->t0;sl->ref=travel;sl->t0=now;sl->big=1; }   /* one big step: maybe the sensor */
    } else sl->big=0;
    bool go=false;
    const uint32_t down=(uint32_t)travel-sl->ref,dt=(uint8_t)(now-sl->t0);
    if(travel>=u->point&&down>=INTENT_HOLD_DIST_UM) {
        uint32_t v=down*INTENT_FINE_PER_MS/(dt?dt:1u);
        if(v>=s->speed) { if(speed)*speed=(uint16_t)(v>65534u?65534u:v);go=true; }
    }
    const uint32_t window=INTENT_HOLD_DIST_UM*INTENT_FINE_PER_MS/INTENT_MIN_SPEED+8u;   /* 6.9 ms */
    if(!go&&dt>=window) { sl->ref=travel;sl->t0=now;sl->big=0; }             /* slow so far: look again */
    sl->last=travel;sl->tl=now;
    if(go)sl->key=INTENT_NONE;
    return go;
}
/* An early key, one pass: true = let it go now (back near the top without ever reaching its own press, or its
 * reading is no longer valid). */
static inline bool intent_ultra_letgo(const struct intent_ultra *u,uint16_t travel,bool valid) {
    const uint16_t point=u->point?u->point:100u;
    return !valid||travel<point-point/3u;
}

/* ---------- persistent record ---------- */
struct intent_config { uint8_t enabled; uint16_t deep_um,speed; uint64_t key_mask; uint8_t lift_on; uint16_t lift_speed; uint8_t glow,glow_bright; uint16_t ultra; uint64_t ultra_mask; };
/* v3 (v0.40): the key press glow, [0] bit 0 on, bits 1..3 shape 0..6; brightness 1..255 */
static inline bool intent_glow_valid(uint8_t glow,uint8_t bright) { return !(glow&0xf0u)&&((glow>>1)&7u)<=6u&&(bright||!(glow&1u)); }

static inline uint32_t intent_crc32(const uint8_t *p,unsigned n) {
    uint32_t c=0xffffffffu;
    while(n--) { c^=*p++;for(unsigned b=0;b<8;b++)c=(c>>1)^(0xedb88320u&(0u-(c&1u))); }
    return ~c;
}
static inline void intent_put(uint8_t *p,uint64_t v,unsigned n) { for(unsigned i=0;i<n;i++)p[i]=(uint8_t)(v>>(8*i)); }
static inline uint64_t intent_get(const uint8_t *p,unsigned n) { uint64_t v=0;for(unsigned i=0;i<n;i++)v|=(uint64_t)p[i]<<(8*i);return v; }

static inline struct intent_config intent_current(const struct intent_state *s) {
    return (struct intent_config){s->enabled,s->deep_um,s->speed,s->key_mask,0,0,1,200,0,0};
}
static inline struct intent_config intent_default_config(void) {
    return (struct intent_config){INTENT_DEFAULT_ENABLED,INTENT_DEFAULT_DEEP_UM,INTENT_DEFAULT_SPEED,~UINT64_C(0),0,0,1,200,0,0};
}
static inline void intent_apply(struct intent_state *s,struct intent_config c) {
    s->enabled=c.enabled;s->deep_um=c.deep_um;s->speed=c.speed;s->key_mask=c.key_mask;
}
static inline void intent_record_encode(struct intent_config c,uint8_t profile,uint8_t out[INTENT_RECORD_BYTES]) {
    for(unsigned i=0;i<INTENT_RECORD_BYTES;i++)out[i]=0;
    out[0]='I';out[1]='N';out[2]='T';out[3]='1';out[4]=4;out[5]=profile;out[6]=c.enabled;
    intent_put(out+8,c.deep_um,2);intent_put(out+10,c.speed,2);intent_put(out+12,c.key_mask,8);
    out[20]=c.lift_on;intent_put(out+21,c.lift_speed,2);           /* v2 (v0.21): Intent on lift */
    out[23]=c.glow;out[24]=c.glow_bright;                          /* v3 (v0.40): key press glow */
    intent_put(out+25,c.ultra,2);intent_put(out+28,c.ultra_mask,8); /* v4 (v0.45): Ultraclick point, its keys */
    intent_put(out+44,intent_crc32(out,44),4);
}
/* Erased flash (all 0xff), a different profile, bad CRC or out-of-range
 * values are rejected; the caller then uses defaults. v1..v3 are 32 bytes (CRC at 28), v4 48 (CRC at 44). */
static inline bool intent_record_decode(const uint8_t *in,uint8_t profile,struct intent_config *c) {
    if(!in||in[0]!='I'||in[1]!='N'||in[2]!='T'||in[3]!='1'||(in[4]<1||in[4]>4)||in[5]!=profile||in[7])return false;
    const unsigned v=in[4],crc_at=v==4u?44u:28u;
    if(v==4u) { if(in[27])return false;for(unsigned i=36;i<44;i++)if(in[i])return false; }
    else for(unsigned i=v==3?25u:v==2?23u:20u;i<28;i++)if(in[i])return false;      /* v1 records: lift off */
    if((uint32_t)intent_get(in+crc_at,4)!=intent_crc32(in,crc_at))return false;
    struct intent_config x={in[6],(uint16_t)intent_get(in+8,2),(uint16_t)intent_get(in+10,2),intent_get(in+12,8),
                            v>=2?in[20]:0u,v>=2?(uint16_t)intent_get(in+21,2):0u,v>=3?in[23]:1u,v>=3?in[24]:200u,
                            v==4?(uint16_t)intent_get(in+25,2):0u,v==4?intent_get(in+28,8):0u};
    if(!intent_config_valid(x.enabled,x.deep_um,x.speed)||!intent_lift_valid(x.lift_on,x.lift_speed)||!intent_glow_valid(x.glow,x.glow_bright)||!intent_ultra_valid(x.ultra))return false;
    *c=x;return true;
}

static inline void intent_clear(struct intent_state *s) {
    for(unsigned i=0;i<INTENT_SLOTS;i++)s->slot[i].key=INTENT_NONE;
    for(unsigned i=0;i<INTENT_TOPS;i++)s->top[i].key=INTENT_NONE;
}
#endif
