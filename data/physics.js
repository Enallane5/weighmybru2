// What weight and time can and cannot say about pressure, puck resistance, the falling stream and pump
// vibration. Nothing here measures pressure: the scale has no pressure sensor.
const Physics = (() => {
  const num = v => typeof v === 'number' && isFinite(v);
  const round = (v, d = 2) => num(v) ? Math.round(v * 10 ** d) / 10 ** d : null;
  const median = a => {
    if (!a.length) return null;
    const s = [...a].sort((x, y) => x - y), k = s.length >> 1;
    return s.length % 2 ? s[k] : (s[k - 1] + s[k]) / 2;
  };
  const quantile = (a, p) => {
    if (!a.length) return null;
    const s = [...a].sort((x, y) => x - y), i = (s.length - 1) * p, lo = Math.floor(i);
    return s[lo] + (s[Math.min(lo + 1, s.length - 1)] - s[lo]) * (i - lo);
  };

  // Ulka E5 nominal data, bar against mL/min, from the maker. One pump on the bench, not every pump in service.
  const ULKA_E5 = [[0, 650], [2, 520], [4, 420], [6, 350], [7, 330], [8, 300], [10, 210], [12, 140], [14, 60], [15, 0]];

  function flowAt(curve, bar) {
    if (bar <= curve[0][0]) return curve[0][1];
    for (let i = 1; i < curve.length; i++)
      if (bar <= curve[i][0]) {
        const [b0, f0] = curve[i - 1], [b1, f1] = curve[i];
        return f0 + (f1 - f0) * (bar - b0) / (b1 - b0);
      }
    return curve[curve.length - 1][1];
  }
  function barAt(curve, mlMin) {
    if (mlMin >= curve[0][1]) return curve[0][0];
    for (let i = 1; i < curve.length; i++)
      if (mlMin >= curve[i][1]) {
        const [b0, f0] = curve[i - 1], [b1, f1] = curve[i];
        return b0 + (b1 - b0) * (f0 - mlMin) / (f0 - f1);
      }
    return curve[curve.length - 1][0];
  }

  // The pump cannot push less water than leaves the puck once it is wet, so a cup flow sets a ceiling on the
  // pressure the pump could have been making. It is a ceiling only: the OPV, the puck and the plumbing decide
  // where under it the pressure really was. Dissolved coffee is counted as up to 12% of the cup, and the pump
  // allowed 15% more flow than its nominal curve, so the ceiling errs high.
  function pressureCeiling(cupFlowGs, {curve = ULKA_E5, solids = 0.12, pumpSpread = 0.15} = {}) {
    if (!num(cupFlowGs) || cupFlowGs <= 0) return null;
    const water = cupFlowGs * (1 - solids) * 60;
    const loose = curve.map(([b, f]) => [b, f * (1 + pumpSpread)]);
    return round(barAt(loose, water), 1);
  }

  // A warning, not a reading: the main flow was so high that even this generous ceiling sits below where the
  // machine is meant to brew, so the pump probably never got there.
  function highFlowWarning(m, machine = {}) {
    const flow = m.plateau_flow ?? m.median_flow;
    const cap = pressureCeiling(flow, {curve: machine.curve || ULKA_E5});
    const brew = num(machine.opv) ? machine.opv : 9;
    if (cap === null || cap >= brew - 1) return null;
    return {ceiling: cap, flow: round(flow), brew,
      text: `At ${round(flow)} g/s the nominal pump curve allows at most about ${cap} bar, under the ${brew} bar ${num(machine.opv) ? 'set on the OPV' : 'usual for espresso'}. The puck may have given way early or the grind is very coarse; only a pressure gauge can say what the pressure was.`};
  }

  // A relative resistance index from flow alone, taking the pressure as the same throughout: 'inverse' is
  // 1/Q, as for a porous bed (Darcy), 'square' is 1/Q², as for an orifice. A puck is neither, the pressure is
  // not constant, and the two are not interchangeable; each is scaled to 1 at its own reference, and only means
  // something against shots from the same machine and pump setup. Where the flow is low or the readings are
  // disturbed it gives no value rather than a huge one.
  const FORMULA = {inverse: q => 1 / q, square: q => 1 / (q * q)};
  function resistance(t, q, {from, to, formula = 'inverse', minFlow = 0.3, scaleTo = null, skip = []} = {}) {
    const f = FORMULA[formula];
    if (!f) throw new Error('Unknown formula');
    const pts = [];
    for (let i = 0; i < t.length; i++) {
      if (t[i] < from || t[i] > to) continue;
      const bad = !num(q[i]) || q[i] < minFlow || skip.some(([a, b]) => t[i] >= a && t[i] <= b);
      pts.push({t: t[i], r: bad ? null : f(q[i])});
    }
    const ref = scaleTo ?? median(pts.filter(p => p.r !== null).map(p => p.r));
    return {formula, ref, points: pts.map(p => ({t: p.t, r: p.r === null || !ref ? null : round(p.r / ref, 3)}))};
  }

  // The falling stream presses on the cup: mass flow times impact speed, over g, shows as extra grams that
  // vanish when the flow stops. Ideal fall from `heightCm` with no splashing, wall contact or rising level,
  // so it is an upper estimate, and stays off until water pours on a real scale agree with it.
  function impact(flowGs, heightCm, exitSpeed = 0) {
    if (!num(flowGs) || !num(heightCm) || heightCm < 0) return null;
    const v = Math.sqrt(exitSpeed ** 2 + 2 * 9.81 * heightCm / 100);
    return {grams: round(flowGs * v / 9.81, 3), speed: round(v, 2)};
  }
  function correctImpact(w, q, heightCm) {
    return w.map((g, i) => {
      const e = num(q[i]) && q[i] > 0 ? impact(q[i], heightCm) : null;
      return num(g) ? round(g - (e ? e.grams : 0), 2) : null;
    });
  }

  // The firmware's pump-shake detector, run over a sensor recording: second differences of the raw grams
  // averaged over about 100 ms, capped so one knock cannot read as a running pump, smoothed over about half
  // a second, and a start once it stays over the level for 2 s, cleared under 70% of it. After a gap in the
  // readings it starts afresh, as the firmware does.
  function shakeSeries(samples, cal, offset, level, sps = 10) {
    const out = [];
    let interval = 1000 / sps, last = 0, prev = [NaN, NaN], sum = 0, n = 0, sq = 0;
    for (const s of samples) {
      if (last) {
        const dt = s.ms - last;
        if (interval > 0 && dt > Math.max(2.5 * interval, 60)) { prev = [NaN, NaN]; sum = 0; n = 0; }
        if (dt < 500) interval += (dt - interval) * 0.1;
      }
      last = s.ms;
      const per = interval > 0 ? Math.max(1, Math.round(100 / interval)) : 1;
      sum += (s.raw - offset) / cal;
      if (++n >= per) {
        const b = sum / n, d = b - 2 * prev[0] + prev[1];
        if (Math.abs(d) < 2) {
          const a = Math.min(1, 2 * n * interval / 1000), e = d * d / 6;
          sq += (Math.min(e, 4 * level * level) - sq) * a;
        }
        prev = [b, prev[0]];
        sum = 0;
        n = 0;
      }
      out.push({ms: s.ms, shake: Math.sqrt(sq)});
    }
    return out;
  }
  function detections(series, level, holdMs = 2000) {
    const hits = [];
    let since = 0, fired = false;
    for (const p of series) {
      if (p.shake > level && !since) since = p.ms;
      else if (p.shake < 0.7 * level) { since = 0; fired = false; }
      if (since && !fired && p.ms - since >= holdMs) { hits.push(since); fired = true; }
    }
    return hits;
  }

  // Guided calibration: recordings cut into labelled stretches {kind: idle|pump|off|knock, from, to} in the
  // scale's milliseconds. Each stretch is judged by itself, with a margin at both ends for the label timing.
  // A level works if no idle, pump-off or knock stretch fires and every pump stretch does; the one chosen sits
  // midway (by ratio) between the lowest and highest that work. When no level works, the pump cannot be told
  // from the rest on this scale and the start from vibration should stay off.
  const LEVELS = Array.from({length: 61}, (_, i) => 0.002 * Math.pow(10, i / 30));
  function judge(rec, level, margin = 700) {
    const series = shakeSeries(rec.trace.samples, rec.trace.header.cal, rec.trace.header.offset, level, rec.trace.header.sps);
    const res = [];
    for (const lab of rec.labels) {
      const part = series.filter(p => p.ms >= lab.from + margin && p.ms <= lab.to - margin);
      const hits = detections(part, level);
      res.push({kind: lab.kind, from: lab.from, seconds: (lab.to - lab.from) / 1000, hits,
        error: lab.kind === 'pump' && hits.length ? hits[0] - lab.from : null});
    }
    return res;
  }
  // How the shake reading spreads in each kind of stretch, uncapped, to see how far apart they are.
  function spread(recs, margin = 700) {
    const by = {};
    for (const rec of recs) {
      const series = shakeSeries(rec.trace.samples, rec.trace.header.cal, rec.trace.header.offset, 1, rec.trace.header.sps);
      for (const lab of rec.labels) {
        const v = series.filter(p => p.ms >= lab.from + margin && p.ms <= lab.to - margin).map(p => p.shake);
        (by[lab.kind] = by[lab.kind] || []).push(...v);
      }
    }
    const out = {};
    for (const [k, v] of Object.entries(by))
      out[k] = {n: v.length, p5: round(quantile(v, 0.05), 4), p50: round(quantile(v, 0.5), 4), p95: round(quantile(v, 0.95), 4)};
    return out;
  }
  function calibrate(recs) {
    const rate = median(recs.map(r => r.trace.header.sps));
    const ok = LEVELS.filter(level => recs.every(rec => judge(rec, level).every(r => r.kind === 'pump' ? r.hits.length >= 1 : r.hits.length === 0)));
    const pumps = recs.reduce((n, r) => n + r.labels.filter(l => l.kind === 'pump').length, 0);
    const others = recs.reduce((n, r) => n + r.labels.filter(l => l.kind !== 'pump').length, 0);
    const base = {rate, pumps, others, spread: spread(recs)};
    if (!pumps || !others) return {...base, separable: null, text: 'Record at least one pump run and one stretch without the pump.'};
    if (!ok.length) return {...base, separable: false, text: 'On these recordings the pump cannot be told apart from the scale sitting still or being knocked. Keep the vibration start off; the first-drop start and the buttons still work.'};
    const lo = ok[0], hi = ok[ok.length - 1], level = Math.sqrt(lo * hi);
    return {...base, separable: true, level: round(level, 4), lo: round(lo, 4), hi: round(hi, 4), margin: round(hi / lo, 2),
      text: hi / lo < 1.5 ? 'The pump only just stands out: the margin is thin, so check the level on more recordings before relying on it.' : ''};
  }
  // On recordings the level was not chosen from: false starts per minute outside the pump, pump runs missed,
  // and how far the start fell from the marked pump start.
  function validate(recs, level) {
    let quietMs = 0, falses = 0, pumps = 0, missed = 0;
    const errors = [];
    for (const rec of recs)
      for (const r of judge(rec, level)) {
        if (r.kind === 'pump') { pumps++; if (!r.hits.length) missed++; else errors.push(r.error); }
        else { quietMs += r.seconds * 1000; falses += r.hits.length; }
      }
    return {level, pumps, missed, false_per_min: quietMs ? round(falses / (quietMs / 60000), 2) : null,
      start_error_ms: errors.length ? {median: median(errors), worst: Math.max(...errors.map(Math.abs))} : null};
  }

  return {ULKA_E5, flowAt, barAt, pressureCeiling, highFlowWarning, resistance, impact, correctImpact,
    shakeSeries, detections, calibrate, validate, spread, LEVELS};
})();
if (typeof module !== 'undefined') module.exports = Physics;
