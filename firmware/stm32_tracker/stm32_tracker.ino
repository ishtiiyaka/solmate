/* Sol-Mate 2.0 - STM32 B-L475E-IOT01A1: sun tracker, motor M2 (elevation) on, motor M1 (azimuth) LOCKED.
 *
 * Arduino IDE: Board = Discovery, Board part number = B-L475E-IOT01A1, Upload = STM32CubeProgrammer (SWD),
 *              U(S)ART support = Enabled.  Serial Monitor: 115200 baud, line ending "Newline".
 *
 * WIRING (each motor has its own DM542 set to 3200 pulses/rev, PUL- / DIR- to board GND, ENA open)
 *   M1 AZIMUTH   : PA3 (D4) -> PUL+,  PA4 (D7)  -> DIR+
 *   M2 ELEVATION : PB0 (D3) -> PUL+,  PA2 (D10) -> DIR+
 *   ESP32 link   : ESP32 GPIO17 (TX2) -> PA1 (D0);  ESP32 GPIO16 (RX2) <- PA0 (D1);  GND to GND.
 *   Motor supply (24-33 V) goes ONLY to the drivers. Join all grounds. Board pins are 3.3 V only.
 *
 * WHAT CHANGED FROM THE FIRST VERSION
 *   - M1_ENABLED / M2_ENABLED switches below. While one is 0 the board never pulses that motor and never waits for it.
 *   - Pulses come from a 20 kHz timer interrupt, so serial messages and sun maths cannot disturb the motor.
 *   - A new target is accepted while the motor is moving (it slows down, then goes to the new target).
 *   - The real clock keeps running while a simulated sun time (SIM) is used, so "back to real time" is exact.
 *   - Commands may start with a tag ("#12 AZ 180"). The phone link then gets "RES 12 OK" or "RES 12 ERR <reason>".
 *
 * COMMANDS (prefix M1 / M2 picks the axis, none = M1)
 *   Clock : UTC <epoch> | SYNC lat lon zone yyyy mm dd hh mi ss | TIME yyyy mm dd hh mi ss | LOC lat lon | ZONE h
 *   Sim   : SIM <epoch> <speed 0..3600>  (0 = paused) | SIM OFF | SPEED <n> (from now, n times faster; 1 = real time)
 *   Track : TRACK 1 | TRACK 0 | PARK (go to 0 mm) | STATUS
 *   Move  : AZ <deg>  EL <deg>  GOTO <mm>  MM <mm>  REV <n>  F <pulses>  R <pulses>  S (stop)  ESTOP 1|0
 *   Jog   : JOGD <-1|0|1>  inside the travel;  JOGS <-1|0|1>  slow setup jog that IGNORES the travel (to reach the rail end)
 *           both stop by themselves 600 ms after the last command.
 *   Setup : Z (here = 0 mm)  END (here = far end)  TRAVEL <mm>  MAP azmin azmax  ELMAP elmin elmax  INV  V <pulses/s>  A <pulses/s2>  P
 *   Link  : TEL
 *
 * THERE ARE NO LIMIT SWITCHES in this version: position is counted from the pulses sent. If the motor ever slips or the
 * board restarts, set the start point (Z) again. Keep a physical switch on the motor supply within reach.
 */
#include <Arduino.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

// ============================== SETTINGS YOU MAY CHANGE ==============================
#define M1_ENABLED 0              // M1 (azimuth) is LOCKED: never pulsed, never waited for. Set to 1 to use it
#define M2_ENABLED 1              // M2 (elevation) is the working motor. Set to 0 to lock it
#define M1_INVERT  false          // set to true if "Az right" moves the panel toward the EAST
#define M2_INVERT  false
const float VMAX_LIMIT   = 1500.0f;   // pulses/s, highest speed anyone can ask for (3200 pulses/rev -> 28 rpm)
const float VMAX_DEFAULT = 600.0f;    // pulses/s after power-up
const float SETUP_SPEED  = 300.0f;    // pulses/s for the setup jog (about 0.5 mm/s)
const float PULSES_PER_MM = 581.8f;
const float TRAVEL_MM_DEFAULT = 200.0f;
const float TRACK_STEP_MM = 0.5f;     // tracking moves when it is this far off (0.5 mm = 0.45 deg)
// =====================================================================================

const long  PULSES_PER_REV = 3200;
const float VMIN = 100.0f;            // start/stop speed, pulses/s
const uint32_t TICK_HZ = 20000;
const float TICK_S = 1.0f / 20000.0f;
const uint32_t JOG_TIMEOUT_MS = 600;

