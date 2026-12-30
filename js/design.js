// Design layer (cosmetic only). It READS numbers that are already on the screen and writes CSS variables,
// so the power ring, the compass and the elevation bar move. It also applies the light/dark theme.
// It sends nothing, stores nothing about the tracker and changes no app behaviour.
// To remove it: delete the <script src="js/design.js"> line in index.html. The app still works; only the
// ring, compass and bar stay at rest.
const $ = (id) => document.getElementById(id);
const num = (el) => { const v = el ? parseFloat(el.textContent) : NaN; return Number.isFinite(v) ? v : null; };

function watch(id, fn) {
  const el = $(id); if (!el) return;
  const run = () => fn(num(el), el);
  new MutationObserver(run).observe(el, { childList: true, characterData: true, subtree: true });
  run();
}

const rated = () => { try { return JSON.parse(localStorage.getItem('solmate.settings')).thresholds.panel_rated_w || 300; } catch { return 300; } };
const clamp = (v, lo, hi) => Math.max(lo, Math.min(hi, v));

watch('power', (v) => {
  const r = $('powerRing'); if (!r) return;
  const p = v === null ? 0 : clamp((v / rated()) * 100, 0, 100);
  r.style.setProperty('--p', p.toFixed(1)); r.classList.toggle('zero', p < 0.5);   // no dot on an empty ring
  r.dataset.len = String(Math.min(5, Math.max(1, String(Math.round(v === null ? 0 : v)).length)));   // longer numbers get a smaller size
});
watch('az', (v) => { const c = $('compass'); if (c) c.style.setProperty('--az', v === null ? 180 : v); });
watch('el', (v) => { const b = $('elbar'); if (b) b.style.setProperty('--el', v === null ? 0 : clamp(v, 0, 90)); });
watch('device', (_, el) => { document.body.dataset.device = el.textContent.trim().toLowerCase(); });
watch('route', (_, el) => { document.body.dataset.route = el.textContent.trim().toLowerCase().replace(/\s+/g, '-'); });

// the floating banner reports its height so toasts and page padding can sit above it
const bn = $('banner');
if (bn && 'ResizeObserver' in window) new ResizeObserver(() => document.documentElement.style.setProperty('--banner-h', Math.round(bn.getBoundingClientRect().height) + 'px')).observe(bn);

// header gets a thin line once the page is scrolled
const onScroll = () => document.body.classList.toggle('scrolled', window.scrollY > 4);
window.addEventListener('scroll', onScroll, { passive: true }); onScroll();

// ---- theme: auto (follow the phone), dark, light ----
const KEY = 'solmate.theme';
const mode = () => { try { const t = localStorage.getItem(KEY); return t === 'dark' || t === 'light' ? t : 'auto'; } catch { return 'auto'; } };
function applyTheme() {
  const m = mode(); const root = document.documentElement;
  if (m === 'auto') delete root.dataset.theme; else root.dataset.theme = m;
  // one theme-color per colour scheme (status bar). A manual choice sets both; Auto restores the per-scheme pair.
  document.querySelectorAll('meta[name="theme-color"]').forEach((meta) => {
    if (!meta.dataset.auto) meta.dataset.auto = meta.getAttribute('content');
    meta.setAttribute('content', m === 'auto' ? meta.dataset.auto : (m === 'dark' ? '#0e0f11' : '#f4f2ee'));
  });
}
applyTheme();
window.matchMedia('(prefers-color-scheme: dark)').addEventListener('change', applyTheme);
const sel = $('themeSel');
if (sel) { sel.value = mode(); sel.onchange = () => { try { localStorage.setItem(KEY, sel.value); } catch { /* ignore */ } applyTheme(); }; }
