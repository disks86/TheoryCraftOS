/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// PCOUNTER, the performance counters of the NV50 family (docs/Hardware/Nvidia/NV50Tesla.Pcounter.md): the clock domains of each chip
// (1), the registers (2), the logic operations and their per-revision argument selections (3), CTRL (4), the single-event, quad-event and
// record modes (5), the trailer signals every domain has and the generated signal tables (3, 7, Nv50PcounterSignals.hpp), and the record
// packet format (5.3). PCOUNTER has no PMC_ENABLE bit and no interrupt on this family: it is always powered and is polled.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50PcounterSignals.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_nv50 {

// ---- Registers (2); `d` is the domain ----
inline constexpr uint32_t kPcPreSrc = 0xa400, kPcPreOp = 0xa420, kPcStartSrc = 0xa440, kPcStartOp = 0xa460, kPcEventSrc = 0xa480,
                          kPcEventOp = 0xa4a0, kPcStopSrc = 0xa4c0, kPcStopOp = 0xa4e0, kPcSetflagOp = 0xa500, kPcClrflagOp = 0xa520,
                          kPcSrcStatus = 0xa540, kPcSpecSrc = 0xa560, kPcUserTrigger = 0xa580, kPcCtrCycles = 0xa600,
                          kPcCtrCyclesAlt = 0xa640, kPcCtrEvent = 0xa680, kPcRecordAddressHigh = 0xa6a0, kPcCtrStart = 0xa6c0,
                          kPcRecordStatus = 0xa6e0, kPcCtrPre = 0xa700, kPcRecordLimit = 0xa720, kPcCtrStop = 0xa740,
                          kPcRecordStart = 0xa760, kPcThreshold = 0xa780, kPcRecordChan = 0xa7a0, kPcRecordDma = 0xa7a4,
                          kPcGctrl = 0xa7a8, kPcCtrl = 0xa7c0, kPcQuadAck = 0xa7e0, kPcSigStatus = 0xa800;
constexpr uint32_t nv50_pc_reg(uint32_t base, uint32_t domain) { return base + 4 * domain; }
constexpr uint32_t nv50_pc_sig_status(uint32_t domain, uint32_t word) { return kPcSigStatus + 0x20 * domain + 4 * word; }

inline constexpr uint32_t kPcRecordChanValid = 1u << 31, kPcRecordChanMask = 0x3fffffff;
inline constexpr uint32_t kPcGctrlRecordReset = 1u << 0, kPcGctrlPeriodicReset = 1u << 4;
inline constexpr uint32_t kPcRecordStatusFault = 1u << 0, kPcRecordAddressMask = 0xfffffff0;
// CTRL (4).
inline constexpr uint32_t kPcCtrlModeShift = 0, kPcCtrlCounterShift = 4, kPcCtrlSumPeriods = 1u << 8, kPcCtrlEventImportPulse = 1u << 11,
                          kPcCtrlFlagImportPulse = 1u << 13, kPcCtrlRecordShort = 1u << 20, kPcCtrlPeriodicShift = 21,
                          kPcCtrlQuadStateShift = 24, kPcCtrlFaultClear = 1u << 27, kPcCtrlSingleStateShift = 28;
// The truth tables of a single argument (3: input bit i, where bit k of i is argument k); combine them with &, | and ~.
inline constexpr uint16_t kPcArg0 = 0xaaaa, kPcArg1 = 0xcccc, kPcArg2 = 0xf0f0, kPcArg3 = 0xff00, kPcAlways = 0xffff, kPcNever = 0;

inline constexpr uint32_t kNv50PcounterMaxDomains = 8;
inline constexpr uint32_t kNv50PcounterLongPacket = 32, kNv50PcounterShortPacket = 16;

// ---- Domains (1) ----
enum class Nv50PcounterClock : uint8_t { Host, CoreA, CoreB, Shader, Memory, CoreC, Vdec, CoreD };

// The chip's column in the signal tables, by chipset; empty for a chipset outside the family.
[[nodiscard]] Optional<Nv50PcounterColumn> nv50_pcounter_column(uint16_t chipset);
// How many domains the chip has: 5 on G80, 7 on MCP77/MCP79, 8 on the others (MCP89 too: it has the memory clock column of section 7).
uint32_t nv50_pcounter_domains(const Nv50Chip& chip);
// The clock of a domain (1), or empty for a domain the chip does not have.
[[nodiscard]] Optional<Nv50PcounterClock> nv50_pcounter_clock(const Nv50Chip& chip, uint32_t domain);
// The domain that runs on `clock`, or empty when the chip has none (G80: no core C, vdec or core D; MCP77/79: no memory clock).
[[nodiscard]] Optional<uint32_t> nv50_pcounter_domain(const Nv50Chip& chip, Nv50PcounterClock clock);
// The table of section 7 for the domain (the vdec clock: VP2 on G84-G96 and GT200, VP3/VP4 on G98, MCP7x and the GT215 family).
[[nodiscard]] Optional<Nv50PcounterTable> nv50_pcounter_table(const Nv50Chip& chip, uint32_t domain);