// All types come first: the Arduino IDE puts its automatic function prototypes above the first function.
struct SunPos { float az; float el; };
struct LineBuf { char b[96]; int n; };
struct Axis {
  const char *name;
  uint32_t pulPin, dirPin;
  bool  enabled, inv;
  float mapMin, mapMax;          // sun angle at 0 mm and at full travel
  long  travel;                  // pulses of full stroke
  float vmax, accel;
  bool  homed;
  int   jogDir;                  // -1, 0, +1 while a jog button is held
  bool  jogSetup;                // setup jog: ignores the travel
  uint32_t jogUntil, lastTrackMs;
  // shared with the timer interrupt
  volatile long  pos, target;
  volatile float v, vcap, phase; // speed now; temporary speed cap (0 = none); fraction of the next pulse
  volatile int   dirNow, dirHold;
  volatile bool  moving, high;
};

// ---------------------------------------------------------------------------------------------
// Sun position - C++ port of SolTrack (Marc van der Sluys, EUPL-1.2, http://soltrack.sf.net).
// Input: UTC date/time, latitude (N+), longitude (E+) in degrees.  Output: azimuth from North clockwise, elevation (deg).
// ---------------------------------------------------------------------------------------------

static SunPos sunPosition(int Y, int M, int D, int h, int mi, double s, double latDeg, double lonDeg)
{
  const double PI2 = 6.283185307179586, PI1 = 3.141592653589793, R2D = 57.29577951308232;
  const double pressure = 101.0, temperature = 283.0;
  double lat = latDeg / R2D, lon = lonDeg / R2D;
  double sinLat = sin(lat), cosLat = sqrt(1.0 - sinLat * sinLat);

  int yy = Y, mm = M; if (mm <= 2) { yy -= 1; mm += 12; }
  double a = floor(yy / 100.0), b = 2.0 - a + floor(a / 4.0);
  double jd = floor(365.25 * (yy + 4716)) + floor(30.6001 * (mm + 1)) + D + b - 1524.5 + (h + mi / 60.0 + s / 3600.0) / 24.0;
  double tJD = jd - 2451545.0, tJC = tJD / 36525.0, tJC2 = tJC * tJC;

  double l0 = 4.895063168 + 628.331966786 * tJC + 5.291838e-6 * tJC2;
  double ma = 6.240060141 + 628.301955152 * tJC - 2.682571e-6 * tJC2;
  double sec = (3.34161088e-2 - 8.40725e-5 * tJC - 2.443e-7 * tJC2) * sin(ma) + (3.489437e-4 - 1.76278e-6 * tJC) * sin(2 * ma);
  double odot = l0 + sec;
  double omg = 2.1824390725 - 33.7570464271 * tJC + 3.622256e-5 * tJC2;
  double dpsi = -8.338601e-5 * sin(omg);
  double ecc = 0.016708634 - 0.000042037 * tJC - 0.0000001267 * tJC2;
  double nu = ma + sec;
  double dist = 1.0000010178 * (1.0 - ecc * ecc) / (1.0 + ecc * cos(nu));
  double aber = -9.93087e-5 / dist;
  double eps0 = 0.409092804222 - 2.26965525e-4 * tJC - 2.86e-9 * tJC2;
  double deps = 4.4615e-5 * cos(omg);
  double longitude = fmod(odot + aber + dpsi, PI2); if (longitude < 0) longitude += PI2;
  double obl = eps0 + deps, cosObl = cos(obl), sinObl = sqrt(1.0 - cosObl * cosObl);

  double sinLon = sin(longitude);
  double ra = atan2(cosObl * sinLon, cos(longitude)); if (ra < 0) ra += PI2;
  double dec = asin(sinObl * sinLon);

  double gmst = 4.89496121 + 6.300388098985 * tJD + 6.77e-6 * tJC2;
  double agst = gmst + dpsi * cosObl;
  double ha = agst + lon - ra;
  double sinHa = sin(ha), cosHa = cos(ha);
  double sinDec = sin(dec), cosDec = sqrt(1.0 - sinDec * sinDec), tanDec = sinDec / cosDec;
  double azS = atan2(sinHa, cosHa * sinLat - tanDec * cosLat);              // 0 = South
  double sinAlt = sinLat * sinDec + cosLat * cosDec * cosHa;
  double alt = asin(sinAlt), cosAlt = sqrt(1.0 - sinAlt * sinAlt);
  alt -= 4.2635e-5 * cosAlt;                                                // parallax
  double dalt = 2.967e-4 / tan(alt + 3.1376e-3 / (alt + 8.92e-2));          // refraction
  dalt *= pressure / 101.0 * 283.0 / temperature;
  alt += dalt;
  double azN = fmod(azS + PI1, PI2); if (azN < 0) azN += PI2;               // North = 0
  SunPos r; r.az = (float)(azN * R2D); r.el = (float)(alt * R2D);
  return r;
}

