// The command queue and the status lock under real threads: order kept per sender,
// safety commands never refused, and no half-written copies.
#include "bench.h"
#include "Command.h"
#include <atomic>
#include <thread>
#include <vector>

static BenchTest queueThreads("queue_threads", [](Result& r) {
    const int SENDERS = 4, EACH = 20000;
    CommandQueue q;
    std::atomic<int> running{SENDERS};
    std::atomic<long> refusedCritical{0}, pushedCritical{0};
    std::vector<std::thread> senders;
    for (int s = 0; s < SENDERS; s++)
        senders.emplace_back([&, s]() {
            for (int i = 0; i < EACH; i++) {
                Command c;
                bool critical = i % 97 == 0;
                c.type = critical ? Command::STOP : Command::TARE;
                c.source = (Command::Source)s;
                c.value = (float)i;
                if (critical) pushedCritical++;
                if (!q.push(c) && critical) refusedCritical++;
                if (i % 64 == 0) std::this_thread::yield();
            }
            running--;
        });
    std::vector<float> last(SENDERS, -1);
    long got = 0, gotCritical = 0, outOfOrder = 0;
    Command c;
    for (;;) {
        bool more = running > 0;
        if (!q.pop(c)) {
            if (!more) break;
            std::this_thread::yield();
            continue;
        }
        got++;
        if (c.type == Command::STOP) gotCritical++;
        // Evicting a waiting command for a safety one keeps the rest in order.
        if (c.value <= last[c.source]) outOfOrder++;
        last[c.source] = c.value;
    }
    for (auto& t : senders) t.join();
    long lost = q.dropped(), merged = q.merges();
    r.m["commands"] = SENDERS * EACH;
    r.m["delivered"] = got;
    r.m["lost"] = lost;
    r.m["safety_sent"] = pushedCritical;
    r.m["safety_delivered"] = gotCritical;
    r.m["safety_merged"] = merged;
    r.m["out_of_order"] = outOfOrder;
    r.check(refusedCritical == 0, "a safety command was refused");
    r.check(gotCritical + merged == pushedCritical, "a safety command went missing");
    r.check(outOfOrder == 0, "commands from one sender arrived out of order");
    r.check(got == SENDERS * EACH - lost - merged, "commands unaccounted for");
});

static BenchTest statusCopy("status_threads", [](Result& r) {
    struct S { uint32_t seq; float a[24]; };
    Guard g;
    S shared = {};
    std::atomic<bool> stop{false};
    std::thread writer([&]() {
        for (uint32_t i = 1; !stop; i++) {
            S s;
            s.seq = i;
            for (float& v : s.a) v = (float)i;
            Hold h(g);
            shared = s;
        }
    });
    long torn = 0, reads = 0;
    for (int k = 0; k < 200000; k++) {
        S s;
        {
            Hold h(g);
            s = shared;
        }
        reads++;
        for (float v : s.a) if (v != (float)s.seq) { torn++; break; }
    }
    stop = true;
    writer.join();
    r.m["reads"] = reads;
    r.m["torn"] = torn;
    r.check(torn == 0, "a status copy mixed two updates");
});
