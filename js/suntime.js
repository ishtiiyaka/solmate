// Demo 1 controls: simulated sun time (day playback), go to a time of day, motor speed, start point. They follow the motor that is switched on (M1 azimuth or M2 elevation).
// The TRACKER does the sun maths and the timing; this file only sends the request and shows what the tracker reports back.
import { $, link, state, dev, on, command, controlState, confirmDlg, toast, gotoWithConfirm, attachJog, isOnline, azLocked, elLocked, mainAxis } from './core.js';
import { solarPosition, sunPath, tzOffset, dayKey } from './sun.js';

const PULSES_PER_REV = 3200; const PULSES_PER_MM = 581.8;
const num = (v) => typeof v === 'number' && Number.isFinite(v);
const L = () => state.settings.location;
let speed = 30;
let waiting = null;                       // {epoch, speed}: tracker is moving to the start position, playback begins when it arrives

// local date + time at the site -> Date
export function siteDate(day, hm) {
  const [y, m, d] = day.split('-').map(Number); const [h, mi] = hm.split(':').map(Number);
  const guess = Date.UTC(y, m - 1, d, h, mi);
  return new Date(guess - tzOffset(new Date(guess), L().tz) * 60000);
}
const clock = (ms, sec = true) => new Date(ms).toLocaleTimeString('en-GB', { timeZone: L().tz, hour: '2-digit', minute: '2-digit', ...(sec ? { second: '2-digit' } : {}) });
const inputDate = (id, hm) => { const d = $(id).value; const t = $(hm).value; return d && t ? siteDate(d, t) : null; };
const mins = (m) => (m < 1 ? 'under 1 min' : `${Math.round(m)} min`);

function plan() {                                                     // text under the inputs: what will happen
  const d = inputDate('simDate', 'simTime'); if (!d) { $('simPlan').textContent = 'Choose a date and a start time.'; return null; }
  const p = solarPosition(d, L().lat, L().lon);
  const path = sunPath(d, L().lat, L().lon, L().tz, 5); const set = path.length ? path[path.length - 1].t : null;
  if (p.el <= 0) { $('simPlan').textContent = `The sun is below the horizon at ${clock(d, false)}. Sunrise is ${path.length ? clock(path[0].t, false) : 'not on this day'}.`; return null; }
  $('simPlan').textContent = `Sun at ${clock(d, false)}: azimuth ${p.az.toFixed(1)}\u00b0, elevation ${p.el.toFixed(1)}\u00b0. Until sunset (${clock(set, false)}) takes ${mins((set - d) / 60000 / speed)} at ${speed}x.`;
  return d;
}
function gotoPlan() {
  const d = inputDate('todDate', 'todTime'); if (!d) { $('todPlan').textContent = ''; return null; }
  const p = solarPosition(d, L().lat, L().lon); const lim = state.settings.limits;
  const why = p.el <= 0 ? 'The sun is below the horizon then.' : !azLocked() && (p.az < lim.az_min || p.az > lim.az_max) ? `That is outside the tracker's azimuth range (${lim.az_min}\u00b0 to ${lim.az_max}\u00b0).`
    : !elLocked() && (p.el < lim.el_min || p.el > lim.el_max) ? `That is outside the tracker's elevation range (${lim.el_min}\u00b0 to ${lim.el_max}\u00b0).` : '';
  $('todPlan').textContent = `Sun: azimuth ${p.az.toFixed(1)}\u00b0, elevation ${p.el.toFixed(1)}\u00b0. ${why}`; $('todPlan').className = 'note' + (why ? ' warn' : '');
  return why ? null : { d, az: +p.az.toFixed(1), el: +p.el.toFixed(1) };
}

const sim = (epochMs, sp) => command('cmd/sim', { on: true, epoch: Math.round(epochMs / 1000), speed: sp }, { qos: 1 });

