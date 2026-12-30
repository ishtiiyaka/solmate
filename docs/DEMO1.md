# SolMate Demo 1: complete guide

This guide takes you from an empty laptop to a finished demo. Do the parts in order the first time. On demo day you only need **Part 11**.

| Part | What you do | How often |
|---|---|---|
| 1 | Understand the system | Read once |
| 2 | Collect the parts and install the software | Once |
| 3 | Wire everything | Once |
| 4 | Upload the STM32 code | Once, and after code changes |
| 5 | Upload the ESP32 code | Once, and after code changes |
| 6 | Put the app on the phone | Once |
| 7 | Connect the app to the tracker | Once per Wi-Fi network |
| 8 | First movement and calibration | Once |
| 9 | Set the location and time | Once per place |
| 10 | Learn every control | Practise |
| 11 | **Demo day** | Every time |
| 12 | Add the power sensor | When it is ready |
| 13 | Fix problems | When needed |
| 14 | Questions the examiners may ask | Before the demo |

---

## Part 1. How the system works

```
Phone app  --Wi-Fi-->  ESP32  --2 signal wires-->  STM32  --pulses-->  DM542 driver  -->  Motor M2
```

| Part | Its job |
|---|---|
| **Phone app** | Buttons, angles, time, location, sun simulation. It sends requests and shows what the tracker reports |
| **ESP32** | Bridge between Wi-Fi and the STM32. Remembers the settings. Measures panel voltage and current |
| **STM32** | Calculates the sun position and makes the motor pulses |
| **DM542** | Turns the pulses into motor current |
| **M2** | Tilts the panel up and down (**elevation**). This is the motor used in Demo 1 |
| **M1** | Turns the panel east to west (**azimuth**). It is **locked** for now |

**Words used in this guide**

- **Elevation**: height of the sun. 0° is the horizon, 90° is straight up.
- **Azimuth**: compass direction. 90° east, 180° south, 270° west.
- **Start point**: the lower end of the M2 axis. The code calls it 0 mm and, by default, 5°.
- **Far end**: the upper end of the M2 axis. By default 200 mm and 85°.
- **Open loop**: the angle is counted from the motor pulses. There is no angle sensor and there are no limit switches.

**Because it is open loop, remember three rules**

1. Set the start point after **every** STM32 power-up or reset.
2. Watch the axis when you move near its ends.
3. Keep the switch of the motor supply within reach. The E-STOP in the app is software; the switch is the real emergency stop.

---

## Part 2. What you need

**Hardware**

- STM32 board B-L475E-IOT01A1 and its USB cable
- ESP32 Dev Module and its USB cable
- DM542 driver and motor M2
- Motor supply, 24 to 33 V, **with a switch**
- Jumper wires
- Android phone with Chrome
- Laptop
- A 2.4 GHz Wi-Fi network or phone hotspot. The ESP32 cannot see 5 GHz networks
- Multimeter, and something to measure an angle (a phone level app is enough)

**Software on the laptop**

1. **Arduino IDE 2**.
2. **STM32CubeProgrammer** from the ST website. The Arduino IDE uses it to upload to the STM32.
3. In the Arduino IDE open *File > Preferences > Additional boards manager URLs* and add both lines:
   ```
   https://github.com/stm32duino/BoardManagerFiles/raw/main/package_stmicroelectronics_index.json
   https://espressif.github.io/arduino-esp32/package_esp32_index.json
   ```
4. Open *Tools > Board > Boards Manager*. Install **STM32 MCU based boards** and **esp32 by Espressif Systems**. These are large downloads (several GB in total), so free some space on drive C: first.
5. Open *Tools > Manage Libraries*. Install **WebSockets** by **Markus Sattler**.

---

## Part 3. Wiring

**Switch everything off before you wire.**

**ESP32 to STM32**

| ESP32 | STM32 | Carries |
|---|---|---|
| GPIO17 (TX2) | D0 (PA1) | Commands to the STM32 |
| GPIO16 (RX2) | D1 (PA0) | Answers from the STM32 |
| GND | GND | Common ground, always needed |

**STM32 to the M2 driver**

| STM32 | M2 driver |
|---|---|
| D3 (PB0) | PUL+ |
| D10 (PA2) | DIR+ |
| GND | PUL- |
| GND | DIR- |
| not connected | ENA+ and ENA- stay open |

**Driver, supply and motor**