// ---- Signals (3, 7) ----
struct Nv50PcounterRange {
  uint8_t first = 0, last = 0;
};
enum class Nv50PcounterLookup : uint8_t {
  Found,      // `range` holds the chip's signal numbers
  Absent,     // the chip has no such signal (`--`)
  Unknown,    // envytools did not find it on the chip (`??`)
  NoDomain,   // the chip has no domain on that clock
  NoSuchName, // the table has no row (or not that many rows) of that name
};
// The `occurrence`-th row named `name` (rows of the same name, such as "ZCULL.???", count from 0 in table order) of the table of the
// chip's domain on `clock`.
[[nodiscard]] Nv50PcounterLookup nv50_pcounter_find(const Nv50Chip& chip, Nv50PcounterClock clock, const char* name, Nv50PcounterRange* range,
                                                    uint32_t occurrence = 0);
// The trailer of a domain (3): the start of its PCOUNTER.TRAILER row rounded down to 0x20. Empty for a domain the chip does not have.
[[nodiscard]] Optional<uint8_t> nv50_pcounter_trailer_base(const Nv50Chip& chip, uint32_t domain);
enum class Nv50PcounterTrailer : uint8_t {
  Always0,        // 0x0c, G84+
  Periodic,       // 0x0d, G84+: this domain's PERIODIC generator
  WrcacheFlush,   // 0x0e, G84+ (always 0 on G80)
  PmTrigger,      // 0x0f: the PM_TRIGGER method of the 3D, 2D and compute classes
  Event,          // 0x10 + 7 - other: the EVENT input of domain `other`
  Flag,           // 0x18 + 7 - other: the FLAG of domain `other`
};
// The signal number of a trailer signal in `domain`; empty when the chip or the domain lacks it (an Event or Flag of a domain the chip
// does not have, the G84+ signals on G80).
[[nodiscard]] Optional<uint8_t> nv50_pcounter_trailer_signal(const Nv50Chip& chip, uint32_t domain, Nv50PcounterTrailer which,
                                                             uint32_t other = 0);

// ---- Logic operations (3) ----
enum class Nv50PcounterInput : uint8_t { Pre, Start, Event, Stop, SetFlag, ClrFlag };
struct Nv50PcounterOp {
  uint16_t truth = kPcNever;
  bool previous_arg0 = false;   // bit 16: argument 0 from the previous cycle
  bool previous_arg1 = false;   // bit 17
  // Bits 18-20, as the input's column of the 3 table gives them (bit 0 here = register bit 18). PRE/START/SETFLAG/CLRFLAG: bits 18 and
  // 19 (G92+). EVENT/STOP: bit 18 (argument 3 = SETFLAG, every chip), bits 19 and 20 (G92+; 20 only with 18 clear).
  uint8_t select = 0;
};
// The `_OP` word; empty when a selection bit is not defined for the input or not on the chip.
[[nodiscard]] Optional<uint32_t> nv50_pcounter_op_word(const Nv50Chip& chip, Nv50PcounterInput input, const Nv50PcounterOp& op);

// ---- Configuration of a domain (4, 5) ----
enum class Nv50PcounterMode : uint8_t { Single = 0, Quad = 1, Record = 2 };
enum class Nv50PcounterCounterMode : uint8_t { Simple = 0, EventB4 = 1, EventB6 = 2, ExtraB4 = 3, ExtraB6EventB2 = 4 };
enum class Nv50PcounterSingleState : uint8_t { Inactive = 0, WaitPre = 1, WaitStart = 2, Counting = 3 };
enum class Nv50PcounterQuadState : uint8_t { Empty = 0, Valid = 1, Overflow = 3 };

