// Machines, grinders, coffees, recipes and notes on shots. The scale keeps one copy (/api/companion) so
// every phone sees the same; this browser keeps a larger shot archive of its own, with export and backup.
const Companion = (() => {
  // Ulka E-series pump, bar to mL/min, read roughly off the published chart. Only a starting point:
  // pumps differ between batches and voltages, and wear.
  const ULKA_E = [[0, 650], [2, 520], [4, 420], [6, 350], [7, 330], [8, 300], [10, 210], [12, 140], [14, 60], [15, 0]];

  const PRESETS = {
    machines: [{
      id: 'gaggia-classic', name: 'Gaggia Classic', maker: 'Gaggia', model: 'Classic',
      revision: '',   // Classic (to 2015), Classic Pro (2015-2018, 2019 on), Evo Pro (2023 on): pumps and OPV differ
      revisions: ['Classic (to 2015)', 'Classic Pro (2015-2018)', 'Classic Pro (2019 on)', 'Classic Evo Pro (2023 on)'],
      type: 'single boiler, vibration pump, manual switch',
      pump: 'Ulka E-series (EP5 230 V, EX5 120 V)', curve: ULKA_E,
      opv: null,      // bar; measured with a gauge or set by the owner, never assumed from the revision
      basket: {name: 'non-pressurised double', grams: 18}, portafilter: '58 mm',
      tempC: null, preinfusion: null, freeFlow: null, log: [],
    }],
    grinders: [{
      id: 'encore-esp', name: 'Baratza Encore ESP', maker: 'Baratza', model: 'Encore ESP',
      stepped: true, min: 1, max: 40, step: 1, units: 'setting', finer: 'lower',
      espresso: [1, 20],  // the fine half moves in smaller steps than 21-40
      retention: [],
    }],
  };

  const blank = () => ({v: 1, machines: structuredClone(PRESETS.machines), grinders: structuredClone(PRESETS.grinders),
    coffees: [], recipes: [], current: null, shots: {}});

  let data = blank();

  const id = prefix => prefix + '-' + Date.now().toString(36) + Math.random().toString(36).slice(2, 5);
  const find = (list, key) => data[list].find(x => x.id === key) || null;

  // The scale and its shots know a recipe by number. Numbers are never reused, so deleting a recipe
  // cannot hand its shots to another; recipes from before numbering keep their old list position.
  function numberRecipes() {
    data.recipes.forEach((r, i) => { if (!(r.n > 0)) r.n = i + 1; });
    data.recipeN = Math.max(data.recipeN || 0, ...data.recipes.map(r => r.n));
    return data;
  }
  const recipeNo = n => n > 0 ? data.recipes.find(r => r.n === n) || null : null;

  function load() {
    return fetch('/api/companion', {cache: 'no-store'}).then(r => r.ok ? r.json() : {}).catch(() => ({}))
      .then(saved => {
        data = saved && saved.v === 1 ? {...blank(), ...saved} : blank();
        return numberRecipes();
      });
  }

  // The scale keeps 24 KB; notes on shots it no longer has are dropped first.
  function save(liveIds) {
    if (liveIds) for (const k of Object.keys(data.shots)) if (!liveIds.includes(+k)) delete data.shots[k];
    const body = new URLSearchParams({data: JSON.stringify(data)});
    return fetch('/api/companion', {method: 'POST', body}).then(r => r.ok ? r.text() : r.text().then(t => Promise.reject(t)));
  }

  function upsert(list, item) {
    if (!item.id) item.id = id(list.slice(0, -1));
    const i = data[list].findIndex(x => x.id === item.id);
    if (i < 0) data[list].push(item); else data[list][i] = item;
    return item;
  }

  function recipe(r) {
    if (r.dose > 0 && r.yield > 0) r.ratio = Math.round(r.yield / r.dose * 100) / 100;
    if (!(r.n > 0)) r.n = data.recipeN = (data.recipeN || 0) + 1;
    return upsert('recipes', r);
  }

  // What the scale needs to know for the next shot: the rest stays in the browser.
  function scaleSettings(r) {
    const s = {recipe: r.n};
    if (r.dose > 0) s.dose = r.dose;
    if (r.yield > 0) s.target = r.yield;
    if (Number.isFinite(r.grind)) s.grind = r.grind;
    return s;
  }

  function note(shotId, fields) {
    data.shots[shotId] = {...(data.shots[shotId] || {}), ...fields};
    return data.shots[shotId];
  }

  // Days from roasting to the shot, when both are known.
  function beanAge(coffee, unixTime) {
    if (!coffee || !coffee.roastDate || !unixTime) return null;
    return Math.round((unixTime * 1000 - Date.parse(coffee.roastDate)) / 86400000);
  }

  // The archive: every shot this browser has fetched, with its readings, kept after the scale drops it.
  const ARCHIVE = 'wmb-archive';
  const archive = {
    all() { try { return JSON.parse(localStorage.getItem(ARCHIVE)) || {}; } catch (_) { return {}; } },
    put(id, shot) {
      const a = this.all();
      a[id] = shot;
      try { localStorage.setItem(ARCHIVE, JSON.stringify(a)); return true; } catch (_) { return false; }
    },
    remove(id) { const a = this.all(); delete a[id]; localStorage.setItem(ARCHIVE, JSON.stringify(a)); },
  };

  // Shots saved before the scale kept their details: only the list's summary is known, and no pump timing.
  const fromSummary = s => s && {v: 1, time: s.time, yield: s.yield, seconds: s.seconds, dose: s.dose, target: s.target, drop: s.first_drop,
    grind: s.grind, flags: s.flags, pump_on_src: 0, pump_off_src: 0, events: []};

  // A shot as the archive keeps it: what the scale saved, plus this browser's notes.
  function fetchShot(sid, summary) {
    const have = archive.all()[sid];
    if (have && have.info) return Promise.resolve(have);
    return Promise.all([
      fetch('/api/shot?id=' + sid).then(r => r.ok ? r.text() : Promise.reject(r.status)),
      fetch('/api/shot/info?id=' + sid).then(r => r.ok ? r.json() : null).catch(() => null),
    ]).then(([csv, info]) => {
      const shot = {id: sid, csv, info: info || fromSummary(summary)};
      archive.put(sid, shot);
      return shot;
    });
  }

  // The recipe and equipment a shot was made with: the scale's recipe number, grind and the browser's notes.
  function noteFor(sid, info) {
    const r = info ? recipeNo(info.recipe) : null;
    const base = r ? {coffee: r.coffee, machine: r.machine, grinder: r.grinder, basket: r.basket, tempC: r.tempC, target: r.yield, grind: r.grind}
      : {machine: data.machines[0] && data.machines[0].id, grinder: data.grinders[0] && data.grinders[0].id};
    if (info && typeof info.grind === 'number' && isFinite(info.grind)) base.grind = info.grind;
    return {...base, ...(data.shots[sid] || {})};
  }

  // Everything the pages need about one shot, worked out once (needs Metrics).
  const seen = new Map();
  function analysed(sid, summary) {
    if (seen.has(sid)) return Promise.resolve({...seen.get(sid), note: noteFor(sid, seen.get(sid).info)});
    return fetchShot(sid, summary).then(s => {
      if (!s.info) return null;
      const t = Metrics.parseCsv(s.csv);
      const a = {id: sid, time: s.info.time, info: s.info, csv: t, m: Metrics.compute(t, s.info),
        curve: Metrics.aligned(t, s.info, 'share')};
      seen.set(sid, a);
      return {...a, note: noteFor(sid, s.info)};
    });
  }

  // Ids the scale still has, newest first, then older ones only this browser kept.
  function ids() {
    return fetch('/api/shots', {cache: 'no-store'}).then(r => r.ok ? r.json() : []).catch(() => []).then(list => {
      // A scale whose files were wiped numbers its shots from 1 again: a kept shot with the same number
      // but another time is a different shot.
      for (const s of list) { const k = archive.all()[s.id]; if (k && k.info && s.time && k.info.time && k.info.time !== s.time) archive.remove(s.id); }
      const live = list.map(s => s.id), a = archive.all();
      const old = Object.keys(a).map(Number).filter(k => !live.includes(k)).sort((x, y) => y - x);
      return {live, old, list};
    });
  }

  function backup() {
    return JSON.stringify({kind: 'weighmybru-backup', v: 1, made: new Date().toISOString(), companion: data, archive: archive.all()});
  }

  function restore(text) {
    const b = JSON.parse(text);
    if (b.kind !== 'weighmybru-backup' || b.v !== 1) throw new Error('Not a WeighMyBru backup');
    data = {...blank(), ...b.companion};
    numberRecipes();
    const a = {...archive.all(), ...b.archive};
    localStorage.setItem(ARCHIVE, JSON.stringify(a));
    return data;
  }

  // One row per shot, its measurements and notes, for a spreadsheet.
  function csv(rows) {
    const cols = ['id', 'time', 'coffee', 'recipe', 'dose', 'yield', 'ratio', 'target_off', 'seconds', 'first_drop',
      'median_flow', 'peak_flow', 'drip', 'grind', 'sour', 'bitter', 'strength', 'sweet', 'body', 'astringent', 'overall', 'notes'];
    const q = v => v == null ? '' : /[",\n]/.test(String(v)) ? '"' + String(v).replace(/"/g, '""') + '"' : String(v);
    return [cols.join(','), ...rows.map(r => cols.map(c => q(r[c])).join(','))].join('\n') + '\n';
  }

  return {PRESETS, ULKA_E, get data() { return data; }, load, save, upsert, recipe, recipeNo, scaleSettings, note, beanAge, find,
    archive, fetchShot, noteFor, analysed, ids, backup, restore, csv, blank};
})();
if (typeof module !== 'undefined') module.exports = Companion;
