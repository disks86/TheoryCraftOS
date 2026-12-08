# Valve hardware

The Steam Controller (2015 and 2026), the Steam Deck (LCD "Jupiter" and OLED "Galileo"), the Steam Machine's controller receiver, and
SteamVR hardware (Valve Index, the Lighthouse receivers, Watchman dongles, base stations). Each section covers one part. The last
section lists what is not supported and why.

Valve's USB vendor id is `0x28DE`. `src/Hardware/Platform/Valve/ValvePlatform.hpp` names every part (`valve::find_part`).

## Controllers

`src/Hardware/GameController/Valve/` drives every Valve controller. The protocol facts come from Linux `drivers/hid/hid-steam.c`
(including its 2026 "Ibex" support) and SDL's `hidapi_steam.c`, `hidapi_steamdeck.c` and `hidapi_steam_triton.c`, read at the source.

| Product id | Device | Path |
| --- | --- | --- |
| `1102` | Steam Controller (2015), wired | USB, `UsbSteamController` |
| `1142` | Steam Controller wireless receiver (four controllers on interfaces 1 to 4) | USB, `UsbSteamController` per interface |
| `1105`, `1106` | Steam Controller (2015) with its Bluetooth LE firmware | HID over GATT, `BluetoothGamepad` (`Kind::Steam`) |
| `1205` | Steam Deck's built-in controller | USB (internal), `UsbSteamController` |
| `1302` | Steam Controller (2026), wired | USB, `UsbSteamController` |
| `1303` | Steam Controller (2026) over Bluetooth LE | HID over GATT, `BluetoothGamepad` (`Kind::SteamIbex`) |
| `1304` | Steam Controller (2026) "Puck" receiver (interfaces 2 to 5; interface 6 is the pogo-pin charger link and is left alone) | USB, `UsbSteamController` per interface |
| `1305` | The receiver built into the Steam Machine | USB, `UsbSteamController` per interface |

| File | What it does |
| --- | --- |
| `SteamProtocol.hpp/.cpp` | Every id, message, setting and bit. Decoders for the 2015 state report (`01 00 01 3C`), the Deck's (`01 00 09 40`), the 2026 controller's reports `0x42`/`0x45`/`0x47` (state), `0x43` (battery) and `0x79` (wireless), and the 2015 controller's segmented BLE messages (`BleReassembler`, `decode_ble`). Encoders for the feature-report commands (settings, lizard mode, haptic pulses, the Deck's rumble `0xEB`, the 2026 controller's output reports `0x80` rumble and `0x81` pulse). The button mapping to `gamepad::State`. |
| `UsbSteamController.hpp/.cpp` | The USB driver (an `IGameController`). It finds the controller's interface by its report descriptor (the one with a Feature item), reads the serial number, follows a receiver's connect and disconnect events, resends the motors while they run, and keeps lizard mode off while a program uses the controller. |

### Lizard mode

Valve's firmware drives a keyboard and a mouse of its own ("lizard mode": the right trackpad moves the pointer, the triggers click),
on separate USB interfaces. The keyboard and mouse drivers take those interfaces as usual, so a Steam Controller works as a mouse on
the desktop. `GameControllerService::claims_interface` gives the controller interface to the Steam driver only (`SystemInput` skips
it). The game controller service marks a pad *in use* while a program has read it in the last two seconds
(`IGameController::set_in_use`). The Steam drivers turn lizard mode off while the pad is in use, so a game does not also get mouse
clicks, and turn it back on afterwards. The Deck and the 2026 controller turn lizard mode back on by themselves unless they are told
again. Their watchdog is switched off with the same command, and the driver repeats it every three seconds anyway.

### Rumble

The Deck has two motors (`0xEB`, resent every 48 ms while they run). The 2026 controller has two motors (output report `0x80`, resent
every 48 ms). The 2015 controller has only the trackpads' haptic actuators. A "motor" there is a train of pulses: 125 Hz on the left
pad for the low-frequency motor and 250 Hz on the right for the high-frequency one. The pulse length follows the strength
(`steam::encode_rumble_train`).

### Bluetooth LE

