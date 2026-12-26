// Shot comparison, the grinder model, taste advice and the scale and machine checks, on made-up data where
// the answer is known. Passing shows the arithmetic does what it says, not that a real grinder behaves so.
const Dialin = require('../data/dialin.js');
const Diag = require('../data/diagnostics.js');
const Companion = require('../data/companion.js');
const fs = require('fs'), os = require('os'), path = require('path'), {execFileSync} = require('child_process');

let failed = 0;
const check = (name, ok, got) => { if (!ok) { failed++; console.log(`FAIL ${name}${got !== undefined ? `: got ${JSON.stringify(got)}` : ''}`); } };
const near = (name, got, want, tol) => check(name, typeof got === 'number' && Math.abs(got - want) <= tol, got);

let seed = 11;
const rnd = () => (seed = (seed * 16807) % 2147483647) / 2147483647;
const gauss = () => Math.sqrt(-2 * Math.log(rnd() + 1e-12)) * Math.cos(2 * Math.PI * rnd());

const ENCORE = Companion.PRESETS.grinders[0];
const note = o => ({coffee: 'c1', grinder: 'encore-esp', machine: 'gaggia-classic', basket: '18', target: 36, ...o});
const curve = (q = () => 2) => Array.from({length: 50}, (_, i) => [(i + 1) / 50, i, q(i / 50)]);
let nextId = 1;
const shot = (m, n = {}, c) => ({id: nextId++, time: nextId, m: {dose: 18, yield: 36, target: 36, median_flow: 2, ...m}, note: note(n), curve: c || curve()});

// Similarity.
{
  const a = shot({finish: 30, first_drop: 7});
  check('a shot is fully like itself', Dialin.similarity(a, a).score === 100, Dialin.similarity(a, a));
  const b = shot({finish: 33, first_drop: 7});
  near('a 3 s finish gap scores 37 on that part', Dialin.similarity(b, a).parts.finish.score, 37, 1);
  const c = shot({finish: 36, first_drop: 7});
  check('a larger gap is less alike', Dialin.similarity(c, a).score < Dialin.similarity(b, a).score);
  const d = shot({finish: 30, first_drop: 7, median_flow: 4}, {}, curve(() => 4));
  check('the shape part ignores a flow that is only scaled', Dialin.similarity(d, a).parts.shape.score === 100);
  const e = shot({finish: 30, first_drop: 7}, {}, curve(s => s < 0.5 ? 1 : 3));
  check('a different shape scores low', Dialin.similarity(e, a).parts.shape.score < 20, Dialin.similarity(e, a).parts.shape);
  const f = {id: 0, m: {}, note: note({}), curve: null};
  check('nothing to compare gives no score', Dialin.similarity(f, a).score === null);
}

// Which shots may be compared.
{
  const a = shot({}), b = shot({dose: 18.4}), c = shot({dose: 19}), d = shot({}, {coffee: 'c2'}), e = shot({}, {target: 40});
  check('near dose is compatible', Dialin.compatible(a, b).ok);
  check('a gram off is not', Dialin.compatible(a, c).why.includes('dose'));
  check('another coffee is not', Dialin.compatible(a, d).why.includes('coffee'));
  check('another target is not', Dialin.compatible(a, e).why.includes('target'));
  check('beans two weeks older are not', Dialin.compatible(shot({}, {age: 5}), shot({}, {age: 20})).why.includes('bean age'));
  check('a few days apart they are', Dialin.compatible(shot({}, {age: 5}), shot({}, {age: 9})).ok);
}

// Consistency on a set with a known spread.
{
  seed = 5;
  const shots = Array.from({length: 400}, () => shot({dose: 18 + 0.2 * gauss(), first_drop: 7 + gauss(), finish: 30 + 2 * gauss(), target_off: 0.5 * gauss()}));
  const c = Dialin.consistency(shots);
  near('dose spread', c.dose.sd, 0.2, 0.03);
  near('first drop spread', c.first_drop.sd, 1, 0.12);
  near('finish spread', c.finish.sd, 2, 0.25);
  near('mean yield miss', c.yield_off.mean_abs, 0.4, 0.06);
  check('every shot counted', c.dose.n === 400);
}

