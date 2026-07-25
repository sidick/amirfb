/*
 * dirty_queue.h -- the queue between card render hooks and the server
 * task (Phase 2, issue #5).
 *
 * Per docs/proposal.md "Execution model": card hooks run in the
 * rendering task's context -- every application passes through them,
 * often holding layer/Intuition locks, and some paths run at interrupt
 * time -- so they can never touch the network or block. A hook's entire
 * job is to push a compact op record into this ring buffer and return in
 * microseconds; the server process (a separate task, owns bsdsocket)
 * drains it asynchronously.
 *
 * Single-writer/single-reader discipline, no Forbid(): the producer
 * (any hook, but only ever one at a time -- Intuition/layer locking
 * already serialises access to a given bitmap) only ever writes `tail`
 * and only ever reads `head`; the consumer (the one server task) only
 * ever writes `head` and only ever reads `tail`. Each is a plain
 * uint32_t, so a m68k MOVE.L write of either is a single, uninterruptible
 * instruction -- safe against a hook running at interrupt time with no
 * extra locking needed. This is why capacity is required to be a power
 * of two (index wrap via masking, not modulo, and no ambiguity between
 * "empty" and "full" when comparing plain head/tail).
 *
 * The producer never blocks: dirty_queue_push() always returns
 * immediately. Under pressure (queue past its coalesce threshold) it
 * merges the incoming rect into the most recent record instead of
 * appending a new one, downgrading that record to DIRTY_OP_GENERIC
 * (always a safe superset: "just re-scan this rect from the shadow
 * buffer", regardless of which operations contributed to it). Once
 * coalescing starts, tail stops advancing -- count freezes at the
 * threshold, so a naive "queue is completely full" check could never
 * fire through push() alone (a real bug this module's own host tests
 * caught). The actual "degrading in the limit" trigger the proposal
 * describes is area-based instead: if the coalesced rect grows to cover
 * most of the screen (dirty_queue_init()'s screen_w/screen_h), tracking
 * it as a rect at all has stopped being worthwhile, so the driver sets
 * the full-screen-dirty flag -- a safe superset of everything queued so
 * far -- and leaves the stale ring contents for the consumer to discard
 * (dirty_queue_take_full_screen() resets head=tail, since only the
 * consumer may write head). This is the proposal's "self-regulating
 * scheme": slow clients (a slow-draining server) get fewer, larger
 * updates, never more queue pressure fed back into the producer.
 */
#ifndef AMIRFB_DIRTY_QUEUE_H
#define AMIRFB_DIRTY_QUEUE_H

#include "rfb_types.h"

typedef enum {
    DIRTY_OP_FILLRECT = 1,  /* solid rect, colour in dirty_rec.color (native pixel value) */
    DIRTY_OP_COPYRECT,      /* screen-to-screen blit: (src_x,src_y)-sized-(w,h) -> (x,y) */
    DIRTY_OP_GENERIC,       /* anything else (BlitTemplate/Pattern, DrawLine, direct CPU
                             * writes under LockBitMap) -- no synthesis possible, the
                             * consumer must re-encode this rect from the shadow buffer */
    DIRTY_OP_PALETTE        /* colour-only change (CLUT screens); rect covers the
                             * affected bitmap area, palette snapshot is the consumer's
                             * job to capture (out of scope until 8-bit CLUT, issue #11) */
} dirty_op_type;

typedef struct {
    uint16_t x, y, w, h;
    dirty_op_type op;
    uint16_t src_x, src_y;  /* DIRTY_OP_COPYRECT only */
    uint32_t color;         /* DIRTY_OP_FILLRECT only */
} dirty_rec;

/* Power of two, so index wrap is a mask, not a modulo -- required by the
 * ring's wrap arithmetic. 32 records is small (32 * ~20 bytes = ~640
 * bytes, negligible against the arena budget) and never actually gets
 * exhausted: coalescing caps real depth at the threshold below well
 * before the array runs out, absorbing further pressure by growing the
 * last record's bounding box instead. */
#define DIRTY_QUEUE_CAPACITY 32
#define DIRTY_QUEUE_COALESCE_THRESHOLD ((DIRTY_QUEUE_CAPACITY * 3) / 4)

typedef struct {
    dirty_rec recs[DIRTY_QUEUE_CAPACITY];
    /* Monotonically increasing, not masked -- wrap arithmetic and the
     * empty/full distinction both fall out of plain unsigned subtraction
     * (count = tail - head), so head/tail themselves never need masking,
     * only the index used to actually address recs[]. */
    uint32_t head;   /* consumer-owned: only the consumer writes this */
    uint32_t tail;   /* producer-owned: only the producer writes this */
    uint8_t  full_screen_dirty;  /* degrade flag: producer sets, consumer clears */
    uint16_t screen_w, screen_h; /* set once by dirty_queue_init(); see below */
} dirty_queue;

/* screen_w/screen_h are needed only to recognise "the coalesced rect
 * already covers most of the screen" (see dirty_queue_push()) -- the
 * degrade path a naive count-based check can't reach, since once
 * coalescing starts, tail stops advancing and count freezes at the
 * threshold forever (a real bug caught by this module's own host tests:
 * the queue can never actually run out of room through push() alone). */
void dirty_queue_init(dirty_queue *q, uint16_t screen_w, uint16_t screen_h);

/* Producer side. Never blocks, never fails -- see the coalescing/degrade
 * policy above. */
void dirty_queue_push(dirty_queue *q, const dirty_rec *rec);

/* Consumer side: pop up to max records into out[], returns count actually
 * popped (0 if the queue is currently empty). Does not look at
 * full_screen_dirty -- callers should check that first via
 * dirty_queue_take_full_screen() each drain cycle, since when it's set
 * the queue was emptied and individual records would be redundant with
 * (and older than) the full-frame update it calls for. */
size_t dirty_queue_pop(dirty_queue *q, dirty_rec *out, size_t max);

/* Consumer side: atomically test-and-clear the full-screen-dirty flag.
 * Returns non-zero if it was set. */
int dirty_queue_take_full_screen(dirty_queue *q);

#endif /* AMIRFB_DIRTY_QUEUE_H */
