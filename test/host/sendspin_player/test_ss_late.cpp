/*
 * Host tests of the late-stream recovery of components/sendspin_player
 * (ss_late.h, header only). The sync-task hook and the restart that apply
 * it are target-only.
 *
 * The timelines come from a small model of the sending side as the server
 * behaves: it produces each chunk a fixed lead ahead of its play time,
 * writes it to its socket while its count of the player's buffer (chunks
 * sent and not yet past their play time) is below the announced capacity
 * and the socket buffer has room, and drops a chunk whose play time has
 * passed when it leaves its queue. The network delivers the socket's bytes
 * at a rate given per scenario as a multiple of the stream rate (0: a
 * stall). The player converts play times with the Sendspin library's own
 * clock filter (its time_filter.cpp, built here as it is), fed one
 * measurement per time-sync burst while the replies are not stuck behind
 * audio (the first burst of a connection runs before its stream starts). A chunk that arrives after its whole duration has passed is late.
 * A restart drops the connection with both queues, and after the
 * reconnection the server joins the player at the playhead, a start lead
 * ahead.
 */

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>

extern "C" {
#include "check.h"
}
#include "ss_late.h"
#include "time_filter.h"

namespace {

constexpr int64_t DT = 5000;          // model step
constexpr int64_t CHUNK = 85333;      // 8192 frames at 96 kHz
constexpr int64_t LEAD = 5000000;     // the server produces this far ahead
constexpr int64_t O0 = 1000000000;    // server clock minus player clock
constexpr int64_t BURST = 9000000;    // time-sync burst interval
constexpr int64_t SYNC_AFTER = 300000; // first time-sync answer after a connection
constexpr int64_t RECONNECT = 1700000; // restart to the first chunk of the new connection's stream
constexpr int64_t START_LEAD = 500000; // a joining player's lead

struct Params {
    int64_t capacity_us = 1660000; // announced capacity, in audio at the stream's rate
    int64_t socket_us = 1900000;   // the sender's socket buffer, in audio
    int64_t duration_us = 180000000;
    bool recovery = true;
    ss_late_cfg_t cfg = SS_LATE_CFG_DEFAULT;
    std::function<double(int64_t)> rate;          // delivery rate, multiple of the stream rate
    std::function<int64_t(int64_t, int)> bias;    // measurement error (t, measurement index of the connection)
};

struct Outcome {
    uint32_t actions = 0;
    int64_t played_us = 0;     // audio of chunks that arrived in time
    int64_t longest_late_us = 0; // longest stretch from a late chunk to the next playable one
    int64_t first_action_us = -1;
    int64_t late_after_us = 0; // late chunks' audio from 30 s after the last action on
    int64_t last_action_us = -1;
    ss_late_t state;
};

Outcome run(const Params &p)
{
    Outcome o;
    ss_late_t &s = o.state;
    ss_late_init(&s, &p.cfg);

    bool connected = true;
    int64_t reconnect_at = 0;
    auto filter = std::make_unique<sendspin::SendspinTimeFilter>();
    int measurements = 0;
    int64_t next_burst = SYNC_AFTER;
    int64_t next_k = 0;
    std::deque<std::pair<int64_t, int64_t>> socket; // (chunk, sent at)
    std::deque<int64_t> counted;                    // chunks the server counts as held by the player
    double progress = 0;
    int64_t late_since = -1;

    for (int64_t t = 0; t < p.duration_us; t += DT) {
        if (!connected && t >= reconnect_at) {
            connected = true;
            filter = std::make_unique<sendspin::SendspinTimeFilter>();
            measurements = 0;
            next_burst = t + SYNC_AFTER;
            next_k = (t + START_LEAD + CHUNK - 1) / CHUNK;
            ss_late_connection(&s);
        }
        if (!connected) {
            continue;
        }

        // time sync: answered only while the socket holds little audio
        int64_t queued = (int64_t)socket.size() * CHUNK;
        if (t >= next_burst) {
            // the first burst of a connection runs before the stream starts
            if (queued < 200000 || measurements == 0) {
                const int64_t b = p.bias ? p.bias(t, measurements) : 0;
                filter->update(O0 + b, 4000, t);
                measurements++;
            }
            next_burst += BURST;
        }

        // the server writes into its socket
        while (!counted.empty() && counted.front() * CHUNK + CHUNK <= t) {
            counted.pop_front();
        }
        for (;;) {
            const int64_t pk = next_k * CHUNK;
            if (pk - LEAD > t) {
                break; // not produced yet
            }
            if (pk < t) {
                next_k++; // late when it leaves the queue: dropped by the server
                continue;
            }
            if ((int64_t)(counted.size() + 1) * CHUNK > p.capacity_us ||
                (int64_t)(socket.size() + 1) * CHUNK > p.socket_us) {
                break;
            }
            socket.emplace_back(next_k, t);
            counted.push_back(next_k);
            next_k++;
        }

        // the network delivers
        progress += p.rate(t) * (double)DT;
        while (!socket.empty() && progress >= (double)CHUNK) {
            progress -= (double)CHUNK;
            const auto [k, sent] = socket.front();
            socket.pop_front();
            if (measurements == 0) {
                continue; // no clock yet: the sync task waits, the chunk is dropped as late later
            }
            const int64_t server_ts = O0 + k * CHUNK;
            const int64_t client_ts = filter->compute_client_time(server_ts);
            const bool late = client_ts + CHUNK < t;
            const int64_t send_ahead = k * CHUNK - sent;
            if (late) {
                if (late_since < 0) {
                    late_since = t;
                }
                if (o.last_action_us >= 0 && t >= o.last_action_us + 30000000) {
                    o.late_after_us += CHUNK;
                }
            } else {
                if (late_since >= 0 && t - late_since > o.longest_late_us) {
                    o.longest_late_us = t - late_since;
                }
                late_since = -1;
                if (t >= 10000000) {
                    o.played_us += CHUNK; // from 10 s on: the start is the same in every run
                }
            }
            const ss_late_action_t a = ss_late_on_chunk(&s, &p.cfg, t, late, send_ahead, client_ts - server_ts);
            if (a == SS_LATE_RESTART && p.recovery) {
                o.actions++;
                if (o.first_action_us < 0) {
                    o.first_action_us = t;
                }
                o.last_action_us = t;
                connected = false;
                reconnect_at = t + RECONNECT;
                socket.clear();
                counted.clear();
                progress = 0;
                break;
            }
        }
        if (!connected) {
            continue;
        }
        if (socket.empty()) {
            progress = 0; // an idle link does not bank capacity
        }
    }
    if (late_since >= 0 && p.duration_us - late_since > o.longest_late_us) {
        o.longest_late_us = p.duration_us - late_since;
    }
    return o;
}

void report(const char *name, const Outcome &o, int64_t duration_us)
{
    printf("%s: actions=%u silent=%.1fs longest_late=%.1fs detected=%u episodes=%u held_off=%u clock=%u "
           "sent_normal=%u first_action=%.1fs\n",
           name, (unsigned)o.actions, (double)(duration_us - 10000000 - o.played_us) / 1e6, (double)o.longest_late_us / 1e6,
           (unsigned)o.state.detected, (unsigned)o.state.episodes, (unsigned)o.state.held_off,
           (unsigned)o.state.clock, (unsigned)o.state.sent_normal, (double)o.first_action_us / 1e6);
}

double clean(int64_t)
{
    return 3.0;
}

// A stall of `len` from 30 s, then a fast link.
std::function<double(int64_t)> stall(int64_t len)
{
    return [len](int64_t t) { return (t >= 30000000 && t < 30000000 + len) ? 0.0 : 3.0; };
}

// A stall of 3 s from 30 s, then a link that only just carries the stream:
// short loss stalls every 8 s, the average at the stream rate.
double backlog(int64_t t)
{
    if (t < 30000000) {
        return 3.0;
    }
    if (t < 33000000) {
        return 0.0;
    }
    return ((t - 33000000) % 8000000) < 7500000 ? 8.0 / 7.5 : 0.0;
}

// test: a short sender stall that the link recovers from by itself: no action.
void test_short_stall()
{
    for (int64_t len : {3000000, 4000000}) {
        Params p;
        p.duration_us = 90000000;
        p.rate = stall(len);
        Outcome o = run(p);
        report(len == 3000000 ? "short_stall 3 s" : "short_stall 4 s", o, p.duration_us);
        CHECK_EQ(o.actions, 0);
        CHECK(o.longest_late_us < 5000000);
    }
}

// test: a longer stall on a fast link: a late state of a few seconds at
// most; whatever the detector does, it acts at most once.
void test_long_stall()
{
    Params p;
    p.duration_us = 90000000;
    p.rate = stall(8000000);
    Outcome o = run(p);
    report("long_stall 8 s", o, p.duration_us);
    CHECK(o.actions <= 1);
    CHECK(o.longest_late_us < 8000000);
}

// test: the backlog on a link that just carries the stream: without the
// recovery the late state outlasts the run; with it, one restart, then the
// stream plays.
void test_long_backlog()
{
    Params p;
    p.duration_us = 150000000;
    p.rate = backlog;
    p.recovery = false;
    Outcome stock = run(p);
    report("long_backlog stock", stock, p.duration_us);
    CHECK(stock.longest_late_us > 60000000);

    p.recovery = true;
    Outcome o = run(p);
    report("long_backlog recovery", o, p.duration_us);
    CHECK_EQ(o.actions, 1);
    CHECK(o.first_action_us > 33000000 && o.first_action_us < 33000000 + 8000000);
    CHECK_EQ(o.late_after_us, 0);
    CHECK(o.played_us > stock.played_us + 60000000);
}

// test: loss bursts again and again on a link that drains slowly: actions
// stay bounded by the doubling hold-off.
void test_repeated_bursts()
{
    Params p;
    p.duration_us = 1200000000; // 20 minutes
    p.rate = [](int64_t t) {
        const int64_t c = t % 30000000;
        if (c >= 20000000 && c < 26000000) {
            return 0.0;
        }
        return 1.1;
    };
    p.recovery = false;
    report("repeated_bursts stock", run(p), p.duration_us);
    p.recovery = true;
    Outcome o = run(p);
    report("repeated_bursts", o, p.duration_us);
    CHECK(o.actions >= 2);
    CHECK(o.actions <= 5);
    CHECK(o.state.held_off >= 10);
}

// test: the hold-off returns to its first length after clean playback.
void test_backoff_resets()
{
    Params p;
    p.duration_us = 900000000;
    // backlogs at 30 s, 120 s (inside the first hold-off doubled) and 700 s (after a clean stretch)
    p.rate = [](int64_t t) {
        for (int64_t at : {30000000LL, 120000000LL, 700000000LL}) {
            if (t >= at && t < at + 3000000) {
                return 0.0;
            }
            if (t >= at + 3000000 && t < at + 40000000) {
                return ((t - at - 3000000) % 8000000) < 7500000 ? 8.0 / 7.5 : 0.0;
            }
        }
        return 3.0;
    };
    Outcome o = run(p);
    report("backoff_resets", o, p.duration_us);
    CHECK_EQ(o.actions, 3);
    CHECK_EQ(o.state.next_holdoff_us, 2 * (int64_t)p.cfg.holdoff_ms * 1000);
}

// test: the clock filter takes a wrong second measurement (the library sets
// its offset from it unweighed) on a clean link: every chunk is late from
// then on, but a new connection would not help: no action.
void test_wrong_clock()
{
    Params p;
    p.duration_us = 120000000;
    p.rate = clean;
    p.capacity_us = 200000; // a server lead below the wrong step
    p.bias = [](int64_t, int m) { return m >= 1 ? (int64_t)250000 : (int64_t)0; };
    Outcome o = run(p);
    report("wrong_clock 250 ms", o, p.duration_us);
    CHECK_EQ(o.actions, 0);
    CHECK(o.state.detected >= 1);
    CHECK_EQ(o.state.clock, o.state.detected);
    CHECK(o.longest_late_us > 50000000); // the state is real: nothing ends it here
}

// test: the same with the usual server lead and a step beyond it: the
// clock step and the server's normal lead both rule the action out.
void test_wrong_clock_lead()
{
    Params p;
    p.duration_us = 120000000;
    p.rate = clean;
    p.bias = [](int64_t, int m) { return m >= 1 ? (int64_t)2500000 : (int64_t)0; };
    Outcome o = run(p);
    report("wrong_clock 2.5 s", o, p.duration_us);
    CHECK_EQ(o.actions, 0);
    CHECK(o.state.detected >= 1);
}

// test: chunks become late while the server keeps sending with the lead it
// had while they played, and the conversion drifts off without a step:
// not acted on. Without a known lead (all late from the connection's
// start) the same chunks are acted on.
void test_sent_normal()
{
    ss_late_cfg_t c = SS_LATE_CFG_DEFAULT;
    ss_late_t s;
    ss_late_init(&s, &c);
    int n = 0;
    for (int64_t t = 1000000; t < 60000000; t += CHUNK) {
        const int64_t off = t / 100; // 1 % off: a slow walk, no step
        n += ss_late_on_chunk(&s, &c, t, t > 10000000, 1600000, off) == SS_LATE_RESTART;
    }
    CHECK_EQ(n, 0);
    CHECK_EQ(s.detected, 1);
    CHECK_EQ(s.sent_normal, 1);

    ss_late_init(&s, &c);
    n = 0;
    for (int64_t t = 1000000; t < 60000000; t += CHUNK) {
        n += ss_late_on_chunk(&s, &c, t, true, 1600000, 0) == SS_LATE_RESTART;
    }
    CHECK_EQ(n, 1);
}

// test: a server that never stamps a lead: the backlog is still acted on,
// a clock step still rules it out.
void test_no_lead_stamp()
{
    ss_late_cfg_t c = SS_LATE_CFG_DEFAULT;
    ss_late_t s;
    ss_late_init(&s, &c);
    int n = 0;
    for (int64_t t = 1000000; t < 30000000; t += CHUNK) {
        n += ss_late_on_chunk(&s, &c, t, t > 10000000, 0, 0) == SS_LATE_RESTART;
    }
    CHECK_EQ(n, 1);

    ss_late_init(&s, &c);
    n = 0;
    for (int64_t t = 1000000; t < 30000000; t += CHUNK) {
        const int64_t off = t > 9000000 ? 250000 : 0;
        n += ss_late_on_chunk(&s, &c, t, t > 10000000, 0, off) == SS_LATE_RESTART;
    }
    CHECK_EQ(n, 0);
    CHECK_EQ(s.clock, 1);
}

// test: the server recovers just before the threshold: no action; a late
// state with gaps in arrival (nothing arrives) is not acted on either.
void test_recovers_first_and_gaps()
{
    ss_late_cfg_t c = SS_LATE_CFG_DEFAULT;
    ss_late_t s;
    ss_late_init(&s, &c);
    int n = 0;
    int64_t t = 1000000;
    for (; t < 1000000 + 4900000; t += CHUNK) {
        n += ss_late_on_chunk(&s, &c, t, true, 0, 0) == SS_LATE_RESTART;
    }
    n += ss_late_on_chunk(&s, &c, t, false, 0, 0) == SS_LATE_RESTART;
    CHECK_EQ(n, 0);
    CHECK_EQ(s.episodes, 1);
    CHECK(s.last_us >= 4800000 && s.last_us <= 5000000);

    for (t += 2000000; t < 60000000; t += 2000000) {
        n += ss_late_on_chunk(&s, &c, t, true, 0, 0) == SS_LATE_RESTART;
    }
    CHECK_EQ(n, 0);
    CHECK_EQ(s.detected, 0);
}

// test: settings outside their ranges are refused.
void test_cfg()
{
    ss_late_cfg_t c = SS_LATE_CFG_DEFAULT;
    CHECK(ss_late_cfg_valid(&c));
    c.late_ms = 500;
    CHECK(!ss_late_cfg_valid(&c));
    c = SS_LATE_CFG_DEFAULT;
    c.holdoff_max_ms = c.holdoff_ms - 1;
    CHECK(!ss_late_cfg_valid(&c));
    c = SS_LATE_CFG_DEFAULT;
    c.sent_short_pct = 101;
    CHECK(!ss_late_cfg_valid(&c));
}

} // namespace

int main(int argc, char **argv)
{
    const char *t = argc > 1 ? argv[1] : "";
    if (strcmp(t, "short_stall") == 0) {
        test_short_stall();
    } else if (strcmp(t, "long_stall") == 0) {
        test_long_stall();
    } else if (strcmp(t, "long_backlog") == 0) {
        test_long_backlog();
    } else if (strcmp(t, "repeated_bursts") == 0) {
        test_repeated_bursts();
    } else if (strcmp(t, "backoff_resets") == 0) {
        test_backoff_resets();
    } else if (strcmp(t, "wrong_clock") == 0) {
        test_wrong_clock();
    } else if (strcmp(t, "wrong_clock_lead") == 0) {
        test_wrong_clock_lead();
    } else if (strcmp(t, "sent_normal") == 0) {
        test_sent_normal();
    } else if (strcmp(t, "no_lead_stamp") == 0) {
        test_no_lead_stamp();
    } else if (strcmp(t, "recovers_first") == 0) {
        test_recovers_first_and_gaps();
    } else if (strcmp(t, "cfg") == 0) {
        test_cfg();
    } else {
        return 2;
    }
    return check_result(t);
}
