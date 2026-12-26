// Shot measurements from a saved shot: its readings (/api/shot) and what the scale noted (/api/shot/info).
// Times are seconds from the pump start when the pump start is known, otherwise from the timer start.
// Anything that cannot be known from what was recorded is null, never a guess.
const Metrics = (() => {
  const EV = {TIMER_START: 1, PUMP_ON: 2, FIRST_DROP: 3, FIRST_GRAM: 4, CUE: 5, PUMP_OFF: 6, TIMER_STOP: 7,
    FLOW_END: 8, SETTLED: 9, CUP_REMOVED: 10, CUP_BACK: 11, TARE: 12, DISTURBANCE: 13, OVERLOAD: 14,
    ABORT: 15, SENSOR_GAP: 16, MAX_TIME: 17};
  const SRC = ['none', 'timer', 'marked', 'inferred', 'machine'];
  const GRAMS = [5, 10, 15, 20, 25, 30, 40];
  const PARTS = [0.1, 0.25, 0.5, 0.75, 0.9];

  const num = v => typeof v === 'number' && isFinite(v);
  const median = a => {
    const s = a.filter(num).sort((x, y) => x - y), n = s.length;
    return n ? (n % 2 ? s[n >> 1] : (s[n / 2 - 1] + s[n / 2]) / 2) : null;
  };
  const mean = a => a.length ? a.reduce((s, v) => s + v, 0) / a.length : null;
  const round = (v, d = 2) => num(v) ? Math.round(v * 10 ** d) / 10 ** d : null;

  function parseCsv(text) {
    const t = [], w = [];
    for (const line of text.trim().split('\n').slice(1)) {
      const [s, g] = line.split(',');
      t.push(+s);
      w.push(g === '' || g === undefined ? null : +g);
    }
    return {t, w};
  }

  // Flow from the weight by a straight-line fit over a window centred on each reading:
  // after the shot there is no need for the lag a live filter has.
  function flowSeries(t, w, half = 0.5) {
    const q = new Array(t.length).fill(null);
    let a = 0, b = 0;
    for (let i = 0; i < t.length; i++) {
      while (t[a] < t[i] - half) a++;
      while (b + 1 < t.length && t[b + 1] <= t[i] + half) b++;
      let n = 0, sx = 0, sy = 0, sxx = 0, sxy = 0;
      for (let k = a; k <= b; k++) {
        if (w[k] === null) continue;
        const x = t[k] - t[i];
        n++; sx += x; sy += w[k]; sxx += x * x; sxy += x * w[k];
      }
      const v = sxx - sx * sx / n;
      if (n >= 4 && v > 1e-9) q[i] = (sxy - sx * sy / n) / v;
    }
    return q;
  }

  // The first time the weight reaches g, read from a running maximum so a wobble cannot cross twice.
  // Readings before the first drop are a finger on a pad or the cup settling, not coffee.
  function timeTo(t, w, g, from = -Infinity) {
    let top = -Infinity, pt = null, pw = null;
    for (let i = 0; i < t.length; i++) {
      if (w[i] === null || t[i] < from) continue;
      const v = Math.max(top, w[i]);
      if (v >= g) return pt === null || v === pw ? t[i] : pt + (t[i] - pt) * (g - pw) / (v - pw);
      top = v; pt = t[i]; pw = v;
    }
    return null;
  }

  function weightAt(t, w, at) {
    let best = null, d = Infinity;
    for (let i = 0; i < t.length; i++)
      if (w[i] !== null && Math.abs(t[i] - at) < d) { d = Math.abs(t[i] - at); best = w[i]; }
    return d <= 0.5 ? best : null;
  }

  function between(t, q, from, to) {
    const out = [];
    for (let i = 0; i < t.length; i++) if (t[i] >= from && t[i] <= to && q[i] !== null) out.push({t: t[i], q: q[i]});
    return out;
  }

  function rolling(pts, span) {
    const out = [];
    let a = 0, sum = 0;
    for (let b = 0; b < pts.length; b++) {
      sum += pts[b].q;
      while (pts[b].t - pts[a].t > span) sum -= pts[a++].q;
      if (pts[b].t - pts[a].t >= span * 0.9) out.push({t: pts[b].t - span / 2, q: sum / (b - a + 1)});
    }
    return out;
  }

  function fit(pts) {
    const n = pts.length;
    if (n < 3) return null;
    const mt = mean(pts.map(p => p.t)), mq = mean(pts.map(p => p.q));
    let sxx = 0, sxy = 0;
    for (const p of pts) { sxx += (p.t - mt) ** 2; sxy += (p.t - mt) * (p.q - mq); }
    const slope = sxx > 0 ? sxy / sxx : 0;
    const resid = Math.sqrt(mean(pts.map(p => (p.q - mq - slope * (p.t - mt)) ** 2)));
    return {slope, resid, mean: mq};
  }

  // Stretches of half a second or more where the flow leaves its 5 s running median by 30% and 0.4 g/s.
  function deviations(pts) {
    const out = [];
    let run = null;
    for (let i = 0; i < pts.length; i++) {
      const near = pts.filter(p => Math.abs(p.t - pts[i].t) <= 2.5).map(p => p.q);
      const m = median(near), d = pts[i].q - m;
      const off = Math.abs(d) > Math.max(0.4, 0.3 * Math.abs(m)) ? Math.sign(d) : 0;
      if (off && run && run.sign === off) run.end = pts[i].t;
      else {
        if (run && run.end - run.start >= 0.5) out.push(run);
        run = off ? {sign: off, start: pts[i].t, end: pts[i].t, peak: d} : null;
      }
      if (run && Math.abs(d) > Math.abs(run.peak)) run.peak = d;
    }
    if (run && run.end - run.start >= 0.5) out.push(run);
    return out.map(r => ({kind: r.sign > 0 ? 'surge' : 'dip', at: round(r.start, 1), seconds: round(r.end - r.start, 1), by: round(r.peak)}));
  }

  function compute(csv, info) {
    const {t: t0, w} = typeof csv === 'string' ? parseCsv(csv) : csv;
    const at = s => (num(s) ? s : null);
    const pumpKnown = info.pump_on_src > 0 && num(info.pump_on);
    const zero = pumpKnown ? info.pump_on : 0;
    const t = t0.map(s => s - zero);
    const rel = s => (num(s) ? s - zero : null);
    const ev = (info.events || []).map(([type, source, quality, s, value]) => ({type, source: SRC[source] || 'none', quality, at: s - zero, value}));
    const first = type => ev.find(e => e.type === type) || null;

    const drop = rel(at(info.drop));
    const pumpOff = info.pump_off_src > 0 ? rel(at(info.pump_off)) : null;
    const flowEnd = rel(at(info.flow_end));
    const settled = rel(at(info.settled));
    const removed = first(EV.CUP_REMOVED);
    const last = removed ? removed.at : t[t.length - 1];
    const yieldG = num(info.yield) ? info.yield : median(w.filter((v, i) => v !== null && t[i] > last - 1 && t[i] <= last));
    const end = num(flowEnd) ? flowEnd : num(pumpOff) ? pumpOff : last;
    const q = flowSeries(t, w);
    const span = num(drop) && end > drop ? end - drop : null;
    // While the pump ran: the drip after it stops is not the extraction. When the stop is not known, the main
    // flow is taken to end where it last ran at half its middle rate.
    let pumped = num(pumpOff) ? Math.min(pumpOff, end) : end;
    if (!num(pumpOff) && num(drop) && end > drop + 2) {
      const mid = median(between(t, q, drop, end).map(p => p.q));
      for (let i = t.length - 1; i >= 0 && mid > 0; i--) if (t[i] > drop && t[i] <= end && q[i] !== null && q[i] >= mid / 2) { pumped = t[i]; break; }
    }
    const run = num(drop) && pumped > drop ? pumped - drop : null;
    const active = run ? between(t, q, drop, pumped) : [];
    const third = k => run ? between(t, q, drop + run * k / 3, drop + run * (k + 1) / 3).map(p => p.q) : [];
    const from = num(drop) ? drop - 0.3 : -Infinity;
    const inner = span && pumped > drop ? between(t, q, drop + Math.min(2, span * 0.2), pumped - Math.min(1, span * 0.1)) : [];
    const smooth = rolling(inner, 2);
    const plateau = run ? between(t, q, drop + run * 0.25, drop + run * 0.75) : [];
    const trend = fit(inner), early = fit(run ? between(t, q, drop, drop + run / 3) : []), late = fit(run ? between(t, q, pumped - run / 3, pumped) : []);
    const cue = first(EV.CUE);
    const target = num(info.target) ? info.target : null;
    const full = num(pumpOff) ? pumpOff : end;

    const m = {
      basis: pumpKnown ? 'pump start' : 'timer start',
      pump_start: SRC[info.pump_on_src] || 'none',
      pump_stop: SRC[info.pump_off_src] || 'none',
      dose: num(info.dose) ? info.dose : null,
      net: yieldG,
      gross: null,
      yield: yieldG,
      ratio: num(info.dose) && num(yieldG) ? round(yieldG / info.dose) : null,
      target,
      target_off: target !== null && num(yieldG) ? round(yieldG - target, 1) : null,
      seconds: round(num(info.seconds) ? info.seconds - (pumpKnown ? zero : 0) : last, 1),
      active_seconds: round(span, 1),
      first_drop: pumpKnown ? round(drop, 1) : null,
      first_drop_err: pumpKnown ? round(info.drop_err) : null,
      first_gram: pumpKnown && first(EV.FIRST_GRAM) ? round(first(EV.FIRST_GRAM).at, 1) : null,
      to_grams: {},
      to_target: {},
      avg_flow: full > 0 && num(yieldG) && pumpKnown ? round(yieldG / full) : null,
      active_flow: span && active.length ? round((weightAt(t, w, end) - weightAt(t, w, drop)) / span) : null,
      median_flow: round(median(active.map(p => p.q))),
      peak_flow: smooth.length ? round(Math.max(...smooth.map(p => p.q))) : null,
      min_flow: smooth.length ? round(Math.min(...smooth.map(p => p.q))) : null,
      early_flow: round(mean(third(0))),
      middle_flow: round(mean(third(1))),
      late_flow: round(mean(third(2))),
      plateau_flow: round(median(plateau.map(p => p.q))),
      acceleration: early ? round(early.slope) : null,
      deceleration: late ? round(-late.slope) : null,
      variability: trend && trend.mean > 0.2 ? round(trend.resid / trend.mean) : null,
      deviations: deviations(inner),
      stages: null,
      after_cue: cue && num(yieldG) ? round(yieldG - cue.value, 1) : null,
      drip: num(pumpOff) && num(yieldG) && num(info.pump_off_w) ? round(yieldG - info.pump_off_w, 1) : null,
      drip_seconds: num(pumpOff) && num(flowEnd) ? round(Math.max(0, flowEnd - pumpOff), 1) : null,
      drip_estimated: info.pump_off_src === 3,
      settle_seconds: num(settled) && num(flowEnd) ? round(settled - flowEnd, 1) : null,
      finish: null,
      events: ev.map(e => ({...e, at: round(e.at)})),
      flags: info.flags,
    };
    for (const g of GRAMS) if (num(yieldG) && g <= yieldG) m.to_grams[g] = round(timeTo(t, w, g, from), 1);
    if (target !== null) for (const p of PARTS) m.to_target[Math.round(p * 100)] = round(timeTo(t, w, p * target, from), 1);

    if (span && num(m.plateau_flow)) {
      const ramp = active.find(p => p.q >= 0.8 * m.plateau_flow);
      const main = ramp ? ramp.t : drop;
      const stop = num(pumpOff) ? pumpOff : cue ? cue.at : end;
      m.stages = {
        preinfusion: pumpKnown ? round(drop, 1) : null,
        ramp: round(main - drop, 1),
        main: round(Math.max(0, Math.min(stop, end) - main), 1),
        tail: num(pumpOff) && num(flowEnd) ? round(Math.max(0, flowEnd - pumpOff), 1) : null,
      };
    }
    // When the cup reached the target, or came within a few tenths of it; for a shot stopped well short,
    // when it would have at the flow the pump was stopped on. Where a slow tail crosses the target exactly is noise.
    if (target !== null && num(yieldG)) {
      if (yieldG >= target - 0.5) m.finish = round(timeTo(t, w, Math.min(target, yieldG - 0.3), from), 1);
      else if (late && late.mean > 0.3 && num(pumpOff) && num(info.pump_off_w))
        m.finish = round(pumpOff + (target - info.pump_off_w) / late.mean, 1);
    }
    return m;
  }

  // Curves to lay shots over each other: flow against weight; [weight, flow] at each time from the pump
  // start; and [time, flow] when the cup reached each 2% of the final yield.
  function aligned(csv, info, mode) {
    const {t: t0, w} = typeof csv === 'string' ? parseCsv(csv) : csv;
    const zero = info.pump_on_src > 0 && num(info.pump_on) ? info.pump_on : 0;
    const t = t0.map(s => s - zero), q = flowSeries(t, w);
    const out = [];
    if (mode === 'weight') {
      for (let g = 1; g <= (info.yield || 0); g++) {
        const s = timeTo(t, w, g);
        if (s === null) break;
        const i = t.findIndex(x => x >= s);
        out.push([g, round(q[i])]);
      }
    } else if (mode === 'share') {
      const from = num(info.drop) ? info.drop - zero - 0.3 : -Infinity;
      for (let p = 0.02; p <= 1.0001 && info.yield > 0; p += 0.02) {
        const s = timeTo(t, w, p * info.yield, from), i = s === null ? -1 : t.findIndex(x => x >= s);
        out.push([round(p), round(s, 1), i < 0 ? null : round(q[i])]);
      }
    } else {
      for (let i = 0; i < t.length; i += 5) if (t[i] >= 0) out.push([round(t[i], 1), w[i], round(q[i])]);
    }
    return out;
  }

  return {EV, compute, aligned, flowSeries, timeTo, parseCsv};
})();
if (typeof module !== 'undefined') module.exports = Metrics;
