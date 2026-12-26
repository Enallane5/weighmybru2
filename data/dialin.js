// Comparing shots and suggesting the next one. A shot here is {id, time, m, note}: m from Metrics.compute,
// note the recipe and equipment it was made with ({coffee, machine, grinder, basket, dose, target, grind,
// tempC, roastDays, taste, favorite}). Similar means alike in what the scale measured, not better tasting.
const Dialin = (() => {
  const num = v => typeof v === 'number' && isFinite(v);
  const mean = a => a.length ? a.reduce((s, v) => s + v, 0) / a.length : null;
  const sd = a => {
    if (a.length < 2) return null;
    const m = mean(a);
    return Math.sqrt(a.reduce((s, v) => s + (v - m) ** 2, 0) / (a.length - 1));
  };
  const round = (v, d = 2) => num(v) ? Math.round(v * 10 ** d) / 10 ** d : null;
  const pick = (shots, f) => shots.map(f).filter(num);

  // Shots that can share a grinder model or a consistency figure: same coffee and equipment, near the same recipe.
  function compatible(a, b) {
    const why = [];
    for (const k of ['coffee', 'grinder', 'machine', 'basket'])
      if ((a.note[k] || null) !== (b.note[k] || null)) why.push(k);
    if (num(a.m.dose) && num(b.m.dose) && Math.abs(a.m.dose - b.m.dose) > 0.5) why.push('dose');
    const ta = a.note.target ?? a.m.target, tb = b.note.target ?? b.m.target;
    if (num(ta) && num(tb) && Math.abs(ta - tb) > Math.max(2, 0.05 * ta)) why.push('target');
    if ((a.note.tempC ?? null) !== (b.note.tempC ?? null)) why.push('temperature');
    if (num(a.note.age) && num(b.note.age) && Math.abs(a.note.age - b.note.age) > 10) why.push('bean age');
    return {ok: !why.length, why};
  }

  // Flow against share of the yield, in 2% steps ([share, time, flow] from Metrics.aligned 'share'),
  // scaled by the shot's own median flow.
  function shape(curve, m) {
    if (!curve || !curve.length || !num(m.median_flow) || m.median_flow <= 0) return null;
    return curve.map(p => num(p[2]) ? p[2] / m.median_flow : null);
  }
  function curveGap(a, b) {
    if (!a || !b) return null;
    const n = Math.min(a.length, b.length);
    let s = 0, k = 0;
    for (let i = Math.floor(n * 0.1); i < n; i++) if (num(a[i]) && num(b[i])) { s += (a[i] - b[i]) ** 2; k++; }
    return k >= 5 ? Math.sqrt(s / k) : null;
  }

  // How alike a shot is to a reference, 0-100. Each part scores exp(-(gap/scale)^2), so a gap of one scale
  // gives 37; the parts the two shots both have are averaged by weight. The flow-shape part compares shape only,
  // so the time parts are what keep a fast shot from matching a slow one.
  const PARTS = {
    shape: {w: 0.35, scale: 0.15, unit: ''},
    finish: {w: 0.25, scale: 3, unit: 's'},
    first_drop: {w: 0.15, scale: 1.5, unit: 's'},
    yield: {w: 0.15, scale: 1.5, unit: 'g'},
    dose: {w: 0.10, scale: 0.5, unit: 'g'},
  };
  function similarity(shot, ref) {
    const gaps = {
      shape: curveGap(shape(shot.curve, shot.m), shape(ref.curve, ref.m)),
      finish: num(shot.m.finish) && num(ref.m.finish) ? shot.m.finish - ref.m.finish : null,
      first_drop: num(shot.m.first_drop) && num(ref.m.first_drop) ? shot.m.first_drop - ref.m.first_drop : null,
      yield: num(shot.m.yield) && num(ref.m.yield) ? shot.m.yield - ref.m.yield : null,
      dose: num(shot.m.dose) && num(ref.m.dose) ? shot.m.dose - ref.m.dose : null,
    };
    let s = 0, w = 0;
    const parts = {}, missing = [];
    for (const [k, p] of Object.entries(PARTS)) {
      if (!num(gaps[k])) { missing.push(k); continue; }
      const score = Math.exp(-((gaps[k] / p.scale) ** 2));
      parts[k] = {gap: round(gaps[k]), score: Math.round(score * 100)};
      s += p.w * score;
      w += p.w;
    }
    return {score: w >= 0.4 ? Math.round(s / w * 100) : null, parts, missing};
  }

  // Each measure on its own; n is how many shots it rests on.
  function consistency(shots) {
    const fig = (vals, d = 2) => ({n: vals.length, sd: round(sd(vals), d), mean: round(mean(vals), d)});
    const shapes = shots.map(s => shape(s.curve, s.m)).filter(Boolean);
    const gaps = [];
    for (let i = 0; i < shapes.length; i++)
      for (let j = i + 1; j < shapes.length; j++) { const g = curveGap(shapes[i], shapes[j]); if (num(g)) gaps.push(g); }
    const stage = k => fig(pick(shots, s => s.m.stages && s.m.stages[k]), 1);
    return {
      dose: fig(pick(shots, s => s.m.dose)),
      yield_off: {...fig(pick(shots, s => s.m.target_off), 1), mean_abs: round(mean(pick(shots, s => num(s.m.target_off) ? Math.abs(s.m.target_off) : null)), 1)},
      first_drop: fig(pick(shots, s => s.m.first_drop), 1),
      finish: fig(pick(shots, s => s.m.finish), 1),
      flow_shape: {n: shapes.length, mean_gap: round(mean(gaps), 3)},
      stages: {ramp: stage('ramp'), main: stage('main'), tail: stage('tail')},
      variability: fig(pick(shots, s => s.m.variability), 3),
    };
  }

  // The shot the user wants to repeat: the one marked favourite, else the best liked, else none.
  function reference(shots) {
    const fav = shots.filter(s => s.note.favorite).sort((a, b) => b.time - a.time)[0];
    if (fav) return fav;
    const rated = shots.filter(s => s.note.taste && num(s.note.taste.overall)).sort((a, b) => b.note.taste.overall - a.note.taste.overall || b.time - a.time);
    return rated.length && rated[0].note.taste.overall >= 3 ? rated[0] : null;
  }

  // Valid settings of the grinder near a value: stepped grinders only stop on whole steps.
  function snap(g, grinder) {
    const step = grinder.step || 1;
    const v = grinder.stepped ? Math.round(g / step) * step : Math.round(g * 10) / 10;
    return Math.min(grinder.max, Math.max(grinder.min, v));
  }

  // Least squares on y = a + b·x, with what is needed for a prediction interval.
  function line(xs, ys) {
    const n = xs.length, mx = mean(xs), my = mean(ys);
    let sxx = 0, sxy = 0;
    for (let i = 0; i < n; i++) { sxx += (xs[i] - mx) ** 2; sxy += (xs[i] - mx) * (ys[i] - my); }
    if (sxx === 0) return null;
    const b = sxy / sxx, a = my - b * mx;
    let sse = 0, sst = 0;
    for (let i = 0; i < n; i++) { sse += (ys[i] - a - b * xs[i]) ** 2; sst += (ys[i] - my) ** 2; }
    const s = n > 2 ? Math.sqrt(sse / (n - 2)) : null;
    return {a, b, n, mx, sxx, s, se_b: s !== null ? s / Math.sqrt(sxx) : null, r2: sst > 0 ? 1 - sse / sst : null,
      band: x => s === null ? null : s * Math.sqrt(1 + 1 / n + (x - mx) ** 2 / sxx)};
  }

  // Two-sided 90% t values for small samples; past 30 the normal value.
  const T90 = [0, 6.31, 2.92, 2.35, 2.13, 2.02, 1.94, 1.89, 1.86, 1.83, 1.81, 1.80, 1.78, 1.77, 1.76, 1.75];
  const t90 = df => df < T90.length ? T90[df] : df < 30 ? 1.7 : 1.645;

  // How the time to the target yield follows the grind setting, for shots compatible with `now`. Each setting
  // tried is one independent observation (repeat shots at a setting are averaged first), so three shots at one
  // setting teach nothing about the slope. Without enough settings, or when the slope is not clearly in the
  // physical direction (finer, slower), it only says which way to go.
  function grinderModel(shots, now, grinder, want) {
    const pool = shots.filter(s => s !== now && compatible(s, now).ok && num(s.note.grind) && num(s.m.finish));
    const by = new Map();
    for (const s of pool) {
      const g = s.note.grind;
      if (!by.has(g)) by.set(g, []);
      by.get(g).push(s);
    }
    const xs = [...by.keys()], ys = xs.map(g => mean(by.get(g).map(s => s.m.finish)));
    const support = pool.map(s => s.id);
    const base = {support, settings: xs.length, shots: pool.length};
    if (!num(want)) return {...base, kind: 'none', note: 'No preferred shot to aim at yet: mark one as a favourite or rate a few.'};
    if (xs.length < 3) return {...base, kind: 'direction', note: `${xs.length} grind setting${xs.length === 1 ? '' : 's'} tried with this recipe; three are needed before a setting can be predicted.`};
    const L = line(xs, ys);
    const finerIsLower = grinder.finer !== 'higher';
    const expected = finerIsLower ? -1 : 1;   // the sign of seconds per step towards coarse
    if (!L || !num(L.se_b) || Math.sign(L.b) !== expected || Math.abs(L.b / L.se_b) < 2)
      return {...base, kind: 'direction', slope: round(L && L.b), note: 'These shots do not yet show a clear link between grind and time: other changes may be hiding it.'};
    const ideal = (want - L.a) / L.b;
    const lo = Math.min(...xs) - 2 * (grinder.step || 1), hi = Math.max(...xs) + 2 * (grinder.step || 1);
    const beyond = ideal < lo || ideal > hi;
    const setting = snap(Math.min(hi, Math.max(lo, ideal)), grinder);
    const y = L.a + L.b * setting, half = t90(L.n - 2) * L.band(setting);
    return {...base, kind: 'model', setting, slope: round(L.b), r2: round(L.r2),
      predicted: {finish: round(y, 1), low: round(y - half, 1), high: round(y + half, 1)},
      beyond, note: beyond ? 'The aim lies past the settings tried: this step goes as far as the shots support.' : ''};
  }

  // Taste on 0-5 scales, strength from -2 (weak) to 2 (strong). The compass reads sour against bitter for
  // extraction and strength on its own, and suggests one change. The measured shot decides between changes
  // that would fix the same taste: a sour shot that already ran slow gets more water rather than a finer grind.
  function advise({taste, shot, ref, grinder, machine, model}) {
    if (!taste) return null;
    const x = (taste.bitter || 0) - (taste.sour || 0) + ((taste.astringent || 0) > 2 ? 1 : 0);
    const y = taste.strength || 0;
    const fast = ref && num(shot.m.finish) && num(ref.m.finish) ? shot.m.finish - ref.m.finish : null;
    const steps = n => `${n} step${n === 1 ? '' : 's'}`;
    const finer = grinder && grinder.finer === 'higher' ? 1 : -1;
    const grindTo = dir => {
      if (model && model.kind === 'model') return {setting: model.setting, why: `the grinder model puts ${model.predicted.finish} s (${model.predicted.low}-${model.predicted.high}) there`};
      if (!grinder || !num(shot.note.grind)) return {setting: null, why: ''};
      const n = grinder.stepped && (grinder.step || 1) >= 1 ? 1 : 2;
      return {setting: snap(shot.note.grind + dir * finer * n * (grinder.step || 1), grinder), why: `no model yet, so ${steps(n)} at a time`};
    };
    const out = (change, dir, text, extra = {}) => ({change, dir, text, ...extra});
    if (Math.abs(x) <= 1 && Math.abs(y) <= 0)
      return out('none', 0, 'Balanced: keep this recipe, and mark the shot as a favourite to aim at it.');
    if (x < -1) {
      if (y > 0) return out('yield', 1, 'Sour and strong: run the shot longer, about 2 g more in the cup.');
      if (num(fast) && fast > 3) {
        if (machine && num(machine.tempC)) return out('temp', 1, 'Sour although the shot ran slower than your reference: try the brew temperature 1-2 °C higher.');
        return out('yield', 1, 'Sour although the shot ran slower than your reference: grinding finer would slow it more, so try 2 g more in the cup.');
      }
      const g = grindTo(1);
      return out('grind', 1, `Sour: grind finer${g.setting !== null ? `, to ${g.setting}` : ''}.`, {setting: g.setting, why: g.why});
    }
    if (x > 1) {
      if (y < 0) return out('yield', -1, 'Bitter and thin: stop the shot sooner, about 2 g less in the cup.');
      if (num(fast) && fast < -3) return out('dose', 1, 'Bitter although the shot ran faster than your reference: check the dose and the puck, or try 0.5 g more coffee.');
      const g = grindTo(-1);
      return out('grind', -1, `Bitter: grind coarser${g.setting !== null ? `, to ${g.setting}` : ''}.`, {setting: g.setting, why: g.why});
    }
    if (y < 0) return out('yield', -1, 'Weak: stop the shot sooner, about 2 g less in the cup, or use 0.5-1 g more coffee if the basket allows.');
    return out('yield', 1, 'Strong: let the shot run longer, about 2 g more in the cup.');
  }

  function matches(shot, words, coffees) {
    if (!words) return true;
    const c = coffees && coffees.find(x => x.id === shot.note.coffee);
    const hay = [c && c.name, c && c.roaster, shot.note.notes, shot.note.grind, shot.m.yield].join(' ').toLowerCase();
    return words.toLowerCase().split(/\s+/).every(w => hay.includes(w));
  }

  return {compatible, similarity, consistency, reference, grinderModel, advise, snap, line, matches, PARTS};
})();
if (typeof module !== 'undefined') module.exports = Dialin;