- Motor supply + and - go to the driver's V+ and GND. **Never connect the motor supply to the STM32 or the ESP32.**
- The two motor coils go to A+ A- and B+ B-.
- Set the driver switches to **3200 pulses per revolution**, using the table printed on the driver.
- Set the driver current to the current on the motor label.
- **Never connect or disconnect a motor wire while the driver is powered.** It can destroy the driver.

For later, M1 uses D4 (PA3) to PUL+ and D7 (PA4) to DIR+ on its own driver.

**Check before power**

- [ ] All grounds are joined
- [ ] No 24 V wire touches either board
- [ ] TX goes to RX: GPIO17 to D0, GPIO16 to D1
- [ ] The motor supply switch is off

---

## Part 4. Upload the STM32 code

1. Open `firmware/stm32_tracker/stm32_tracker.ino`.
2. Check the switches near the top:
   ```cpp
   #define M1_ENABLED 0      // locked
   #define M2_ENABLED 1      // running
   #define M2_INVERT  false  // changed in Part 8 if the direction is wrong
   ```
3. Plug in the STM32 through its ST-LINK USB socket.
4. In *Tools* choose:

   | Setting | Value |
   |---|---|
   | Board | Discovery |
   | Board part number | B-L475E-IOT01A1 |
   | U(S)ART support | Enabled |
   | Upload method | STM32CubeProgrammer (SWD) |
   | Port | the STM32's COM port |

5. Press **Upload**.
6. Open the Serial Monitor: **115200** baud, line ending **Newline**. Press the black reset button. You should see:
   ```
   Sol-Mate tracker ready. M1 azimuth LOCKED, M2 elevation on.
   ```
7. Type `STATUS` and press Enter. It should print the time, the sun angles and the state of both motors.

---

## Part 5. Upload the ESP32 code

1. In the folder `firmware/esp32_bridge`, copy `secrets.example.h` and name the copy `secrets.h`.
2. Open `secrets.h` and fill in your network:
   ```cpp
   #define WIFI_SSID "your hotspot name"
   #define WIFI_PASS "your hotspot password"
   ```
   `secrets.h` is never uploaded to GitHub. Do not write the password in any other file.
3. Open `firmware/esp32_bridge/esp32_bridge.ino`.
4. **If the voltage divider and ACS712 are not wired yet**, change this line, otherwise the app may show false readings:
   ```cpp
   #define POWER_SENSOR_FITTED 0
   ```
5. In *Tools* choose the board **ESP32 Dev Module** and the ESP32's COM port.
6. Press **Upload**. If it stays on "Connecting...", hold the **BOOT** button until it continues.
7. Turn on the hotspot. Open the Serial Monitor at **115200** and press the ESP32's reset (EN) button. You should see something like:
   ```
   Joining Wi-Fi...
   Wi-Fi OK. In the app use:  ws://192.168.43.60:8081   (or ws://solmate.local:8081)
   power sensor off | STM32 alive | el 5.0 | apps 0
   ```
8. **Write the address down.** Here it is `192.168.43.60`; yours will be different.

If you see `STM32 SILENT`, check the two signal wires, GND and the STM32's power.

> The STM32 and ESP32 codes belong together. When you upload a new version of one, upload the other from the same folder too.

**No Wi-Fi?** After 20 seconds the ESP32 opens its own network, **SolMate**, password `solmate123`. Connect the phone to it and use the address `192.168.4.1`. The phone has no internet on that network, so the map and the forecast will not load.

---

## Part 6. Put the app on the phone

There are two ways. Prepare both, so that you have a backup.

### Way A: GitHub Pages (main way)

You can install the app, and phone GPS works.

1. The new version must be published first. The website keeps showing the old version 1.0 until the changes are committed and pushed to GitHub.
2. On the phone open Chrome and go to `https://ishtiiyaka.github.io/solmate_app/`.
3. Go to **Settings > About and data**. It must say **v1.1.1**. If it shows an older version, close all tabs of the app and open it again.
4. Install it: Chrome menu (three dots) > **Add to Home screen** or **Install app**.
5. Open it once with internet. After that it also opens offline.

### Way B: from the laptop (backup)

1. If `start.bat` is running, close it. That is the simulator and it uses the same port.
2. Connect the laptop to the **same** Wi-Fi or hotspot as the phone.
3. Double-click `serve.bat`. If Windows Firewall asks, allow access.
4. The window shows the laptop's IPv4 address. On the phone open `http://<that address>:8000`.

