/* Sol-Mate 2.0 - ESP32 bridge: SolMate app  <-- Wi-Fi / WebSocket :8081 -->  ESP32  <-- UART2 -->  STM32, plus panel power monitor.
 *
 * The app talks JSON frames {"topic":"cmd/jog","payload":{...}} (contract: docs/TOPICS.md). This sketch turns them into the
 * STM32's text commands, waits for the STM32's real answer, and only then tells the app "ok" or the reason for a refusal.
 *
 * ARDUINO IDE
 *   Board: "ESP32 Dev Module".  Library Manager: install "WebSockets" by Markus Sattler (Links2004).
 *   Copy secrets.example.h to secrets.h and fill in the Wi-Fi name and password.  Serial Monitor: 115200 baud, "Newline".
 *   If it cannot join the Wi-Fi it opens its own network "SolMate" and the address is ws://192.168.4.1:8081.
 *
 * WIRING
 *   STM32 link (3.3 V logic):  GPIO17 (TX2) -> STM32 PA1 (D0);  GPIO16 (RX2) <- STM32 PA0 (D1);  GND to GND.
 *   Power path:  panel +  -> ACS712 IP+ ... IP- -> LOAD +   ;  LOAD - -> panel -      (thick 4 mm2 wire)
 *   Voltage   :  panel + (before the ACS712) -> 150 kOhm -> node GPIO34 -> 10 kOhm -> GND, 100 nF across the 10 kOhm
 *   Current   :  ACS712 VCC -> 5V (VIN), GND -> GND, OUT -> 10 kOhm -> node GPIO35 -> 20 kOhm -> GND, 100 nF across the 20 kOhm
 *   NEVER connect the panel wire to an ESP32 pin; only the divider midpoints go to GPIO34 / GPIO35. All grounds joined.
 *
 * POWER_SENSOR_FITTED: set to 0 while the divider and ACS712 are NOT wired. An open pin gives random numbers, and those must
 *   never be shown as measurements. With 0 the app shows "--" for voltage, current and power. Motor control works either way.
 *
 * SERIAL COMMANDS   ZERO (no current!)  RAW  SHOW  CALV <volts>  CALI <amps>  INVI  RESETCAL  STM <text>  (e.g. STM STATUS)
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <math.h>

// ============================== SETTINGS YOU MAY CHANGE ==============================
#define POWER_SENSOR_FITTED 1       // 0 until the voltage divider and the ACS712 are wired
#define PIN_VOLT        34          // ADC1 only (ADC2 does not work while Wi-Fi is on)
#define PIN_CURR        35
static const float V_R1 = 150000.0f, V_R2 = 10000.0f;      // voltage divider (ratio 1/16)
static const float I_R1 = 10000.0f,  I_R2 = 20000.0f;      // ACS712 output divider
static const float ACS_SENS = 0.066f;                      // ACS712-30A: 66 mV per amp  (20 A module: 0.100)
static const float I_DEADBAND = 0.10f;
static const float I_ALERT_A  = 20.0f;                     // alert only, nothing is switched
static const int   PPS_MAX = 1500, PPS_MIN = 100;          // motor speed limits, pulses/s (same limit as the STM32)
// =====================================================================================

// What is remembered in flash
struct Saved { float vGain, iGain, iSign, vZero, lat, lon, zone, azMin, azMax, elMin, elMax, travel, pps; int rev; };
static Saved cfg = { 1.0f, 1.0f, 1.0f, 0.0f, 31.5204f, 74.3587f, 5.0f, 90.0f, 270.0f, 5.0f, 85.0f, 0.0f, 600.0f, 0 };
static float travel2 = 0.0f;                               // M2 travel in mm, kept separately (0 = not set yet, the STM32 uses its default)

struct Tel { bool valid; uint32_t lastRx; float az, azT, el, elT, sunAz, sunEl; int moving, tracking, homed, timeSet, estop, m2, sim; float simX; long sunEpoch; float pps, travel, pos; int m1; float travel2, pos2; };
struct Pending { bool used; int tag, client, kind; char id[40]; uint32_t ms; };       // a command waiting for the STM32's answer

#ifndef HOST_TEST
#include <WiFi.h>
#include <ESPmDNS.h>
#include <WebSocketsServer.h>
#include <Preferences.h>
#include <time.h>
#include "secrets.h"
WebSocketsServer webSocket(8081);
Preferences prefs;
static uint32_t nowMs() { return millis(); }
static float readMv(int pin) { return (float)analogReadMilliVolts(pin); }
static void say(const char *s) { Serial.println(s); }
static void stmRaw(const char *line) { Serial2.println(line); }
static void wsSend(int client, const char *text) { webSocket.sendTXT((uint8_t)client, text); }
static void wsBroadcast(const char *text) { webSocket.broadcastTXT(text); }
static bool ntpTime(long long &t) { time_t x = time(nullptr); if (x > 1700000000L) { t = x; return true; } return false; }
static void nvsLoad() { Saved s; prefs.begin("solmate", true); if (prefs.getBytesLength("cfg") == sizeof s && prefs.getBytes("cfg", &s, sizeof s) == sizeof s) cfg = s; travel2 = prefs.getFloat("travel2", 0.0f); prefs.end(); }
static void nvsSave() { prefs.begin("solmate", false); prefs.putBytes("cfg", &cfg, sizeof cfg); prefs.putFloat("travel2", travel2); prefs.end(); }
static void adcInit() { analogReadResolution(12); analogSetPinAttenuation(PIN_VOLT, ADC_11db); analogSetPinAttenuation(PIN_CURR, ADC_11db); }
#else
static uint32_t nowMs();
static float readMv(int pin);
static void say(const char *s);
static void stmRaw(const char *line);
static void wsSend(int client, const char *text);
static void wsBroadcast(const char *text);
static bool ntpTime(long long &t) { (void)t; return false; }
static void nvsLoad() {}
static void nvsSave() {}
static void adcInit() {}
#endif

// ============================== state ==============================
static Tel tel;
static Pending pend[10];
enum { K_NORMAL = 0, K_ONLY_ERRORS, K_STOW, K_UNSTOW, K_END, K_END2 };
static int  nextTag = 1, clientsUp = 0;
static bool stowed = false, haveTime = false, saveTravel = false, saveTravel2 = false, sendTelSoon = false;
static int  cfgStep = -1;                                    // >= 0: settings are being sent to the STM32, one line at a time
static long long epochBase = 0; static uint32_t epochMs0 = 0;
static uint32_t lastPoll = 0, lastTel = 0, lastStatus = 0, lastPrint = 0, lastCfg = 0, lastClock = 0;

static bool  zeroSaved = false, sensorFault = false, haveMeas = false, ocNote = false;
static float vZero = 2.5f, vPanel = 0, iLoad = 0, iRaw = 0, pWatt = 0;       // vZero: ACS712 output at 0 A (before the divider)
static uint32_t ocSince = 0, lastMeas = 0, lastOcEvent = 0;

// ------------------------------- tiny JSON helpers (flat key search) -------------------------------
static const char *findKey(const char *j, const char *key)
{
  char pat[48]; snprintf(pat, sizeof pat, "\"%s\"", key);
  const char *p = j;
  while (p && (p = strstr(p, pat)) != NULL) {
    const char *q = p + strlen(pat);
    while (*q == ' ') q++;
    if (*q == ':') { q++; while (*q == ' ') q++; return q; }
    p = q;
  }
  return NULL;
}
static bool jNum(const char *j, const char *k, double &v) { const char *q = findKey(j, k); if (!q) return false; char *e; double x = strtod(q, &e); if (e == q) return false; v = x; return true; }
static bool jStr(const char *j, const char *k, char *out, int n) { const char *q = findKey(j, k); if (!q || *q != '"') return false; q++; int i = 0; while (*q && *q != '"' && i < n - 1) out[i++] = *q++; out[i] = 0; return true; }
static bool jBool(const char *j, const char *k, bool &v) { const char *q = findKey(j, k); if (!q) return false; if (!strncmp(q, "true", 4)) { v = true; return true; } if (!strncmp(q, "false", 5)) { v = false; return true; } return false; }

// ------------------------------- time -------------------------------
static long long unixNow() { return epochBase + (long long)((nowMs() - epochMs0) / 1000); }
static void setUnix(long long t) { epochBase = t; epochMs0 = nowMs(); haveTime = true; }
static long long tsNow() { return haveTime ? unixNow() : (long long)(nowMs() / 1000); }
static void sendClock() { if (!haveTime) return; char b[40]; snprintf(b, sizeof b, "UTC %lld", unixNow()); stmRaw(b); lastClock = nowMs(); }

// Settings go to the STM32 one line every 60 ms, so its small receive buffer cannot overflow.
static void configTick()
{
  if (cfgStep < 0 || nowMs() - lastCfg < 60) return;
  lastCfg = nowMs();
  char b[80]; b[0] = 0;
  switch (cfgStep++) {
    case 0: snprintf(b, sizeof b, "LOC %.4f %.4f", cfg.lat, cfg.lon); break;
    case 1: snprintf(b, sizeof b, "ZONE %.2f", cfg.zone); break;
    case 2: snprintf(b, sizeof b, "MAP %.1f %.1f", cfg.azMin, cfg.azMax); break;
    case 3: snprintf(b, sizeof b, "ELMAP %.1f %.1f", cfg.elMin, cfg.elMax); break;
    case 4: snprintf(b, sizeof b, "M1 V %.0f", cfg.pps); break;
    case 5: snprintf(b, sizeof b, "M2 V %.0f", cfg.pps); break;
    case 6: if (cfg.travel >= 20) snprintf(b, sizeof b, "M1 TRAVEL %.1f", cfg.travel); break;
    case 7: if (travel2 >= 20) snprintf(b, sizeof b, "M2 TRAVEL %.1f", travel2); break;
    default: cfgStep = -1; sendClock(); return;
  }
  if (b[0]) stmRaw(b);
}

// ============================== power measurement ==============================
static float avgMv(int pin, int n) { float s = 0; for (int i = 0; i < n; i++) s += readMv(pin); return s / n; }
static float acsVolts() { return (avgMv(PIN_CURR, 128) / 1000.0f) * (I_R1 + I_R2) / I_R2; }   // ACS712 OUT, divider undone

static void measureOnce()
{
  float vpin = avgMv(PIN_VOLT, 64) / 1000.0f;
  vPanel = vpin * (V_R1 + V_R2) / V_R2 * cfg.vGain; if (vPanel < 0.3f) vPanel = 0;
  float vacs = acsVolts();
  sensorFault = (vacs < 0.5f || vacs > 4.7f);                // OUT stuck at a rail: no 5 V supply, wire off, or divider wrong
  if (sensorFault) { iRaw = 0; iLoad = 0; pWatt = 0; }
  else {
    iRaw = (vacs - vZero) / ACS_SENS * cfg.iSign * cfg.iGain;
    float i = (fabsf(iRaw) < I_DEADBAND) ? 0.0f : iRaw;
    iLoad = haveMeas ? 0.8f * iLoad + 0.2f * i : i;
    pWatt = vPanel * (iLoad > 0 ? iLoad : 0.0f);
  }
  haveMeas = true;
  uint32_t now = nowMs();
  if (iLoad > I_ALERT_A) {                                   // alert only
    if (!ocSince) ocSince = now ? now : 1;
    if (now - ocSince >= 1000 && (lastOcEvent == 0 || now - lastOcEvent >= 30000)) { lastOcEvent = now; ocNote = true; say("OVER-CURRENT ALERT (nothing is switched off)."); }
  } else ocSince = 0;
}

static void doZero()                                         // no current must flow
{
  char b[190];
  float vacs = acsVolts();
  for (int i = 0; i < 3; i++) vacs = 0.5f * vacs + 0.5f * acsVolts();
  if (vacs < 2.1f || vacs > 2.9f) {
    snprintf(b, sizeof b, "ZERO refused: ACS712 reads %.2f V (should be about 2.5 V with no current). Check its 5 V supply, OUT wiring and the divider.", vacs); say(b);
    return;
  }
  vZero = vacs; zeroSaved = true; iLoad = 0; cfg.vZero = vZero; nvsSave();
  snprintf(b, sizeof b, "ACS712 zero set and saved: %.3f V", vZero); say(b);
}

// ============================== messages to the app ==============================
static void sendAck(int client, const char *id, bool ok, const char *reason)
{
  char b[200]; int n = snprintf(b, sizeof b, "{\"topic\":\"ack\",\"payload\":{");
  if (id && id[0]) n += snprintf(b + n, sizeof b - n, "\"id\":\"%s\",", id);
  n += snprintf(b + n, sizeof b - n, "\"ok\":%s", ok ? "true" : "false");
  if (!ok && reason) n += snprintf(b + n, sizeof b - n, ",\"reason\":\"%s\"", reason);
  snprintf(b + n, sizeof b - n, "}}");
  if (client >= 0) wsSend(client, b);
}

static const char *modeNow() { return !tel.valid ? "fault" : (stowed ? "stow" : (tel.tracking ? "auto" : "manual")); }
static const char *tf(int v) { return v ? "true" : "false"; }

static void sendTelemetry(int client)                          // client < 0: everyone
{
  char b[900]; int n = snprintf(b, sizeof b,
    "{\"topic\":\"telemetry\",\"payload\":{\"source\":\"esp32\",\"ts\":%lld,\"mode\":\"%s\",\"estop\":%s,\"fault\":%s,\"moving\":%s,\"rev\":%d",
    tsNow(), modeNow(), tf(tel.estop), tel.valid ? "null" : "\"stm32_silent\"", tf(tel.valid && tel.moving), cfg.rev);
  if (tel.valid) {                                             // STM32 silent: no angles at all, the app shows "--"
    n += snprintf(b + n, sizeof b - n, ",\"homed\":%s,\"calibrated\":%s,\"speed_pps\":%.0f,\"travel_mm\":%.1f,\"pos_mm\":%.1f,\"time_ok\":%s",
                  tf(tel.homed), tf(tel.homed), tel.pps, tel.m1 ? tel.travel : tel.travel2, tel.m1 ? tel.pos : tel.pos2, tf(tel.timeSet));      // travel and position of the motor in use
    if (tel.m1) n += snprintf(b + n, sizeof b - n, ",\"az_deg\":%.1f,\"az_target\":%.1f", tel.az, tel.azT);
    else n += snprintf(b + n, sizeof b - n, ",\"az_locked\":true");                // a locked motor has no angle to show
    if (tel.m2) n += snprintf(b + n, sizeof b - n, ",\"el_deg\":%.1f,\"el_target\":%.1f", tel.el, tel.elT);
    else n += snprintf(b + n, sizeof b - n, ",\"el_locked\":true");
    n += snprintf(b + n, sizeof b - n, ",\"sim\":%s", tf(tel.sim));
    if (tel.timeSet || tel.sim) n += snprintf(b + n, sizeof b - n, ",\"sun_ts\":%ld,\"sim_speed\":%.0f,\"sun_az\":%.1f,\"sun_el\":%.1f", tel.sunEpoch, tel.simX, tel.sunAz, tel.sunEl);
  }
  if (POWER_SENSOR_FITTED && haveMeas) {
    n += snprintf(b + n, sizeof b - n, ",\"power_ok\":%s,\"voltage_v\":%.2f", tf(!sensorFault), vPanel);
    if (!sensorFault) n += snprintf(b + n, sizeof b - n, ",\"current_a\":%.2f,\"power_w\":%.1f", iLoad > 0 ? iLoad : 0.0f, pWatt);
  } else n += snprintf(b + n, sizeof b - n, ",\"power_ok\":false");
  snprintf(b + n, sizeof b - n, "}}");
  if (client < 0) wsBroadcast(b); else wsSend(client, b);
}

static void sendEventOvercurrent()
{
  char b[240]; snprintf(b, sizeof b,
    "{\"topic\":\"event\",\"payload\":{\"ts\":%lld,\"type\":\"overcurrent\",\"sev\":\"crit\",\"msg\":\"Current above %.0f A (alert, load not switched)\"}}", tsNow(), I_ALERT_A);
  wsBroadcast(b);
}

// ============================== commands to the STM32, with its answer ==============================
static void stmAsk(int client, const char *id, int kind, const char *line)
{
  int slot = 0; for (int i = 0; i < 10; i++) { if (!pend[i].used) { slot = i; break; } if (pend[i].ms < pend[slot].ms) slot = i; }
  Pending &p = pend[slot];
  p.used = true; p.tag = nextTag; p.client = client; p.kind = kind; p.ms = nowMs();
  strncpy(p.id, id ? id : "", sizeof p.id - 1); p.id[sizeof p.id - 1] = 0;
  char b[110]; snprintf(b, sizeof b, "#%d %s", nextTag, line);
  nextTag = nextTag >= 9999 ? 1 : nextTag + 1;
  stmRaw(b);
}

static void onResult(int tag, bool ok, const char *reason)
{
  for (int i = 0; i < 10; i++) if (pend[i].used && pend[i].tag == tag) {
    Pending &p = pend[i]; p.used = false;
    if (ok && p.kind == K_STOW) stowed = true;
    if (ok && p.kind == K_UNSTOW) stowed = false;
    if (ok && p.kind == K_END) saveTravel = true;
    if (ok && p.kind == K_END2) saveTravel2 = true;             // the new travel arrives with the next TEL line
    if (!ok || p.kind != K_ONLY_ERRORS) sendAck(p.client, p.id, ok, reason);
    if (p.kind != K_ONLY_ERRORS) { stmRaw("TEL"); lastPoll = nowMs(); sendTelSoon = true; }     // show the effect at once
    return;
  }
}

static const char *manualGate()                                // NULL = manual moves allowed, else the rejection reason
{
  if (!tel.valid) return "stm32_silent";
  if (tel.estop) return "estop";
  if (stowed) return "stowed";
  if (tel.tracking) return "not_manual";
  return NULL;
}

void onAppFrame(int client, const char *frame)
{
  char topic[32]; if (!jStr(frame, "topic", topic, sizeof topic)) return;
  const char *pl = findKey(frame, "payload"); if (!pl) pl = "{}";
  char id[40] = ""; jStr(pl, "id", id, sizeof id);
  char b[96];

  if (!strcmp(topic, "cmd/ping")) { sendAck(client, id, true, NULL); return; }

  // stop and E-stop are always passed on, whatever the state looks like from here
  if (!strcmp(topic, "cmd/estop")) {
    bool on = true; jBool(pl, "estop", on);
    stmAsk(client, id, K_NORMAL, on ? "ESTOP 1" : "ESTOP 0"); return;
  }
  if (!strcmp(topic, "cmd/stop")) { stmAsk(client, id, K_UNSTOW, "S"); return; }

  if (!strcmp(topic, "cmd/time")) {                            // from the phone: seconds since 1970 + its UTC offset
    double ep = 0, off = 0; if (!jNum(pl, "epoch", ep) || ep < 1.6e9) { sendAck(client, id, false, "bad_args"); return; }
    if (jNum(pl, "tz_offset_min", off) && off >= -720 && off <= 840) cfg.zone = (float)(off / 60.0);
    setUnix((long long)ep); sendClock(); sendAck(client, id, true, NULL); return;
  }

  if (!strcmp(topic, "settings/set")) {
    double rev = cfg.rev, la = cfg.lat, lo = cfg.lon, a0 = cfg.azMin, a1 = cfg.azMax, e0 = cfg.elMin, e1 = cfg.elMax;
    jNum(pl, "rev", rev); jNum(pl, "lat", la); jNum(pl, "lon", lo); jNum(pl, "az_min", a0); jNum(pl, "az_max", a1);
    jNum(pl, "el_min", e0); jNum(pl, "el_max", e1);
    char r[160];
    if (la < -90 || la > 90 || lo < -180 || lo > 180 || a0 < 0 || a1 > 360 || a0 >= a1 || e0 >= e1 || e0 < 0 || e1 > 90) {
      snprintf(r, sizeof r, "{\"topic\":\"settings/applied\",\"payload\":{\"rev\":%d,\"ok\":false,\"reason\":\"bad_args\",\"ts\":%lld}}", (int)rev, tsNow());
      wsSend(client, r); return;
    }
    cfg.lat = (float)la; cfg.lon = (float)lo; cfg.azMin = (float)a0; cfg.azMax = (float)a1; cfg.elMin = (float)e0; cfg.elMax = (float)e1; cfg.rev = (int)rev;
    nvsSave(); cfgStep = 0;
    snprintf(r, sizeof r, "{\"topic\":\"settings/applied\",\"payload\":{\"rev\":%d,\"ok\":true,\"ts\":%lld}}", cfg.rev, tsNow());
    wsBroadcast(r); return;
  }

  if (strncmp(topic, "cmd/", 4)) return;
  if (!tel.valid) { sendAck(client, id, false, "stm32_silent"); return; }        // everything below needs the STM32

  if (!strcmp(topic, "cmd/jog")) {                             // repeated every 200 ms while the button is held
    char axis[8] = ""; double dir = 0; bool setup = false;
    jStr(pl, "axis", axis, sizeof axis); jNum(pl, "dir", dir); jBool(pl, "setup", setup);
    int ax = !strcmp(axis, "az") ? 1 : (!strcmp(axis, "el") ? 2 : 0);
    if (!ax) { sendAck(client, id, false, "bad_args"); return; }
    const char *why = dir == 0 ? NULL : manualGate(); if (why) { sendAck(client, id, false, why); return; }
    snprintf(b, sizeof b, "M%d %s %d", ax, setup ? "JOGS" : "JOGD", dir > 0 ? 1 : (dir < 0 ? -1 : 0));
    stmAsk(client, id, K_ONLY_ERRORS, b); return;
  }

  if (!strcmp(topic, "cmd/goto")) {                            // az, el or both
    double az = 0, el = 0; bool hasAz = jNum(pl, "az", az), hasEl = jNum(pl, "el", el);
    if (!hasAz && !hasEl) { sendAck(client, id, false, "bad_args"); return; }
    const char *why = manualGate(); if (why) { sendAck(client, id, false, why); return; }
    if (hasAz && !tel.m1) { sendAck(client, id, false, "m1_locked"); return; }        // checked before anything moves
    if (hasEl && !tel.m2) { sendAck(client, id, false, "m2_locked"); return; }
    if ((hasAz && (az < cfg.azMin || az > cfg.azMax)) || (hasEl && (el < cfg.elMin || el > cfg.elMax))) { sendAck(client, id, false, "out_of_limits"); return; }
    if (hasEl) { snprintf(b, sizeof b, "EL %.2f", el); stmAsk(client, id, hasAz ? K_ONLY_ERRORS : K_NORMAL, b); }
    if (hasAz) { snprintf(b, sizeof b, "AZ %.2f", az); stmAsk(client, id, K_NORMAL, b); }
    return;
  }

  if (!strcmp(topic, "cmd/mode")) {
    char m[12] = ""; jStr(pl, "mode", m, sizeof m);
    if (!strcmp(m, "auto")) { if (!tel.timeSet) sendClock(); stmAsk(client, id, K_UNSTOW, "TRACK 1"); }
    else if (!strcmp(m, "manual")) stmAsk(client, id, K_UNSTOW, "TRACK 0");
    else sendAck(client, id, false, "bad_mode");
    return;
  }
  if (!strcmp(topic, "cmd/stow")) { stmAsk(client, id, K_STOW, "PARK"); return; }

  if (!strcmp(topic, "cmd/sim")) {                             // simulated sun time: {on:true, epoch, speed} or {on:false}
    bool on = false; double ep = 0, sp = 1; jBool(pl, "on", on); jNum(pl, "epoch", ep); jNum(pl, "speed", sp);
    if (!on) { stmAsk(client, id, K_NORMAL, "SIM OFF"); return; }
    if (ep < 946684800.0 || sp < 0 || sp > 3600) { sendAck(client, id, false, "bad_args"); return; }
    snprintf(b, sizeof b, "SIM %lld %.0f", (long long)ep, sp); stmAsk(client, id, K_NORMAL, b); return;
  }

  if (!strcmp(topic, "cmd/speed")) {                           // motor speed in pulses/s
    double pps = 0; if (!jNum(pl, "pps", pps) || pps < PPS_MIN || pps > PPS_MAX) { sendAck(client, id, false, "bad_args"); return; }
    cfg.pps = (float)pps; nvsSave();
    snprintf(b, sizeof b, "M2 V %.0f", pps); stmRaw(b);
    snprintf(b, sizeof b, "M1 V %.0f", pps); stmAsk(client, id, K_NORMAL, b); return;
  }

  if (!strcmp(topic, "cmd/home")) {                            // here is the start (0 mm) or the far end of the rail
    char axis[8] = "", what[8] = ""; strcpy(axis, tel.m1 ? "az" : "el"); jStr(pl, "axis", axis, sizeof axis); jStr(pl, "what", what, sizeof what);
    const char *why = manualGate(); if (why) { sendAck(client, id, false, why); return; }
    int ax = !strcmp(axis, "el") ? 2 : 1; bool end = !strcmp(what, "end");
    snprintf(b, sizeof b, "M%d %s", ax, end ? "END" : "Z"); stmAsk(client, id, end ? (ax == 1 ? K_END : K_END2) : K_NORMAL, b); return;
  }

  sendAck(client, id, false, "unknown_cmd");                   // cmd/clean, cmd/calib: no hardware for them yet
}

// ============================== lines from the STM32 ==============================
void onStmLine(const char *line)
{
  if (!strncmp(line, "RES ", 4)) {
    int tag = 0; char res[8] = "", why[32] = "";
    if (sscanf(line + 4, "%d %7s %31s", &tag, res, why) >= 2) onResult(tag, !strcmp(res, "OK"), why[0] ? why : "rejected");
    return;
  }
  if (!strcmp(line, "BOOT")) { say("STM32 restarted: sending location, time and settings. The start point must be set again."); stowed = false; cfgStep = 0; return; }
  if (strncmp(line, "TEL ", 4)) { if (strcmp(line, "OK")) say(line); return; }
  Tel t = tel;
  if (sscanf(line + 4, "%f %f %f %f %f %f %d %d %d %d %d %d %d %f %ld %f %f %f %d %f %f", &t.az, &t.azT, &t.el, &t.elT, &t.sunAz, &t.sunEl,
             &t.moving, &t.tracking, &t.homed, &t.timeSet, &t.estop, &t.m2, &t.sim, &t.simX, &t.sunEpoch, &t.pps, &t.travel, &t.pos, &t.m1, &t.travel2, &t.pos2) != 21) {
    static bool told = false; if (!told) { told = true; say("The STM32 status line does not match: upload the STM32 sketch from the same folder version too."); }
    return;
  }
  if (!tel.valid) cfgStep = 0;                                 // first contact, or it was silent: give it the settings
  t.valid = true; t.lastRx = nowMs();
  if (stowed && t.tracking) stowed = false;
  bool changed = t.moving != tel.moving || t.tracking != tel.tracking || t.estop != tel.estop || t.homed != tel.homed || t.sim != tel.sim || !tel.valid;
  tel = t;
  if (saveTravel) { saveTravel = false; cfg.travel = t.travel; nvsSave(); }
  if (saveTravel2) { saveTravel2 = false; travel2 = t.travel2; nvsSave(); }
  if (changed || sendTelSoon) { sendTelSoon = false; lastTel = nowMs(); sendTelemetry(-1); }
}

// ============================== Serial Monitor commands (ESP32) ==============================
void onSerialLine(char *line)
{
  if (!strncasecmp(line, "STM ", 4)) { stmRaw(line + 4); return; }
  for (char *q = line; *q; ++q) if (*q >= 'a' && *q <= 'z') *q -= 32;
  char *c = strtok(line, " \t"); if (!c) return;
  char *arg = strtok(NULL, " \t");
  char b[190];
  if (!strcmp(c, "ZERO")) { say("zeroing: make sure NO current flows (panel covered or ACS712 input unplugged)..."); doZero(); }
  else if (!strcmp(c, "RAW")) {
    snprintf(b, sizeof b, "GPIO34=%.0f mV  GPIO35=%.0f mV  ACS out=%.3f V  zero=%.3f V  iRaw=%.2f A", avgMv(PIN_VOLT, 64), avgMv(PIN_CURR, 64), acsVolts(), vZero, iRaw); say(b);
  }
  else if (!strcmp(c, "CALV")) {
    float real = arg ? (float)atof(arg) : 0;
    if (real < 1.0f || vPanel < 1.0f) say("ERR use: CALV <volts shown by the multimeter>  (panel must be producing voltage)");
    else { cfg.vGain *= real / vPanel; nvsSave(); snprintf(b, sizeof b, "voltage gain = %.4f (saved)", cfg.vGain); say(b); }
  }
  else if (!strcmp(c, "CALI")) {
    float real = arg ? (float)atof(arg) : 0;
    if (sensorFault || real < 0.5f || fabsf(iRaw) < 0.3f) say("ERR use: CALI <amps shown by the clamp meter>  (load must be ON and drawing current)");
    else { cfg.iGain *= real / fabsf(iRaw); nvsSave(); snprintf(b, sizeof b, "current gain = %.4f (saved)", cfg.iGain); say(b); }
  }
  else if (!strcmp(c, "INVI")) { cfg.iSign = -cfg.iSign; nvsSave(); say(cfg.iSign > 0 ? "current sign: normal (saved)" : "current sign: flipped (saved)"); }
  else if (!strcmp(c, "RESETCAL")) { cfg.vGain = cfg.iGain = cfg.iSign = 1.0f; cfg.vZero = 0; vZero = 2.5f; zeroSaved = false; nvsSave(); say("calibration cleared (zero back to 2.500 V)"); }
  else if (!strcmp(c, "SHOW")) {
    snprintf(b, sizeof b, "vgain=%.4f igain=%.4f isign=%+.0f vzero=%.3f V (%s) sensorFault=%d", cfg.vGain, cfg.iGain, cfg.iSign, vZero, zeroSaved ? "saved" : "nominal", sensorFault ? 1 : 0); say(b);
    snprintf(b, sizeof b, "stm32=%s  lat=%.4f lon=%.4f zone=%.1f  az %.0f-%.0f  speed=%.0f pulses/s  apps connected=%d", tel.valid ? "alive" : "silent", cfg.lat, cfg.lon, cfg.zone, cfg.azMin, cfg.azMax, cfg.pps, clientsUp); say(b);
  }
  else say("ERR CMD  (ZERO, RAW, CALV x, CALI x, INVI, RESETCAL, SHOW, STM <text>)");
}

void onClientConnected(int client)
{
  clientsUp++;
  wsSend(client, "{\"topic\":\"status\",\"payload\":\"online\"}");
  sendTelemetry(client);
}
void onClientGone()
{
  if (clientsUp > 0) clientsUp--;
  if (clientsUp == 0) { stmRaw("M1 JOGD 0"); stmRaw("M2 JOGD 0"); }                // nobody listening: end a jog (auto tracking keeps running)
}

// ============================== periodic work ==============================
void bridgeInit()
{
  memset(&tel, 0, sizeof tel); memset(pend, 0, sizeof pend);
  adcInit(); nvsLoad();
  if (cfg.vZero > 2.1f && cfg.vZero < 2.9f) { vZero = cfg.vZero; zeroSaved = true; }
  if (!POWER_SENSOR_FITTED) say("Power sensor switched off in the sketch (POWER_SENSOR_FITTED 0).");
  else say(zeroSaved ? "ACS712 zero read from memory." : "ACS712 zero = 2.500 V (nominal). For accuracy: no current, then type ZERO.");
}

void bridgeTick()
{
  uint32_t now = nowMs();
  if (POWER_SENSOR_FITTED && now - lastMeas >= 100) { lastMeas = now; measureOnce(); }
  if (ocNote) { ocNote = false; sendEventOvercurrent(); }

  if (tel.valid && now - tel.lastRx > 3000) { tel.valid = false; tel.moving = 0; say("STM32 SILENT: check its power, D0/D1 wires and GND."); sendTelemetry(-1); }
  for (int i = 0; i < 10; i++) if (pend[i].used && now - pend[i].ms > 1500) {       // no answer: say so, never pretend it worked
    pend[i].used = false; sendAck(pend[i].client, pend[i].id, false, "stm32_silent");
  }
  if (now - lastPoll >= 300) { lastPoll = now; stmRaw("TEL"); }
  if (!haveTime) { long long t; if (ntpTime(t)) setUnix(t); }                       // internet time until the phone sends its own
  if (tel.valid) configTick();
  if (tel.valid && cfgStep < 0 && haveTime && now - lastClock >= (tel.timeSet ? 600000u : 3000u)) sendClock();     // the STM32 clock drifts: correct it every 10 min

  uint32_t period = (tel.valid && (tel.moving || tel.sim)) ? 500 : 1000;
  if (now - lastTel >= period) { lastTel = now; sendTelemetry(-1); }
  if (now - lastStatus >= 30000) { lastStatus = now; wsBroadcast("{\"topic\":\"status\",\"payload\":\"online\"}"); }

  if (now - lastPrint >= 5000) {
    lastPrint = now; char b[190]; int n = 0;
    if (!POWER_SENSOR_FITTED) n = snprintf(b, sizeof b, "power sensor off");
    else if (!sensorFault) n = snprintf(b, sizeof b, "V=%.2f V  I=%.2f A  P=%.1f W", vPanel, iLoad > 0 ? iLoad : 0.0f, pWatt);
    else n = snprintf(b, sizeof b, "V=%.2f V  CURRENT SENSOR FAULT (check ACS712 5 V supply / divider)", vPanel);
    snprintf(b + n, sizeof b - n, " | STM32 %s | %s %.1f | apps %d", tel.valid ? "alive" : "SILENT", tel.m1 ? "az" : "el", tel.m1 ? tel.az : tel.el, clientsUp);
    say(b);
  }
}

#ifndef HOST_TEST
// ------------------------------- hardware glue -------------------------------
static char rxLine[220]; static int rxN = 0;
static char cmdLine[96]; static int cmdN = 0;
static bool wifiWasUp = false; static uint32_t wifiLost = 0, wifiTry = 0; static bool apOn = false;

static void wsEvent(uint8_t num, WStype_t type, uint8_t *payload, size_t length)
{
  static char buf[1700];
  if (type == WStype_CONNECTED) onClientConnected(num);
  else if (type == WStype_DISCONNECTED) onClientGone();
  else if (type == WStype_TEXT && length < sizeof buf) { memcpy(buf, payload, length); buf[length] = 0; onAppFrame(num, buf); }
}

static void wifiTick()
{
  bool up = WiFi.status() == WL_CONNECTED; uint32_t now = millis();
  if (up && !wifiWasUp) {
    Serial.print("Wi-Fi OK. In the app use:  ws://"); Serial.print(WiFi.localIP()); Serial.println(":8081   (or ws://solmate.local:8081)");
    configTime(0, 0, "pool.ntp.org", "time.google.com"); MDNS.begin("solmate");
    if (apOn) { WiFi.softAPdisconnect(true); apOn = false; }
  }
  if (!up && wifiWasUp) { wifiLost = now; Serial.println("Wi-Fi lost, trying again..."); }
  wifiWasUp = up;
  if (up) return;
  if (!apOn && now - wifiLost > 20000) {                       // no Wi-Fi for 20 s: open our own network, keep trying in between
    WiFi.mode(WIFI_AP_STA); WiFi.softAP("SolMate", AP_PASS); apOn = true;
    Serial.print("No Wi-Fi. Own network 'SolMate' is open. In the app use:  ws://"); Serial.print(WiFi.softAPIP()); Serial.println(":8081");
  }
  if (now - wifiTry > 30000 && !(apOn && WiFi.softAPgetStationNum() > 0)) { wifiTry = now; WiFi.disconnect(); WiFi.begin(WIFI_SSID, WIFI_PASS); }
}

void setup()
{
  Serial.begin(115200);
  Serial2.setRxBufferSize(512);
  Serial2.begin(115200, SERIAL_8N1, 16, 17);
  bridgeInit();
  WiFi.mode(WIFI_STA); WiFi.setSleep(false);                   // no Wi-Fi sleep: jog and E-stop react faster
  WiFi.begin(WIFI_SSID, WIFI_PASS); wifiLost = wifiTry = millis();
  Serial.println("Joining Wi-Fi...");
  webSocket.begin();
  webSocket.onEvent(wsEvent);
  webSocket.enableHeartbeat(5000, 3000, 2);                    // drops phones that vanished
}

void loop()
{
  webSocket.loop();
  wifiTick();
  while (Serial2.available()) {
    char c = (char)Serial2.read();
    if (c == '\n' || c == '\r') { rxLine[rxN] = 0; if (rxN) onStmLine(rxLine); rxN = 0; }
    else if (rxN < (int)sizeof rxLine - 1) rxLine[rxN++] = c;
  }
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\n' || c == '\r') { cmdLine[cmdN] = 0; if (cmdN) onSerialLine(cmdLine); cmdN = 0; }
    else if (cmdN < (int)sizeof cmdLine - 1) cmdLine[cmdN++] = c;
  }
  bridgeTick();
}
#endif
