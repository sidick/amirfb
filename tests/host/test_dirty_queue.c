/*
 * Host unit tests for the dirty-region ring buffer (Phase 2, issue #5):
 * push/pop ordering, wraparound, the coalesce-threshold degrade policy
 * (issue #53), and the full-screen-dirty degrade path. No Amiga, no
 * emulator -- pure data structure logic, run via `make test`.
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

    dirty_queue_init(&q);
    CHECK(dirty_queue_pop(&q, out, 4) == 0);
    CHECK(dirty_queue_take_full_screen(&q) == 0);
}

static void test_basic_push_pop_order(void)
{
    dirty_queue q;
    dirty_rec out[8];
    size_t n;

    dirty_queue_init(&q);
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

    dirty_queue_init(&q);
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

    dirty_queue_init(&q);
    for (i = 0; i < DIRTY_QUEUE_CAPACITY * 3 + 5; i++) {
        dirty_rec r = make_rec(DIRTY_OP_GENERIC, i & 0xFFFF, 0, 1, 1);
        dirty_queue_push(&q, &r);
        CHECK(dirty_queue_pop(&q, out, 1) == 1);
        CHECK(out[0].x == (uint16_t)i);
    }
    CHECK(q.full_screen_dirty == 0);
}

/* Push enough records without draining to cross the coalesce threshold;
 * the crossing push must degrade straight to full-screen-dirty rather
 * than mutate the already-published last record in place (issue #53 --
 * that record sits within [head, tail), visible to a consumer that could
 * be mid-copy inside dirty_queue_pop()). */
static void test_coalesce_under_pressure(void)
{
    dirty_queue q;
    dirty_rec out[DIRTY_QUEUE_CAPACITY];
    int i;

    dirty_queue_init(&q);
    for (i = 0; i < DIRTY_QUEUE_COALESCE_THRESHOLD; i++) {
        dirty_rec r = make_rec(DIRTY_OP_FILLRECT, i, 0, 1, 1);
        dirty_queue_push(&q, &r);
    }
    CHECK(q.tail - q.head == (uint32_t)DIRTY_QUEUE_COALESCE_THRESHOLD);
    CHECK(q.full_screen_dirty == 0);

    /* This push crosses the threshold: degrade, don't grow or mutate. */
    {
        dirty_rec r = make_rec(DIRTY_OP_FILLRECT, 500, 500, 2, 2);
        dirty_queue_push(&q, &r);
    }
    CHECK(q.full_screen_dirty == 1);
    /* Records queued before the threshold was crossed are untouched --
     * the degrade flag doesn't rewrite them, just supersedes them. */
    CHECK(q.tail - q.head == (uint32_t)DIRTY_QUEUE_COALESCE_THRESHOLD);
    {
        size_t n = dirty_queue_pop(&q, out, 1);
        CHECK(n == 1);
        CHECK(out[0].op == DIRTY_OP_FILLRECT && out[0].x == 0);
    }
}

/* Further pushes once full_screen_dirty is set must be pure no-ops --
 * checked directly rather than via any leftover union/area arithmetic
 * (issue #53 removed the area-based coalescing path entirely). */
static void test_pushes_after_degrade_are_noop(void)
{
    dirty_queue q;
    int i;

    dirty_queue_init(&q);
    for (i = 0; i < DIRTY_QUEUE_COALESCE_THRESHOLD; i++) {
        dirty_rec r = make_rec(DIRTY_OP_GENERIC, 0, 0, 1, 1);
        dirty_queue_push(&q, &r);
    }
    {
        dirty_rec r = make_rec(DIRTY_OP_FILLRECT, 1, 1, 1, 1);
        dirty_queue_push(&q, &r);
    }
    CHECK(q.full_screen_dirty == 1);
    {
        uint32_t tail_before = q.tail;
        dirty_rec r = make_rec(DIRTY_OP_GENERIC, 999, 999, 1, 1);
        dirty_queue_push(&q, &r);
        CHECK(q.tail == tail_before);
        CHECK(q.full_screen_dirty == 1);
    }
}

/* Exercises the full degrade/take/reuse cycle: crossing the threshold
 * sets the flag, dirty_queue_take_full_screen() consumes it exactly
 * once and discards whatever was still queued, and the queue is usable
 * again afterward. */
static void test_full_screen_degrade(void)
{
    dirty_queue q;
    dirty_rec out[DIRTY_QUEUE_CAPACITY];
    int i;

    dirty_queue_init(&q);
    for (i = 0; i < DIRTY_QUEUE_COALESCE_THRESHOLD; i++) {
        dirty_rec r = make_rec(DIRTY_OP_GENERIC, i, 0, 1, 1);
        dirty_queue_push(&q, &r);
    }
    CHECK(q.full_screen_dirty == 0);

    {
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
    test_pushes_after_degrade_are_noop();
    test_full_screen_degrade();

    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("all dirty queue tests passed\n");
    return 0;
}
