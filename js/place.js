// Installed location from the phone's GPS (the tracker has no GPS of its own). Takes the best fix of up to 20 seconds.
import { $, state, emit, toast, saveSettings, link } from './core.js';
import * as S from './store.js';
import { publish } from './settings.js';

export const placeInfo = () => S.load('place', {});                    // {at, acc, lat, lon}: where the saved location came from

export function bestFix(onProgress, maxMs = 20000, goodM = 15) {
  return new Promise((resolve, reject) => {
    if (!navigator.geolocation) return reject(new Error('This browser has no location service'));
    if (!window.isSecureContext) return reject(new Error('Phone location only works on the https:// address of the app'));
    let best = null; let err = null;
    const end = () => { clearTimeout(to); navigator.geolocation.clearWatch(w); if (best) resolve(best); else reject(new Error(err || 'No GPS position. Go outside or near a window and try again')); };
    const w = navigator.geolocation.watchPosition((p) => {
      if (!best || p.coords.accuracy < best.acc) best = { lat: +p.coords.latitude.toFixed(6), lon: +p.coords.longitude.toFixed(6), acc: Math.round(p.coords.accuracy) };
      onProgress(best); if (best.acc <= goodM) end();
    }, (e) => { err = e.code === 1 ? 'Location permission was refused. Allow it in the browser settings for this site' : e.message; if (e.code === 1) end(); },
    { enableHighAccuracy: true, maximumAge: 0, timeout: maxMs });
    const to = setTimeout(end, maxMs);
  });
}

let busy = false;
export async function useMyLocation() {
  if (busy) return; busy = true;
  const btns = [$('mapSet'), $('gpsBtn')]; btns.forEach((b) => { b.disabled = true; });
  try {
    const f = await bestFix((b) => { $('gpsNote').textContent = $('locNote').textContent = `Finding your position... within ${b.acc} m so far`; });
    Object.assign(state.settings.location, { lat: f.lat, lon: f.lon, tz: Intl.DateTimeFormat().resolvedOptions().timeZone || state.settings.location.tz });
    saveSettings(); S.save('place', { ...f, at: Date.now() }); emit('limits');
    if (f.acc > 1000) toast(`Only accurate to ${f.acc} m. Turn on GPS / precise location and try again, or type the coordinates.`, 'bad', 7000);
    else toast(`Location saved (within ${f.acc} m)`, 'ok');
    if (link.route && !state.locked && !state.readOnly) await publish(); else toast('Not connected: press Publish in Settings later', '', 5000);
  } catch (e) { toast(e.message, 'bad', 7000); } finally { busy = false; btns.forEach((b) => { b.disabled = false; }); placeText(); }
}

export function placeText() {
  const L = state.settings.location; const p = placeInfo(); const same = p.lat === L.lat && p.lon === L.lon;
  const isDefault = L.lat === S.DEVICE_DEFAULTS.location.lat && L.lon === S.DEVICE_DEFAULTS.location.lon;
  const t = same ? `${L.lat.toFixed(5)}, ${L.lon.toFixed(5)}. From this phone's GPS, within ${p.acc} m (${new Date(p.at).toLocaleString([], { dateStyle: 'short', timeStyle: 'short' })}).`
    : isDefault ? 'Your location is NOT set. This is the built-in example (Lahore). Tap "Use my location".' : `${L.lat}, ${L.lon}. Typed in by hand.`;
  $('gpsNote').textContent = $('locNote').textContent = t;
  $('gpsNote').className = $('locNote').className = 'note' + (isDefault && !same ? ' warn' : '');
}