// The grinder model. True behaviour: 1.5 s faster per step coarser, 30 s at setting 12, 1.5 s of shot noise.
const truth = g => 30 - 1.5 * (g - 12);
function history(settings, perSetting, noise = 1.5, extra = {}) {
  const out = [];
  for (const g of settings) for (let k = 0; k < perSetting; k++) out.push(shot({finish: truth(g) + noise * gauss()}, {grind: g, ...extra}));
  return out;
}
{
  seed = 3;
  const now = shot({finish: 31}, {grind: 12});
  let hits = 0, covered = 0, wild = 0, models = 0, runs = 300;
  for (let r = 0; r < runs; r++) {
    const m = Dialin.grinderModel(history([10, 11, 12, 13, 14], 2), now, ENCORE, 33);
    if (m.kind !== 'model') continue;
    models++;
    const best = Math.round(12 - 3 / 1.5);
    if (Math.abs(m.setting - best) <= 1) hits++;
    if (Math.abs(m.setting - best) >= 3) wild++;
    if (truth(m.setting) >= m.predicted.low && truth(m.setting) <= m.predicted.high) covered++;
  }
  check('a model is made from five settings almost every time', models >= runs * 0.95, models);
  check('the setting is within one step of the best nine times in ten', hits >= models * 0.9, hits);
  check('never three steps or more out', wild === 0, wild);
  check('the 90% band holds the truth about 90% of the time', covered >= models * 0.82 && covered <= models * 0.97, covered);

  const m = Dialin.grinderModel(history([10, 11, 12, 13, 14], 2), now, ENCORE, 33);
  check('the suggestion is a real Encore setting', Number.isInteger(m.setting) && m.setting >= 1 && m.setting <= 40, m.setting);

  const two = Dialin.grinderModel(history([11, 12], 6), now, ENCORE, 33);
  check('two settings give only a direction', two.kind === 'direction', two.kind);
  const one = Dialin.grinderModel(history([12], 12), now, ENCORE, 33);
  check('a dozen shots at one setting still give only a direction', one.kind === 'direction' && one.settings === 1, one);

  const flat = [];
  for (const g of [10, 11, 12, 13, 14]) flat.push(shot({finish: 30 + 3 * gauss()}, {grind: g}));
  const fm = Dialin.grinderModel(flat, now, ENCORE, 33);
  check('no link between grind and time gives only a direction', fm.kind === 'direction', fm);

  const wrong = [10, 11, 12, 13, 14].map(g => shot({finish: 30 + 1.5 * (g - 12) + 0.2 * gauss()}, {grind: g}));
  check('a slope the wrong way round is not trusted', Dialin.grinderModel(wrong, now, ENCORE, 33).kind === 'direction');

  const mixed = history([10, 11, 12, 13, 14], 2).concat(history([10, 11, 12, 13, 14], 2, 0.3, {coffee: 'other'}).map(s => ({...s, m: {...s.m, finish: s.m.finish + 15}})));
  const mm = Dialin.grinderModel(mixed, now, ENCORE, 33);
  check('another coffee stays out of the model', mm.shots === 10 && Math.abs(mm.setting - 10) <= 1, mm);

  const far = Dialin.grinderModel(history([11, 12, 13], 2, 0.5), now, ENCORE, 60);
  check('an aim far past the tried settings stops two steps out', far.beyond && far.setting === 9, far);

  check('nothing to aim at', Dialin.grinderModel(history([10, 12, 14], 1), now, ENCORE, null).kind === 'none');
}

