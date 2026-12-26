// Pump curve, pressure ceiling, resistance index, stream impact and the vibration detector on made-up data.
// Given a folder of simulator recordings (sim/vib_check.py) it also calibrates the vibration start on some
// and judges it on the rest.
const P = require('../data/physics.js');
const fs = require('fs'), path = require('path');
const Diag = require('../data/diagnostics.js');

let failed = 0;
const check = (name, ok, got) => { if (!ok) { failed++; console.log(`FAIL ${name}${got !== undefined ? `: got ${JSON.stringify(got)}` : ''}`); } };
const near = (name, got, want, tol) => check(name, typeof got === 'number' && Math.abs(got - want) <= tol, got);
let seed = 17;
const rnd = () => (seed = (seed * 16807) % 2147483647) / 2147483647;
const gauss = () => Math.sqrt(-2 * Math.log(rnd() + 1e-12)) * Math.cos(2 * Math.PI * rnd());

near('pump flow at 9 bar', P.flowAt(P.ULKA_E5, 9), 255, 0.01);
near('pressure at 255 mL/min', P.barAt(P.ULKA_E5, 255), 9, 0.01);
near('no flow past 15 bar', P.flowAt(P.ULKA_E5, 16), 0, 0);
check('the ceiling falls as the flow rises', P.pressureCeiling(1) > P.pressureCeiling(3) && P.pressureCeiling(3) > P.pressureCeiling(6));
check('an ordinary flow gives no warning', P.highFlowWarning({plateau_flow: 2}) === null);
const warn = P.highFlowWarning({plateau_flow: 7});
check('a very high flow warns', warn && warn.ceiling < 8, warn);
check('the warning never states a pressure as measured', warn && /at most about/.test(warn.text) && /pressure gauge/.test(warn.text));
check('the OPV setting is used when known', P.highFlowWarning({plateau_flow: 5.5}, {opv: 12}) !== null && P.highFlowWarning({plateau_flow: 5.5}, {opv: 7}) === null);
check('no flow, no ceiling', P.pressureCeiling(0) === null);

{
  const t = Array.from({length: 101}, (_, i) => i / 10), q = t.map(s => s < 3 ? 0.1 : s < 6 ? 2 : 1);
  const inv = P.resistance(t, q, {from: 0, to: 10, formula: 'inverse', scaleTo: 0.5});
  const sq = P.resistance(t, q, {from: 0, to: 10, formula: 'square', scaleTo: 0.25});
  const at = (r, s) => r.points.find(p => Math.abs(p.t - s) < 0.01).r;
  check('no index where the flow is too low', at(inv, 1) === null);
  near('inverse flow doubles when the flow halves', at(inv, 8) / at(inv, 4), 2, 1e-6);
  near('inverse square quadruples', at(sq, 8) / at(sq, 4), 4, 1e-6);
  const skipped = P.resistance(t, q, {from: 0, to: 10, skip: [[4, 5]]});
  check('a disturbed stretch gives no index', at(skipped, 4.5) === null);
  let bad = false;
  try { P.resistance(t, q, {from: 0, to: 10, formula: 'other'}); } catch (_) { bad = true; }
  check('an unnamed formula is refused', bad);
}

near('stream impact, 2 g/s from 8 cm', P.impact(2, 8).grams, 0.255, 0.002);
near('falling speed from 8 cm', P.impact(2, 8).speed, 1.25, 0.01);
check('the correction takes the impact off while it flows', JSON.stringify(P.correctImpact([10, 20, 30], [0, 2, 0], 8)) === '[10,19.75,30]', P.correctImpact([10, 20, 30], [0, 2, 0], 8));

// The detector on white noise: second differences of noise σ, over six, average back to σ².
const samples = (n, {sps = 10, sigma = 0.01, cal = 400, gapAt = -1, jump = 0} = {}) => {
  const out = [];
  let ms = 0;
  for (let i = 0; i < n; i++) {
    ms += i === gapAt ? 1000 : 1000 / sps;
    out.push({ms: Math.round(ms), raw: Math.round(84000 + ((i >= gapAt && gapAt >= 0 ? jump : 0) + sigma * gauss()) * cal)});
  }
  return out;
};
{
  const s = P.shakeSeries(samples(3000, {sigma: 0.02}), 400, 84000, 1);
  const tail = s.slice(500).map(p => p.shake);
  near('shake reads the noise of white readings', tail.reduce((a, b) => a + b, 0) / tail.length, 0.02, 0.003);
  const g = P.shakeSeries(samples(200, {sigma: 0.002, gapAt: 100, jump: 0.5}), 400, 84000, 1);
  check('a gap with a step in it does not read as shaking', Math.max(...g.slice(100, 110).map(p => p.shake)) < 0.01, Math.max(...g.slice(100, 110).map(p => p.shake)));
  const hits = P.detections([...Array(50)].map((_, i) => ({ms: i * 100, shake: i >= 10 && i < 40 ? 0.05 : 0.001})), 0.03);
  check('a start once the shake has lasted 2 s, dated from when it began', hits.length === 1 && hits[0] === 1000, hits);
  const brief = P.detections([...Array(50)].map((_, i) => ({ms: i * 100, shake: i >= 10 && i < 25 ? 0.05 : 0.001})), 0.03);
  check('no start for a shake under 2 s', brief.length === 0);
}

// Simulator recordings, when given.
const [dir, rates, fit, hold] = process.argv.slice(2);
if (dir) {
  const load = (sps, s) => {
    const d = path.join(dir, `${sps}-${s}`), b = fs.readFileSync(path.join(d, 'trace.bin'));
    return {trace: Diag.parseTrace(b.buffer.slice(b.byteOffset, b.byteOffset + b.length)), labels: JSON.parse(fs.readFileSync(path.join(d, 'labels.json'))).labels};
  };
  for (const sps of rates.split(',')) {
    const train = fit.split(',').map(s => load(sps, s)), test = hold.split(',').map(s => load(sps, s));
    const c = P.calibrate(train);
    const sp = Object.entries(c.spread).map(([k, v]) => `${k} ${v.p50} (${v.p5}-${v.p95})`).join(', ');
    console.log(`${sps}/s: shake, median (5-95%): ${sp}`);
    if (!c.separable) { console.log(`${sps}/s: not separable on the fitting recordings: ${c.text}`); continue; }
    const v = P.validate(test, c.level);
    console.log(`${sps}/s: level ${c.level} g (works from ${c.lo} to ${c.hi}); on unseen recordings ${v.missed}/${v.pumps} pump runs missed, ` +
      `${v.false_per_min} false starts a minute, start ${v.start_error_ms ? v.start_error_ms.median + ' ms late (worst ' + v.start_error_ms.worst + ')' : '-'}`);
    check(`${sps}/s: no pump run missed on unseen recordings`, v.missed === 0, v);
    check(`${sps}/s: no false start on unseen recordings`, v.false_per_min === 0, v);
  }
}

console.log(failed ? `${failed} failed` : 'all passed');
process.exit(failed ? 1 : 0);
