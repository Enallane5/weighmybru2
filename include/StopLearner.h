#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>

// How early to show the stop cue, in seconds of current flow: the barista's reaction plus what
// still lands once the pump is off. Learned from the last few clean shots; the median ignores a
// one-off late or early stop, and a value far from the rest is refused unless the next one agrees with it.
class StopLearner {
public:
    static const int N = 8;
    static constexpr float MIN = 0.3f, MAX = 4.0f;

    struct Store {
        uint8_t version = 2, n = 0, next = 0, refusedInRow = 0;
        float obs[N] = {};
        float lastRefused = NAN;
    };

    float estimate(float fallback) const {
        if (!s.n) return fallback;
        return median(s.obs, s.n);
    }
    int count() const { return s.n; }
    float spread() const {  // median absolute deviation, seconds
        if (s.n < 2) return NAN;
        float m = median(s.obs, s.n), d[N];
        for (int i = 0; i < s.n; i++) d[i] = fabsf(s.obs[i] - m);
        return median(d, s.n);
    }

    // False when the value was refused as an outlier.
    bool add(float lead) {
        if (!(lead >= MIN && lead <= MAX)) return false;
        if (s.n >= 3) {
            float m = median(s.obs, s.n), mad = spread();
            if (fabsf(lead - m) > fmaxf(0.6f, 4.5f * mad)) {
                // Two refused in a row that agree, or three of any kind, mean the habit changed;
                // odd shots land all over the place.
                bool agree = s.refusedInRow && fabsf(lead - s.lastRefused) < fmaxf(0.3f, 3 * mad);
                float before = s.lastRefused;
                s.lastRefused = lead;
                if (!agree && ++s.refusedInRow < 3) return false;
                s.n = 0;
                s.next = 0;
                if (agree) keep(before);
            }
        }
        s.refusedInRow = 0;
        s.lastRefused = NAN;
        keep(lead);
        return true;
    }
    void clear() { s = Store(); }

    const Store& store() const { return s; }
    bool load(const void* p, size_t len) {
        Store t;
        // The first layout had no last refused value; it is otherwise the same.
        if (len == sizeof t - sizeof t.lastRefused) {
            memcpy(&t, p, len);
            if (t.version != 1) return false;
            t.version = 2;
            t.lastRefused = NAN;
        } else if (len == sizeof t) {
            memcpy(&t, p, sizeof t);
            if (t.version != 2) return false;
        } else {
            return false;
        }
        if (t.n > N || t.next >= N) return false;
        for (int i = 0; i < t.n; i++)
            if (!(t.obs[i] >= MIN && t.obs[i] <= MAX)) return false;
        s = t;
        return true;
    }

    static float median(const float* v, int n) {
        float t[N];
        for (int i = 0; i < n; i++) t[i] = v[i];
        for (int i = 1; i < n; i++)
            for (int j = i; j > 0 && t[j - 1] > t[j]; j--) {
                float x = t[j]; t[j] = t[j - 1]; t[j - 1] = x;
            }
        return n % 2 ? t[n / 2] : 0.5f * (t[n / 2 - 1] + t[n / 2]);
    }

private:
    Store s;
    void keep(float lead) {
        s.obs[s.next] = lead;
        s.next = (s.next + 1) % N;
        if (s.n < N) s.n++;
    }
};