With way B the phone's GPS does not work and the app cannot be installed. You can still type the location by hand.

Way A and way B keep separate settings, so enter the ESP32 address in both.

---

## Part 7. Connect the app to the tracker

**Keep the motor supply off for this part.**

1. Connect the phone to the same Wi-Fi or hotspot as the ESP32.
2. Power the STM32 and the ESP32.
3. In the app open **Settings > Connection**.
4. Type the address in **ESP32 address**, for example `192.168.43.60`. The app adds the rest.
5. **Use local connection when available** must be ticked. Leave the three cloud fields empty.
6. Press **Save and reconnect**.
7. If Chrome asks whether the site may access devices on your local network, press **Allow**.
8. Open the **Live** tab and check:

| Field | Must show |
|---|---|
| Local | Connected |
| Device | Online |
| Azimuth | M1 locked |
| Elevation | -- (until the start point is set) |
| SIM badge at the top | **Must not be there.** If it is, you are connected to the simulator |

**Test the link:** Settings > Diagnostics and link test > **Test local link**. It sends 20 messages and shows the delay and the losses. **Export results CSV** gives you a table for your report.

The hotspot can give the ESP32 a new address. If the app cannot connect, look at the ESP32 Serial Monitor again.

---

## Part 8. First movement and calibration

Do this once, slowly, with nobody touching the tracker.

### 8.1 Check the motor and the direction

1. With the motor supply **off**, move M2 by hand to about the middle if it can be moved.
2. Switch the motor supply **on**. The motor should hold its position.
3. In the app open **Control** and scroll to **Start point**. It must say **M2, elevation**.
4. Tick *I can see the rail and reach the motor power switch*.
5. Hold **Down** for one second, then let go. The motor must stop when you let go.

| What happens | What to do |
|---|---|
| The panel tilts toward the horizon | Correct, continue |
| The panel tilts up | Set `M2_INVERT` to `true` in the STM32 code and upload again |
| The other motor moves | The driver wires are swapped. Check Part 3 |
| Nothing moves | See Part 13 |

### 8.2 Set the start point

1. Hold **Down** until M2 is about **5 mm before** its lower end. Watch it: this jog ignores the travel limits. It is slow on purpose (0.5 mm/s, so 100 mm takes over 3 minutes). To save time, move the axis near the lower end by hand first, with the motor supply off, if it can be moved.
2. Press **Set start point**, then **Set**.
3. The panel now shows *Set. Position 0 mm of 200 mm*, and the other controls become active.

### 8.3 Test the E-STOP

1. Set **Elevation** to 10° and press **Go to position**.
2. Press **E-STOP** while it moves. The motor must stop at once.
3. Press **Reset** in the red banner.

Do not continue until this works.

### 8.4 Set the far end

**Do this before any long move.** Until then the code assumes 200 mm of travel. If your axis is shorter, it would hit its end.

1. In the **Jog** panel hold the **up** arrow and watch the axis the whole time. Let go about 20 mm before the upper end.
2. In the **Start point** panel hold **Up** for the last part, to about 5 mm before the end. This jog is slow (0.5 mm/s) and also goes past 200 mm if your axis is longer.
3. Press **Set far end (once)**, then **Set**.
4. The ESP32 remembers this travel, also after a power cut.

### 8.5 Tell the app the real angles

The code assumes 5° at the start point and 85° at the far end. Measure yours.

1. At the start point, measure the elevation the panel faces. A panel lying flat faces 90°. A panel standing upright faces 0°. So **elevation = 90° minus the tilt from flat**.
2. Do the same at the far end.
3. In **Settings > Travel limits (degrees)** type them in **Elevation min** and **Elevation max**.
4. Press **Publish to device** under *Sync with device*. It must say *Applied by device*.
5. Check it: go to 45° and measure the panel. Write the difference down for your report.

If your mechanism uses a linear actuator, the angle may not change evenly with the millimetres. Then the two ends are exact and the middle can be a little off. Measure it at 3 to 5 angles so that you know the error.

### 8.6 Find a safe motor speed

In **Control > Motor speed** try these steps. After each one, move from one end to the other.

| Pulses/s | Motor rpm | Axis speed | Full 200 mm travel |
|---|---|---|---|
| 300 | 5.6 | 0.5 mm/s | about 6 min 30 s |
| 600 (default) | 11.3 | 1.0 mm/s | about 3 min 15 s |
| 900 | 16.9 | 1.5 mm/s | about 2 min 10 s |
| 1200 | 22.5 | 2.1 mm/s | about 1 min 40 s |
| 1500 (limit) | 28.1 | 2.6 mm/s | about 1 min 20 s |