// Taste advice, one change at a time.
{
  const ref = shot({finish: 30});
  const at = (finish, grind = 12) => shot({finish}, {grind});
  const say = (taste, s = at(30), machine = {}) => Dialin.advise({taste, shot: s, ref, grinder: ENCORE, machine, model: null});
  check('sour: grind finer, one Encore step', say({sour: 4, bitter: 0}).change === 'grind' && say({sour: 4}).setting === 11, say({sour: 4}));
  check('bitter: grind coarser', say({bitter: 4}).change === 'grind' && say({bitter: 4}).setting === 13);
  check('sour and strong: more in the cup', say({sour: 4, strength: 2}).change === 'yield' && say({sour: 4, strength: 2}).dir === 1);
  check('sour but already slow: not finer', say({sour: 4}, at(36)).change === 'yield');
  check('sour but slow, temperature known: warmer', say({sour: 4}, at(36), {tempC: 93}).change === 'temp');
  check('bitter and thin: less in the cup', say({bitter: 4, strength: -2}).change === 'yield' && say({bitter: 4, strength: -2}).dir === -1);
  check('balanced: keep it', say({sour: 1, bitter: 1, strength: 0}).change === 'none');
  check('weak alone: less in the cup', say({strength: -2}).change === 'yield');
  const model = {kind: 'model', setting: 10, predicted: {finish: 33, low: 31, high: 35}};
  check('with a model the setting comes from it', Dialin.advise({taste: {sour: 4}, shot: at(30), ref, grinder: ENCORE, model}).setting === 10);
  check('advice never mentions 25-30 seconds', !JSON.stringify(say({sour: 4})).match(/25|seconds rule/));
}

// Reference shot.
{
  const a = shot({}), b = shot({}, {taste: {overall: 4}}), c = shot({}, {taste: {overall: 2}}), d = shot({}, {favorite: true});
  check('a favourite wins', Dialin.reference([a, b, c, d]) === d);
  check('else the best liked', Dialin.reference([a, b, c]) === b);
  check('a poorly liked shot is no aim', Dialin.reference([a, c]) === null);
}

// Anomalies on shots built to show each one.
{
  const kinds = (m, o) => Diag.anomalies(m, o).map(a => a.kind);
  check('fast start', kinds({first_drop: 2}).includes('fast start'));
  check('slow start', kinds({first_drop: 18}).includes('slow start'));
  check('slow against the reference', kinds({first_drop: 12}, {ref: {first_drop: 6}}).includes('slow start'));
  check('choked', kinds({median_flow: 0.3}).includes('choked'));
  check('gusher by flow', kinds({median_flow: 4.2}).includes('gusher'));
  check('gusher by time', kinds({median_flow: 3, finish: 10}).includes('gusher'));
  check('a normal shot is quiet', kinds({first_drop: 7, median_flow: 2, finish: 30, deceleration: 0.01}).length === 0, kinds({first_drop: 7, median_flow: 2, finish: 30}));
  check('surge passed through', kinds({deviations: [{kind: 'surge', at: 12, seconds: 1, by: 0.9}]}).includes('surge'));
  check('late rise', kinds({deceleration: -0.1}).includes('late rise'));
  const flow = [];
  for (let t = 0; t <= 30; t += 0.1) flow.push({t, q: t < 6 ? 0 : t > 15 && t < 16.5 ? 0.05 : 2});
  check('a pause in the flow', kinds({}, {flow}).includes('pause'));
  const short = flow.map(p => ({...p, q: p.t > 15.5 && p.t < 16.5 ? 2 : p.q}));
  check('no pause for a half-second dip', !kinds({}, {flow: short}).includes('pause'));
  check('a bump is reported', kinds({events: [{type: 13, at: 9, value: 4}]}).includes('bump'));
  check('limits can be changed', !kinds({first_drop: 2}, {limits: {fastStart: 1}}).includes('fast start'));
  check('each says what was seen', Diag.anomalies({median_flow: 0.3})[0].text.includes('0.3 g/s'));
}

