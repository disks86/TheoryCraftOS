# Smart cards

The smart-card stack has three layers in `src/SmartCard`, and the Remote Desktop redirection sits on top of them:

| Layer | Files | What it does |
| --- | --- | --- |
| Card protocols | `Atr.*`, `T1.*` | ISO 7816-3: the ATR, PPS, and the T=1 block protocol |
| Reader driver | `Ccid.*`, `ISmartCardReader.hpp` | USB CCID 1.1 readers, one `ISmartCardReader` per slot |
| Resource manager | `SmartCardManager.*`, `SmartCardTypes.hpp` | PC/SC: contexts, readers, sharing, transactions, events |
| Service | `SmartCardService.*` | finds CCID readers (at start-up and on hot-plug), polls for card events |
| RDP | `Network/RemoteDesktop/Rdp/RdpSmartCard.*` | MS-RDPESC: the readers offered to a remote computer |

The constants (return codes, protocols, share modes, dispositions, states, attributes, IOCTLs) use the Windows values, so they travel
unchanged through the RDP redirection and the Windows layer.

## Card protocols (ISO 7816-3)

- **ATR** (`parse_atr`): TS (direct and inverse convention), T0, and the interface bytes TA/TB/TC/TD of each level. It reads Fi/Di (TA1),
  the extra guard time (TC1), WI (TC2 for T=0), the specific or negotiable mode (TA2), IFSC, BWI/CWI and the EDC kind (TA/TB/TC of the
  first T=1 level), and the clock-stop and class indicators (T=15). It checks TCK whenever a protocol other than T=0 is offered. The
  historical bytes and the length limit of 33 bytes are checked too.
- **PPS** (`build_pps_request`, `check_pps_response`): PPS0, PPS1 and PCK. The response must echo the protocol. If it leaves out PPS1,
  the card keeps the default Fi/Di.
- **T=1** (`T1Protocol`): I-, R- and S-blocks with LRC or CRC (as pcsc-lite has it: reflected 0x8408, initial 0xFFFF, high byte first).
  - Chaining works in both directions within IFSC and IFSD, with the IFSD request at start-up.
  - The card can ask for WTX and IFS, and the host answers; WTX stretches the reader's time-out.
  - Error handling: R-blocks with error codes, up to three retries, RESYNCH and one retransmission of the whole APDU, then
    SCARD_E_COMM_DATA_LOST on an ABORT.

## CCID readers (USB CCID 1.1)

`find_ccid_function` and `parse_ccid_descriptor` read the class descriptor (54 bytes) from the configuration. They reject readers
that work at character level, readers that claim two exchange levels, and readers that offer no protocol.

`CcidDevice` owns the bulk and interrupt pipes and the message sequence numbers. It handles:
- time extensions (command status 2),
- stale replies, which it skips,
- failed transfers: the Abort class request, then PC_to_RDR_Abort.

NotifySlotChange messages on the interrupt endpoint drive `card_present()` and `card_events()`. A reader without an interrupt endpoint
gets GetSlotStatus instead. Each `CcidSlot` handles the rest:

- **Power**: it tries 1.8 V, then 3 V, then 5 V, as `bVoltageSupport` allows, and stops when the ATR's class indicator allows the voltage.
- **Parameters**: it sends the PPS itself only at TPDU level when the reader has neither automatic PPS nor automatic parameters, and only
  when TA1 can run within the reader's clock and data rate. Then it sends SetParameters (T=0 or T=1 structure) and reads them back with
  GetParameters. On T=1 it sends the IFSD request.
- **TPDU level**: T=1 runs on the host (`T1Protocol` through XfrBlock). On T=0, case 4S commands go out without Le, and an extended APDU
  is refused with SCARD_E_INVALID_PARAMETER. The 61xx and 6Cxx answers reach the caller, as Windows does.
- **Short and extended APDU level**: commands and responses longer than the message size travel in chained XfrBlocks
  (wLevelParameter 1, 3, 2 and 0x10). A short-APDU reader refuses extended APDUs.
- **Controls**: GET_FEATURE_REQUEST (PC/SC part 10) lists VERIFY_PIN_DIRECT, MODIFY_PIN_DIRECT and IFD_PIN_PROPERTIES for PIN-pad
  readers, plus CCID_ESCAPE. The PIN structures become PC_to_RDR_Secure messages and are checked against their lengths. Escape goes to
  PC_to_RDR_Escape. Any other code returns ERROR_INVALID_FUNCTION.
- **Eject**: PC_to_RDR_Mechanical, for readers that have the mechanism.

## The resource manager (PC/SC)

`SmartCardManager` follows the semantics of Windows' winscard. Every call returns an SCARD_* code.

- **Contexts**: user and system scopes, Cancel, and Release. Releasing a context closes its card handles and ends its waits.
- **Readers**:
  - The name is the reader's name plus an index.
  - Groups: SCard$DefaultReaders and SCard$AllReaders, plus groups added with introduce, forget, add-to and remove-from.
  - Aliases (IntroduceReader), and the device type id.