async function startSim() {
  const d = plan(); if (!d) return toast('Choose a time when the sun is up', 'bad');
  const cs = controlState(); if (!cs.modeOk) return toast(cs.why, 'bad');
  if (dev.tel.homed === false) return toast('Set the start point first (below)', 'bad');
  if (!(await confirmDlg('Start the sun simulation?', `The tracker first moves to the ${clock(d, false)} position, then follows the sun at ${speed}x. Keep clear of the tracker.`, 'Start'))) return;
  if (!(await sim(d, 0)).ok) return;                                                // hold the sun still at the start time
  if (!(await command('cmd/mode', { mode: 'auto' }, { qos: 1 })).ok) { command('cmd/sim', { on: false }, { qos: 1 }); return; }
  waiting = { epoch: d.getTime(), speed, since: Date.now() }; toast('Moving to the start position', 'ok');
}
function arrived() {                                                  // called with every telemetry message
  if (!waiting) return;
  const t = dev.tel || {};
  if (!t.sim || t.mode !== 'auto') { if (Date.now() - waiting.since > 3000) waiting = null; return; }        // cancelled on the tracker
  if (Date.now() - waiting.since < 1500 || t.moving || !(num(t.az_target) || num(t.el_target))) return;
  if ((num(t.az_target) && Math.abs(t.az_deg - t.az_target) > 1) || (num(t.el_target) && Math.abs(t.el_deg - t.el_target) > 1)) return;
  const w = waiting; waiting = null; sim(w.epoch, w.speed).then((r) => { if (r.ok) toast(`Following the sun at ${w.speed}x`, 'ok'); });
}
async function pauseResume() {
  const t = dev.tel || {}; if (!t.sim || !num(t.sun_ts)) return;
  waiting = null; await sim(t.sun_ts * 1000, t.sim_speed > 0 ? 0 : speed);
}
async function realTime() { waiting = null; const r = await command('cmd/sim', { on: false }, { qos: 1 }); if (r.ok) toast('Back to real time', 'ok'); }

function setSpeed(v, live = true) {
  speed = v; document.querySelectorAll('#simSpeed button').forEach((b) => b.classList.toggle('on', Number(b.dataset.x) === v)); plan();
  const t = dev.tel || {};
  if (waiting) waiting.speed = v;
  else if (live && isOnline() && t.sim && t.sim_speed > 0) sim(t.sun_ts * 1000, v);         // change the pace without stopping
}

const ppsText = (p) => `${p} pulses/s = ${(p / PULSES_PER_REV * 60).toFixed(1)} rpm = ${(p / PULSES_PER_MM).toFixed(1)} mm/s`;
let speedTouched = false;
const sunTxt = (t) => (azLocked() ? `sun elevation ${t.sun_el}\u00b0` : `sun azimuth ${t.sun_az}\u00b0`);

async function setStart(what) {
  const end = what === 'end'; const lim = state.settings.limits; const axis = mainAxis(); const isEl = axis === 'el';
  const ok = await confirmDlg(end ? 'Set the far end here?' : 'Set the start point here?',
    end ? `The present position becomes the far end (${isEl ? `${lim.el_max}\u00b0, panel up` : `${lim.az_max}\u00b0, west side`}). The tracker will not go past it.` : `The present position becomes 0 mm (${isEl ? `${lim.el_min}\u00b0, panel down` : `${lim.az_min}\u00b0, east side`}). It should be about 5 mm before the ${isEl ? 'lower' : 'rail'} end.`, 'Set');
  if (!ok) return;
  const r = await command('cmd/home', { axis, what }, { qos: 1 }); if (r.ok) toast(end ? 'Far end saved' : 'Start point set', 'ok');
}

// the start point panel belongs to the motor that is switched on
let homeAxis = 'az';
function labelHome() {
  const a = mainAxis(); if (a === homeAxis) return; homeAxis = a; const el = a === 'el';
  const names = el ? ['Down', 'Up'] : ['East', 'West'];
  document.querySelectorAll('#homeJog .jogbtn').forEach((b, i) => {
    b.dataset.axis = a; b.querySelector('span').textContent = names[i]; b.querySelector('use').setAttribute('href', el ? ['#i-down', '#i-up'][i] : ['#i-left', '#i-right'][i]);
    b.setAttribute('aria-label', `Setup jog toward the ${i ? 'far end' : 'start'} (${names[i].toLowerCase()})`);
  });
  $('homeMotor').textContent = el ? 'M2, elevation' : 'M1, azimuth';
  $('homeHelp').textContent = $('homeHelp').textContent.replace(/^Hold \w+ until/, `Hold ${names[0]} until`);
}