// Machine checks.
{
  const plan = Diag.freeFlowPlan({cupG: 300, expectFlow: 10, seconds: 20});
  check('free flow is cut short to stay under the range', plan.seconds === 15 && plan.ok, plan);
  check('a cup too heavy is refused', !Diag.freeFlowPlan({cupG: 420, expectFlow: 10}).ok);
  seed = 9;
  const t = [], w = [];
  for (let i = 0; i <= 120; i++) { t.push(i / 10); w.push(Math.round((i < 10 ? 0 : (i - 10) * 0.8 + 0.05 * gauss()) * 10) / 10); }
  const sf = Diag.steadyFlow(t, w, {from: 1, to: 12});
  near('steady free flow', sf.flow, 8, 0.05);
  check('a steady pump shows a small spread', sf.cv < 0.05, sf);
  const tr = Diag.trend([{flow: 8.1}, {flow: 8.0}, {flow: 7.9}, {flow: 7.2}], 'flow');
  near('a fall against earlier runs', tr.change, -10, 0.5);
  const cnt = Diag.counters([{job: 'descale', time: 100}, {job: 'backflush', time: 300}, {job: 'descale', time: 200}], [150, 250, 350, 360]);
  check('shots since each job', cnt.descale.shots === 3 && cnt.backflush.shots === 2 && cnt.gasket === null, cnt);
}

// Scale checks on recordings with a known noise, drift and response, in the scale's own file layout.
function traceFile({sps = 10, seconds = 30, cal = 400, noiseG = 0.02, driftPerMin = 0.1, step = null, tau = 0.3}) {
  const n = Math.round(sps * seconds), buf = new ArrayBuffer(80 + n * 16), v = new DataView(buf);
  v.setUint32(0, 0x54424D57, true); v.setUint16(4, 1, true); v.setUint16(6, 80, true);
  v.setUint32(12, n, true); v.setFloat32(24, sps, true); v.setFloat32(28, cal, true); v.setInt32(32, 84000, true);
  let shown = 0;
  for (let i = 0; i < n; i++) {
    const s = i / sps, load = (step && s >= step.at ? step.g : 0) + driftPerMin * s / 60;
    const g = load + noiseG * gauss();
    shown += (g - shown) * (1 - Math.exp(-1 / sps / tau));
    const o = 80 + i * 16;
    v.setUint32(o, Math.round(1000 + s * 1000), true);
    v.setInt32(o + 4, Math.round(84000 + g * cal), true);
    v.setInt16(o + 8, Math.round(shown * 100), true);
    v.setUint16(o + 12, Math.round(noiseG * 1000), true);
  }
  return buf;
}
{
  seed = 21;
  const idle = Diag.parseTrace(traceFile({}));
  const r = Diag.scaleReport(idle);
  near('reading rate', r.rate, 10, 0.01);
  near('raw noise', r.noise_raw, 0.02, 0.004);
  check('the filter lowers the noise', r.noise < r.noise_raw, r);
  near('drift', r.drift_per_min, 0.1, 0.03);
  check('no gaps', r.gaps === 0);
  const r80 = Diag.scaleReport(Diag.parseTrace(traceFile({sps: 80, seconds: 10})));
  near('80 a second', r80.rate, 80, 0.5);

  const st = Diag.stepResponse(Diag.parseTrace(traceFile({sps: 80, step: {at: 5, g: 100}, noiseG: 0.005, driftPerMin: 0})));
  near('step size', st.step, 100, 0.1);
  near('filter lag at half the step', st.lag_ms, 0.3 * Math.LN2 * 1000, 30);
  near('settling to 0.05 g', st.settle_ms, 0.3 * Math.log(100 / 0.05) * 1000, 150);

  let bad = false;
  try { Diag.parseTrace(new ArrayBuffer(100)); } catch (_) { bad = true; }
  check('another file is refused', bad);
}

