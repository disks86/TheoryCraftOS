# Qualcomm Cloud AI 100 (AIC100, AIC080, AIC200): state of the driver unit

The unit `src/Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100` (manifest `Driver.unit`, prefix `QcomAic`, namespace `hardware::qcom_aic`,
built into the x86-64 kernel: the card is a PCIe function and only the x86-64 image binds PCI functions to units) is written from
[docs/Hardware/Qualcomm/CloudAi100.md](../../Qualcomm/CloudAi100.md) and its companions
[CloudAi100.Nnc.md](../../Qualcomm/CloudAi100.Nnc.md) and [CloudAi100.Metadata.md](../../Qualcomm/CloudAi100.Metadata.md). It is being written
in passes; this file is the hand-over between them. **It has never run on hardware**: there is no card here, and QEMU has no model of
the device. What exists is checked against host models written from the same document (section 7.2 of the contract).

State after pass 1: the bus layer (identification, PCI resources, register access rules), the MHI host layer (host-memory formats,
contexts and rings, power-up, READY and M0, event processing, channel start and transfers, doorbells, SoC reset, the card-left-in-SBL
recovery) and the first-stage image load (BHI for AIC100/AIC080, BHIe for AIC200) are implemented and tested against the MHI device
model.

State after pass 2: the boot-time services above MHI (Sahara image transfer and memory dump, boot log, boot and periodic timesync, RAS
reports), the NNC control wire format (header, CRC, every transaction the host builds or decodes, the MANAGE validation of 17) and the
control channel (request flow, receive path, bring-up with the version check and the CRC mode, device states) are implemented and tested
through the real MHI host layer against device models. Nothing is registered yet, and nothing is offered upward yet; the device object that
starts these services in order (C7, I1) is the next step.

State after pass 3: the data path (DBC queue memory, buffer objects, slicing into DBC requests, submission with the 16.5 fix, completion in
single-vector and polled mode, WAIT, statistics) and the MANAGE layer above the control channel (clients with partitions, passthrough,
DMA transfers with continuation and abort, activate with the wait for a DBC's previous owner, deactivate, TERMINATE on close, memory kept
after time-outs) are implemented and tested against the control, QSM and DMA Bridge models. Still nothing is registered; the device object
(C7, I1) and the NNC commands (D7) are next.

State after pass 4: the NNC commands above MANAGE (STATUS, LOAD/UNLOAD of networks and constants, ACTIVATE/DEACTIVATE with SS_UNDER_SSR
retried, activation state, resource and performance information, resource groups), long-running commands (WORK_IN_PROGRESS parked in
`QcomAicManage`, PROGRESS_CHECK as messages of their own) and subsystem restart (SSR events driving the DBC states, the crash-dump download
and its file) are implemented and tested. Still nothing is registered: the device object that starts the services in order and handles
SYS_ERR, reset and suspend (C7, G1, G2, I1, I3) is the next step.

State after pass 5: the unit is a driver. `QcomAicDevice` claims the function, maps the BARs, attaches the single MSI vector (or polls),
boots the card from PBL through the SBL image, Sahara and the EE events to ONLINE, starts each stage's protocols, recovers from SYS_ERR
(teardown and re-boot), from SoC resets that RAS or SSR requested and from a card left in SBL, stops in RDDM (collecting the MHI RAM dump
when given a size), suspends and resumes (D3hot/D0 with a full re-boot) and handles the PCI reset paths; `QcomAicRegistration.cpp`
registers it for the four device IDs. The compiled-network formats are read (QPC container, network ELF sections, raw metadata) and the
metadata's DMA list becomes DBC slices with the card addresses of 9.5. The MHI host layer is tested with real threads (TSan clean); since review pass 1 the data path too (QcomAicDataPathThreadTest).

State after pass 6: every checklist item is done or recorded as an open gap. The FlatBuffers metadata (`metadata_fb`, Metadata 4) is read
into the same record as the raw section, with the FlatBuffers verifier's rules and the runtime's `requiredFields` compatibility check, and
`parse_network_metadata` picks the section the way the runtime does. The `INeuralProcessingUnit` adapter (`QcomAicNpu`) is offered while the
card is ONLINE: it reports the card's NSPs and DDR from STATUS and passes every operation to the fallback unit, because the card computes
only networks compiled by Qualcomm's compiler (gap G-NPU). What remains is outside the unit: the integration requests R1 to R4, and a run on
a real card.

## Checklist

In bring-up order. `[x]` done and tested, `[ ]` remaining, `[gap]` recorded under Open gaps with its cause.