// ------------------------------- serial ports -------------------------------
Uart BridgeSerial(PA1, PA0);     // RX = PA1 (D0), TX = PA0 (D1)  -> ESP32 bridge

struct Out {                               // readable replies go to the USB monitor AND the phone link
  void print(const char *x)    { Serial.print(x);    BridgeSerial.print(x); }
  void print(char x)           { Serial.print(x);    BridgeSerial.print(x); }
  void print(long x)           { Serial.print(x);    BridgeSerial.print(x); }
  void print(int x)            { Serial.print(x);    BridgeSerial.print(x); }
  void print(float x, int d)   { Serial.print(x, d); BridgeSerial.print(x, d); }
  void println()               { Serial.println();   BridgeSerial.println(); }
  void println(const char *x)  { Serial.println(x);  BridgeSerial.println(x); }
  void println(float x, int d) { Serial.println(x, d); BridgeSerial.println(x, d); }
};
Out out;

static const char *gErr = NULL;            // reason code of the command being handled (NULL = accepted)
static bool fail(const char *code, const char *text)
{
  gErr = code; out.print("ERR "); out.println(text); return false;
}

// ------------------------------- motors -------------------------------

Axis ax[2];
volatile bool estop = false;

static void initAxis(Axis &a, const char *name, uint32_t pul, uint32_t dir, bool en, bool inv, float m0, float m1)
{
  a.name = name; a.pulPin = pul; a.dirPin = dir; a.enabled = en; a.inv = inv; a.mapMin = m0; a.mapMax = m1;
  a.travel = (long)(TRAVEL_MM_DEFAULT * PULSES_PER_MM); a.vmax = VMAX_DEFAULT; a.accel = 600.0f;
  a.homed = false; a.jogDir = 0; a.jogSetup = false; a.jogUntil = 0; a.lastTrackMs = 0;
  a.pos = 0; a.target = 0; a.v = 0; a.vcap = 0; a.phase = 0; a.dirNow = 0; a.dirHold = 0; a.moving = false; a.high = false;
  pinMode(pul, OUTPUT); digitalWrite(pul, LOW);
  pinMode(dir, OUTPUT); digitalWrite(dir, LOW);
}

static float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
static float travelMm(const Axis &a) { return a.travel / PULSES_PER_MM; }

// Runs 20 000 times a second. One pulse = one tick high. Speed follows a trapezoid; the DIR pin settles 200 us before pulses.
static void stepAxis(Axis &a)
{
  if (a.high) { digitalWrite(a.pulPin, LOW); a.high = false; }
  if (!a.moving) return;
  if (estop) { a.v = 0; a.phase = 0; a.target = a.pos; a.moving = false; return; }

  float lim = (a.vcap > 0 && a.vcap < a.vmax) ? a.vcap : a.vmax;
  float vmin = lim < VMIN ? lim : VMIN;

  if (a.v <= 0) {                                             // standing still: choose the direction
    long rem = a.target - a.pos;
    if (rem == 0) { a.moving = false; return; }
    int d = rem > 0 ? 1 : -1;
    if (d != a.dirNow) { a.dirNow = d; digitalWrite(a.dirPin, ((d > 0) != a.inv) ? HIGH : LOW); a.dirHold = 4; }
    a.v = vmin; a.phase = 0;
    return;
  }
  if (a.dirHold > 0) { a.dirHold = a.dirHold - 1; return; }

  long ahead = (a.target - a.pos) * a.dirNow;                 // pulses left in the present direction (negative = target is behind)
  if (ahead <= 0 || (float)ahead <= a.v * a.v / (2.0f * a.accel)) {
    a.v = a.v - a.accel * TICK_S;
    if (a.v < vmin) { if (ahead <= 0) { a.v = 0; a.phase = 0; return; } a.v = vmin; }
  }
  else if (a.v < lim) { a.v = a.v + a.accel * TICK_S; if (a.v > lim) a.v = lim; }
  else if (a.v > lim) { a.v = a.v - a.accel * TICK_S; if (a.v < lim) a.v = lim; }

  a.phase = a.phase + a.v * TICK_S;
  if (a.phase >= 1.0f) {
    a.phase = a.phase - 1.0f;
    digitalWrite(a.pulPin, HIGH); a.high = true;
    a.pos = a.pos + a.dirNow;
    if (a.pos == a.target && a.v <= 2.0f * VMIN) { a.v = 0; a.phase = 0; a.moving = false; }
  }
}

