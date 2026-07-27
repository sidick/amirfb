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

static void union_rect_into(dirty_rec *dst, const dirty_rec *src)
{
    uint16_t x1 = dst->x < src->x ? dst->x : src->x;
    uint16_t y1 = dst->y < src->y ? dst->y : src->y;
    uint16_t dst_x2 = (uint16_t)(dst->x + dst->w);
    uint16_t dst_y2 = (uint16_t)(dst->y + dst->h);
    uint16_t src_x2 = (uint16_t)(src->x + src->w);
    uint16_t src_y2 = (uint16_t)(src->y + src->h);
    uint16_t x2 = dst_x2 > src_x2 ? dst_x2 : src_x2;
    uint16_t y2 = dst_y2 > src_y2 ? dst_y2 : src_y2;

    dst->x  = x1;
    dst->y  = y1;
    dst->w  = (uint16_t)(x2 - x1);
    dst->h  = (uint16_t)(y2 - y1);
    /* Downgrade to GENERIC unconditionally: a coalesced record no longer
     * corresponds to any single accelerated op, so the consumer must
     * re-encode it from the shadow buffer rather than try to synthesise
     * RRE/CopyRect for it. Always safe -- a superset of both inputs. */
    dst->op = DIRTY_OP_GENERIC;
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
 * does it) and the two fields a consumer write to is already the documented
 * contract for (full_screen_dirty: producer sets, consumer clears -- see
 * the struct's own comment; screen_w/screen_h: benign if the producer's
 * concurrent read in push()'s degrade-area check tears, unlike tail/recs). */
void dirty_queue_init(dirty_queue *q, uint16_t screen_w, uint16_t screen_h)
{
    q->screen_w = screen_w;
    q->screen_h = screen_h;
    q->full_screen_dirty = 0;
    q->head = q->tail;
}

/* Once a coalesced rect covers this much of the screen's area, treat it
 * as full-screen-dirty rather than keep growing it: any further pressure
 * would just keep merging into an ever-larger rect forever (count can
 * never reach DIRTY_QUEUE_CAPACITY through push() alone once coalescing
 * has started -- tail simply stops advancing), and a rect this large
 * isn't saving the consumer anything over a full-frame update anyway. */
#define DIRTY_QUEUE_DEGRADE_AREA_NUM 3
#define DIRTY_QUEUE_DEGRADE_AREA_DEN 4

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
        /* Merge into the most recently pushed record rather than
         * appending a new one. Simple and always correct (the union is
         * never smaller than either input); a future optimisation could
         * search for a specifically overlapping record instead of always
         * the tail, at the cost of a producer-side scan we don't want
         * given hooks must return in microseconds. */
        dirty_rec *last = rec_at(q, q->tail - 1);
        uint32_t area, screen_area;

        union_rect_into(last, rec);

        area = (uint32_t)last->w * last->h;
        screen_area = (uint32_t)q->screen_w * q->screen_h;
        if (screen_area > 0 &&
            area * DIRTY_QUEUE_DEGRADE_AREA_DEN >=
                screen_area * DIRTY_QUEUE_DEGRADE_AREA_NUM)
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