struct Nv50PcounterConfig {
  Nv50PcounterMode mode = Nv50PcounterMode::Single;
  Nv50PcounterCounterMode counter = Nv50PcounterCounterMode::Simple;
  uint8_t pre_src[4] = {}, start_src[4] = {}, event_src[4] = {}, stop_src[4] = {};
  Nv50PcounterOp pre, start, event, stop, setflag, clrflag;
  bool sum_periods = false;          // EVENT_CTR_PERIOD (single mode): CTR_EVENT sums every period
  bool event_import_pulse = false;   // EVENT_IMPORT_MODE: other domains' EVENT as one pulse per rising edge
  bool flag_import_pulse = false;    // FLAG_IMPORT_MODE
  uint8_t periodic = 0;              // PERIODIC_PERIOD, G84+: 0 off, n = a pulse every 2^(9+n) cycles
  // Quad mode, G84+: the SWAP signal. Without one, SPEC_SRC selects the trailer's always-0 signal and only swap() swaps.
  bool swap_on_signal = false;
  uint8_t swap_signal = 0;
  bool record_short = false;         // record mode: SHORT packets (16 bytes, 4 event counters) instead of LONG
  // Single mode: THRESHOLD and the initial CTR_PRE and CTR_STOP (CTR_PRE + 1 PRE pulses before the first period, CTR_STOP + 1 periods).
  uint32_t threshold = 0, pre_count = 0, stop_count = 0;
};

enum class Nv50PcounterStatus : uint8_t {
  Ok,
  BadArgument,    // a field out of range, a misaligned or 4 GiB-crossing record buffer
  NotSupported,   // the chip lacks it (record mode and SPEC_SRC before G84, USER_TRIGGER before GT215, a G92+ selection)
  NoDomain,       // the chip has no such domain
  NotConfigured,  // the domain is not in the mode the call needs
  Busy,           // the record target (one channel and DMA object for all domains, 2) is bound to another target
  Stuck,          // a record-buffer fault: the domain stays stuck until the GPU is reset (5.3 step 5)
  NoResponse,     // all-ones reads, or the quad state never went back to EMPTY
};
const char* nv50_pcounter_status_name(Nv50PcounterStatus status);

// The CTRL word of a configuration (validated by start()).
[[nodiscard]] Optional<uint32_t> nv50_pcounter_ctrl_word(const Nv50Chip& chip, const Nv50PcounterConfig& config);

struct Nv50PcounterSample {
  uint32_t cycles = 0, cycles_alt = 0, event = 0, start = 0, pre = 0, stop = 0;
  Nv50PcounterSingleState single = Nv50PcounterSingleState::Inactive;
  Nv50PcounterQuadState quad = Nv50PcounterQuadState::Empty;
  bool overflowed = false;   // quad mode: a set was swapped in before the last one was acknowledged (that one is lost)
};
// The share of `cycles` in which `event` counted, in parts per million (6); 0 for an empty period.
uint32_t nv50_pcounter_share_ppm(uint32_t event, uint32_t cycles);

// ---- Record packets (5.3) ----
struct Nv50PcounterPacket {
  uint64_t cycles = 0;          // 48 bits
  uint16_t stops = 0;           // 12 bits: 1 normally, 0 for a counter that reached 0xf000, above 1 when triggers queued up
  uint16_t counters[12] = {};   // PRE_SRC[0..3], START_SRC[0..3], EVENT_SRC[0..3]
  uint8_t counter_count = 0;    // 12 (LONG) or 4 (SHORT)
};
// Decodes the packet at the start of `bytes`; empty when fewer bytes than one packet of the format.
[[nodiscard]] Optional<Nv50PcounterPacket> nv50_pcounter_decode_packet(ConstByteView bytes, bool short_format);

struct Nv50PcounterRecordProgress {
  uint64_t next_va = 0;        // where the next packet goes (RECORD_STATUS with the domain's high byte)
  uint64_t bytes_written = 0;  // from the buffer start
  uint32_t packets = 0;
  bool full = false;           // a packet landed at or past RECORD_LIMIT: nothing more is written until restart_record()
  bool faulted = false;        // a VM fault on the buffer: the domain is stuck (5.3 step 5)
};

// The PCOUNTER of one device. Not thread-safe: the device calls it under its lock.
class Nv50Pcounter {
 public:
  Nv50Pcounter() = default;
  // Every domain back to single mode with its count stopped; on G84+ the record target unbound and GCTRL cleared. NoResponse when the
  // device reads all-ones.
  [[nodiscard]] Nv50PcounterStatus init(const Nv50Chip& chip, driver::IRegisterSpace& bar0);
  // Stops every domain and unbinds the record target (device stop, suspend). Stuck domains stay stuck.
  void shutdown();
  bool initialised() const { return bar0_ != nullptr; }
  uint32_t domains() const { return domains_; }