static void motionTick() { stepAxis(ax[0]); stepAxis(ax[1]); }

static bool canMove(Axis &a)
{
  if (!a.enabled) return fail(a.name[0] == 'E' ? "m2_locked" : "m1_locked", "this motor is switched off in the firmware");
  if (estop) return fail("estop", "ESTOP is active");
  return true;
}

// Go to an absolute position (pulses). Works while moving too. free = ignore the travel (setup only).
static bool moveTo(Axis &a, long t, float cap, bool free)
{
  if (!canMove(a)) return false;
  if (!free && (t < 0 || t > a.travel)) return fail("out_of_limits", "outside the travel");
  noInterrupts();
  a.vcap = cap; a.target = t;
  if (t != a.pos) a.moving = true;
  interrupts();
  return true;
}

static void softStop(Axis &a)
{
  a.jogDir = 0;
  noInterrupts();
  if (a.moving) {
    if (a.v <= 0) { a.target = a.pos; a.moving = false; }
    else {
      long d = (long)(a.v * a.v / (2.0f * a.accel)) + 1;
      long ahead = (a.target - a.pos) * a.dirNow;
      if (ahead <= 0 || ahead > d) a.target = a.pos + a.dirNow * d;     // otherwise it is already stopping at the target
    }
  }
  interrupts();
}
static void stopAll() { softStop(ax[0]); softStop(ax[1]); }

// ------------------------------- clocks and location -------------------------------
long long utcBase = 0; uint32_t utcMs = 0;         // real clock
bool timeSet = false;
long long simBase = 0; uint32_t simMs = 0;         // simulated sun clock (demo)
float simSpeed = 1.0f; bool simOn = false;
float zoneHours = 5.0f;
float latDeg = 31.5204f, lonDeg = 74.3587f;        // until the app or LOC sends the real place
bool tracking = false;

static long long daysFromCivil(long long y, int m, int d)
{
  if (m <= 2) y -= 1;
  long long era = (y >= 0 ? y : y - 399) / 400;
  int yoe = (int)(y - era * 400);
  int doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
  int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + (long long)doe - 719468;
}

static void civilFromDays(long long z, int &y, int &m, int &d)
{
  z += 719468;
  long long era = (z >= 0 ? z : z - 146096) / 146097;
  int doe = (int)(z - era * 146097);
  int yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  long long yy = (long long)yoe + era * 400;
  int doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  int mp = (5 * doy + 2) / 153;
  d = doy - (153 * mp + 2) / 5 + 1;
  m = mp < 10 ? mp + 3 : mp - 9;
  y = (int)(yy + (m <= 2 ? 1 : 0));
}

static long long realUtc() { return utcBase + (long long)((millis() - utcMs) / 1000); }
static long long sunUtc()                          // the time the tracker uses for the sun
{
  if (!simOn) return realUtc();
  return simBase + (long long)((double)(millis() - simMs) * simSpeed / 1000.0);
}
static void setReal(long long t) { utcBase = t; utcMs = millis(); timeSet = true; }

static void utcParts(long long t, int &Y, int &M, int &D, int &h, int &mi, int &s)
{
  long long days = t / 86400, rem = t % 86400;
  if (rem < 0) { rem += 86400; days -= 1; }
  civilFromDays(days, Y, M, D);
  h = (int)(rem / 3600); mi = (int)((rem % 3600) / 60); s = (int)(rem % 60);
}

static SunPos sunNow()
{
  int Y, M, D, h, mi, s;
  utcParts(sunUtc(), Y, M, D, h, mi, s);
  return sunPosition(Y, M, D, h, mi, s, latDeg, lonDeg);
}