The 2015 controller's BLE firmware sends its state as segmented input report `0x03` (20 bytes each: a header with the segment number and
"last" bit, then 18 bytes). The messages carry only the parts that changed (a mask in the first two bytes). Commands go the other way
as segmented feature report `0x03`. `GattPadLink` queues feature-report writes in order and writes them with a response, so the
segments arrive in sequence. Classic Bluetooth HID (HIDP) has no SET_REPORT path yet and returns false, but none of Valve's
controllers use classic Bluetooth.

## Steam Deck

### Identification

The Deck's SMBIOS says system manufacturer `Valve` and product `Jupiter` (LCD) or `Galileo` (OLED). `valve::identify` returns the
model, the APU and the panel. The boot log prints it after the SMBIOS line.

Both panels are 800x1280 portrait panels mounted on their side (Linux's `DRM_MODE_PANEL_ORIENTATION_RIGHT_UP`). The firmware's
framebuffer (GOP) is already turned to 1280x800 landscape, so the desktop is the right way up on the firmware framebuffer. A display
driver that sets its own mode has to rotate the picture. The kernel tells the monitors so after reading SMBIOS
(`SystemMonitors::set_panel_orientation(Rotate90, 800, 1280)`), and the built-in panel is turned whenever it runs at 800x1280. See
[Display.md](Display.md#rotation). The lowest backlight level
that the panel still shows is 1, as in Linux.

### Platform device (VLV0100)

`src/Hardware/Platform/Valve/SteamDeckAcpi.hpp/.cpp` drives Valve's ACPI device `VLV0100`. Its AML methods reach the embedded
controller, so the driver only calls them through the AML interpreter. The method names and meanings come from Linux's
`drivers/platform/x86/steamdeck.c` and the `steamdeck-hwmon` driver.

| Method | Meaning | API |
| --- | --- | --- |
| `FANR` | fan speed (rpm) | `fan_rpm(0)` (hardware monitor) |
| `FSSR` / `FANS(rpm)` | the fan's target speed, 0 to 7300 | `fan_target_rpm`, `set_fan_target_rpm` |
| `FANC` | 1 while the fan works | `fan_fault` |
| `BATT` | battery temperature (°C) | `temperature_millicelsius(0)` (hardware monitor) |
| `PDVL` / `PDAM` | USB-C power delivery voltage (mV) and current (mA) | `voltage_millivolts(0)`, `usb_c_current_milliamps` |
| `FCBL` / `SFBL(%)` | the battery charge limit | `charge_limit_percent`, `set_charge_limit_percent` |
| `GCHR` / `CHGR(%)` | the charge rate | `charge_rate_percent`, `set_charge_rate_percent` |
| `CHBV(%)` | power LED brightness | `set_led_brightness_percent` |
| `GLDM` / `SLDM(n)` | LED brightness multiplier | `led_multiplier`, `set_led_multiplier` |
| `PDCS` | USB-C status: bit 0 attached, bit 3 data host | `usb_c_status` |
| `PDFW`, `BOID` | PD controller firmware version, board id | `pd_firmware_version`, `board_id` |
| `SCBP(on)` | power to the controller board | `set_controller_power` |

A method that the firmware lacks (older BIOSes have neither the LED multiplier nor the charge rate) reads as an empty `Optional`, and a
write to it fails. At boot, `main.cpp` finds the device, registers it with the hardware monitor as the embedded controller's sensors
(unless a Chrome EC already did), and listens for its notification `0x80` (the USB-C port changed, `usb_c_changes()`).

## SteamVR: Valve Index, Vive and Lighthouse

`src/Hardware/VirtualReality/` holds the VR devices: `IVrDevice` (a tracked device's IMU, its Lighthouse pulse count, a controller's
inputs and haptics), `VrTypes.hpp` (the readings in SI units, the controller state) and `VrDeviceService` (USB scan, a 2 ms polling
thread, hot-plug, one mutex). The wire formats come from Monado (`src/xrt/drivers/vive`) and libsurvive (`driver_vive.c`), read at
the source. Base-station power comes from lighthouse-v2-manager and lighthouse_pm.

| Product id | Device | Driver |
| --- | --- | --- |
| `28DE:2000` | Vive "Lighthouse FPGA RX": interface 0 IMU, interface 1 photodiode pulses | `UsbLighthouseHeadset` |
| `28DE:2300` | Vive Pro and Index sensor device ("Index HMD"; the 2018 tracker also uses this id, and its configuration says which it is) | `UsbLighthouseHeadset` |
| `28DE:2101` | Watchman dongle (Vive wand, trackers) | `UsbWatchmanDongle` |
| `28DE:2102` | Watchman dongle of the Index controllers' generation | `UsbWatchmanDongle` |

| File | What it does |
| --- | --- |
| `Valve/LighthouseProtocol.hpp/.cpp` | IMU report `0x20` (three samples, the round-robin sequencer), ranges (feature `0x01`), firmware (`0x05`), the configuration (features `0x10`/`0x11`: zlib parts, then JSON with the model, serial and IMU calibration, read by a strict bounded parser), pulses `0x25` (Lighthouse 1.0) and `0x27` (2.0), the Vive mainboard's status `0x03` and power command, Watchman messages `0x23`/`0x24`/`0x26` for both generations (buttons, trigger, trackpad or thumbstick, Index finger curls and force, battery, IMU), the haptic command (`FF 8F`), and the Lighthouse 2.0 base stations' BLE power service. |
| `Valve/UsbLighthouse.hpp/.cpp` | The USB drivers. A headset's sensor device is described at start, then its sensor reports are turned on (`04 00`, `07 02`). A dongle is described when its controller first talks: the dongle answers feature reports only while a device is paired and on. |

The readings are calibrated (range × factory scale − bias) but stay in the IMU's own axes. Pose tracking (fusing the IMU with the
Lighthouse pulses) belongs to a solver above the drivers and is not part of this work.

## Headsets on the display side

A VR headset's display must not become part of the desktop. `src/Hardware/Monitor/Edid.cpp` sets `EdidInfo::non_desktop` from
Microsoft's HMD vendor-specific data block (OUI `5C 12 CA`), from a DisplayID 2.0 extension whose primary use is a head-mounted
display, and from a list of known headsets (`edid_is_known_headset`: Valve `VLV` 0x91A8 and 0x91B0 to 0x91BE, HTC, Oculus, Windows
Mixed Reality, Sony, Sensics, OSVR, AUO panels). This is the same list that Linux's `drm_edid.c` uses. `SystemMonitors` leaves
headsets out of the layout, including when they are hot-plugged.

## Gaps

- **Steam Machine (2026) and Steam Frame identification.** Valve has not published the SMBIOS names or PCI ids of either machine, and no
  primary source gives them. A Valve machine that is not a Deck is the `Unknown` model. On the Steam Machine, its built-in controller
  receiver (`28DE:1305`) is supported.
- **Screen rotation on real hardware.** The panel is turned in software (see [Display.md](Display.md#rotation)), which is tested in QEMU
  with a forced rotation. It has not been run on a Deck with a display driver that sets the 800x1280 mode, and the Deck's touchscreen has not
  been checked against the turned panel.
- **Deck audio** (AMD ACP with the NAU8821 codec and the CS35L41 amplifiers) is not driven.
- **Classic Bluetooth HID SET_REPORT** (feature-report writes over HIDP) is not implemented. No Valve controller needs it.
- **External USB hubs.** The USB host controllers here address devices on root ports only. The Valve Index connects through a USB hub
  inside the headset, so its parts (the Lighthouse receiver, the Watchman dongles, the camera and the audio device) are reached only
  once hub support exists. A Watchman dongle or a controller plugged straight into a root port works.
- **Wired VR devices.** The Vive wand on its cable (`28DE:2012`) and the wired trackers (`28DE:2022`, and `28DE:2300` when it is a
  tracker) send their buttons in a report that no source read documents. Monado declares its layout but never uses it. They are
  listed in the parts catalogue but not driven.
- **Pose tracking.** No Lighthouse solver exists yet. The drivers deliver the calibrated IMU samples and count the pulses, but positions
  are not computed. The headset's display is excluded from the desktop, and nothing drives it as a VR display yet (no compositor or
  OpenXR runtime).
- **Base stations** are described (service, characteristics, power values), but there is no BLE client that switches them on and off.
- **Controller pairing and power-off** commands (`FF AD`, `9F`) come from libsurvive only, and their payloads are partly guessed, so
  they are not sent.
- Product ids marked "(unverified)" in `ValvePlatform.cpp` are taken from open-source drivers' tables without a second source.