If the motor buzzes, skips or stalls, go back one step. After a skip the angle is wrong, so set the start point again. The speed is remembered.

---

## Part 9. Location and time

**Location**

1. Use the https address of the app (way A). Turn on the phone's location. Go outdoors or near a window.
2. Open **Live**, scroll to **Location** and press **Use my location**. Allow the permission.
3. Wait up to 20 seconds. The text shows the coordinates and *within ... m*. Under 50 m is good.
4. If the app is connected, it sends the location to the tracker by itself, and the ESP32 remembers it.

Without GPS, type the latitude and longitude in **Settings > Location and time** and press **Publish to device**. You can read them in Google Maps by holding your finger on the place.

**Time**

You do not need to do anything. The phone sends its clock when it connects and every 10 minutes. Keep the phone on automatic date and time.

**Check it:** in **Control > Sun simulation** the line must show *Real time* with the correct time and the sun elevation. Compare it with any sun-position website.

---

## Part 10. Every control explained

### Manual mode

| Control | What it does |
|---|---|
| **Jog** up / down arrows (El) | Moves while you hold. Stops when you let go, or if the connection drops |
| **STOP** | Normal stop, slows down smoothly |
| **Go to angle** | Set the Elevation slider, press **Go to position**. Moves of more than 20° ask you to confirm |
| **Use current** | Puts the sliders at the present angle |
| **Go to a time of day** | Choose a date and time, press **Move to that sun position**. The panel goes where the sun is at that time |
| **Saved positions** | Give the slider position a name and use it again later |

The azimuth buttons and slider are grey because M1 is locked.

### Auto mode

Follows the **real** sun now. At night it parks at the start point. So in an evening demo, Auto alone shows nothing. Use the sun simulation.

### Sun simulation

Plays a day faster. The motor movement is real; only the clock used for the sun is simulated.

1. Choose a **date** and a **start time** after sunrise.
2. Choose the speed: 1x, 10x, 20x, 30x, 60x or 120x.
3. Press **Start** and confirm. The tracker first goes to the start position, then the day begins to play.
4. You can change the speed or press **Pause** while it runs.
5. Press **Back to real time** at the end.

Sunrise to sunset in Lahore:

| Date | Highest sun | 20x | 30x | 60x | 120x |
|---|---|---|---|---|---|
| 30 December | 35° | 30 min | 20 min | 10 min | 5 min |
| 20 March | 58° | 36 min | 24 min | 12 min | 6 min |
| 21 June | 82° | 42 min | 28 min | 14 min | 7 min |

**21 June shows the largest movement**, almost the full range of M2. For 120x use a motor speed of at least 900 pulses/s, so that the motor keeps up.

### Safety controls

| Control | What it does | How to continue |
|---|---|---|
| **E-STOP** | Stops the pulses at once and blocks every movement | **Reset** in the red banner |
| **Stow** | Goes to the start point and stays there | **Resume**. This starts **Auto**. For manual control press **Manual** instead |

### What the Live tab shows

| Field | Meaning in Demo 1 |
|---|---|
| Solar output, voltage, current | Real, once the sensor of Part 12 is fitted. Before that: `--` |
| Elevation | The angle counted from the motor pulses |
| Fixed panel, irradiance, wind, water | 0 and "not fitted" |

Cleaning is switched off. Temperature and IMU were removed.

---

## Part 11. Demo day

### The evening before

- [ ] Run the complete demo once from start to end
- [ ] Charge the phone and the laptop
- [ ] Check that way A **and** way B open on the phone
- [ ] Record a video of the working tracker as a last backup
- [ ] Pack: both USB cables, spare jumper wires, screwdriver, multimeter, tape
- [ ] Use your own hotspot at the demo. University Wi-Fi often blocks devices from talking to each other

### Set up (allow 20 minutes)

1. Motor supply **off**. Turn on the hotspot.
2. Power the STM32 and the ESP32. Wait for `Wi-Fi OK` and `STM32 alive`.
3. Open the app. Live must show **Connected** and **Online**, without the SIM badge.
4. If you are in a new place, press **Use my location**.
5. Motor supply **on**.
6. **Control > Start point:** go to the lower end and press **Set start point**.
7. Test one small move and one E-STOP. Press Reset.
8. Set the motor speed you found in Part 8.6.