// ------------------------------- angle <-> position -------------------------------
static float angleToMm(const Axis &a, float ang)
{
  float span = a.mapMax - a.mapMin; if (span < 1.0f) span = 1.0f;
  return clampf((ang - a.mapMin) / span, 0.0f, 1.0f) * travelMm(a);
}
static float posToAngle(const Axis &a, long p) { return a.mapMin + (a.travel > 0 ? (float)p / (float)a.travel : 0.0f) * (a.mapMax - a.mapMin); }
static float sunTargetMm(int i, const SunPos &p) { return p.el <= 0.0f ? 0.0f : angleToMm(ax[i], i == 0 ? p.az : p.el); }   // night: park at 0
static float targetAngle(int i, const SunPos &p)
{
  Axis &a = ax[i];
  if (tracking) return p.el <= 0.0f ? a.mapMin : clampf(i == 0 ? p.az : p.el, a.mapMin, a.mapMax);
  if (a.jogSetup || a.jogDir != 0) return posToAngle(a, a.pos);
  return posToAngle(a, a.target);
}
static bool allHomed() { return (!ax[0].enabled || ax[0].homed) && (!ax[1].enabled || ax[1].homed); }

// TEL az az_target el el_target sun_az sun_el moving tracking homed timeset estop m2_enabled sim sim_speed sun_epoch max_pps travel_mm pos_mm m1_enabled m2_travel_mm m2_pos_mm
static void printTel()
{
  SunPos p = sunNow();
  float f[6] = { posToAngle(ax[0], ax[0].pos), targetAngle(0, p), posToAngle(ax[1], ax[1].pos), targetAngle(1, p), p.az, p.el };
  BridgeSerial.print("TEL");
  for (int i = 0; i < 6; i++) { BridgeSerial.print(' '); BridgeSerial.print(f[i], 2); }
  int b[7] = { (ax[0].moving || ax[1].moving) ? 1 : 0, tracking ? 1 : 0, allHomed() ? 1 : 0, timeSet ? 1 : 0, estop ? 1 : 0, ax[1].enabled ? 1 : 0, simOn ? 1 : 0 };
  for (int i = 0; i < 7; i++) { BridgeSerial.print(' '); BridgeSerial.print(b[i]); }
  BridgeSerial.print(' '); BridgeSerial.print(simOn ? simSpeed : 1.0f, 0);
  BridgeSerial.print(' '); BridgeSerial.print((long)sunUtc());
  BridgeSerial.print(' '); BridgeSerial.print(ax[0].vmax, 0);
  BridgeSerial.print(' '); BridgeSerial.print(travelMm(ax[0]), 1);
  BridgeSerial.print(' '); BridgeSerial.print(ax[0].pos / PULSES_PER_MM, 1);
  BridgeSerial.print(' '); BridgeSerial.print(ax[0].enabled ? 1 : 0);
  BridgeSerial.print(' '); BridgeSerial.print(travelMm(ax[1]), 1);
  BridgeSerial.print(' '); BridgeSerial.println(ax[1].pos / PULSES_PER_MM, 1);
}

static void p2(int v) { if (v < 10) out.print('0'); out.print(v); }

static void printStatus()
{
  int Y, M, D, h, mi, s;
  utcParts(sunUtc() + (long long)(zoneHours * 3600.0f), Y, M, D, h, mi, s);
  SunPos p = sunNow();
  out.print(simOn ? "SIMULATED " : "LOCAL "); out.print(Y); out.print('-'); p2(M); out.print('-'); p2(D); out.print(' ');
  p2(h); out.print(':'); p2(mi); out.print(':'); p2(s);
  out.print("  zone "); out.print(zoneHours, 1); out.print("  lat "); out.print(latDeg, 4);
  out.print("  lon "); out.print(lonDeg, 4); out.print("  speed x"); out.println(simOn ? simSpeed : 1.0f, 0);
  out.print("SUN  azimuth "); out.print(p.az, 1); out.print("  elevation "); out.print(p.el, 1);
  out.println(p.el <= 0 ? "  (below horizon: park)" : "");
  for (int i = 0; i < 2; i++) {
    out.print(ax[i].name); if (!ax[i].enabled) { out.println(": LOCKED (switched off in the firmware)"); continue; }
    out.print(": target "); out.print(sunTargetMm(i, p), 1);
    out.print(" mm | pos "); out.print(ax[i].pos / PULSES_PER_MM, 1);
    out.print(" mm | travel "); out.print(travelMm(ax[i]), 0);
    out.print(" mm | homed "); out.print(ax[i].homed ? 1 : 0);
    out.print(" | map "); out.print(ax[i].mapMin, 0); out.print('-'); out.print(ax[i].mapMax, 0); out.println(" deg");
  }
  out.print("tracking "); out.println(tracking ? "ON" : "off");
  if (!timeSet) out.println("NOTE: time not set yet - the app sends it, or type SYNC ...");
}