- **Card database**: card types by ATR and mask, provider ids and provider names, LocateCards by name or by ATR mask.
- **GetStatusChange**:
  - The state bits (CHANGED, UNKNOWN, UNAVAILABLE, EMPTY, PRESENT, ATRMATCH, EXCLUSIVE, INUSE, MUTE, UNPOWERED) come with the event
    count in the high word.
  - The `\\?PnP?\Notification` pseudo reader counts the readers.
  - It handles time-outs and infinite waits, and Cancel from another thread. `check_status_change` is the non-waiting form.
- **Connect / Reconnect / Disconnect**:
  - Share modes are exclusive, shared and direct. Direct needs no card, and with it only Control works.
  - Protocol negotiation honours the specific mode.
  - Dispositions: leave, reset, unpower, eject.
  - A reset through one handle gives SCARD_W_RESET_CARD on every other handle, and a removal gives SCARD_W_REMOVED_CARD, until each
    handle reconnects.
- **Transactions**: BeginTransaction waits while another handle holds the card; `try_begin_transaction` does not. Transmit outside a
  transaction takes one for the length of the call, so a card never sees two callers' APDUs interleaved.
- **Transmit, Control, attributes**:
  - Transmit carries the PCI.
  - Control handles GET_ATTRIBUTE, SET_ATTRIBUTE and GET_STATE; every other code goes to the reader.
  - GetAttrib covers the vendor, IFD, channel, protocol, clock, data-rate, ATR, current-parameter, friendly-name (A and W),
    device-unit, characteristics and power attributes.
  - SetAttrib takes SUPRESS_T1_IFS_REQUEST. Any other writable-looking attribute returns ERROR_NOT_SUPPORTED, as Windows does.
- **Cache**: ReadCache and WriteCache keyed by card identifier and name, with the freshness counter (SCARD_W_CACHE_ITEM_STALE) and a
  size limit (SCARD_W_CACHE_ITEM_TOO_BIG).

Locking: each reader has an I/O mutex for card exchanges, and the manager has one mutex for its tables, always taken in that order. Card
state fields are written with both mutexes held. Handle and context ids are 32-bit and never 0.

## The service

`SmartCardService` (set up in `main.cpp`):
- takes up every CCID function on the USB bus at start-up;
- watches the ports (`UsbPortWatcher`) for readers plugged in and pulled out;
- polls the manager every 200 ms on its thread, `smart-cards`.

`system_smart_cards()` returns the system's manager, which the Remote Desktop environment uses.

## Remote Desktop (MS-RDPESC)

See [RemoteDesktop.md](RemoteDesktop.md). `RdpSmartCard` answers every SCARD_IOCTL_* of MS-RDPESC 2.2.2:
- ANSI and Unicode variants;
- AccessStartedEvent and ReleaseStartedEvent;
- GetReaderIcon, which returns SCARD_E_FILE_NOT_FOUND because CCID readers bring no icon.

Decoding follows NDR's deferred-pointer order and checks every count against the IDL's `[range]`, every conformant count against its
size field, and every string against the bytes there are. A call that does not decode gets STATUS_INVALID_PARAMETER. An answer longer
than the server's output buffer gets STATUS_BUFFER_TOO_SMALL.

## Tests

- `tests/SmartCardTest.cpp` (`tests/run_host_tests.sh SmartCardTest`; it also runs under ThreadSanitizer):
  - ATRs and PPS, including truncation and bit flips;
  - T=1 against a fake card with injected faults (bad EDC, WTX, IFS change, mute exchanges, resync, a card that stays broken, garbage
    blocks);
  - CCID against a fake host controller: TPDU T=1 and T=0, short and extended APDU levels with chaining, notifications, time extensions,
    abort, the PIN pad, escape, eject, unplugging, and damaged descriptors and replies;
  - the manager from several threads: transactions never interleave, and status-change waiters run alongside.
- `tests/FakeSmartCard.hpp`: the fake applet (SELECT, echo, long answers, counter, command chaining, T=0 GET RESPONSE), the card side
  of T=1, and a fake reader.
- `tests/RdpChannelsTest.cpp` (`test_smart_cards`):
  - every IOCTL through rdpdr, including waits answered by poll, Cancel, transactions across two contexts, reset and removal codes,
    buffer sizes, and contexts and handles of this computer being out of reach;
  - more than a thousand damaged calls (cut short, bits flipped, each 4-byte field made huge).

## Not done

- **winscard.dll** for Windows programs is not built yet. `src/Windows/stubs/winscard.inc` still lists its exports as stubs. It needs a
  system call to the manager.
- **PKINIT** (smart-card sign-in to Kerberos and CredSSP's TSSmartCardCreds) and the PIV and GIDS card clients it would use are not
  written. A card can still be used on a remote sign-in screen through the redirection.
- **QEMU usb-ccid**: the reader alone was booted (`-device qemu-xhci,id=xhci -device usb-ccid,bus=xhci.0`): it is found and offered
  as one reader. A card in it was not tried, because QEMU's emulated card (`ccid-card-emulated`) needs an NSS certificate database made
  with certutil, and the host does not have it.