function render() {
  labelHome();
  const cs = controlState(); const t = dev.tel || {}; const online = isOnline(); const simOn = online && t.sim === true;
  $('simState').textContent = waiting ? 'Moving to the start position...' : !online ? 'Not connected'
    : simOn ? `Simulated sun time ${clock(t.sun_ts * 1000)} \u00b7 ${t.sim_speed > 0 ? t.sim_speed + 'x' : 'paused'} \u00b7 ${sunTxt(t)}${t.sun_el <= 0 ? ' (sun has set, parked)' : ''}`
      : t.time_ok === false ? 'Tracker clock not set yet' : num(t.sun_ts) ? `Real time ${clock(t.sun_ts * 1000)} \u00b7 ${sunTxt(t)}${t.sun_el <= 0 ? ' (night)' : ''}` : '--';
  $('simStart').disabled = !cs.modeOk; $('simReal').disabled = !(cs.modeOk && simOn);
  $('simPause').disabled = !(cs.modeOk && simOn && !waiting); $('simPause').textContent = simOn && t.sim_speed === 0 && !waiting ? 'Resume' : 'Pause';
  $('todGo').disabled = !cs.manual;
  $('spdApply').disabled = !cs.modeOk;
  if (!speedTouched && num(t.speed_pps)) $('spdRange').value = t.speed_pps;
  $('spdTxt').textContent = ppsText(Number($('spdRange').value));
  $('spdNow').textContent = online && num(t.speed_pps) ? `Tracker now uses ${ppsText(t.speed_pps)}.` : '';
  const need = online && t.homed === false;
  $('homeState').textContent = !online ? 'Not connected.' : need ? 'NOT SET. The tracker does not know where it is after a power-up.' : num(t.pos_mm) ? `Set. Position ${t.pos_mm} mm of ${t.travel_mm} mm.` : '--';
  $('homeState').className = 'note' + (need ? ' warn' : '');
  document.querySelectorAll('#homeJog .jogbtn').forEach((b) => { b.disabled = !(cs.setup && $('homeClear').checked); });
  $('homeSet').disabled = !cs.setup; $('homeEnd').disabled = !(cs.setup && !need);
}

export function initSunTime() {
  const today = dayKey(Date.now(), L().tz);
  $('simDate').value = today; $('todDate').value = today; $('simTime').value = '08:00'; $('todTime').value = '12:00';
  ['simDate', 'simTime'].forEach((id) => { $(id).oninput = plan; }); ['todDate', 'todTime'].forEach((id) => { $(id).oninput = gotoPlan; });
  document.querySelectorAll('#simSpeed button').forEach((b) => { b.onclick = () => setSpeed(Number(b.dataset.x)); });
  $('simStart').onclick = startSim; $('simPause').onclick = pauseResume; $('simReal').onclick = realTime;
  $('todGo').onclick = () => { const g = gotoPlan(); if (!g) return toast('The tracker cannot point there', 'bad'); gotoWithConfirm(g.az, g.el, `the ${clock(g.d, false)} sun position`); };
  $('spdRange').oninput = () => { speedTouched = true; render(); };
  $('spdApply').onclick = async () => { const r = await command('cmd/speed', { pps: Number($('spdRange').value) }, { qos: 1 }); if (r.ok) { speedTouched = false; toast('Motor speed set', 'ok'); } };
  $('homeSet').onclick = () => setStart('start'); $('homeEnd').onclick = () => setStart('end'); $('homeClear').onchange = render;
  attachJog($('homeJog'), { setup: true });
  setSpeed(30, false); gotoPlan();
  on('limits', () => { plan(); gotoPlan(); }); on('telemetry', arrived); let locks = ''; on('telemetry', () => { const k = `${azLocked()}${elLocked()}`; if (k !== locks) { locks = k; gotoPlan(); } }); on('render', render); render();
  // the phone gives the tracker its clock: on every new connection and every 10 minutes
  let sentAt = 0; let sentRoute = null;
  setInterval(() => {
    if (!link.route) { sentRoute = null; return; }
    if (state.locked || state.readOnly || !isOnline()) return;
    if (sentRoute === link.route && Date.now() - sentAt < 600000) return;
    sentRoute = link.route; sentAt = Date.now();
    link.send('cmd/time', { epoch: Math.round(Date.now() / 1000), tz_offset_min: tzOffset(new Date(), L().tz), id: 'time' }, { qos: 1 });
  }, 1000);
}