static void trackStep()
{
  if (!tracking || estop) return;
  for (int i = 0; i < 2; i++) {
    Axis &a = ax[i];
    if (!a.enabled || millis() - a.lastTrackMs < 250) continue;
    a.lastTrackMs = millis();
    long tp = (long)(sunTargetMm(i, sunNow()) * PULSES_PER_MM);
    if (tp > a.travel) tp = a.travel;
    if (labs(tp - a.target) >= (long)(TRACK_STEP_MM * PULSES_PER_MM)) moveTo(a, tp, 0, false);
  }
}

// ------------------------------- commands -------------------------------
static bool jog(Axis &A, int d, bool setup)
{
  if (d == 0) { softStop(A); return true; }
  if (!canMove(A)) return false;
  if (tracking) return fail("not_manual", "tracking is on (TRACK 0 first)");
  if (!setup && !A.homed) return fail("set_start_first", "start point not set (Z first)");
  if (!setup && ((d < 0 && A.pos <= 0) || (d > 0 && A.pos >= A.travel))) { softStop(A); return true; }     // already at the end
  A.jogUntil = millis() + JOG_TIMEOUT_MS;
  if (A.jogDir == d && A.jogSetup == setup && A.moving) return true;                                       // still held
  A.jogDir = d; A.jogSetup = setup;
  return setup ? moveTo(A, A.pos + d * 10L * A.travel, SETUP_SPEED, true) : moveTo(A, d > 0 ? A.travel : 0, 0, false);
}

static bool manualMove(Axis &A, long t)
{
  if (!canMove(A)) return false;
  if (!A.homed) return fail("set_start_first", "start point not set (Z first)");
  tracking = false; A.jogDir = 0; A.jogSetup = false;
  return moveTo(A, t, 0, false);
}

