// Each saved shot's measurements beside the same measurements of the pour as it really was.
const fs = require('fs'), path = require('path');
const M = require('../data/metrics.js');
const root = process.argv[2];
const keys = ['first_drop', 'yield', 'median_flow', 'plateau_flow', 'peak_flow', 'early_flow', 'late_flow', 'active_flow',
  'drip', 'to_grams.10', 'to_grams.20', 'to_grams.30', 'to_target.50', 'to_target.90', 'finish'];
const limit = {first_drop: 0.35, yield: 0.3, median_flow: 0.15, plateau_flow: 0.15, peak_flow: 0.3, early_flow: 0.3,
  late_flow: 0.3, active_flow: 0.15, drip: 0.5, 'to_grams.10': 0.4, 'to_grams.20': 0.4, 'to_grams.30': 0.4,
  'to_target.50': 0.4, 'to_target.90': 0.4, finish: 0.4};
const get = (m, k) => k.split('.').reduce((o, p) => (o == null ? null : o[p]), m);
const err = Object.fromEntries(keys.map(k => [k, []]));
let missing = 0;
for (const run of fs.readdirSync(root).filter(d => !d.startsWith('fs-'))) {
  const dir = path.join(root, run);
  for (const f of fs.readdirSync(dir).filter(f => f.endsWith('.truth.json'))) {
    const n = f.split('.')[0];
    const csv = fs.readFileSync(path.join(dir, n + '.csv'), 'utf8');
    const info = JSON.parse(fs.readFileSync(path.join(dir, n + '.json'), 'utf8'));
    const tr = JSON.parse(fs.readFileSync(path.join(dir, f), 'utf8'));
    const z = tr.timer0;
    const t = [], w = [];
    for (const [s, g] of tr.curve) if (s >= z) { t.push(s - z); w.push(g); }
    const truthInfo = {...info, pump_on: tr.pump_on - z, drop: tr.drop - z, pump_off: tr.pump_off - z,
      flow_end: tr.flow_end - z, yield: w[w.length - 1], drop_err: 0,
      pump_off_w: w[t.findIndex(s => s >= tr.pump_off - z)]};
    const got = M.compute(csv, info), want = M.compute({t, w}, truthInfo);
    for (const k of keys) {
      const a = get(got, k), b = get(want, k);
      if (b == null) continue;
      if (a == null) { missing++; console.log(`missing ${k} in ${run}/${n}`); continue; }
      err[k].push(a - b);
    }
  }
}
let bad = 0;
for (const k of keys) {
  const e = err[k];
  if (!e.length) continue;
  const rms = Math.sqrt(e.reduce((s, v) => s + v * v, 0) / e.length);
  const bias = e.reduce((s, v) => s + v, 0) / e.length;
  const ok = rms <= limit[k];
  bad += !ok;
  console.log(`${ok ? 'ok  ' : 'FAIL'} ${k.padEnd(14)} shots ${String(e.length).padStart(3)}  rms ${rms.toFixed(3)}  bias ${bias.toFixed(3)}  limit ${limit[k]}`);
}
console.log(bad || missing ? `${bad} measurements off, ${missing} missing` : 'all measurements within their limits');
process.exit(bad || missing ? 1 : 0);
