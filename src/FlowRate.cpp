#include "FlowRate.h"

void FlowRate::update(float weight, uint32_t ms) {
    if (count) {
        float prev = w[(head - 1 + N) % N];
        // A cup placed or lifted is not flow.
        if (fabsf(weight - prev) > 5.0f || weight < peak - 1.0f) {
            clear();
            settleUntil = ms + 500;
        }
    }
    w[head] = weight;
    t[head] = ms;
    head = (head + 1) % N;
    if (count < N) count++;

    int oldest = (head - count + N) % N;
    float spacing = count > 1 ? (float)(ms - t[oldest]) / (count - 1) : 100;
    uint32_t window = spacing < 40 ? 750 : 1000;
    while (count > 2 && ms - t[(head - count + N) % N] > window) count--;

    peak = -1e9f;
    double st = 0, sw = 0;
    for (int i = 0; i < count; i++) {
        int k = (head - 1 - i + N) % N;
        st += (int32_t)(t[k] - ms);
        sw += w[k];
        peak = max(peak, w[k]);
    }
    double mt = st / count, mw = sw / count, num = 0, den = 0;
    for (int i = 0; i < count; i++) {
        int k = (head - 1 - i + N) % N;
        double dt = (int32_t)(t[k] - ms) - mt;
        num += dt * (w[k] - mw);
        den += dt * dt;
    }
    bool enough = count >= 3 && ms - t[(head - count + N) % N] >= 300;
    float f = enough && den > 0 ? (float)(num / den * 1000.0) : 0;
    flowRate = fabsf(f) < 0.05f || (int32_t)(ms - settleUntil) < 0 ? 0 : f;
}

void FlowRate::shift(float grams) {
    for (int i = 0; i < N; i++) w[i] += grams;
    peak += grams;
}

void FlowRate::clear() {
    count = 0;
    flowRate = 0;
    peak = -1e9f;
}
