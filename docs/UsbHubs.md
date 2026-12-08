# USB hubs

External USB hubs (class 0x09), USB 2.0 and SuperSpeed, work on every host controller: xHCI, EHCI, UHCI and OHCI. A device behind a hub
(or behind several) is enumerated like one on a root port and every class driver finds it without changes. The Valve Index headset, docks
and monitors with built-in hubs depend on this.

## How drivers see devices behind hubs

`IUsbHostController` names devices by a `port` number. The root ports come first (`0 .. root ports - 1`). After them come
`UsbHubTree::kMaxDevices` (64) more handles, one for each device behind a hub, hubs included. `port_count()` covers both ranges. So a
driver that walks `0 .. port_count()` and watches `port_generation()` (directly or through `UsbPortWatcher`) also sees devices plugged
into hubs, and sees them come and go. `port_info()` on a hub handle reports whether a device is there and how fast it is.
`UsbPortWatcher` tracks 128 ports per controller.

A hub is itself an ordinary enumerated device (on a root port or a hub handle). Class drivers skip it because of its class.

## The hub driver

`src/Hardware/Bus/Usb/Hub/UsbHubTree.*` is the hub class driver. Each controller owns one and reaches it through `IUsbHubHost`. It runs
on the bus's hot-plug thread (`IUsbBus::service_hotplug()` → `poll_hotplug()`), and at start-up from the controller's `initialize()`
(`settle()`), so devices behind hubs are there before the drivers first look.

- **Finding hubs.** Any handle whose generation moved and which holds a device of class 9, or a class-0 device whose first interface is
  class 9, is taken up. The driver selects the configuration. SuperSpeed hubs then get `SET_HUB_DEPTH`. The driver reads the hub
  descriptor (0x29 for USB 2.0, 0x2A for SuperSpeed) and, on a USB 3.1+ hub, the BOS descriptor's SuperSpeedPlus sublink speeds. It
  tells the controller the device is a hub and powers every port, then waits bPwrOn2PwrGood (at least 100 ms). It starts the status
  change interrupt pipe and looks at every port once. A hub without a usable pipe has its ports polled on every 4th poll instead.
- **Ports.** When the change bitmap flags a port, the driver reads GET_PORT_STATUS and acknowledges every change bit. On a new
  connection it waits until the connection has been stable for 100 ms. It then resets the port: a warm reset (BH_PORT_RESET) for a
  SuperSpeed link in SS.Inactive or compliance, or when a hot reset does not bring the link up. It waits 10 ms of reset recovery and
  reads the speed. USB 2.0 hubs report low, full or high speed. SuperSpeed hubs report SuperSpeed, or SuperSpeedPlus when the extended
  port status's Rx sublink id has the SuperSpeedPlus protocol. The device is then enumerated under a free handle. It gets three tries;
  after that it is left alone until it is plugged in again.
- **Removal.** Several conditions release the device and everything below it, deepest hubs first: a disconnect, a connect change, a
  port the hub disabled, a config error, or a link that fell to SS.Inactive. The same happens to everything behind a hub when the hub's
  own handle generation moves, for example when the hub was pulled from a root port.
- **Over-current.** A port that lost power to over-current is switched on again once the condition clears. Hub-wide over-current and
  local-power changes are acknowledged, and all ports are powered again.
- **Limits.** Five hubs deep, as USB allows: a sixth hub is enumerated but not used as a hub. 16 hubs and 64 devices behind hubs per
  controller. Ports above 15 on a USB 2.0 hub appear in the xHCI route string as 15, as the xHCI specification says. Hubs stay in their
  default single-TT setting.

## Where a device is: `UsbDeviceLocation`

For each device behind a hub, the driver works out the following and passes it to the controller's `enumerate_child()`:

- the parent hub handle and port, and the tier;
- the root port the chain starts at;
- the xHCI route string: 4 bits per tier, with the port of the hub on the root port in bits 3:0;
- the speed;
- for a low- or full-speed device behind a high-speed hub, the transaction translator. That is the nearest high-speed hub upstream and
  the port the chain leaves it by. A full-speed hub behind a high-speed one passes that translator on to its own devices.

## Per controller

- **xHCI.** The child's slot context gets the route string, the root port, and the translator hub's slot ID and port. Hubs get the Hub
  flag, the number of ports and, for a high-speed hub, the TT think time, through a slot-only Configure Endpoint command (Evaluate
  Context on xHCI 0.95).
- **EHCI.** High-speed devices behind hubs are addressed directly. Full- and low-speed ones use split transactions: every queue head
  names the translator's hub address and port. Control endpoints set the C flag. Interrupt endpoints get a start-split mask in
  micro-frame 0 and complete-splits in micro-frames 2–4. Root ports now notice devices plugged in and out. Queue heads are unlinked
  safely before they are freed: the async advance doorbell for the asynchronous schedule, and two frames of waiting for the periodic
  one.
- **UHCI and OHCI.** They handle full-speed hubs with full- and low-speed devices. The controller sends the preamble for a low-speed
  device behind a hub by itself, so nothing needs to be configured. Root ports now notice devices plugged in and out (the shared
  `LegacyHostController`).

## Tests

- `tests/run_host_tests.sh UsbHubTest`. It parses hub descriptors, port status and BOS descriptors, with every truncation and 20,000
  random bit flips each. With a fake controller and simulated hubs it checks: start-up enumeration of nested hubs; routes and
  translators; hot-plug through the pipe and through polling; a device swapped between two looks; failing devices and resets;
  over-current; SuperSpeed and SuperSpeedPlus; the five-hub limit; running out of handles; and a `UsbPortWatcher` seeing devices behind
  hubs.
- QEMU (`scripts/qemu-run.py`): `usb-hub` with a `usb-kbd` and a `usb-tablet` behind it, on `qemu-xhci`, `piix3-usb-uhci` and
  `pci-ohci`. Both devices are enumerated at boot under hub handles and taken over by `SystemInput`. While the system runs, a second
  keyboard is plugged into the hub through QMP (`device_add usb-kbd,bus=xhci.0,port=1.3`) and removed again (`Input: USB HID keyboard:
  added` / `removed`). Key presses on the keyboards behind the hub reach the guest: QEMU's `usb_xhci_xfer_success` trace shows 8-byte
  reports on their slots. Pulling the hub itself (`device_del` of the hub) releases everything behind it.

### Open gaps

- QEMU has no high-speed hub (`usb-hub` is full speed) and no SuperSpeed hub. So EHCI split transactions, the xHCI translator fields and
  SuperSpeed hubs have been checked only against the specifications and the host test's simulated hubs, not against hardware.
- Multi-TT hubs stay in single-TT mode (alternate setting 0). This is correct but gives up some full- and low-speed bandwidth on hubs
  that have a translator per port.
- Selective suspend, remote wake-up, U1/U2 link power management, port indicators and the hub's TT buffer clearing (CLEAR_TT_BUFFER
  after a stalled split transaction) are not used.