static void handleLine(char *line)
{
  gErr = NULL;
  for (char *q = line; *q; ++q) if (*q >= 'a' && *q <= 'z') *q -= 32;
  long tag = -1;
  char *c = strtok(line, " \t"); if (!c) return;
  if (c[0] == '#') { tag = atol(c + 1); c = strtok(NULL, " \t"); if (!c) return; }
  int ai = 0;
  if (!strcmp(c, "M1") || !strcmp(c, "M2")) {
    ai = (c[1] == '2') ? 1 : 0;
    c = strtok(NULL, " \t"); if (!c) { out.println("ERR use: M1 <command> or M2 <command>"); return; }
  }
  Axis &A = ax[ai];
  char *w[9]; float a[9]; int n = 0; char *t;
  while (n < 9 && (t = strtok(NULL, " \t")) != NULL) { w[n] = t; a[n] = (float)atof(t); n++; }
  for (int i = n; i < 9; i++) { w[i] = NULL; a[i] = 0; }
  int dir = a[0] > 0.5f ? 1 : (a[0] < -0.5f ? -1 : 0);
  bool said = false;                                                     // true = the command printed its own text

  if (!strcmp(c, "TEL"))       { printTel(); return; }
  else if (!strcmp(c, "ESTOP")) {
    if (n >= 1 && dir > 0) { estop = true; tracking = false; ax[0].jogDir = ax[1].jogDir = 0; out.println("ESTOP ON"); }
    else { estop = false; out.println("ESTOP OFF"); }
    said = true;
  }
  else if (!strcmp(c, "S"))    { tracking = false; stopAll(); out.println("STOP"); said = true; }
  else if (!strcmp(c, "JOGD")) { jog(A, dir, false); said = true; }
  else if (!strcmp(c, "JOGS")) { jog(A, dir, true); said = true; }
  else if (!strcmp(c, "UTC")) {
    unsigned long e = n ? strtoul(w[0], NULL, 10) : 0;
    if (e < 1600000000UL) fail("bad_args", "use: UTC <seconds since 1970>"); else setReal((long long)e);
  }
  else if (!strcmp(c, "SIM")) {
    if (n >= 1 && !strcmp(w[0], "OFF")) simOn = false;
    else {
      unsigned long e = n ? strtoul(w[0], NULL, 10) : 0;
      if (n < 2 || e < 946684800UL || a[1] < 0 || a[1] > 3600) fail("bad_args", "use: SIM <seconds since 1970> <speed 0..3600>  or  SIM OFF");
      else { simBase = (long long)e; simMs = millis(); simSpeed = a[1]; simOn = true; }
    }
  }
  else if (!strcmp(c, "SPEED")) {
    if (n < 1 || a[0] < 1 || a[0] > 3600) fail("bad_args", "use: SPEED 1..3600");
    else if (a[0] == 1.0f) simOn = false;
    else { long long now = sunUtc(); simBase = now; simMs = millis(); simSpeed = a[0]; simOn = true; }
  }
  else if (!strcmp(c, "LOC")) {
    if (n < 2 || a[0] < -90 || a[0] > 90 || a[1] < -180 || a[1] > 180) fail("bad_args", "use: LOC lat lon");
    else { latDeg = a[0]; lonDeg = a[1]; }
  }
  else if (!strcmp(c, "ZONE")) { if (n < 1 || a[0] < -12 || a[0] > 14) fail("bad_args", "use: ZONE hours"); else zoneHours = a[0]; }
  else if (!strcmp(c, "TIME") || !strcmp(c, "SYNC")) {
    int o = c[0] == 'S' ? 3 : 0;                                         // index of the year
    bool bad = n < o + 6 || a[o] < 2000 || a[o] > 2099 || a[o+1] < 1 || a[o+1] > 12 || a[o+2] < 1 || a[o+2] > 31 ||
               a[o+3] < 0 || a[o+3] > 23 || a[o+4] < 0 || a[o+4] > 59 || a[o+5] < 0 || a[o+5] > 59;
    if (o && (a[0] < -90 || a[0] > 90 || a[1] < -180 || a[1] > 180 || a[2] < -12 || a[2] > 14)) bad = true;
    if (bad) fail("bad_args", o ? "use: SYNC lat lon zone yyyy mm dd hh mi ss" : "use: TIME yyyy mm dd hh mi ss");
    else {
      if (o) { latDeg = a[0]; lonDeg = a[1]; zoneHours = a[2]; }
      long long loc = daysFromCivil((long long)a[o], (int)a[o+1], (int)a[o+2]) * 86400LL + (long long)a[o+3] * 3600LL + (long long)a[o+4] * 60LL + (long long)a[o+5];
      setReal(loc - (long long)(zoneHours * 3600.0f));
    }
  }
  else if (!strcmp(c, "MAP") || !strcmp(c, "ELMAP")) {
    Axis &B = ax[c[0] == 'E' ? 1 : 0];
    if (n < 2 || a[1] <= a[0]) fail("bad_args", "use: MAP min max / ELMAP min max"); else { B.mapMin = a[0]; B.mapMax = a[1]; }
  }
  else if (!strcmp(c, "TRACK")) {
    if (dir <= 0) { tracking = false; stopAll(); }
    else if (estop) fail("estop", "ESTOP is active");
    else if (!allHomed()) fail("set_start_first", "start point not set (Z first)");
    else if (!timeSet && !simOn) fail("time_not_set", "time not set (SYNC first)");
    else { tracking = true; for (int i = 0; i < 2; i++) { ax[i].jogDir = 0; ax[i].jogSetup = false; ax[i].lastTrackMs = millis() - 1000; } }
  }
  else if (!strcmp(c, "PARK")) {
    if (estop) fail("estop", "ESTOP is active");
    else if (!allHomed()) fail("set_start_first", "start point not set (Z first)");
    else for (int i = 0; i < 2; i++) if (ax[i].enabled) manualMove(ax[i], 0);
  }
  else if (!strcmp(c, "STATUS")) { printStatus(); said = true; }
  else if (!strcmp(c, "AZ") || !strcmp(c, "EL")) {
    Axis &B = ax[c[0] == 'E' ? 1 : 0];
    if (n < 1) fail("bad_args", "use: AZ <deg> / EL <deg>");
    else if (a[0] < B.mapMin || a[0] > B.mapMax) fail("out_of_limits", "angle outside the map");
    else manualMove(B, (long)(angleToMm(B, a[0]) * PULSES_PER_MM));
  }
  else if (!strcmp(c, "F"))    manualMove(A, A.pos + (long)a[0]);
  else if (!strcmp(c, "R"))    manualMove(A, A.pos - (long)a[0]);
  else if (!strcmp(c, "REV"))  manualMove(A, A.pos + (long)(a[0] * PULSES_PER_REV));
  else if (!strcmp(c, "MM"))   manualMove(A, A.pos + (long)(a[0] * PULSES_PER_MM));
  else if (!strcmp(c, "GOTO")) manualMove(A, (long)(a[0] * PULSES_PER_MM));
  else if (!strcmp(c, "INV"))  {
    if (A.moving) fail("busy", "motor is moving"); else { A.inv = !A.inv; A.dirNow = 0; out.print(A.name); out.println(A.inv ? " direction flipped" : " direction normal"); said = true; }
  }
  else if (!strcmp(c, "V"))    { if (n < 1) fail("bad_args", "use: V <pulses/s>"); else { float v = clampf(a[0], 50.0f, VMAX_LIMIT); noInterrupts(); A.vmax = v; interrupts(); } }
  else if (!strcmp(c, "A"))    {
    if (A.moving) fail("busy", "motor is moving"); else if (n < 1) fail("bad_args", "use: A <pulses/s2>"); else A.accel = clampf(a[0], 50.0f, 5000.0f);
  }
  else if (!strcmp(c, "P"))    { for (int i = 0; i < 2; i++) { out.print(ax[i].name); out.print(" pos="); out.print((long)ax[i].pos); out.print(" ("); out.print(ax[i].pos / PULSES_PER_MM, 1); out.print(" mm)  "); } out.println(); said = true; }
  else if (!strcmp(c, "Z"))    {
    if (!A.enabled) fail(ai ? "m2_locked" : "m1_locked", "this motor is switched off in the firmware");
    else if (tracking) fail("not_manual", "tracking is on (TRACK 0 first)");
    else if (A.moving) fail("busy", "motor is moving");
    else { noInterrupts(); A.pos = 0; A.target = 0; interrupts(); A.homed = true; A.jogSetup = false; }
  }
  else if (!strcmp(c, "END"))  {
    if (tracking) fail("not_manual", "tracking is on (TRACK 0 first)");
    else if (A.moving) fail("busy", "motor is moving");
    else if (!A.homed) fail("set_start_first", "start point not set (Z first)");
    else if (A.pos < (long)(20 * PULSES_PER_MM)) fail("too_close", "move at least 20 mm away from the start first");
    else { A.travel = A.pos; A.jogSetup = false; out.print(A.name); out.print(" travel set to "); out.print(travelMm(A), 1); out.println(" mm"); said = true; }
  }
  else if (!strcmp(c, "TRAVEL")) {
    if (A.moving) fail("busy", "motor is moving");
    else if (n < 1 || a[0] < 20 || a[0] > 2000) fail("bad_args", "use: TRAVEL 20..2000 mm"); else A.travel = (long)(a[0] * PULSES_PER_MM);
  }
  else fail("unknown_cmd", "CMD");

  if (!gErr && !said) out.println("OK");
  if (tag >= 0) {
    BridgeSerial.print("RES "); BridgeSerial.print(tag);
    if (gErr) { BridgeSerial.print(" ERR "); BridgeSerial.println(gErr); } else BridgeSerial.println(" OK");
  }
}