### A. Identification, bus resources, register access (doc 1, 4, 5, 6)
- [x] A1. Register, enumeration, channel-map, Sahara-command and transaction-type constants generated from section 5, 8.1, 8.4, 10.2.5 (`generate_tables.py` -> `QcomAicRegisters.hpp`); NNC constants, enumerations and structure layouts generated from the Nnc companion (`QcomAicNnc.hpp`).
- [x] A2. Family table (1.1, 1.2): device IDs, BAR masks, MHI/DBC BAR, controller name, SBL image, BHIe segment size, Sahara mode; channel set per family (8.1); image tables (8.3); kernel timeouts (6.5).
- [x] A3. PCI probe (4.1, 7.1 steps 1-2): BAR decode and sizing, memory-BAR mask equals the family's, MHI BAR at least 4 KiB, DBC BAR covers the 16 DBC windows, memory decoding and bus mastering on (and off again), DMA ownership claimed and released.
- [x] A4. MSI (4.2, 7.1 step 4): single-vector mode through `PciMsi` (MMC read, MME 0, the line's vector as data) with a line from `allocate_message_line()`, MSI switched off again when the line cannot be attached, re-programmed after resume, off at stop. The message address comes from an `IQcomAicMessageAddress` the owner gives (`QcomAicDevice::Options::msi`) until R2 lands; without one the device polls. The 17-vector mode is a gap (G-MSI17). QcomAicDeviceTest `test_msi`.
- [x] A5. Register access rules (5, 6.1, 16.1): every MHI read checked against all-ones (the DBC reads come with E4/E5); SOC_HW_VERSION never read (0x60110200 reported instead); QTimer read high, low, high (5.1) and converted to microseconds.
- [x] A6. SoC reset (6.3): SOC_RESET_REQ bit 0 then the read-back.

### B. MHI host layer (doc 7.2-7.6, 8.1-8.2, 6.2, 6.4)
- [x] B1. Host-memory formats (8.2): 44-byte channel, event and command contexts; 16-byte ring elements (TRE, commands, events) encoded and decoded; ring alignment to its own length (7.2 step 4); full rule; device pointer validation.
- [x] B2. Host structures (7.2): 128-entry channel context array with `chtype`/`erindex`/DISABLED for the family's channels, one 32-element event ring and its context, a 128-element command ring and its context.
- [x] B3. Power-up (7.3): INTVEC 0, environment check (PBL, PTHRU, EDL, AMSS; SBL is the 7.9 case), SYS_ERR reset with the RESET poll and INTVEC rewrite.
- [x] B4. READY and M0 (7.5): RESET and READY polls (25 ms interval, 2000 ms timeout), CHDBOFF/ERDBOFF range checks, context base registers, the four window registers in order, MHICFG NER/NHWER read-modify-writes, event ring handed to the device, M0 request, the STATE_CHANGE M0 doorbell round (wake doorbell around it).
- [x] B5. Event processing (8.2): STATE_CHANGE, CMD_COMPLETION, EE_EVENT, TX_EVENT (with DB_MODE/OOB re-ring), every device pointer validated, elements given back and the event doorbell rung.
- [x] B6. Channels (7.6, 10.1): START (and STOP, RESET) through the command ring with completion wait; transfer rings with CHAIN/IEOT, receive buffers with IEOT, free-element check before queueing a message, completion per element with byte counts and codes.
- [x] B7. Doorbells (6.2): 64-bit values written high word then low word; wake doorbell in channel 127's slot.
- [x] B8. Card left in SBL (7.9, 16.2): SoC reset, EXECENV polled every second for PBL up to 25 s, power-up again.

### C. Boot (doc 7.4, 7.7, 8.3-8.5, 13.3, 13.4)
- [x] C1. BHI load (7.4 step 3): image in one coherent buffer, STATUS 0, address high/low, size, random nonzero 30-bit session ID, status poll, error code and debug words on failure, buffer freed.
- [x] C2. BHIe load (7.4 step 4, 5.3): 512 KiB segments plus the vector table, TXVEC registers, sequence number, status poll (only a status carrying this load's sequence number counts, so a status left by an earlier load is not taken for it).
- [x] C3. Sahara image transfer (8.4): HELLO checks and reply, READ_DATA lookup/limits/overflow checks and RESET answers, non-streaming chained reply (AIC100) and streaming reply (AIC200), END_OF_IMAGE and DONE, image kept open across requests.
- [x] C4. Sahara memory dump (8.5): MEM_DEBUG64 checks, table read, 64-byte entries, 0x10-byte rule, chunking, RESET at the end, the dump file layout.
- [x] C5. Boot log (13.4): 16 x 512-byte receive buffers, overflowed buffers kept, trailing NUL stripped, buffer reposted; text bounded at 64 KiB keeping the newest whole messages.
- [x] C6. Boot timesync (13.3): CMD_TO_HOST answered with SYNC_REQ and host UTC, receive buffer reposted before the reply. The clock is an `IQcomAicWallClock` the device object is given (R3); without one the request stays unanswered and is counted.
- [x] C7. Boot orchestration (7.1, 7.6, 7.7): power-up, PBL loads the SBL (BHI or BHIe, firmware `qcom/aic100/sbl.bin` / `qcom/aic200/sbl.bin`), M0; EE SBL starts Sahara (mandatory), boot log and boot timesync; EE AMSS (confirmed by EXECENV) resets the SBL channels and starts control (bring-up with the version check), SSR, RAS and periodic timesync, then ONLINE; a warm card in AMSS goes straight to the AMSS stage; EDL, WFW and other environments fail the boot (7.4 step 2, 8.7); a virtual function found in PBL fails (only the PF boots). QcomAicDeviceTest `test_boot_*`, `test_card_left_in_sbl`, `test_warm_start_in_amss`.

### D. Control path (doc 7.8, 7.10, 10.2, 10.3, 17)
- [x] D1. Message header and CRC-32 (10.2.1, 10.2.3).
- [x] D2. Transactions (10.2.5) encoded and decoded; user message validation (17 MANAGE rules). (The DMA pair writer with the 1 KiB reserve is here too; building pairs from pinned memory is D5.)
- [x] D3. Request flow (10.2.2, 10.2.4): receive buffer posted first, free-element wait (20 x 100 ms), sequence matching, 60 s timeout, bad magic/CRC dropped, orphan responses scanned for DEACTIVATE_FROM_DEV (10.2.7), lost receive buffer remembered (16.7).
- [x] D4. STATUS version check 5.x and CRC mode switch (7.8, 10.2.6); device states OFFLINE/BOOT/ONLINE (7.10).
- [x] D5. DMA transfer pairs from pinned memory with 1 KiB kept free, continuation and abort (10.2.5, 10.2.8).
- [x] D6. Activate (queue buffer, DBC assignment, wait for the previous owner), deactivate (local disable, device reply), terminate on close (10.2.5, 10.2.9).
- [x] D7. NNC commands (10.3, 10.3.2, 11.2): STATUS (the 504-byte `host_api_info_data_t` decoded), LOAD_CONSTANTS, LOAD_CONSTANTS_EX, LOAD_CONSTANTS_PAYLOAD (tag 300) and LOAD_ELF (tag 100) each with its DMA transfer in the same message, ACTIVATE with the activate transaction (DBC assigned, virtual channel above 15 refused), DEACTIVATE with the deactivate transaction, UNLOAD_ELF, UNLOAD_CONSTANTS, ACTIVATE_STATE_CMD (1 to 8 entries), RESOURCE_INFO, PERFORMANCE_INFO, CREATE/RELEASE_RESOURCE_GROUP, DELAYED_STATUS; SS_UNDER_SSR on activate, deactivate and state commands is TryAgain, and a refused deactivate gives the DBC its deactivate transaction disabled back to the client (`QcomAicManage::reclaim`).
- [x] D8. Long-running commands (10.3.1): WORK_IN_PROGRESS answered with PROGRESS_CHECK messages of their own every second (a new transaction ID per answer followed) up to ten minutes, then abandoned; the call's DMA copies and queue buffers are parked meanwhile (the card may still read them), an ACTIVATE_FROM_DEV in the final answer installs the parked queue, abandon and close retire them (matching rule: gap G-LRC).
- [x] D9. Partitions (10.3.3): VALIDATE_PARTITION and tagging a client's messages.

### E. Data path (doc 9.2, 9.3, 10.4-10.7, 14.3, 14.4, 16.3, 16.5)
- [x] E1. DBC queue memory (9.3): size rule with overflow check, request queue at the start, response queue at the end.
- [x] E2. Buffer objects (9.2): page-rounded, scatter-gathered from the largest blocks, segments.
- [x] E3. Slices to requests (10.6): validation, presync copied to every request, completion and doorbell on the last, fence on semaphore 0 as an enabled NOP (16.8), total at most queue size - 1.
- [x] E4. Submission (10.7): REQHP/REQTP under the DBC lock, free-space rule, request IDs, one REQTP write, roll back on failure; partial submission with the 16.5 fix.
- [x] E5. Completion (14.3, 14.4): hard and thread parts, single-vector demultiplexing, polled mode, at most 128 per round, nonzero response status reported to the waiter (16.3), WAIT with the 5000 ms default. The re-enable race of 14.3 belongs to the per-DBC vectors of the 17-vector mode (masking a vector while its thread runs); in single-vector mode nothing is masked, so it cannot occur (G-MSI17): the thread part lingers 10 x 100 us for late responses instead.
- [x] E6. Statistics (10.7 step 5, 17 PERF_STATS): queue level before submission, request count, latencies.

### F. Firmware services (doc 13.2, 13.3, 15.4)
- [x] F1. RAS reports (13.2): checks, every syndrome decoder, saturating counters, the last 8 reports, SoC reset on UE.
- [x] F2. Periodic timesync (13.3): offset = host UTC - QTimer, one in flight, `tick(now)` with the period (calling it on a timer is the device object's, I1; wall clock: R3).
- [x] F3. SSR (15.4): events, DBC states, crash-dump download and file layout. `QcomAicSsr` on channels 6/7: BEFORE_SHUTDOWN releases the
  DBC and puts it under SSR, AFTER_POWER_UP sets it IDLE, unknown events and NACKs are answered NACK; the 15.4 drop rules (DBC 16 and above,
  length above 32 outside a read answer); DEBUG_TRANSFER_INFO acknowledged only in BEFORE_POWER_UP with a nonzero multiple of 64 and the
  buffers in hand; the table, then every region in reads of at most the buffer less 16; the file header, table and regions to an
  `IQcomAicDumpSink`; DONE_RSP ret 0 publishes, other values discard; AFTER_POWER_UP during a download abandons it with a NACK; a broken read
  answer, a zero-length entry or a sink that refuses resets the SoC (15.6). QcomAicSsrTest (since the review after pass 6 also
  `test_malformed`: every truncated prefix and every bit flip of an event, an offer, the table's and a region's read answer and a stray
  DONE_RSP; each dump ends in exactly one way, a failure always with one SoC reset, and the host's messages keep to 15.4).

### G. Interrupts, errors, power (doc 14.1, 14.2, 15.2, 15.3, 15.5, 15.6, 8.6)
- [x] G1. MHI interrupt (14.2) and the SYS_ERR teardown and re-boot (15.3): the hard part counts and signals the deferred work, the thread part runs the DBC service and the service pass; SYS_ERR in AMSS or SBL releases every DBC (OFFLINE), powers MHI down (channels dropped locally, every pending element handed back Invalid), and boots again; SYS_ERR in PBL, EDL or PTHRU is counted as fatal and re-booted; SYS_ERR in RDDM stops in Crashed (14.2); a link that reads all-ones, a requested SoC reset (RAS UE, SSR dump failure) or a card back in PBL waits for PBL (1 s polls, 25 s) and boots again. QcomAicDeviceTest `test_sys_err_*`, `test_ras_uncorrectable_resets_and_reboots`, `test_link_down`.
- [x] G2. Suspend refusal while busy (a DBC with work in flight) or not ONLINE, suspend (OFFLINE, MHI down, header saved, MSI off, function off, D3hot when the PM capability exists) and resume (D0, 10 ms, header restored, function on, MSI re-programmed, full boot) (15.5); `before_reset`/`after_reset` and `reset()` (SoC reset, PBL, boot; the way out of Crashed) (15.6). QcomAicDeviceTest `test_suspend_resume`, `test_pci_reset_paths`.
- [x] G3. RDDM receive vector (8.6), off unless `Options::rddm_bytes` is set (no source gives the size: gap G-RDDM): BHIE RXVECADDR..RXVECSTATUS cleared at mapping time, the segments (512 KiB by default) and vector table allocated once at start, the receive vector programmed with a new sequence number before every power-up, RXVECSTATUS polled every 2 ms (only this sequence number counts) when the card enters RDDM and the dump copied to `rddm_dumps()`; `force_crash_dump()` writes MHISTATE = SYS_ERR and polls EXECENV every 2 ms for 200 ms (outside a panic: no SoC reset). `QcomAicRddm` in `QcomAicBhi`; QcomAicDeviceTest `test_rddm_dump`.

### H. Vendor networks (doc 11.6, 9.5, Metadata companion)
- [x] H1. QPC container (Metadata 5): header (magic, version 0.x, compression, size within the file, base 0, 8-aligned records), segment records with NUL-terminated names and data inside the container, the static-constants offset inside `constants.bin`, CRC records. `parse_qpc` in `QcomAicNetwork`; QcomAicNetworkTest (every truncation, every bit flip of header and records, allocation failure).
- [x] H2. Network ELF metadata, raw (Metadata 1) and FlatBuffers (Metadata 4). Done: the ELF32/ELF64 little-endian section lookup (extended section numbering, NOBITS) and the raw `AICMetadata` record with the network name, L2TCM init bytes, every size and flag, the DMA requests with their semaphore and doorbell operations, one NSP multicast table per NSP, the host multicast table, thread descriptors and constant mappings, each offset and count checked against the section (`elf_section`, `parse_metadata`; QcomAicNetworkTest with truncations, bit flips and allocation failure). The raw reader also gives the semaphore initial values (numSemaphores words at semaphoreInitStateOffset, none at offset 0). Pass 6: the FlatBuffers `metadata_fb` reader (`parse_metadata_fb`): root table `Metadata` and every table of section 4 with the field IDs and scalar widths generated from the companion (`generate_tables.py` -> `QcomAicMetadataFb.hpp`); verified as read (offsets nonzero, below 2^31 and inside the buffer, tables 4-aligned, vtables 2-aligned with an even size of at least 4, fields inside the inline size and aligned to their width, vectors and strings inside the buffer, strings NUL-terminated); missing scalars 0, a shorter vtable read as missing fields; the same value rules as the raw reader; counts the raw record cannot hold Unsupported; every `requiredFields` entry checked against the generated list of known field paths (an unknown one is Unsupported, as the runtime's compatibility check refuses it); a shorter L2TCMInitState vector allowed (the rest zero, `l2tcm_init_size`), a longer one refused; table visits bounded by a quarter of the buffer's bytes (shared tables cannot make the work quadratic); a failed parse leaves the record empty. `parse_network_metadata`: `metadata_fb` when the ELF has it, else `metadata`. QcomAicNetworkTest `test_metadata_fb` (the same content as the raw sample, field by field and through `metadata_slices`; missing fields; every known required field; enumeration and format refusals; the visit bound; every truncation; every bit flip; allocation failure) and `test_network_metadata`.
- [x] H3. DBC requests from the metadata DMA list (11.6) with card addresses per 9.5: `metadata_slices` gives, for one host buffer and direction, a slice per request in metadata order (host offset, size, MCID window or DDR base plus devOffset, the doorbell at MCID window plus offset with its data and width, up to four semaphores with opcode, sync, fences, number and value); more than four semaphore operations or more than one doorbell is Unsupported, an index above 31, a value above 0xfff or a wrapping address BadLayout. Attached and run on the DMA Bridge model in QcomAicNetworkTest.

### I. Upper layers
- [x] I1. Device object (`QcomAicDevice`): phases Stopped, PowerUp, WaitEnvironment, Sbl, Online, Crashed, Failed, Suspended; one status text per outcome; every service serialized under the device mutex, listener callbacks only set atomic flags; a service thread every 10 ms (or `poll()`); counters; `drop_retired()` after every teardown; the dump buffers (Sahara, SSR, RDDM) kept across boots; everything undone on a failed start (function off, DMA released, nothing allocated). QcomAicDeviceTest (allocation failure at every index of `start()` too).
- [x] I2. `INeuralProcessingUnit` adapter `QcomAicNpu` (what the card can serve through it: gap G-NPU). `neural_processing_unit()` of the driver instance while the device is ONLINE; one NNC STATUS through a client of its own after every start and resume gives `compute_units()` (NSPs) and `memory_bytes()` (DDR, KiB x 1024) and the facts `describe()` shows (firmware and NSP firmware versions, image variant, serial numbers, NSPs free, memory free, networks loaded and active, metadata and NNC protocol versions); a STATUS that fails leaves both at 0; suspend and stop forget them. `computes_in_hardware()` and `quantized_in_hardware()` are false and every operation goes to the fallback (`set_fallback`), unchanged; without one every operation is refused (false or 0). QcomAicDeviceTest `test_npu` (through the registry and `DriverHost`, with the NNC firmware model), `test_npu_without_card`, `test_registration`.
- [x] I3. `QcomAicRegistration.cpp`: `register_qcom_aic` with PCI matches 0x17cb:0xa100/0xa080/0xa110/0xa111, kind NeuralProcessingUnit, a factory that refuses missing services, an `IDriverInstance` forwarding status, stop, suspend and resume, and offering the `QcomAicNpu` adapter (I2) while ONLINE. QcomAicDeviceTest `test_registration` (through `DriverRegistry` and `DriverHost::bind_pci`).
- [x] I4. Device model for the MHI register block, BHI/BHIe, contexts, rings and channels (`tests/FakeQcomAicMhi.hpp`), PCI model (`tests/FakeQcomAicPci.hpp`).
- [x] I5. Multithreaded host test (`tests/HostThreads.cpp`): QcomAicMhiThreadTest runs event passes on one thread while two threads queue on the same uplink, one keeps receive buffers posted on the echoing downlink and one starts and resets three other channel pairs; then `power_down()` against a running event pass and a sending device. Every element completes exactly once. Clean under ASan/UBSan (the unit check) and under ThreadSanitizer (built by hand into `build/hosttmp`, `-fsanitize=thread`: no report). The MHI model became thread-safe for it (one recursive mutex; ring and context memory written as atomic words). Review pass 1: the data path got the same treatment. QcomAicDataPathThreadTest runs the DMA Bridge model on its own thread (a device slower than the host), the shared vector's fast routine (`interrupt()`) from the model's MSI, the thread part (`service()`) and the polled path (`poll()`) on threads of their own, and four submitters on three DBCs (two share a four-element queue and meet TryAgain about a thousand times a run), each sending two BOs in one EXECUTE and reading the data back: 600 round trips, every byte checked, every response matched once (no unmatched, failed or lost one), both sides of every queue empty at the end. Then 24 teardown rounds: two submitters keep a DBC busy while the main thread takes it away at a different moment each round, by DEACTIVATE (disable, the device lets go, release) or by SSR (the device stops, BEFORE_SHUTDOWN); every WAIT ends Ok or with the teardown's own status (NoPermission, Pipe), never a timeout, about 45 waits a run are ended in flight, the queue memory is freed under the consumers, and after AFTER_POWER_UP the DBC is activated again and carries traffic. Clean under ASan/UBSan (25 runs, and 12 at once on a loaded host) and under ThreadSanitizer (built by hand into `build/hosttmp/qcomaic-dpt`, 10 runs: no report; TSan only warns that it does not model `atomic_thread_fence`). The DBC model became thread-safe for it (its mutex now also covers the RSPHP check and the card memory; `deconfigure()` is the device's side of a deactivate or restart, after which late REQTP/RSPHP writes are counted, not violations).

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| 5 registers, 8.1 channel map, 8.4 Sahara commands, 10.2.5 transaction types; Nnc companion | `QcomAicRegisters.hpp`, `QcomAicNnc.hpp` (generated by `generate_tables.py`) | QcomAicFamilyTest | complete |
| 1.1, 1.2 identification, 6.5 timeouts, 8.1 channel sets, 8.3 image tables | `QcomAicFamily.hpp/.cpp` | QcomAicFamilyTest | complete |
| 4.1 PCI configuration, 7.1 steps 1-2 | `QcomAicPci.hpp/.cpp` | QcomAicPciTest | complete against the PCI model; MSI: A4 |
| 8.2 host-memory formats, 7.2 step 4 ring alignment | `QcomAicMhiFormat.hpp/.cpp` | QcomAicMhiFormatTest | complete |
| 5.1, 6.1-6.3, 7.2, 7.3, 7.5, 7.6, 7.9, 8.2 event processing, 10.1, 16.1 | `QcomAicMhi.hpp/.cpp` | QcomAicMhiTest | complete against the MHI model |
| 7.4 BHI and BHIe | `QcomAicBhi.hpp/.cpp` | QcomAicMhiTest | complete against the MHI model |
| 8.4 Sahara image transfer, 8.5 memory dump, 16.6 | `QcomAicSahara.hpp/.cpp`, `QcomAicChannel.hpp/.cpp` (channel client interface, dump sink and buffer) | QcomAicSaharaTest | complete against the Sahara model |
| 13.4 boot log | `QcomAicBootLog.hpp/.cpp` | QcomAicServicesTest | complete |
| 13.3 boot and periodic timesync | `QcomAicTimesync.hpp/.cpp` | QcomAicServicesTest | complete; wall clock through `IQcomAicWallClock` (R3) |
| 13.2 RAS | `QcomAicRas.hpp/.cpp` | QcomAicServicesTest | complete |
| 10.2.1, 10.2.3, 10.2.5, 10.2.6, 10.2.9, 17 wire format | `QcomAicControlWire.hpp/.cpp` | QcomAicControlWireTest | complete |
| 7.8, 7.10, 10.2.2, 10.2.4, 10.2.7, 16.7 control channel | `QcomAicControl.hpp/.cpp` | QcomAicControlTest | complete against the control model |
| 9.3, 10.4-10.6, 16.5, 16.8 queue layout, element formats, slicing | `QcomAicDbcFormat.hpp/.cpp` (element offsets generated from 10.4/10.5) | QcomAicDataPathTest | complete |
| 9.2 buffer objects | `QcomAicBufferObject.hpp/.cpp` | QcomAicDataPathTest | complete |
| 10.7, 14.3, 14.4, 16.3, 17 data-path ioctls | `QcomAicDataPath.hpp/.cpp` | QcomAicDataPathTest | complete against the DMA Bridge model |
| 10.2.4, 10.2.5, 10.2.7-10.2.9, 10.3.3, 17 MANAGE, clients | `QcomAicManage.hpp/.cpp` | QcomAicManageTest | complete against the QSM model |
| 10.3, 10.3.1, 10.3.2, 11.2 NNC commands, long-running commands | `QcomAicCommands.hpp/.cpp` (layouts from the generated `QcomAicNnc.hpp`); parking in `QcomAicManage` | QcomAicCommandsTest | complete against the NNC firmware model |
| 15.4 SSR, 15.6 dump failure | `QcomAicSsr.hpp/.cpp` (the dump sink of `QcomAicChannel.hpp`) | QcomAicSsrTest | complete against the SSR model |
| 7.1-7.10, 14.2, 15.3, 15.5, 15.6 device object, 4.2 MSI | `QcomAicDevice.hpp/.cpp` | QcomAicDeviceTest | complete against the board model |
| registration | `QcomAicRegistration.cpp` | QcomAicDeviceTest | complete |
| 8.6 RDDM | `QcomAicRddm` in `QcomAicBhi.hpp/.cpp`, `QcomAicMhi::map(rddm)`, `force_sys_err()` | QcomAicDeviceTest | complete against the MHI model; size: G-RDDM |
| 9.5, 11.6, Metadata 1, 4 and 5 | `QcomAicNetwork.hpp/.cpp`, `QcomAicMetadataFb.hpp` (generated by `generate_tables.py`) | QcomAicNetworkTest | complete |
| `INeuralProcessingUnit` (contract 4.6) | `QcomAicNpu.hpp/.cpp`, offered by `QcomAicRegistration.cpp` | QcomAicDeviceTest | complete (computes nothing on the card: G-NPU) |
| the MHI host layer under threads | (`QcomAicMhi`) | QcomAicMhiThreadTest | complete |
| the data path under threads (6.4 lock rules, 10.2.5, 14.3, 14.4, 15.4) | (`QcomAicDataPath`) | QcomAicDataPathThreadTest | complete against the DMA Bridge model |
| the device models | `tests/FakeQcomAicSsr.hpp` (SSR device side), `tests/FakeQcomAicNnc.hpp` (the QSM's NNC command side, offsets written from the companion), `tests/FakeQcomAicDbc.hpp` (DMA Bridge), `tests/FakeQcomAicQsm.hpp` (QSM answers to MANAGE), `tests/FakeQcomAicMhi.hpp`, `tests/FakeQcomAicPci.hpp`, `tests/FakeQcomAicSahara.hpp`, `tests/FakeQcomAicControl.hpp`, `tests/FakeQcomAicBench.hpp` (MHI model plus a channel router), `tests/FakeQcomAicBoard.hpp` (the whole card: PCI, MHI, Sahara, control, QSM, DBC and SSR models chained, firmware directory, register-space source, interrupt lines) | (used by the tests above) | - |

## Never run on hardware

Nothing of this unit has run on a Cloud AI 100. There is no card in this environment and QEMU has no model of the device. The MHI
model was written by the same agent as the driver, from the same document; it is a second reading of that document, not an independent
one (the contract asks for an independent reader where possible).

## Open gaps

| Gap | Cause |
|---|---|
| G-MSI17: the 17-vector MSI mode (4.2) | The shared layer hands out one message line at a time (`allocate_message_line()`), and `PciMsi` programs one vector; multiple-message MSI needs 32 consecutive, aligned vectors. The unit uses the single-vector mode the document describes as the fallback (4.2, 16.4). Request R4. |
| G-MODEL: device models not independent | The MHI, Sahara and control models were written by the driver's author (see above). |
| G-DUMPHDR: Sahara dump file header fields | 8.5 gives the layout of the dump file header but not what `dump_size` and `table_size` count. Taken from the Linux reference (`sahara.c`, consulted for this fact only): `dump_size` is the whole file (header + table + data), `table_size` the table's length in bytes, and the table entries are written in the device's 64-byte layout with the two strings NUL-terminated. Unverified on a card. |
| G-LRC: long-running command matching | The document marks it unverified (10.3.1, 19). The unit follows the literal reading: each PROGRESS_CHECK is a control message of its own, the final answer may come in answer to any of them, a WORK_IN_PROGRESS with a new transaction ID is followed under that ID, and an ACTIVATE_FROM_DEV or DEACTIVATE_FROM_DEV in a check's answer is matched against the parked call. The interval (1 s) and the limit (10 min) are the unit's choice: no source gives them. |
| G-STATUSINFO: STATUS `info_type` values | No source lists them; the caller passes the byte (Mesa's use corresponds to 0). |
| G-RDDM: RDDM dump size | No source gives a dump size for these cards (8.6), and qaic configures no RAM dump. The mechanism is implemented and tested against the model; it is off unless the owner gives `Options::rddm_bytes`. |
| G-NSPMC: number of NSP multicast tables | Metadata 1 gives `nspMulticastTables` without a count. The unit reads one table per NSP (`numNSPs`). Unverified against a compiled network. |
| G-SEMOP: metadata semaphore opcodes | 11.6 says the runtime copies the opcode; the unit takes the metadata values (NOP 0 to P 6) as the DBC's semaphore commands of 10.4 (P as WaitGt0, both 6). |
| G-NPU: the card computes none of the `INeuralProcessingUnit` operations | The card runs only networks compiled ahead of time by Qualcomm's compiler into a QPC (Hexagon V68 programs with HMX/HVX code for the NSPs, the metadata, the constants). The interface describes single operations at run time (8-bit matrix products, quantized convolutions, additions, activations); turning one into an NSP program needs that compiler, which this system does not have and which cannot run in the kernel. `QcomAicNpu` reports the card truthfully (NSPs, DDR, `computes_in_hardware()` and `quantized_in_hardware()` false) and passes every operation to the fallback (the CPU's unit), refusing them without one. Compiled networks are run through the device object (QcomAicCommands LOAD_ELF / LOAD_CONSTANTS / ACTIVATE, QcomAicDataPath with `metadata_slices`). Closing the gap needs a Hexagon code generator for these operations, which is a project of its own. |
| G-FBREQ: `requiredFields` names | Metadata 4 does not say what `requiredFields` holds. Taken from the reference runtime (`metadataflatbufDecode.hpp` and `metadata_flat_knownFields.h` of the qaic software kit, consulted for this fact only): each entry is a field path `AicMetadataFlat_Metadata->field->subfield`, and the decoder refuses a buffer naming a field it does not know. The unit's known list is generated from the companion's section 4 (68 paths); a network compiled with a later schema (the kit's current schema adds `portTable`, `execContext`, `QNNConfig`, `networkHeapBehavior`, `L2TCMInitStateNonZeroRegions`, `transactionId`) that marks one of those required is refused with Unsupported until the companion is regenerated. The L2TCM rule (a vector shorter than L2TCMInitSize, the rest zero) is from the same decoder. Unverified against a compiled network. |

## Decisions taken where the document is silent

- Sahara READ_DATA with length 0 is answered with RESET (the document lists the limits but not zero); a Sahara packet whose length field
  differs from the received byte count is ignored.
- A Sahara request that arrives while the previous image data is still in flight is held (one) and served when the data completes.
- Boot log: a receive buffer that completes with an error code is counted and reposted; one that comes back Invalid (channel reset) is not.
  The text kept is bounded at 64 KiB; when it is full the newest whole messages filling half the bound are kept.
- User messages (17): the fixed-size user transactions (activate, deactivate, status) must have exactly their size; a DMA transaction
  with 0 bytes, an activate with queue size 0 and a deactivate of DBC 16 or above are refused as bad values.
- Control channel: up to 8 requests in flight; a request that timed out keeps its transmit buffer until the device consumed it (or the
  channel is reset), never freeing memory the device may still read. A response above 4 KiB (overflow) fails its request with TooLarge.
- The bring-up STATUS response is checked against its CRC when it announces CRC use, even though checking was off when it arrived.
- Data path: a slice with no transfer (size 0) needs an offset inside the BO (the request covers the page holding it); a slice whose
  device address plus size wraps is refused; a fence on semaphore 0 of a NOP request makes it an enabled NOP (16.8). DBC registers that
  read out of range (REQHP/RSPTP beyond the queue size) fail the call with NoDevice. Request IDs skip those still in flight.
- A waiter whose DBC goes away learns why: released by its owner (NoPermission), SSR (Pipe), device offline (NoDevice).
- Buffer objects take the largest power-of-two block up to 4 MiB that fits what is left; a block the memory refuses is halved down to 4 KiB
  and the smaller size kept for the rest of the object. The DBC queue buffer is device-coherent memory, like the MHI rings.
- MANAGE: the 4096-byte limit of 17 is counted in the user layout; a DMA transaction carries the bytes to send (in-kernel clients have no
  user pages), copied into device memory built like a buffer object, one pair per block. Only one transfer per message may need
  continuing; a transfer after it that does not fit is refused (TooLarge) before anything is sent. A continuation is checked against the
  chunk ID and the byte count described so far; a mismatch fails the call (BadResponse). A failure after the first part was sent sends the
  abort (count 0, tag 0, the chunk ID).
- MANAGE: chunk IDs come from a per-client counter that skips 0. A deactivate disables the DBC locally first (and re-enables it if the call
  fails before sending or the device refuses). Waiting for the previous owner of a DBC to release it gives up after 100 ms of event passes
  (configurable) with Timeout. When a request times out or fails its CRC, its DMA copies and queue buffers are kept (room for them is
  reserved before sending) until `drop_retired()`, called after the card is reset; the DBCs it disabled stay disabled.
- NNC commands: a refused DEACTIVATE gives the DBC back to its owner (`QcomAicManage::reclaim`), since the local disable happened before the
  device answered. When the final answer of an activate never comes, its queue is retired, not freed. Parked long-running calls keep their
  memory; their room counts in the retired reserve; a call over its limit (10 min) or closed with its client is retired.
- SSR: the dump receive buffer is 64 KiB less a cache line (an MHI element carries at most 0xffff bytes); reads ask for at most that less the
  16-byte answer prefix. A table is at most 64 KiB (1024 entries). One dump at a time; a second offer while one downloads is refused. After a
  failure resets the SoC, nothing more is posted or sent on the channel until `close()`. A read answer for another DBC, with no data, more
  data than asked or a length beyond the buffer or the bytes received fails the dump.
- Client handles come from a counter starting at 0, skipping handles still open; at most 64 clients. TERMINATE is sent only while ONLINE.
- Device object: channels without a protocol here (loopback, diag, QDSS, telemetry, debug, IPCR) are never started. The boot from power-up to
  ONLINE is given 120 s (no source gives a limit). A card found in AMSS goes straight to the AMSS stage without waiting for an EE event; an
  EE AMSS event is believed only when EXECENV reads AMSS. SYS_ERR during the boot fails the start (the owner may start again). After a SoC
  reset the device waits for PBL with the 7.9 cadence (1 s polls, 25 s). Sahara and SSR dumps are kept in memory up to 64 MiB each.
- Suspend needs no PM capability: without one the function is only switched off. Resume waits the D3hot-to-D0 delay before touching the
  function.
- FlatBuffers metadata: a missing `networkName` is an empty name (the raw record requires one); a missing `hostMulticastTable` is an empty
  table; the vector of NSP multicast tables gives its own count (not checked against `numNSPs`); a field must lie inside its table's inline
  size and may not overlap the vtable offset (stricter than the FlatBuffers verifier, never violated by a builder); a buffer that makes the
  reader visit more tables than a quarter of its bytes is BadLayout. `semaphoreInitState` is read as [uint32] words in both encodings (the
  raw table gives only the offset, not the element type).
- `INeuralProcessingUnit`: the adapter is offered whenever the card is ONLINE, also when its STATUS failed (then with 0 NSPs and 0 bytes);
  `busy_us()` is 0 (the adapter computes nothing on the card).
- QPC: a container with a nonzero `base` (pointers, not offsets) is refused; segment data must lie inside the container's `size`.
- MHI power-down: the controller resets MHI first and then drops every channel locally (pending elements handed back Invalid), since the
  device forgets its ring positions with the reset (the MHI model now does too).

## Integration requests

### R1: offer the Cloud AI 100 PCI functions to the driver host
- File: `src/main.cpp` (x86-64 bring-up, after the `DriverHost` is created and the PCI bus is enumerated)
- Change: for every PCI function with vendor 0x17cb and device 0xa100, 0xa080, 0xa110 or 0xa111 (class 0x12 processing accelerator, which
  `GpuPool` never sees), call `DriverHost::bind_pci(info)`; again after the file system is mounted for a function whose instance did not
  start (its `start()` needs `qcom/aic100/sbl.bin`).
- Why: only `GpuPool` calls `bind_pci`, and only for display adapters.
- Without it: the unit is never bound on a machine; its tests drive it directly (and through `DriverHost::bind_pci` in QcomAicDeviceTest).
  The factory is `hardware::qcom_aic::register_qcom_aic` (`register:` line of `Driver.unit`).

### R2: the message address of a message line
- File: `src/Hardware/Driver/InterruptLines.hpp` (`IInterruptLines::MessageLine`), `src/Hardware/Driver/KernelInterruptLines.cpp`
- Change: add `uint64_t address = 0;` to `MessageLine`, filled on x86-64 with `0xFEE00000 | (apic_id << 12)` of the core that takes the
  driver-unit vectors (the BSP), so that a unit can program `PciMsi::enable(function, line.address, line.vector)`.
- Why: a unit cannot learn the local APIC ID through `DriverServices`, and an MSI without the right destination is lost.
- Without it: the unit polls (section 3.11 of the contract): MHI events and DBC responses every service pass (10 ms by default). The
  registration starts the device with default options, so it polls; an owner that knows the address can pass an
  `IQcomAicMessageAddress` (`QcomAicDevice::Options::msi`), which is what the unit will take from `MessageLine::address` once R2 lands.

### R3: a wall-clock source for driver units
- File: `src/Hardware/Driver/RegisterSpace.hpp` (`ITimeSource`) or a new shared header
- Change: `virtual bool utc_us(uint64_t* out) const` (UTC microseconds since 1970; false when the clock is not known).
- Why: the boot and periodic timesync protocols (13.3) send the host's UTC time.
- Without it: the unit defines `IQcomAicWallClock` (`QcomAicTimesync.hpp`) and the device object takes one; with none given, the boot
  timesync request stays unanswered (counted) and the periodic timesync reports `NoClock` and sends nothing.

### R4: multiple-message MSI
- File: `src/Hardware/Bus/Pci/PciMsi.hpp/.cpp`, `src/Hardware/Driver/InterruptLines.hpp`
- Change: `allocate_message_lines(count)` returning a power-of-two block of consecutive vectors aligned to its size, and
  `PciMsi::enable(function, address, first_vector, count)` writing Multiple Message Enable.
- Why: the card's preferred mode is 17 vectors (4.2), one per DBC.
- Without it: single-vector mode; every DBC response is demultiplexed from vector 0 (14.3), which the document supports.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100 --clean
scripts/driver-unit-check.sh src/Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100 --test QcomAicMhiTest
```

Tests: QcomAicFamilyTest, QcomAicPciTest, QcomAicMhiFormatTest, QcomAicMhiTest, QcomAicSaharaTest, QcomAicServicesTest,
QcomAicControlWireTest, QcomAicControlTest, QcomAicDataPathTest, QcomAicManageTest, QcomAicCommandsTest, QcomAicSsrTest, QcomAicDeviceTest,
QcomAicMhiThreadTest and QcomAicDataPathThreadTest (real threads, `tests/HostThreads.cpp`), QcomAicNetworkTest. Last result (review pass 1):

```
compile x86_64: ok (22 sources, 0 warnings)
test QcomAicFamilyTest: passed
test QcomAicPciTest: passed
test QcomAicMhiFormatTest: passed
test QcomAicMhiTest: passed
test QcomAicSaharaTest: passed
test QcomAicServicesTest: passed
test QcomAicControlWireTest: passed
test QcomAicControlTest: passed
test QcomAicDataPathTest: passed
test QcomAicManageTest: passed
test QcomAicCommandsTest: passed
test QcomAicSsrTest: passed
test QcomAicDeviceTest: passed
test QcomAicMhiThreadTest: passed
test QcomAicDataPathThreadTest: passed
test QcomAicNetworkTest: passed
driver-unit-check: QcomAic passed
```

Model assumptions (each a switch in `tests/FakeQcomAicMhi.hpp`): CHDBOFF 0x400, ERDBOFF 0x800, BHIOFF 0x300, BHIEOFF 0x900; RESET clears after
a few reads; STATE_CHANGE(M0) follows the M0 request at once; after SOC_RESET_REQ, EXECENV reads all-ones for a few reads, then PBL with READY; MHICTRL.RESET makes the device forget its ring positions and
channels; a host write of MHISTATE = SYS_ERR sends it to RDDM, where it writes the RAM dump through a programmed receive vector. The board
(`tests/FakeQcomAicBoard.hpp`) runs the Sahara script again on every START of channel 3 and reports EE AMSS after the last DONE.
Sahara and control models: their assumptions are listed at the top of `tests/FakeQcomAicSahara.hpp` and `tests/FakeQcomAicControl.hpp`
(the control model answers STATUS, TERMINATE and PASSTHROUGH; the MHI model can stall a channel's doorbell to fill its ring), and at the top of
`tests/FakeQcomAicDbc.hpp` and `tests/FakeQcomAicQsm.hpp` (the QSM model is told a DMA transfer's total size, which the document does not say
how the QSM learns), `tests/FakeQcomAicNnc.hpp` and `tests/FakeQcomAicSsr.hpp`.