Do not press the STM32's reset button after this. It would lose the start point.

### Demo script (about 8 minutes)

The times fit a motor speed of 1200 to 1500 pulses/s. With 600, a 40° move takes over 1.5 minutes: use smaller moves, for example 5° to 20°. If your Elevation max is below 82°, use 20 March instead of 21 June.

| Time | Do | Say |
|---|---|---|
| 0:00 | Show the hardware and the app | "The phone talks to the ESP32 over Wi-Fi. The ESP32 talks to the STM32, which calculates the sun position and drives the motor." |
| 1:00 | Live tab: connection, location, time | "The location comes from the phone's GPS and the clock from the phone." |
| 1:45 | Jog up and down | "It moves only while I hold the button. If the connection drops, it stops by itself." |
| 2:30 | Go to angle: 45° | "The controller counts the pulses to reach the angle." |
| 3:15 | Go to a time of day: 21 June, 12:00 | "It calculates the sun position for that moment and goes there." |
| 4:15 | Simulation: 21 June, 12:00, 120x. It starts at once, because the panel is already there | "The movement is real. Only the clock is 120 times faster." |
| 6:30 | E-STOP while it moves, then Reset, then **Back to real time** | "The motor stops at once and nothing moves until I reset it." |
| 7:00 | Charts tab, Sun path | "Here is the sun's path and the tracker's angle against it." |
| 7:30 | Limits and next steps | "The azimuth motor, the angle sensor, limit switches and self-cleaning come next." |

**Be exact about what is real.** Real: motor movement, sun calculation, location, time, and power if the sensor is fitted. Simulated: the clock during the sun simulation. Not fitted: wind, water, irradiance, cleaning.

### If something fails during the demo

| Problem | Quick action |
|---|---|
| Something moves wrongly | E-STOP. If it does not stop, switch the motor supply off |
| The app lost the connection | Check the hotspot, reopen the app |
| It will not connect at all | Way B with `serve.bat` |
| The start point was lost | Go to the lower end, press **Set start point**. The jog is slow, so talk about the design meanwhile |
| The motor does not work | Show the video and explain the live app |

### Afterwards

Press **Stow** and wait until it stops. Then switch off the motor supply, then the boards. The panel is now at the start point, so the next set-up is quick.

---

## Part 12. Add the power sensor

**Cover the panel or disconnect it while wiring.**

| From | To |
|---|---|
| Panel + | ACS712 IP+ |
| ACS712 IP- | Load + |
| Load - | Panel - |
| Panel + (before the ACS712) | 150 kΩ, then the **voltage point** |
| Voltage point | ESP32 GPIO34, and 10 kΩ to GND, and 100 nF to GND |
| ACS712 VCC / GND | ESP32 5V (VIN) / GND |
| ACS712 OUT | 10 kΩ, then the **current point** |
| Current point | ESP32 GPIO35, and 20 kΩ to GND, and 100 nF to GND |
| Panel - | ESP32 GND |

Use thick wire (4 mm²) for the panel current. **Never connect the panel directly to an ESP32 pin.** The divider is meant for panels up to about 45 V open circuit; check the label.

1. Before you connect GPIO34 and GPIO35, measure both points with a multimeter. Both must be **below 3.1 V**.
2. Set `POWER_SENSOR_FITTED` to `1` and upload the ESP32 code.
3. With **no current flowing**, type `ZERO` in the ESP32 Serial Monitor.
4. Measure the panel voltage with the multimeter and type it, for example `CALV 36.5`.
5. With the load running, measure the current and type it, for example `CALI 4.2`.
6. If the current is negative, type `INVI`.

All values are remembered. `SHOW` prints them and `RESETCAL` clears them. Above 20 A the app shows an alert, but nothing is switched off.

---

## Part 13. Fix problems

### Upload

| Problem | Fix |
|---|---|
| STM32: programmer not found | Install STM32CubeProgrammer, restart the Arduino IDE |
| STM32: no target found | Use the ST-LINK USB socket and a data cable, not a charging cable |
| ESP32: `secrets.h: No such file` | Part 5, step 1. Check that it is not named `secrets.h.txt` |
| ESP32: `WebSocketsServer.h: No such file` | Install the WebSockets library by Markus Sattler |
| ESP32: stays on "Connecting..." | Hold BOOT. Disconnect other wires if needed |
| Any other error | Copy the first red lines. The code passed tests on a PC, but it has not yet been compiled with the Arduino tools or run on the real boards |

