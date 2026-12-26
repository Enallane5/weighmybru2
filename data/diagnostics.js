// Checks on shots, the machine and the scale itself. They report what the readings show; the thresholds are
// first guesses until real shots and real scales have been measured, and every one can be changed.
const Diagnostics = (() => {
  const num = v => typeof v === 'number' && isFinite(v);
  const mean = a => a.length ? a.reduce((s, v) => s + v, 0) / a.length : null;
  const sd = a => {
    if (a.length < 2) return null;
    const m = mean(a);
    return Math.sqrt(a.reduce((s, v) => s + (v - m) ** 2, 0) / (a.length - 1));
  };
  const median = a => {
    if (!a.length) return null;
    const s = [...a].sort((x, y) => x - y), k = s.length >> 1;
    return s.length % 2 ? s[k] : (s[k - 1] + s[k]) / 2;
  };
  const round = (v, d = 2) => num(v) ? Math.round(v * 10 ** d) / 10 ** d : null;
  const slope = (xs, ys) => {
    const mx = mean(xs), my = mean(ys);
    let a = 0, b = 0;
    for (let i = 0; i < xs.length; i++) { a += (xs[i] - mx) * (ys[i] - my); b += (xs[i] - mx) ** 2; }
    return b ? a / b : null;
  };

  const LIMITS = {
    fastStart: 3, slowStart: 15, startGap: 4,          // s, absolute and against the reference
    chokeFlow: 0.5, gushFlow: 3.5, gushFinish: 12,      // g/s, s
    pause: 0.2, pauseSeconds: 1,                        // a flow under 0.2 g/s for a second, once flow had begun
    lateRise: 0.05,                                     // g/s per second over the last third
    shapeScore: 50,                                     // similarity of the flow shape to the reference
  };

  // Things worth a look in one shot. `flow` is [{t, q}] from Metrics.flowSeries, `sim` the Dialin similarity
  // to the reference. None of these says why: a gusher can be the grind, the dose, the puck or the beans.
  function anomalies(m, {flow, ref, sim, limits} = {}) {
    const L = {...LIMITS, ...limits}, out = [];
    const add = (kind, text, value, limit) => out.push({kind, text, value: round(value), limit});
    if (num(m.first_drop)) {
      if (m.first_drop < L.fastStart) add('fast start', `First drop ${m.first_drop} s after the pump started.`, m.first_drop, L.fastStart);
      if (m.first_drop > L.slowStart) add('slow start', `First drop ${m.first_drop} s after the pump started.`, m.first_drop, L.slowStart);
      if (ref && num(ref.first_drop) && Math.abs(m.first_drop - ref.first_drop) > L.startGap)
        add(m.first_drop < ref.first_drop ? 'fast start' : 'slow start', `First drop ${m.first_drop} s, against ${ref.first_drop} s in the reference.`, m.first_drop - ref.first_drop, L.startGap);
    }
    if (num(m.median_flow) && m.median_flow < L.chokeFlow) add('choked', `Median flow ${m.median_flow} g/s.`, m.median_flow, L.chokeFlow);
    if (num(m.median_flow) && m.median_flow > L.gushFlow) add('gusher', `Median flow ${m.median_flow} g/s.`, m.median_flow, L.gushFlow);
    else if (num(m.finish) && m.finish < L.gushFinish) add('gusher', `Reached the target in ${m.finish} s.`, m.finish, L.gushFinish);
    for (const d of m.deviations || [])
      add(d.kind, `Flow ${d.kind === 'surge' ? 'rose' : 'fell'} ${Math.abs(d.by)} g/s away from its running median for ${d.seconds} s at ${d.at} s.`, d.by, null);
    if (flow) {
      const start = flow.findIndex(p => p.q > L.pause * 3);
      let since = null;
      for (let i = start < 0 ? flow.length : start; i < flow.length; i++) {
        const p = flow[i];
        if (m.events && m.events.some(e => e.type === 6 && p.t >= e.at)) break;
        if (p.q < L.pause) { if (since === null) since = p.t; }
        else if (since !== null) {
          if (p.t - since >= L.pauseSeconds) add('pause', `Flow stopped for ${round(p.t - since, 1)} s at ${round(since, 1)} s, then started again.`, p.t - since, L.pauseSeconds);
          since = null;
        }
      }
    }
    if (num(m.deceleration) && -m.deceleration > L.lateRise)
      add('late rise', `Flow kept rising through the last third, by ${round(-m.deceleration)} g/s each second.`, -m.deceleration, L.lateRise);
    if (sim && sim.parts && sim.parts.shape && sim.parts.shape.score < L.shapeScore)
      add('unlike reference', `Flow shape scores ${sim.parts.shape.score} of 100 against the reference.`, sim.parts.shape.score, L.shapeScore);
    for (const e of m.events || []) {
      if (e.type === 13) add('bump', `Something knocked the scale at ${e.at} s; readings near it are less sure.`, e.value, null);
      if (e.type === 14) add('overload', `Over the scale's range at ${e.at} s.`, e.value, null);
      if (e.type === 16) add('sensor gap', `No readings for ${e.value} s at ${e.at} s.`, e.value, null);
    }
    return out;
  }

  // Free flow from the group with no portafilter, timed by hand: the water and the cup must stay under the
  // scale's range, so the run is cut short by the time it would come close.
  function freeFlowPlan({cupG, capacityG = 500, expectFlow = 10, seconds = 10}) {
    const room = capacityG * 0.9 - cupG;
    const longest = Math.max(0, Math.floor(room / expectFlow));
    return {seconds: Math.min(seconds, longest), room: Math.round(room), ok: longest >= 5};
  }

  // A pour with the pump on: the steady part's mean flow and how much it moves. `t` and `w` are seconds and grams.
  function steadyFlow(t, w, {from, to, skip = 2, tail = 1} = {}) {
    const a = (from ?? t[0]) + skip, b = (to ?? t[t.length - 1]) - tail;
    const pts = [];
    for (let i = 0; i < t.length; i++) if (t[i] >= a && t[i] <= b && num(w[i])) pts.push([t[i], w[i]]);
    if (pts.length < 6) return null;
    const flow = slope(pts.map(p => p[0]), pts.map(p => p[1]));
    const seg = [];
    for (let s = a; s + 1 <= b; s += 1) {
      const p = pts.filter(q => q[0] >= s && q[0] < s + 1);
      if (p.length >= 3) seg.push(slope(p.map(q => q[0]), p.map(q => q[1])));
    }
    return {flow: round(flow), cv: seg.length >= 3 ? round(sd(seg) / mean(seg), 3) : null, seconds: round(b - a, 1)};
  }

  // Compares a machine test with earlier runs of the same procedure.
  function trend(results, key) {
    const vals = results.filter(r => num(r[key])).map(r => r[key]);
    if (vals.length < 2) return null;
    const last = vals[vals.length - 1], before = median(vals.slice(0, -1));
    return {last, before: round(before), change: round((last - before) / before * 100, 1)};
  }

  // Shots made since each maintenance job, from the log and the shot times.
  function counters(log, shotTimes) {
    const out = {};
    for (const job of ['descale', 'backflush', 'gasket', 'screen']) {
      const last = log.filter(e => e.job === job).map(e => e.time).sort((a, b) => b - a)[0];
      out[job] = last ? {since: last, shots: shotTimes.filter(t => t > last).length} : null;
    }
    return out;
  }

  // The scale's sensor recording (/api/trace/file), the same layout as Trace.h.
  function parseTrace(buf) {
    const v = new DataView(buf);
    if (buf.byteLength < 80 || v.getUint32(0, true) !== 0x54424D57) throw new Error('Not a WeighMyBru recording');
    const h = {
      version: v.getUint16(4, true), time: v.getUint32(8, true), samples: v.getUint32(12, true),
      gaps: v.getUint32(16, true), lost: v.getUint32(20, true), sps: v.getFloat32(24, true),
      cal: v.getFloat32(28, true), offset: v.getInt32(32, true), threshold: v.getFloat32(36, true),
      stabilityMs: v.getUint16(40, true), median: v.getUint8(42), average: v.getUint8(43),
      dose: v.getFloat32(44, true), target: v.getFloat32(48, true), grind: v.getInt16(52, true) / 10,
      recipe: v.getUint16(54, true), machine: v.getUint8(56), events: v.getUint8(57),
      shotFlags: v.getUint16(58, true), shotStartMs: v.getInt32(60, true),
      firmware: new TextDecoder().decode(new Uint8Array(buf, 64, 16)).replace(/\0.*$/, ''),
    };
    const hb = v.getUint16(6, true) || 80;
    const n = h.samples || Math.floor((buf.byteLength - hb) / 16);
    const s = [];
    for (let i = 0; i < n; i++) {
      const o = hb + i * 16;
      s.push({ms: v.getUint32(o, true), raw: v.getInt32(o + 4, true), w: v.getInt16(o + 8, true) / 100,
        q: v.getInt16(o + 10, true) / 100, jitter: v.getUint16(o + 12, true) / 1000, phase: v.getUint8(o + 14), flags: v.getUint8(o + 15)});
    }
    const ev = [];
    if (h.samples) for (let i = 0; i < h.events; i++) {
      const o = hb + n * 16 + i * 12;
      if (o + 12 > buf.byteLength) break;
      ev.push({type: v.getUint8(o), source: v.getUint8(o + 1), quality: v.getUint8(o + 2), ms: v.getInt32(o + 4, true), value: v.getFloat32(o + 8, true)});
    }
    return {header: h, samples: s, events: ev};
  }

  // What a recording says about the scale: the reading rate and its gaps, and the noise and drift while
  // nothing touches it. Raw noise is in grams from the counts and the calibration, before any filter.
  function scaleReport(trace, {from = 0, to = Infinity} = {}) {
    const s = trace.samples.filter(p => p.ms >= from && p.ms <= to);
    if (s.length < 10) return null;
    const dt = [];
    for (let i = 1; i < s.length; i++) dt.push(s[i].ms - s[i - 1].ms);
    const typical = median(dt);
    const gaps = dt.filter(d => d > typical * 1.8).length;
    const period = mean(dt.filter(d => d <= typical * 1.8));   // readings land on whole milliseconds
    const secs = s.map(p => (p.ms - s[0].ms) / 1000);
    const cal = trace.header.cal || 1;
    const raw = s.map(p => p.raw / cal), w = s.map(p => p.w);
    const drift = slope(secs, w);
    const detrend = a => { const b = slope(secs, a), m = mean(a), ms = mean(secs); return a.map((v, i) => v - m - b * (secs[i] - ms)); };
    return {
      rate: round(1000 / period, 1), gaps, lost: trace.header.lost, seconds: round(secs[secs.length - 1], 1),
      noise_raw: round(sd(detrend(raw)), 3), noise: round(sd(detrend(w)), 3),
      jitter: round(median(s.map(p => p.jitter)), 3), drift_per_min: round(drift * 60, 3),
    };
  }

  // After a weight goes on: how long until the shown weight stays within `band` of where it ends, and how far
  // the filtered weight lags the raw counts at half the step.
  function stepResponse(trace, {band = 0.05} = {}) {
    const s = trace.samples, cal = trace.header.cal || 1;
    if (s.length < 20) return null;
    const raw = s.map(p => p.raw / cal);
    let at = -1, best = 0;
    for (let i = 3; i < s.length; i++) { const d = Math.abs(raw[i] - raw[i - 3]); if (d > best) { best = d; at = i; } }
    if (best < 1) return null;
    const before = median(s.slice(Math.max(0, at - 15), Math.max(1, at - 5)).map(p => p.w));
    const after = median(s.slice(-10).map(p => p.w));
    const half = (before + after) / 2, up = after > before;
    const cross = (vals, i0) => { for (let i = i0; i < vals.length; i++) if (up ? vals[i] >= half : vals[i] <= half) return i; return -1; };
    const rawZero = median(s.slice(Math.max(0, at - 15), Math.max(1, at - 5)).map(p => p.raw / cal)) - before;
    const ri = cross(raw.map(v => v - rawZero), at - 5), wi = cross(s.map(p => p.w), at - 5);
    let settled = -1;
    for (let i = s.length - 1; i >= at; i--) if (Math.abs(s[i].w - after) > band) { settled = i + 1; break; }
    const t0 = s[Math.max(0, at - 3)].ms;
    return {step: round(after - before), settle_ms: settled > 0 && settled < s.length ? s[settled].ms - t0 : null,
      lag_ms: ri >= 0 && wi >= 0 ? s[wi].ms - s[ri].ms : null};
  }

  // Checks with known weights, read off the scale by hand. Each reading is {known, shown, up} (up: the load
  // was rising when it was read).
  function weights(readings, capacityG = 500) {
    const ok = readings.filter(r => num(r.known) && num(r.shown));
    if (!ok.length) return null;
    const err = ok.map(r => r.shown - r.known);
    const xs = ok.map(r => r.known), ys = ok.map(r => r.shown);
    const b = new Set(xs).size > 1 ? slope(xs, ys) : null, a = b !== null ? mean(ys) - b * mean(xs) : null;
    const lin = b !== null ? Math.max(...ok.map(r => Math.abs(r.shown - (a + b * r.known)))) : null;
    const groups = new Map();
    for (const r of ok) { if (!groups.has(r.known)) groups.set(r.known, []); groups.get(r.known).push(r); }
    const rep = [...groups.values()].filter(g => g.length >= 3).map(g => sd(g.map(r => r.shown)));
    const hyst = [...groups.values()].map(g => {
      const u = g.filter(r => r.up === true).map(r => r.shown), d = g.filter(r => r.up === false).map(r => r.shown);
      return u.length && d.length ? Math.abs(mean(u) - mean(d)) : null;
    }).filter(num);
    return {
      worst_error: round(err.reduce((m, e) => Math.abs(e) > Math.abs(m) ? e : m, 0)),
      gain_error_pct: b !== null ? round((b - 1) * 100, 3) : null,
      linearity_pct_fs: lin !== null ? round(lin / capacityG * 100, 3) : null,
      repeatability: rep.length ? round(Math.max(...rep), 3) : null,
      hysteresis: hyst.length ? round(Math.max(...hyst), 3) : null,
    };
  }

  return {LIMITS, anomalies, freeFlowPlan, steadyFlow, trend, counters, parseTrace, scaleReport, stepResponse, weights};
})();
if (typeof module !== 'undefined') module.exports = Diagnostics;
