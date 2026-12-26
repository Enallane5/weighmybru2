// Shot measurements against shots built by hand, where every answer is known exactly.
const M = require('../data/metrics.js');
let failed = 0;
const near = (name, got, want, tol = 0.05) => {
  const ok = want === null ? got === null : got !== null && Math.abs(got - want) <= tol;
  if (!ok) { failed++; console.log(`FAIL ${name}: got ${got}, want ${want}`); }
};

// Pump on at 0, first drop at 6 s, 2 g/s to 36 g at 24 s, pump off, 1 g more over 2 s, then still.
function shot({flow = t => 2, drop = 6, off = 24, drip = 1, noise = 0} = {}) {
  const t = [], w = [];
  let g = 0, seed = 7;
  const rnd = () => ((seed = (seed * 16807) % 2147483647) / 2147483647 - 0.5) * 2;
  for (let i = 0; i <= 320; i++) {
    const s = i / 10;
    if (s > drop && s <= off) g += flow(s) / 10;
    else if (s > off && s <= off + 2) g += drip / 20;
    t.push(s);
    w.push(Math.round((g + noise * rnd()) * 10) / 10);
  }
  return {t, w};
}
const info = (o = {}) => ({pump_on_src: 1, pump_on: 0, pump_off_src: 1, pump_off: 24, pump_off_w: 36, drop: 6, drop_err: 0.2,
  flow_end: 26, settled: 28, yield: 37, dose: 18, target: 36, seconds: 24, flags: 1,
  events: [[1, 1, 100, 0, null], [3, 3, 80, 6, 0.2], [4, 3, 90, 6.5, 1], [5, 3, 80, 22.5, 33], [6, 1, 100, 24, 36], [8, 3, 70, 26, 37]], ...o});

let m = M.compute(shot(), info());
near('first drop', m.first_drop, 6);
near('ratio', m.ratio, 37 / 18, 0.01);
near('target off', m.target_off, 1);
near('time to 10 g', m.to_grams[10], 11, 0.1);
near('time to 30 g', m.to_grams[30], 21, 0.1);
near('time to half the target', m.to_target[50], 15, 0.1);
near('median flow', m.median_flow, 2, 0.1);
near('plateau flow', m.plateau_flow, 2, 0.05);
near('early flow', m.early_flow, 2, 0.35);
near('variability', m.variability, 0, 0.05);
near('drip', m.drip, 1);
near('drip seconds', m.drip_seconds, 2);
near('after cue', m.after_cue, 4);
near('settle seconds', m.settle_seconds, 2);
near('finish', m.finish, 24, 0.1);
near('avg flow', m.avg_flow, 37 / 24, 0.01);
if (m.deviations.length) { failed++; console.log('FAIL a steady shot has deviations', m.deviations); }

// Started by hand with no pump start known: no first drop, no average from the pump start.
m = M.compute(shot(), info({pump_on_src: 0}));
near('no pump start: first drop', m.first_drop, null);
near('no pump start: avg flow', m.avg_flow, null);
if (m.basis !== 'timer start') { failed++; console.log('FAIL basis', m.basis); }

// The pump stop never known: no drip.
m = M.compute(shot(), info({pump_off_src: 0}));
near('no pump stop: drip', m.drip, null);
near('no pump stop: drip seconds', m.drip_seconds, null);

// A flow that speeds up, and a two-second surge in the middle.
m = M.compute(shot({flow: t => 1 + (t - 6) * 0.1}), info({yield: 31, pump_off_w: 30}));
near('acceleration', m.acceleration, 0.1, 0.03);
m = M.compute(shot({flow: t => (t > 14 && t < 16 ? 4.5 : 2)}), info({yield: 42, pump_off_w: 41}));
const surge = m.deviations.find(d => d.kind === 'surge');
if (!surge || Math.abs(surge.at - 14.2) > 0.6) { failed++; console.log('FAIL surge not found', m.deviations); }

// Readings missing for a second change nothing that can still be known.
const gap = shot();
for (let i = 120; i < 130; i++) gap.w[i] = null;
m = M.compute(gap, info());
near('gap: time to 20 g', m.to_grams[20], 16, 0.15);
near('gap: median flow', m.median_flow, 2, 0.1);

// Noise of a tenth of a gram keeps the flows close.
m = M.compute(shot({noise: 0.1}), info());
near('noisy: median flow', m.median_flow, 2, 0.15);
near('noisy: time to 20 g', m.to_grams[20], 16, 0.25);

// Pump stop unknown and the flow tapering for 3 s before it ends: the taper is not the main flow.
{
  const taper = shot({flow: s => s < 21 ? 2 : Math.max(0, 2 - (s - 21) * 0.67), off: 24, drip: 0});
  const u = M.compute(taper, info({pump_off_src: 0, pump_off: null, pump_off_w: null, flow_end: 24.5}));
  near('late flow without a known pump stop', u.late_flow, 2, 0.15);
  near('no dip from the taper', u.deviations.length, 0, 0);
  near('no drip without a known pump stop', u.drip, null);
}

// Aligned curves.
const byWeight = M.aligned(shot(), info(), 'weight');
near('weight-aligned flow at 20 g', byWeight[19][1], 2, 0.1);
const share = M.aligned(shot(), info(), 'share');
near('half the yield', share[24][1], 6 + 37 * 0.5 / 2, 0.15);
near('flow at half the yield', share[24][2], 2, 0.1);

console.log(failed ? `${failed} failed` : 'metrics: all passed');
process.exit(failed ? 1 : 0);