### Connection

| You see | Fix |
|---|---|
| Local: Disconnected | Same network on both? Is the address still the same? Is the hotspot 2.4 GHz? |
| Local: Blocked | Type a local address such as `192.168.43.60`. Use Chrome on Android. Otherwise way B |
| You pressed Block in Chrome | Tap the icon left of the address > Permissions, allow local network, reload |
| The motor board (STM32) does not answer | STM32 power, GND, GPIO17 to D0, GPIO16 to D1, and upload both codes from the same folder |
| Laptop address does not open on the phone | Windows Firewall, same network, `serve.bat` still running |
| The SIM badge is showing | Close `start.bat`, enter the ESP32 address again |
| No position from GPS | Use the https address, turn on precise location, go outdoors |

### Motor

| You see | Fix |
|---|---|
| "Set the start point first" | Normal after a power-up. Part 8.2 |
| The app says it moves, the motor does not | Motor supply, PUL and DIR wires, driver light |
| The driver is on but the motor ignores the pulses | Some DM542 versions need 5 V signals, and the STM32 gives 3.3 V. Use a level shifter |
| Motor vibrates but does not turn | One coil is wired wrongly, or the driver current is too low |
| It skips at high speed | Lower the motor speed, set the start point again |
| Wrong direction | `M2_INVERT` |
| The distance is wrong, for example half | The driver is not set to 3200 pulses per revolution |
| The angle differs from the panel | Part 8.5. After a slip: set the start point again |
| "Outside the travel limits" | The angle is not between Elevation min and max |
| "That is outside the tracker's elevation range" | The sun is lower than 5° at that time. Choose a later time |
| Auto does nothing | At night it parks. Use the sun simulation |

### Useful commands in the Serial Monitor

| STM32 | Does | ESP32 | Does |
|---|---|---|---|
| `STATUS` | Time, sun, both motors | `SHOW` | All settings |
| `P` | Position of both motors | `RAW` | Sensor pin voltages |
| `S` | Stop | `ZERO` | Current sensor zero |
| `ESTOP 1` / `ESTOP 0` | E-stop on / off | `STM STATUS` | Sends `STATUS` to the STM32 |
| `M2 JOGS 1` | Small move up | `STM S` | Stops the motor |
| `M2 Z` | Set the start point here | | |

---

## Part 14. Questions the examiners may ask

**How do you know the sun's position?** The STM32 calculates it with the SolTrack algorithm from the date, time, latitude and longitude. It does not need a light sensor, so clouds do not confuse it. The app calculates it separately with another method, and in our test both agreed within about 0.2°.

**How accurate is the angle?** One motor pulse is about 0.0007°. The tracker moves again when it is 0.5 mm, about 0.2°, away from the target. The real accuracy depends on the mechanics and on how well the start point is set. Say the error you measured in Part 8.5.

**What happens if the motor slips?** The controller does not notice, because it is open loop. The next step is an angle sensor and limit switches.

**What happens if the Wi-Fi fails?** A jog stops within about 0.6 seconds. Auto tracking continues, because the STM32 calculates the sun by itself.

**What happens if the STM32 stops answering?** The app shows a fault and hides the angle. A command is shown as accepted only after the STM32 itself has confirmed it.

**Why two boards?** The STM32 does the exact pulse timing without interruption. The ESP32 handles the Wi-Fi.

**Why only one motor?** Elevation is shown in Demo 1. The software for azimuth is ready but locked until that axis works. With elevation only, the panel follows the height of the sun but not its direction.

**Why 1500 pulses/s?** It is the chosen safe limit, about 28 rpm. The sun moves at most about 13° of elevation per hour, so real tracking needs far less.

**Is the simulation fake?** The clock is simulated. The sun calculation, the commands and the motor movement are the same as in real tracking.

---

## Using M1 later

1. Wire the M1 driver as in Part 3.
2. In the STM32 code set `M1_ENABLED` to `1` and upload. The app unlocks the azimuth by itself.
3. With both motors on, the **Start point** panel is for M1. Set the start point of M2 by typing `M2 Z` in the STM32 Serial Monitor after each power-up.

## Testing without hardware

`start.bat` starts a simulator and opens the app with it. The app then shows the **SIM** badge. Never use it in the demo as if it were the real tracker.

The message format between the app and the ESP32 is described in [TOPICS.md](TOPICS.md).