LineBuf usbIn = {{0}, 0}, linkIn = {{0}, 0};

static void feed(LineBuf &lb, char ch)
{
  if (ch == '\n' || ch == '\r') { lb.b[lb.n] = 0; if (lb.n) handleLine(lb.b); lb.n = 0; }
  else if (lb.n < (int)sizeof(lb.b) - 1) lb.b[lb.n++] = ch;
}

HardwareTimer *motionTimer = NULL;

void setup()
{
  initAxis(ax[0], "AZ", PA3, PA4, M1_ENABLED, M1_INVERT, 90.0f, 270.0f);
  initAxis(ax[1], "EL", PB0, PA2, M2_ENABLED, M2_INVERT,  5.0f,  85.0f);
  Serial.begin(115200);
  BridgeSerial.begin(115200);
  utcMs = millis();
  motionTimer = new HardwareTimer(TIM6);
  motionTimer->setOverflow(TICK_HZ, HERTZ_FORMAT);
  motionTimer->attachInterrupt(motionTick);
  motionTimer->resume();
  BridgeSerial.println("BOOT");                    // tells the ESP32 to send location, time and settings again
  Serial.print("Sol-Mate tracker ready. M1 azimuth "); Serial.print(M1_ENABLED ? "on" : "LOCKED"); Serial.print(", M2 elevation "); Serial.println(M2_ENABLED ? "on." : "LOCKED.");
  Serial.println("Set the start point (app: Control > Start point, or type M1 Z / M2 Z here for the motor that is on), then Auto. STATUS shows the sun.");
}

void loop()
{
  for (int i = 0; i < 2; i++) if (ax[i].jogDir != 0 && (int32_t)(millis() - ax[i].jogUntil) > 0) softStop(ax[i]);   // button released or link lost
  trackStep();
  while (Serial.available()) feed(usbIn, (char)Serial.read());
  while (BridgeSerial.available()) feed(linkIn, (char)BridgeSerial.read());
}
