# Laptop hotkeys

The best-selling laptops of the last few years (Dell Inspiron, XPS and Latitude; HP Pavilion, Envy, Spectre, EliteBook, ProBook, OMEN and
Victus; Lenovo ThinkPad, IdeaPad, Yoga and Legion; ASUS Zenbook, Vivobook, ExpertBook, ROG and TUF; and most Intel laptops and
convertibles of any maker) send some of their keys through the ACPI tables instead of the keyboard controller. On such a machine, the
brightness, microphone mute, sleep and tablet power buttons, and on some models the volume and media keys, do nothing unless the vendor's
interface is driven. `src/Hardware/Platform/Laptop/` drives these interfaces. Each driver follows its Linux counterpart in
`drivers/platform/x86/`, read from the current source.

| Driver | Machines | ACPI interface | Linux |
| --- | --- | --- | --- |
| `DellWmiHotkeys` (`Acpi/`) | Dell | WMI event 9DBB5994 | `dell/dell-wmi-base.c` |
| `HpWmiHotkeys` | HP | WMI event 95F24279, BIOS method 5FB7F034 | `hp/hp-wmi.c` |
| `ThinkPadHotkeys` | ThinkPad | HKEY (LEN0068, LEN0268, IBM0068): MHKV, MHKA, MHKM, MHKC, MHKP | `lenovo/thinkpad_acpi.c` |
| `IdeaPadHotkeys` | IdeaPad, Yoga, Legion | VPC2004: VPCR / VPCW | `lenovo/ideapad-laptop.c` |
| `AsusWmiHotkeys` | ASUS | WMI event 0B3CBB35, management method 97845ED0 | `asus-wmi.c`, `asus-nb-wmi.c` |
| `IntelHidEvents` | Intel laptops (any maker) | INT33D5 and successors: `_DSM` EEEC56B3 or HDMM, HDSM, HDEM, BTNL, HEBC, BTNC / BTNE | `intel/hid.c` |
| `IntelVirtualButtons` | Intel convertibles | INT33D6: VBDL | `intel/vbtn.c` |

`AcpiWmi` is the ACPI-WMI bus that the Dell, HP and ASUS drivers share. It parses `_WDG`, calls `WMxx` methods, reads event data
with `_WED`, and enables events with `WExx`. `LaptopHotkeys` finds every driver's device, listens to the ACPI notifications as one listener,
and logs which drivers it started. Their keys go to a `PlatformKeySink`. In `main.cpp`:

- Ordinary keys (brightness, volume, mute, media, the Windows key of a tablet, navigation keys from Intel's HID filter) go to a
  `LaptopKeyboard`. This keyboard joins the merged keyboard, so the keys reach the desktop and programs as a USB keyboard's media keys do.
- The power and sleep keys count as presses of the ACPI power and sleep buttons.
- The microphone mute key toggles the capture hub's master mute. Dell is the exception: its firmware mutes the microphone itself, so
  `DellWmiHotkeys` recognises the key and drops it.

## What is reported

Each driver follows Linux in what it drops:

- A key that the firmware also sends through the keyboard controller is dropped, so it does not arrive twice. Linux marks these
  `KE_IGNORE`, or puts them in thinkpad_acpi's reserved mask. On a ThinkPad these keys are left out of the firmware's mask, so the
  firmware keeps handling them.
- The brightness keys are dropped when the ACPI video extensions already report them.
- A key that has no use in this system is not reported. Examples are radio kill and WLAN keys, touchpad toggles, keyboard-light keys,
  vendor launcher keys, display-switch keys, rotation lock, and the tablet-mode and dock switches.

Acer has no driver. The keys of `acer-wmi.c` that mean something here (volume, media and brightness) are the ones Linux marks
`KE_IGNORE`, because the keyboard controller sends them too.

## Battery charge limits

`LaptopChargeLimit` (`src/Hardware/Platform/Laptop/LaptopChargeLimit.hpp`) stops charging before the battery is full, as Linux's
`thinkpad_acpi.c`, `ideapad-laptop.c` and `asus-wmi.c` do. The limit is kept in the system settings ("power" / "battery_charge_limit",
the same setting as the Framework EC's). It is given to the firmware again at every start, because some firmware forgets it on a power
cycle. The boot log shows the control that was found and what it is set to.

| Machines | How | Limit |
|---|---|---|
| ThinkPad (HKEY) | `BCSG` / `BCSS` stop threshold per battery (1 primary, 2 secondary when `BCTG` bit 9 says the batteries are addressed one by one). The value is read back, and read again after 500 ms if needed. A start threshold (`BCTG` / `BCCS`) at or above the new stop is set back to 0. | 20-100 % |
| IdeaPad, Yoga, Legion (VPC2004) | `GBMD` bit 5 reads conservation mode, `SBMC(3)` / `SBMC(5)` turn it on and off. Rapid charge (`SBMC(8)`) is turned off first, because the two cannot be on together. | On below 100 %. The firmware chooses the level (60-80 %). |
| ASUS (management WMI) | `DEVS(0x00120057, percent)` must answer 1. It is used only when `DSTS` (`DCTS` where the WMI `_UID` is "ASUSWMI") of RSOC has the presence bit. | 20-100 %. The firmware cannot be read back, so the last value set is reported. |

The 20 % floor is the system's own, the same as the Framework EC's.

The limit is changed in **Battery Settings**. It opens from the battery's icon in the taskbar (right of the VPN padlock, filled as far as
the battery is charged) and from the battery under **Batteries** in the computer manager's hardware tree. Both have the same menu
(Battery Settings, Properties), and the tree's Device menu has Battery Settings too. `SystemBattery` (`src/SystemBattery.hpp`) puts
the battery's charge and whichever charge limit the machine has behind `desktop::IBatterySettings`: the ThinkPad, IdeaPad and ASUS
ones above, the Framework EC's and the Steam Deck's (`src/Hardware/Battery/ChargeLimitControls.hpp`). The Steam Deck's kept limit is
now given back at start-up too.

## Not done

- **Hardware.** No driver has run on a real machine. Each one is checked only against firmware tables in `LaptopHotkeysTest`, which are
  written to behave as Linux expects the vendor's firmware to behave.
- **Unused keys.** The keys listed above as having no use are not reported. They need a component that acts on them, such as a radio
  kill switch, a touchpad toggle, a keyboard-backlight control or a tablet mode.
- **Other vendor features.** Fan and performance profiles, keyboard backlight, ThinkPad force-discharge / inhibit-charge, IdeaPad rapid
  charge as a setting of its own, and the IdeaPad WMI key GUIDs are not implemented.

- **Sleep.** Wakeup mode (the power button waking the machine from S0ix) does not apply, because these devices are not armed for sleep.

Tests: `LaptopHotkeysTest` covers each driver and each charge limit against a DSDT that acts like the vendor's firmware, `_WDG` parsing with every cut and every
bit flipped, and the keyboard. `AcpiEventsTest` covers the Dell decoder.