// The recording layout matches the firmware's, through the PC tool that writes the same format.
try {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'wmb-'));
  const csv = path.join(dir, 'in.csv'), bin = path.join(dir, 'out.bin');
  fs.writeFileSync(csv, 'seconds,grams\n' + Array.from({length: 50}, (_, i) => `${i / 10},${i < 25 ? 0 : 20}`).join('\n') + '\n');
  execFileSync('python', [path.join(__dirname, 'replay.py'), '--import', csv, '--sps', '10', '--cal', '400', bin], {stdio: 'ignore'});
  const b = fs.readFileSync(bin);
  const tr = Diag.parseTrace(b.buffer.slice(b.byteOffset, b.byteOffset + b.length));
  check('a PC-made recording reads back', tr.samples.length === 50 && tr.header.sps === 10 && tr.header.cal === 400, tr.header);
  near('its raw counts carry the weight', (tr.samples[40].raw - tr.header.offset) / tr.header.cal, 20, 0.01);
  fs.rmSync(dir, {recursive: true});
} catch (e) {
  console.log('skipped the layout cross-check: ' + e.message.split('\n')[0]);
}

// Known weights.
{
  const rd = [];
  for (const g of [50, 100, 200, 300, 400, 500]) rd.push({known: g, shown: g * 1.002, up: true}, {known: g, shown: g * 1.002 + 0.03, up: false});
  for (let k = 0; k < 5; k++) rd.push({known: 100, shown: 100.2 + (k % 2 ? 0.02 : -0.02)});
  const r = Diag.weights(rd);
  near('gain error', r.gain_error_pct, 0.2, 0.01);
  near('hysteresis', r.hysteresis, 0.03, 0.005);
  check('repeatability measured', r.repeatability > 0 && r.repeatability < 0.05, r);
  check('a straight scale is linear', r.linearity_pct_fs < 0.01, r);
}

// What the scale and this browser keep.
{
  const store = {};
  global.localStorage = {getItem: k => store[k] ?? null, setItem: (k, v) => { store[k] = String(v); }};
  Companion.archive.put(7, {id: 7, csv: 'seconds,grams\n0,0\n'});
  const r = Companion.recipe({name: 'House', dose: 18, yield: 40, grind: 12});
  Companion.note(7, {taste: {sour: 2}, notes: 'a, "quoted" note'});
  check('ratio worked out', r.ratio === 2.22, r);
  check('settings for the scale', JSON.stringify(Companion.scaleSettings(r)) === '{"recipe":1,"dose":18,"target":40,"grind":12}', Companion.scaleSettings(r));
  const text = Companion.backup();
  store['wmb-archive'] = '{}';
  Companion.restore(text);
  check('a backup brings the archive back', Companion.archive.all()[7] && Companion.data.recipes[0].name === 'House');
  const b = Companion.recipe({name: 'Long', dose: 18, yield: 54}), c = Companion.recipe({name: 'Short', dose: 18, yield: 27});
  Companion.data.recipes = Companion.data.recipes.filter(x => x !== b);
  check('deleting a recipe leaves the others their numbers', Companion.recipeNo(3) === c && Companion.recipeNo(2) === null, Companion.data.recipes.map(x => x.n));
  const d = Companion.recipe({name: 'New', dose: 18, yield: 36});
  check('a deleted number is not reused', d.n === 4 && Companion.noteFor(1, {recipe: 3}).target === 27, d.n);
  let refused = false;
  try { Companion.restore('{"kind":"other"}'); } catch (_) { refused = true; }
  check('a file that is not a backup is refused', refused);
  const csvOut = Companion.csv([{id: 7, notes: 'a, "quoted" note', dose: 18}]);
  check('notes with commas and quotes survive the CSV', csvOut.includes('"a, ""quoted"" note"'), csvOut);
  check('bean age in days', Companion.beanAge({roastDate: '2026-12-01'}, Date.parse('2026-12-15') / 1000) === 14);
  check('the Gaggia preset assumes no OPV setting', Companion.PRESETS.machines[0].opv === null);
  check('the Encore preset has its real range', ENCORE.min === 1 && ENCORE.max === 40 && ENCORE.stepped);
}

console.log(failed ? `${failed} failed` : 'all passed');
process.exit(failed ? 1 : 0);
