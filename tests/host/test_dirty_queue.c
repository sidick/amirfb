/*
 * Host unit tests for the dirty-region ring buffer (Phase 2, issue #5):
 * push/pop ordering, wraparound, the coalesce-under-pressure policy, and
 * the full-screen-dirty degrade path. No Amiga, no emulator -- pure data
 * structure logic, run via `make test`.
 */
#include <stdio.h>
#include <string.h>

#include "../../src/rfb/dirty_queue.h"

static int failures;

#define CHECK(cond) do { \
    if (!(cond)) { \
        failures++; \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    } \
} while (0)

static dirty_rec make_rec(dirty_op_type op, int x, int y, int w, int h)
{
    dirty_rec r;
    memset(&r, 0, sizeof(r));
    r.op = op;
    r.x = (uint16_t)x; r.y = (uint16_t)y; r.w = (uint16_t)w; r.h = (uint16_t)h;
    return r;
}

static void test_empty_queue(void)
{
    dirty_queue q;
    dirty_rec out[4];

    dirty_queue_init(&q, 800, 600);
    CHECK(dirty_queue_pop(&q, out, 4) == 0);
    CHECK(dirty_queue_take_full_screen(&q) == 0);
}

static void test_basic_push_pop_order(void)
{
    dirty_queue q;
    dirty_rec out[8];
    size_t n;

    dirty_queue_init(&q, 800, 600);
    {
        dirty_rec r = make_rec(DIRTY_OP_FILLRECT, 10, 20, 30, 40);
        r.color = 0xF800;
        dirty_queue_push(&q, &r);
    }
    {
        dirty_rec r = make_rec(DIRTY_OP_COPYRECT, 100, 100, 50, 50);
        r.src_x = 0; r.src_y = 0;
        dirty_queue_push(&q, &r);
    }

    n = dirty_queue_pop(&q, out, 8);
    CHECK(n == 2);
    CHECK(out[0].op == DIRTY_OP_FILLRECT);
    CHECK(out[0].x == 10 && out[0].y == 20 && out[0].w == 30 && out[0].h == 40);
    CHECK(out[0].color == 0xF800);
    CHECK(out[1].op == DIRTY_OP_COPYRECT);
    CHECK(out[1].x == 100 && out[1].src_x == 0);

    /* Drained: nothing left. */
    CHECK(dirty_queue_pop(&q, out, 8) == 0);
}

static void test_pop_respects_max(void)
{
    dirty_queue q;
    dirty_rec out[8];
    int i;

    dirty_queue_init(&q, 800, 600);
    for (i = 0; i < 5; i++) {
        dirty_rec r = make_rec(DIRTY_OP_GENERIC, i, i, 1, 1);
        dirty_queue_push(&q, &r);
    }

    CHECK(dirty_queue_pop(&q, out, 3) == 3);
    CHECK(out[0].x == 0 && out[1].x == 1 && out[2].x == 2);
    CHECK(dirty_queue_pop(&q, out, 8) == 2);
    CHECK(out[0].x == 3 && out[1].x == 4);
}

/* Push/pop one at a time, many more times than DIRTY_QUEUE_CAPACITY, to
 * exercise index wraparound in rec_at()'s masking -- occupancy stays at
 * 1 throughout, so this never touches the coalesce/degrade paths, purely
 * testing that wrapping around the ring repeatedly preserves ordering. */
static void test_wraparound(void)
{
    dirty_queue q;
    dirty_rec out[1];
    int i;

    dirty_queue_init(&q, 800, 600);
    for (i = 0; i < DIRTY_QUEUE_CAPACITY * 3 + 5; i++) {
        dirty_rec r = make_rec(DIRTY_OP_GENERIC, i & 0xFFFF, 0, 1, 1);
        dirty_queue_push(&q, &r);
        CHECK(dirty_queue_pop(&q, out, 1) == 1);
        CHECK(out[0].x == (uint16_t)i);
    }
    CHECK(q.full_screen_dirty == 0);
}

/* Push enough records without draining to cross the coalesce threshold;
 * subsequent pushes should merge into the last record (bounding union,
 * downgraded to GENERIC) rather than growing the queue further. */
static void test_coalesce_under_pressure(void)
{
    dirty_queue q;
    dirty_rec out[DIRTY_QUEUE_CAPACITY];
    size_t n;
    int i;

    dirty_queue_init(&q, 800, 600);
    for (i = 0; i < DIRTY_QUEUE_COALESCE_THRESHOLD; i++) {
        dirty_rec r = make_rec(DIRTY_OP_FILLRECT, i, 0, 1, 1);
        dirty_queue_push(&q, &r);
    }
    CHECK(q.tail - q.head == (uint32_t)DIRTY_QUEUE_COALESCE_THRESHOLD);

    /* This push should coalesce, not grow the queue. */
    {
        dirty_rec r = make_rec(DIRTY_OP_FILLRECT, 500, 500, 2, 2);
        dirty_queue_push(&q, &r);
    }
    CHECK(q.tail - q.head == (uint32_t)DIRTY_QUEUE_COALESCE_THRESHOLD);
    CHECK(q.full_screen_dirty == 0);

    n = dirty_queue_pop(&q, out, DIRTY_QUEUE_CAPACITY);
    CHECK(n == (size_t)DIRTY_QUEUE_COALESCE_THRESHOLD);
    /* The last record was coalesced: bounding union of (thresh-1,0,1,1)
     * and (500,500,2,2), downgraded to GENERIC. */
    {
        const dirty_rec *last = &out[n - 1];
        CHECK(last->op == DIRTY_OP_GENERIC);
        CHECK(last->x == (uint16_t)(DIRTY_QUEUE_COALESCE_THRESHOLD - 1));
        CHECK(last->y == 0);
        CHECK(last->x + last->w == 502); /* 500+2 */
        CHECK(last->y + last->h == 502);
    }
    /* Earlier records untouched by the merge. */
    CHECK(out[0].op == DIRTY_OP_FILLRECT && out[0].x == 0);
}

