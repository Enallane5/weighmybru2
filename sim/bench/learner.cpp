// The stop learner against simpler ways of keeping a stop lead, on the same runs of shots: a steady
// barista, one with odd shots mixed in, one whose habit changes, and one drifting slowly.
#include "bench.h"
#include "StopLearner.h"
#include <algorithm>
#include <cmath>
#include <random>
#include <vector>

namespace {

struct Keeper {
    virtual ~Keeper() {}
    virtual void add(float lead) = 0;
    virtual float estimate() const = 0;
};

struct Learner : Keeper {
    StopLearner l;
    void add(float lead) override { l.add(lead); }
    float estimate() const override { return l.estimate(1.0f); }
};

struct LastMean : Keeper {
    std::vector<float> v;
    void add(float lead) override {
        if (lead < StopLearner::MIN || lead > StopLearner::MAX) return;
        v.push_back(lead);
        if (v.size() > 8) v.erase(v.begin());
    }
    float estimate() const override {
        if (v.empty()) return 1.0f;
        float s = 0;
        for (float x : v) s += x;
        return s / v.size();
    }
};

struct LastMedian : LastMean {
    float estimate() const override {
        if (v.empty()) return 1.0f;
        return StopLearner::median(v.data(), (int)v.size());
    }
};

struct Smoothed : Keeper {
    float e = NAN;
    void add(float lead) override {
        if (lead < StopLearner::MIN || lead > StopLearner::MAX) return;
        e = std::isnan(e) ? lead : e + 0.3f * (lead - e);
    }
    float estimate() const override { return std::isnan(e) ? 1.0f : e; }
};

// Runs of shots: true lead for shot i, and how likely an odd one is.
struct Run {
    const char* name;
    float (*lead)(int i);
    double oddShare;
};

float steady(int) { return 1.2f; }
float changed(int i) { return i < 30 ? 1.2f : 1.8f; }
float drifting(int i) { return 1.0f + 0.6f * i / 59.0f; }

const Run RUNS[] = {
    {"steady", steady, 0.0},
    {"odd_shots", steady, 0.15},
    {"habit_change", changed, 0.0},
    {"drift", drifting, 0.0},
};

}  // namespace

static BenchTest learnerCompare("learner_compare", [](Result& r) {
    const int SHOTS = 60, REPEATS = 300;
    const char* names[] = {"learner", "mean8", "median8", "smooth"};
    for (const Run& run : RUNS) {
        double err[4] = {}, recover[4] = {};
        for (int rep = 0; rep < REPEATS; rep++) {
            std::mt19937 rng(1000 + rep);
            std::normal_distribution<float> scatter(0, 0.12f);
            std::uniform_real_distribution<float> u(0, 1), odd(0.3f, 4.0f);
            Learner a;
            LastMean b;
            LastMedian c;
            Smoothed d;
            Keeper* k[4] = {&a, &b, &c, &d};
            int back[4] = {-1, -1, -1, -1};
            for (int i = 0; i < SHOTS; i++) {
                float truth = run.lead(i);
                for (int j = 0; j < 4; j++) {
                    float miss = fabsf(k[j]->estimate() - truth);
                    if (i >= 5) err[j] += miss;
                    if (i >= 30 && back[j] < 0 && miss < 0.15f) back[j] = i - 30;
                }
                float seen = u(rng) < run.oddShare ? odd(rng) : truth + scatter(rng);
                for (Keeper* p : k) p->add(seen);
            }
            for (int j = 0; j < 4; j++) recover[j] += back[j] < 0 ? SHOTS - 30 : back[j];
        }
        int best = 0;
        for (int j = 0; j < 4; j++) {
            err[j] /= REPEATS * (SHOTS - 5);
            recover[j] /= REPEATS;
            r.m[std::string(run.name) + "_" + names[j] + "_err_s"] = err[j];
            if (err[j] < err[best]) best = j;
        }
        if (run.lead == changed) r.m["habit_change_learner_shots_to_follow"] = recover[0];
        r.check(err[0] <= 1.25 * err[best] + 0.01,
                std::string("the learner keeps the lead worse than ") + names[best] + " for " + run.name);
    }
    r.check(r.m["habit_change_learner_shots_to_follow"] <= 6, "the learner is slow to follow a changed habit");
});

// A learner saved by the first layout loads with its leads; damaged or foreign blobs do not.
static BenchTest learnerStore("learner_store", [](Result& r) {
    StopLearner a;
    for (float x : {1.1f, 1.2f, 1.3f}) a.add(x);
    StopLearner::Store s = a.store();
    s.version = 1;
    StopLearner b;
    r.check(b.load(&s, sizeof s - sizeof s.lastRefused), "the first layout does not load");
    r.m["old_count"] = b.count();
    r.m["old_estimate"] = b.estimate(0);
    r.check(b.count() == 3 && fabsf(b.estimate(0) - 1.2f) < 1e-6f, "the first layout loads the wrong leads");
    StopLearner c;
    r.check(c.load(&a.store(), sizeof(StopLearner::Store)) && c.count() == 3, "the current layout does not load");
    StopLearner::Store bad = a.store();
    bad.obs[0] = 9.0f;
    r.check(!c.load(&bad, sizeof bad), "a lead out of range was loaded");
    r.check(!c.load(&s, sizeof s), "a first-layout version in the current size was loaded");
    r.check(!c.load(&s, 3), "a short blob was loaded");
});
