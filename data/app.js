function get(path) {
  return fetch(path, {cache: 'no-store'}).then(r => r.ok ? r.json() : Promise.reject(r.status));
}

function api(path, params, method = 'POST') {
  const body = params ? new URLSearchParams(params) : undefined;
  return fetch(path, {method, body}).then(r => r.text().then(t => r.ok ? t : Promise.reject(t || r.status)));
}

// One event stream for live readings. EventSource reconnects by itself; the
// watchdog covers a stream that stays open but goes quiet, as a phone leaving WiFi does.
function stream(on) {
  let es, heard = 0;
  const open = () => {
    if (es) es.close();
    es = new EventSource('/events');
    for (const name of ['live', 'status']) es.addEventListener(name, e => {
      heard = Date.now();
      on.link?.(true);
      try { on[name]?.(JSON.parse(e.data)); } catch (_) {}
    });
    es.onerror = () => on.link?.(false);
  };
  open();
  setInterval(() => {
    if (Date.now() - heard > 4000) { on.link?.(false); open(); heard = Date.now(); }
  }, 1000);
  document.addEventListener('visibilitychange', () => { if (!document.hidden) open(); });
}

function toast(msg) {
  let t = document.getElementById('toast');
  if (!t) { t = document.createElement('div'); t.id = 'toast'; document.body.appendChild(t); }
  t.textContent = msg;
  t.className = 'show';
  clearTimeout(t.timer);
  t.timer = setTimeout(() => t.className = '', 2500);
}

// The tab bar at the foot of every page.
function tabs(here) {
  const n = document.createElement('nav');
  n.className = 'tabs';
  n.innerHTML = [['/', 'Brew'], ['/history.html', 'History'], ['/dialin.html', 'Dial-in'], ['/checks.html', 'Checks'], ['/settings.html', 'Settings']]
    .map(([href, name]) => `<a href="${href}"${name === here ? ' class="on" aria-current="page"' : ''}>${name}</a>`).join('');
  document.body.appendChild(n);
}

const esc = s => String(s ?? '').replace(/[&<>"']/g, c => '&#' + c.charCodeAt(0) + ';');
const fixed = (v, d = 1, unit = '') => typeof v === 'number' && isFinite(v) ? v.toFixed(d) + unit : '–';