  // Programs a domain for single or quad mode and starts it (5.1, 5.2). Single: CTRL, the sources, the operations but PRE_OP, SPEC_SRC,
  // THRESHOLD, the initial CTR_PRE and CTR_STOP, then PRE_OP, which starts the count. Quad: CTRL first, then the same, then the swap that
  // the PRE_OP write makes is acknowledged so that the first period starts empty. Record configurations go to start_record().
  [[nodiscard]] Nv50PcounterStatus start(uint32_t domain, const Nv50PcounterConfig& config);
  // Stops a domain: CTRL back to single mode and a STOP_SRC write (which ends a single count, 3). A recording domain stops writing;
  // the record target is unbound when no domain records any more.
  [[nodiscard]] Nv50PcounterStatus stop(uint32_t domain);
  // The counters as they are now (single mode: the current or last period; quad mode: the last set swapped in, not acknowledged).
  [[nodiscard]] Nv50PcounterStatus read(uint32_t domain, Nv50PcounterSample* out);
  // Quad mode: a swap now (the PRE_OP write, 5.2).
  [[nodiscard]] Nv50PcounterStatus swap(uint32_t domain);
  // Quad mode: when a set is waiting (VALID or OVERFLOW), reads it into `out`, acknowledges it (twice after an OVERFLOW: the earlier set
  // was overwritten) and returns true in `*got`; false when the state is EMPTY.
  [[nodiscard]] Nv50PcounterStatus collect(uint32_t domain, Nv50PcounterSample* out, bool* got);

  // Record mode (5.3, G84+). The target is one channel (its instance address, 4 KiB aligned, in VRAM) and one DMA object of it (its
  // offset in the instance block >> 4, as RAMHT gives it) for every domain: Busy when another target is bound while a domain records.
  // `va`/`bytes`: the buffer in the DMA object's address space, 16-byte aligned, a whole number of packets, below 2^40 (2^32 on G84-G86)
  // and inside one 4 GiB block.
  [[nodiscard]] Nv50PcounterStatus start_record(uint32_t domain, const Nv50PcounterConfig& config, uint64_t channel_instance,
                                                uint32_t dma_object, uint64_t va, uint64_t bytes);
  // Writing RECORD_START again: the buffer from its start, the counters reset.
  [[nodiscard]] Nv50PcounterStatus restart_record(uint32_t domain);
  [[nodiscard]] Nv50PcounterStatus record_progress(uint32_t domain, Nv50PcounterRecordProgress* out);
  // The channel at `channel_instance` is going away (closed or faulted): every domain recording into it is stopped. Returns how many.
  uint32_t release_channel(uint64_t channel_instance);
  bool recording() const { return record_domains_ != 0; }

  // GCTRL (G84+): hold all record counters at 0 / all PERIODIC generators at the start of their period.
  [[nodiscard]] Nv50PcounterStatus hold(bool record_reset, bool periodic_reset);
  // USER_TRIGGER (GT215+): bits 0-1 the values of USER_0 and USER_1, bits 2-3 make them one-cycle pulses.
  [[nodiscard]] Nv50PcounterStatus user_trigger(uint32_t domain, uint32_t bits);
  // SIG_STATUS: one signal as it is now.
  [[nodiscard]] Nv50PcounterStatus signal(uint32_t domain, uint8_t number, bool* level);
  // SRC_STATUS: the sixteen selected signals now (bits 3:0 PRE_SRC, 7:4 START_SRC, 11:8 EVENT_SRC, 15:12 STOP_SRC).
  [[nodiscard]] Nv50PcounterStatus source_status(uint32_t domain, uint16_t* bits);

  Nv50PcounterMode mode(uint32_t domain) const { return domain < domains_ ? state_[domain].mode : Nv50PcounterMode::Single; }
  bool running(uint32_t domain) const { return domain < domains_ && state_[domain].running; }
  bool stuck(uint32_t domain) const { return domain < domains_ && state_[domain].stuck; }

 private:
  struct Domain {
    Nv50PcounterMode mode = Nv50PcounterMode::Single;
    bool running = false;
    bool stuck = false;
    bool record_short = false;
    uint32_t ctrl = 0;
    uint32_t pre_op = 0;
    uint64_t record_va = 0, record_bytes = 0;
  };
  [[nodiscard]] Nv50PcounterStatus check(uint32_t domain) const;
  [[nodiscard]] Nv50PcounterStatus program(uint32_t domain, const Nv50PcounterConfig& config, uint32_t ctrl, bool* dead);
  void unbind_if_idle();

  driver::IRegisterSpace* bar0_ = nullptr;
  Nv50Chip chip_;
  uint32_t domains_ = 0;
  Domain state_[kNv50PcounterMaxDomains];
  uint32_t record_domains_ = 0;   // bit d: domain d records
  uint64_t record_instance_ = 0;
  uint32_t record_dma_ = 0;
};

}  // namespace hardware::nv_nv50
