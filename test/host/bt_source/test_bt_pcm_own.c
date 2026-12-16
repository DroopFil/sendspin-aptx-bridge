/*
 * Host tests of the PCM buffer's ownership (bt_pcm_own.h): every
 * interleaving of a stream start (take the start, free and place the
 * buffer, end) with a release (check, free, done) frees the buffer from
 * one side at a time, and nothing is lost: the start runs once the
 * release is over, a refused release frees nothing.
 */

#include <string.h>

#include "bt_pcm_own.h"
#include "check.h"

/* The steps of each side; a side that cannot go on (a start waiting for a release) stays at its step. */
enum { S_TAKE, S_FREE, S_END, S_DONE };
enum { R_BEGIN, R_FREE, R_END, R_DONE };

typedef struct {
    bt_pcm_own_t o;
    int s, r;
    bool r_refused;
    int buffer;          /* 1: allocated, 0: freed */
    int double_frees;
    bool released_after_end;
} world_t;

static bool step_stream(world_t *w)
{
    switch (w->s) {
    case S_TAKE:
        if (!bt_pcm_own_stream_begin(&w->o)) {
            return false;   /* retried later */
        }
        w->s = S_FREE;
        return true;
    case S_FREE:
        /* pcm_fit at the start: free the old buffer, place a new one */
        if (w->o.releasing) {
            w->double_frees++;   /* the release frees the same pointer right now */
        }
        w->buffer = 1;
        w->s = S_END;
        return true;
    case S_END:
        bt_pcm_own_stream_end(&w->o);
        w->s = S_DONE;
        return true;
    default:
        return false;
    }
}

static bool step_release(world_t *w)
{
    switch (w->r) {
    case R_BEGIN:
        if (!bt_pcm_own_release_begin(&w->o)) {
            w->r_refused = true;
            w->r = R_DONE;
            return true;
        }
        w->r = R_FREE;
        return true;
    case R_FREE:
        if (w->o.stream && w->s != S_TAKE) {
            w->double_frees++;
        }
        w->buffer = 0;
        w->released_after_end = w->s == S_DONE;
        w->r = R_END;
        return true;
    case R_END:
        bt_pcm_own_release_end(&w->o);
        w->r = R_DONE;
        return true;
    default:
        return false;
    }
}

static unsigned s_paths;

/* Every order of the two sides' steps. */
static void explore(world_t w, int depth)
{
    if (w.s == S_DONE && w.r == R_DONE) {
        s_paths++;
        CHECK_EQ(w.double_frees, 0);
        CHECK(!w.o.stream && !w.o.releasing);
        /* a release that went through ran entirely outside the stream: the stream's buffer survives it
         * unless the release came after the stream's end */
        CHECK(w.r_refused || w.buffer == 1 || w.released_after_end);
        return;
    }
    CHECK(depth < 32);
    if (depth >= 32) {
        return;
    }
    world_t a = w;
    bool moved = false;
    if (step_stream(&a)) {
        explore(a, depth + 1);
        moved = true;
    }
    world_t b = w;
    if (step_release(&b)) {
        explore(b, depth + 1);
        moved = true;
    }
    CHECK(moved);   /* never stuck */
}

static void test_interleavings(void)
{
    world_t w;
    memset(&w, 0, sizeof(w));
    w.buffer = 1;
    s_paths = 0;
    explore(w, 0);
    CHECK(s_paths >= 4);
}

/* A release while a stream holds the buffer is refused; after its end it goes through. */
static void test_release_refused(void)
{
    bt_pcm_own_t o = { 0 };
    CHECK(bt_pcm_own_stream_begin(&o));
    CHECK(!bt_pcm_own_release_begin(&o));
    bt_pcm_own_stream_end(&o);
    CHECK(bt_pcm_own_release_begin(&o));
    CHECK(!bt_pcm_own_stream_begin(&o));   /* a start waits for the release */
    CHECK(!bt_pcm_own_release_begin(&o));  /* and a second release is refused */
    bt_pcm_own_release_end(&o);
    CHECK(bt_pcm_own_stream_begin(&o));
}

int main(int argc, char **argv)
{
    const char *t = argc > 1 ? argv[1] : "";
    if (strcmp(t, "interleavings") == 0) test_interleavings();
    else if (strcmp(t, "release_refused") == 0) test_release_refused();
    else {
        fprintf(stderr, "unknown test %s\n", t);
        return 2;
    }
    return check_result(t);
}
