#include "dirty_queue.h"

/* head/tail are monotonically increasing counters, never masked
 * themselves -- only the index used to actually address recs[] is
 * masked. This makes "how many queued" a plain unsigned subtraction
 * (wraparound-safe: tail - head is correct even across a uint32_t wrap,
 * as long as the true count never exceeds UINT32_MAX, trivially true)
 * and keeps empty (head == tail) unambiguous from full without a
 * separate counter or sacrificing a slot. */
static uint32_t queue_count(const dirty_queue *q)
{
    return q->tail - q->head;
}

static dirty_rec *rec_at(dirty_queue *q, uint32_t index)
{
    return &q->recs[index & (DIRTY_QUEUE_CAPACITY - 1)];
}

/* Called from the consumer (server task) on every new connection AND every
 * detected mode switch -- NOT just once at cold start, despite dirty_rec's
 * own header comment suggesting that. The producer (render task, via card
 * hooks) can call dirty_queue_push() at any time with no lock, so this must
 * never touch producer-owned fields (tail, recs[]) -- a memset(q, 0, ...)
 * here raced against a concurrent push() can tear tail/recs[], leaving
 * dirty_queue_pop() handing back a garbage rect (wrong x/y/w/h) that gets
 * Hextile-encoded and sent to the client -- confirmed live as TigerVNC's
 * "Hextile out of bounds" surviving even after fixing the separate
 * amirfb_send_full_frame geometry-reread bug. Only touch consumer-owned
 * head (same "catch up to tail, discard anything queued" the doc comment
 * promises, done the same safe way dirty_queue_take_full_screen() already
 * does it) and full_screen_dirty, the one other field a consumer write to
 * is already the documented contract for (producer sets, consumer
 * clears -- see the struct's own comment). */
void dirty_queue_init(dirty_queue *q)
{
    q->full_screen_dirty = 0;
    q->head = q->tail;
}

void dirty_queue_push(dirty_queue *q, const dirty_rec *rec)
{
    uint32_t count;

    /* Already a superset of everything queued so far -- nothing to do,
     * and critically avoids the producer ever touching head (consumer-
     * owned) to "reset" the queue itself. The consumer resets it when it
     * next observes the flag, in dirty_queue_take_full_screen(). */
    if (q->full_screen_dirty)
        return;

    count = queue_count(q);

    if (count >= DIRTY_QUEUE_COALESCE_THRESHOLD) {
        /* issue #53: used to merge into recs[tail-1] in place, but that
         * slot is within [head, tail) -- already visible to a consumer
         * that may be mid-copy inside dirty_queue_pop(). A producer
         * mutating it concurrently (the whole reason this queue exists:
         * hooks run with no lock, sometimes at interrupt time) could hand
         * the consumer a torn struct, e.g. an old x with an already-
         * unioned, larger w -- an out-of-bounds rect, or a COPYRECT whose
         * size no longer matches its unrelated src_x/src_y. Degrading
         * straight to full-screen-dirty instead only ever touches this
         * flag (producer-owned by contract) and never an already-queued
         * record -- a rect at this depth isn't saving the consumer
         * anything over a full-frame update anyway. */
        q->full_screen_dirty = 1;
        return;
    }

    *rec_at(q, q->tail) = *rec;
    q->tail++;
}

size_t dirty_queue_pop(dirty_queue *q, dirty_rec *out, size_t max)
{
    size_t n = 0;

    while (n < max && q->head != q->tail) {
        out[n] = *rec_at(q, q->head);
        q->head++;
        n++;
    }
    return n;
}

int dirty_queue_take_full_screen(dirty_queue *q)
{
    if (!q->full_screen_dirty)
        return 0;

    q->full_screen_dirty = 0;
    /* Discard anything still queued: superseded by the full-frame update
     * the caller is about to send, and older than it besides. */
    q->head = q->tail;
    return 1;
}