static void test_union_rect_math(void)
{
    dirty_queue q;
    dirty_rec out[DIRTY_QUEUE_CAPACITY];
    int i;

    /* Fill to exactly the threshold with distinct rects, then push one
     * disjoint rect and check the union covers precisely both bounding
     * boxes (not e.g. an off-by-one). */
    dirty_queue_init(&q, 800, 600);
    for (i = 0; i < DIRTY_QUEUE_COALESCE_THRESHOLD - 1; i++) {
        dirty_rec r = make_rec(DIRTY_OP_GENERIC, 0, 0, 1, 1);
        dirty_queue_push(&q, &r);
    }
    {
        dirty_rec r = make_rec(DIRTY_OP_FILLRECT, 10, 10, 5, 5); /* covers (10,10)-(15,15) */
        dirty_queue_push(&q, &r);
    }
    {
        dirty_rec r = make_rec(DIRTY_OP_FILLRECT, 20, 5, 3, 3); /* covers (20,5)-(23,8) */
        dirty_queue_push(&q, &r);
    }

    dirty_queue_pop(&q, out, DIRTY_QUEUE_CAPACITY);
    {
        const dirty_rec *last = &out[DIRTY_QUEUE_COALESCE_THRESHOLD - 1];
        /* union of (10,10,5,5) and (20,5,3,3): x=min(10,20)=10, y=min(10,5)=5,
         * x2=max(15,23)=23, y2=max(15,8)=15 -> x=10,y=5,w=13,h=10 */
        CHECK(last->x == 10 && last->y == 5);
        CHECK(last->w == 13 && last->h == 10);
        CHECK(last->op == DIRTY_OP_GENERIC);
    }
}

/* Cross the coalesce threshold with tiny rects (no degrade yet -- their
 * merged area is negligible), then push one large rect that alone
 * exceeds the degrade-area fraction of the 800x600 screen. This is the
 * real trigger for "degrading in the limit to a single full-screen-dirty
 * flag": count freezes at the threshold once coalescing starts, so it
 * can never itself reach DIRTY_QUEUE_CAPACITY (the bug this test caught
 * in its first version, which tried exactly that and never saw the flag
 * get set). */
static void test_full_screen_degrade(void)
{
    dirty_queue q;
    dirty_rec out[DIRTY_QUEUE_CAPACITY];
    int i;

    dirty_queue_init(&q, 800, 600);
    for (i = 0; i < DIRTY_QUEUE_COALESCE_THRESHOLD; i++) {
        dirty_rec r = make_rec(DIRTY_OP_GENERIC, i, 0, 1, 1);
        dirty_queue_push(&q, &r);
    }
    CHECK(q.full_screen_dirty == 0);

    {
        /* 700*600 = 420,000, well past 3/4 of 800*600 = 360,000. */
        dirty_rec r = make_rec(DIRTY_OP_FILLRECT, 0, 0, 700, 600);
        dirty_queue_push(&q, &r);
    }
    CHECK(q.full_screen_dirty == 1);

    /* Further pushes while the flag is set must not touch head (consumer-
     * owned) or otherwise misbehave. */
    {
        dirty_rec r = make_rec(DIRTY_OP_GENERIC, 999, 999, 1, 1);
        dirty_queue_push(&q, &r);
    }
    CHECK(q.full_screen_dirty == 1);

    CHECK(dirty_queue_take_full_screen(&q) == 1);
    CHECK(q.full_screen_dirty == 0);
    /* Queue was reset as part of taking the flag -- nothing to drain. */
    CHECK(dirty_queue_pop(&q, out, DIRTY_QUEUE_CAPACITY) == 0);
    /* Only fires once. */
    CHECK(dirty_queue_take_full_screen(&q) == 0);

    /* Queue is usable again after the degrade/take cycle. */
    {
        dirty_rec r = make_rec(DIRTY_OP_FILLRECT, 1, 2, 3, 4);
        dirty_queue_push(&q, &r);
    }
    CHECK(dirty_queue_pop(&q, out, 1) == 1);
    CHECK(out[0].x == 1 && out[0].op == DIRTY_OP_FILLRECT);
}

int main(void)
{
    test_empty_queue();
    test_basic_push_pop_order();
    test_pop_respects_max();
    test_wraparound();
    test_coalesce_under_pressure();
    test_union_rect_math();
    test_full_screen_degrade();

    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("all dirty queue tests passed\n");
    return 0;
}
