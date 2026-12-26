// Small canvas charts: lines that break where a value is missing, points, shaded bands, bars, event marks
// and reference lines, with a readout of the values under the finger or pointer.
const Chart = (() => {
  const C = {grid: '#2e2924', text: '#8a7f72', weight: '#e0a95f', flow: '#5fa8d3', ok: '#6cbf7a', stop: '#e0604f',
    ref: '#b9b0a4', series: ['#e0a95f', '#5fa8d3', '#6cbf7a', '#c98bd6', '#e0604f', '#d6c46b', '#7fd1c1', '#b9b0a4']};
  const num = v => typeof v === 'number' && isFinite(v);

  function nice(lo, hi, n = 5) {
    if (!num(lo) || !num(hi)) return {lo: 0, hi: 1, step: 0.2};
    if (hi === lo) { hi += 1; lo -= lo ? 1 : 0; }
    const raw = (hi - lo) / n, mag = 10 ** Math.floor(Math.log10(raw));
    const step = [1, 2, 2.5, 5, 10].map(k => k * mag).find(s => raw <= s);
    return {lo: Math.floor(lo / step) * step, hi: Math.ceil(hi / step - 1e-9) * step, step};
  }
  const label = (v, step) => {
    const d = step >= 1 ? 0 : Math.min(3, Math.ceil(-Math.log10(step)));
    return (Math.abs(v) < step / 1e6 ? 0 : v).toFixed(d);
  };

  function range(spec, key) {
    const ax = spec[key] || {};
    const vals = [];
    for (const s of spec.series || []) if ((s.axis || 'y') === key || key === 'x')
      for (const p of s.pts) { const v = key === 'x' ? p[0] : p[1]; if (num(v)) vals.push(v); if (key === 'x' && s.bars && num(p[1])) vals.push(p[1]); }
    for (const b of spec.bands || []) if (key === 'x') b.pts.forEach(p => vals.push(p[0])); else if ((b.axis || 'y') === key) b.pts.forEach(p => vals.push(p[1], p[2]));
    for (const l of spec.lines || []) if ((l.axis || 'y') === key && key !== 'x') vals.push(l.y);
    if (key === 'x') for (const m of spec.marks || []) if (num(m.x)) vals.push(m.x);
    const lo = num(ax.min) ? ax.min : vals.length ? Math.min(...vals) : 0;
    const hi = num(ax.max) ? ax.max : vals.length ? Math.max(...vals) : 1;
    const r = nice(num(ax.min) ? ax.min : Math.min(lo, ax.zero === false ? lo : 0), hi * (num(ax.max) ? 1 : 1.04), ax.ticks || 5);
    if (num(ax.min)) r.lo = ax.min;
    if (num(ax.max)) r.hi = ax.max;
    return r;
  }

  function draw(canvas, spec) {
    canvas._spec = spec;
    const r = window.devicePixelRatio || 1, w = canvas.clientWidth, h = canvas.clientHeight;
    if (!w || !h) return;
    if (canvas.width !== Math.round(w * r) || canvas.height !== Math.round(h * r)) { canvas.width = Math.round(w * r); canvas.height = Math.round(h * r); }
    const g = canvas.getContext('2d');
    g.setTransform(r, 0, 0, r, 0, 0);
    g.clearRect(0, 0, w, h);
    const has2 = (spec.series || []).some(s => s.axis === 'y2');
    const X = range(spec, 'x'), Y = range(spec, 'y'), Y2 = has2 ? range(spec, 'y2') : null;
    const named = spec.legend !== false && (spec.series || []).some(s => s.name);
    const L = 38, R = has2 ? 40 : 12, T = spec.title ? 30 : named || (spec.marks || []).length ? 20 : 10, B = 26;
    const px = v => L + (w - L - R) * (v - X.lo) / (X.hi - X.lo);
    const py = (v, ax) => { const A = ax === 'y2' ? Y2 : Y; return h - B - (h - T - B) * (v - A.lo) / (A.hi - A.lo); };
    canvas._map = {px, X, L, R, w};
    g.font = '11px system-ui';
    g.lineWidth = 1;
    g.strokeStyle = C.grid;
    g.fillStyle = C.text;
    for (let v = X.lo; v <= X.hi + X.step / 2; v += X.step) {
      g.beginPath(); g.moveTo(px(v), T); g.lineTo(px(v), h - B); g.stroke();
      const s = label(v, X.step);
      g.fillText(s, px(v) - g.measureText(s).width / 2, h - B + 14);
    }
    for (let v = Y.lo; v <= Y.hi + Y.step / 2; v += Y.step) {
      g.beginPath(); g.moveTo(L, py(v)); g.lineTo(w - R, py(v)); g.stroke();
      const s = label(v, Y.step);
      g.fillText(s, L - 5 - g.measureText(s).width, py(v) + 4);
    }
    if (Y2) for (let v = Y2.lo; v <= Y2.hi + Y2.step / 2; v += Y2.step) g.fillText(label(v, Y2.step), w - R + 5, py(v, 'y2') + 4);
    const units = (ax, x, y, align) => { if (!ax || !ax.label) return; g.fillStyle = C.text; g.textAlign = align; g.fillText(ax.label, x, y); g.textAlign = 'left'; };
    units(spec.x, w - R, h - 2, 'right');
    units(spec.y, 2, T - 8 > 10 ? T - 8 : 11, 'left');
    if (Y2) units(spec.y2, w - 2, T - 8 > 10 ? T - 8 : 11, 'right');
    if (spec.title) { g.fillStyle = C.text; g.textAlign = 'center'; g.fillText(spec.title, w / 2, 11); g.textAlign = 'left'; }

    for (const b of spec.bands || []) {
      if (!b.pts.length) continue;
      g.fillStyle = b.color || '#ffffff14';
      g.beginPath();
      b.pts.forEach((p, i) => i ? g.lineTo(px(p[0]), py(p[2], b.axis)) : g.moveTo(px(p[0]), py(p[2], b.axis)));
      [...b.pts].reverse().forEach(p => g.lineTo(px(p[0]), py(p[1], b.axis)));
      g.fill();
    }
    for (const l of spec.lines || []) {
      g.strokeStyle = l.color || C.ref; g.setLineDash(l.dash || [4, 4]);
      g.beginPath(); g.moveTo(L, py(l.y, l.axis)); g.lineTo(w - R, py(l.y, l.axis)); g.stroke(); g.setLineDash([]);
      if (l.label) { g.fillStyle = l.color || C.ref; g.fillText(l.label, L + 4, py(l.y, l.axis) - 3); }
    }
    let lastX = -99, shift = 0;
    for (const m of [...(spec.marks || [])].filter(m => num(m.x)).sort((a, b) => a.x - b.x)) {
      g.strokeStyle = m.color || C.ref; g.setLineDash([2, 3]);
      g.beginPath(); g.moveTo(px(m.x), T); g.lineTo(px(m.x), h - B); g.stroke(); g.setLineDash([]);
      shift = px(m.x) - lastX < 12 ? shift + 11 : 0;
      lastX = px(m.x);
      if (m.label) { g.fillStyle = m.color || C.ref; g.save(); g.translate(px(m.x) + 3 + shift, T + 2); g.rotate(Math.PI / 2); g.fillText(m.label, 0, 0); g.restore(); }
    }
    (spec.series || []).forEach((s, k) => {
      const col = s.color || C.series[k % C.series.length];
      if (s.bars) {
        g.fillStyle = col;
        for (const [x0, x1, v] of s.pts) if (num(v)) g.fillRect(px(x0) + 1, py(v, s.axis), Math.max(1, px(x1) - px(x0) - 2), py(Y.lo < 0 ? 0 : Y.lo, s.axis) - py(v, s.axis));
        return;
      }
      g.strokeStyle = col; g.fillStyle = col; g.lineWidth = s.width || 2; g.setLineDash(s.dash || []);
      if (!s.dotsOnly) {
        g.beginPath();
        let pen = false;
        for (const p of s.pts) {
          if (!num(p[1]) || !num(p[0])) { pen = false; continue; }
          pen ? g.lineTo(px(p[0]), py(p[1], s.axis)) : g.moveTo(px(p[0]), py(p[1], s.axis));
          pen = true;
        }
        g.stroke();
      }
      g.setLineDash([]);
      if (s.dots || s.dotsOnly) for (const p of s.pts) if (num(p[0]) && num(p[1])) { g.beginPath(); g.arc(px(p[0]), py(p[1], s.axis), s.r || 3, 0, 7); g.fill(); }
      g.lineWidth = 1;
    });
    if (named) {
      let x = L + 4;
      const y = spec.title ? 25 : 12;
      for (const [k, s] of (spec.series || []).entries()) {
        if (!s.name) continue;
        g.fillStyle = s.color || C.series[k % C.series.length];
        g.fillRect(x, y - 4, 8, 3);
        g.fillStyle = C.text;
        g.fillText(s.name, x + 11, y);
        x += 20 + g.measureText(s.name).width;
      }
    }
    if (canvas._at !== undefined) cursor(canvas, g, h, T, B);
    if (!canvas._hooked) {
      canvas._hooked = true;
      const move = e => { const b = canvas.getBoundingClientRect(); canvas._at = (e.touches ? e.touches[0].clientX : e.clientX) - b.left; draw(canvas, canvas._spec); };
      canvas.addEventListener('pointermove', move);
      canvas.addEventListener('pointerdown', move);
      canvas.addEventListener('pointerleave', () => { delete canvas._at; draw(canvas, canvas._spec); });
    }
  }

  // The nearest value of each series to the pointer, written beside a thin line.
  function cursor(canvas, g, h, T, B) {
    const {px, X, L, R, w} = canvas._map, spec = canvas._spec;
    const x = X.lo + (canvas._at - L) / (w - L - R) * (X.hi - X.lo);
    if (x < X.lo || x > X.hi) return;
    const rows = [`${(spec.x && spec.x.name) || 'x'} ${x.toFixed(X.step < 1 ? 2 : 1)}${(spec.x && spec.x.unit) || ''}`];
    (spec.series || []).forEach((s, k) => {
      if (!s.pts.length || s.bars) return;
      let best = null;
      for (const p of s.pts) if (num(p[0]) && (!best || Math.abs(p[0] - x) < Math.abs(best[0] - x))) best = p;
      if (best && Math.abs(best[0] - x) <= (X.hi - X.lo) / 30) rows.push({c: s.color || C.series[k % C.series.length], t: `${s.name || ''} ${num(best[1]) ? best[1].toFixed(s.decimals ?? 2) : 'none'}${s.unit || ''}`});
    });
    g.strokeStyle = '#ffffff40';
    g.beginPath(); g.moveTo(px(x), T); g.lineTo(px(x), h - B); g.stroke();
    const bw = Math.max(...rows.map(r => g.measureText(typeof r === 'string' ? r : r.t).width)) + 12, bh = rows.length * 14 + 6;
    const bx = px(x) + bw + 8 > w ? px(x) - bw - 6 : px(x) + 6;
    g.fillStyle = '#000000c0';
    g.fillRect(bx, T, bw, bh);
    rows.forEach((r, i) => { g.fillStyle = typeof r === 'string' ? '#f2ece4' : r.c; g.fillText(typeof r === 'string' ? r : r.t, bx + 6, T + 14 + i * 14); });
  }

  // Counts of values in bins of `width`, as bars.
  function bins(values, width) {
    const v = values.filter(num);
    if (!v.length) return [];
    const lo = Math.floor(Math.min(...v) / width) * width, out = new Map();
    for (const x of v) { const b = lo + Math.floor((x - lo) / width) * width; out.set(b, (out.get(b) || 0) + 1); }
    return [...out.entries()].sort((a, b) => a[0] - b[0]).map(([b, n]) => [b, b + width, n]);
  }

  function redrawAll() { document.querySelectorAll('canvas').forEach(c => c._spec && draw(c, c._spec)); }
  addEventListener('resize', redrawAll);

  return {draw, bins, nice, C, redrawAll};
})();
