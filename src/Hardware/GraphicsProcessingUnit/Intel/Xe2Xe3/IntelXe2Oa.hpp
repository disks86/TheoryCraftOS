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

// The observation architecture (OA) of an Xe2/Xe3 device (docs/Hardware/Intel/Xe2Xe3.md 13.2): the units of each GT with their
// register blocks and engines (13.2.1), the report formats and the report layout (13.2.2), streams (open, enable, read, disable,
// reconfigure, close: 13.2.3), the per-context counters OAR and OAC (13.2.4), the registers a configuration may write (13.2.5) and the
// MERT OA unit of Crescent Island with its three workarounds (13.2.6).
//
// What the stream does not own: the OA buffer (the caller allocates it, maps it in the GGTT below 4 GiB and passes its CPU view; on
// Crescent Island the MERT buffer is local memory, oa_buffer_in_local_memory()), runtime power (the caller holds it for the life of
// the stream, step 1) and the submission of batches (IXe2OaBatchRunner: the metric configuration of step 7 and the context counters of
// 13.2.4 run as batches on a context of the GPU). The stream takes and holds every forcewake well of its GT (step 1).
//
// Threading: one mutex serialises every call; streams on different units are independent. Not for interrupt context: forcewake, the
// 50 ms disable wait and the batches may sleep.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Forcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Quirks.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xe2 {

// --- 13.2.2 report formats

// Every format the kernel registers for version 20 and later, in the order of 13.2.2.
enum class OaFormat : uint8_t {
  Mpec8u64B8C8,
  Mpec8u32B8C8,
  Pec64u64,
  Pec64u64B8C8,
  Pec64u32,
  Pec32u64G1,
  Pec32u32G1,
  Pec32u64G2,
  Pec32u32G2,
  Pec36u64G1_32G2_4,
  Pec36u64G1_4G2_32,
  Count,
};
inline constexpr uint32_t kOaFormatCount = static_cast<uint32_t>(OaFormat::Count);

// DRM_XE_OA_FMT_TYPE_* (MemoryAndSubmission.UapiXe.md). Xe2 registers only OAM_MPEC and PEC formats.
enum class OaFormatType : uint8_t { Oag = 0, Oar = 1, Oam = 2, Oac = 3, OamMpec = 4, Pec = 5 };

struct Xe2OaFormatInfo {
  const char* name;           // "PEC64u64", ...
  OaFormatType type;
  uint8_t counter_select;     // the format code
  uint16_t bytes;             // report size
  uint8_t counter_size;       // OACONTROL bit 8: 1 = 64-bit counters
  uint8_t bc_report;          // OACONTROL bit 9: the B and C counters are reported
};
const Xe2OaFormatInfo& oa_format_info(OaFormat format);

// The user interface's 64-bit format value: type in bits 7:0, counter select in 15:8, counter size in 23:16, B/C report in 31:24
// (DRM_XE_OA_FORMAT_MASK_*). False for a value that names no format of 13.2.2 (bits above 31 must be 0).
[[nodiscard]] bool oa_format_from_uapi(uint64_t value, OaFormat* out);
uint64_t oa_format_to_uapi(OaFormat format);

// --- 13.2.1 units

// DRM_XE_OA_UNIT_TYPE_*.
enum class OaUnitType : uint8_t { Oag = 0, Oam = 1, OamSag = 2, Mert = 3 };
const char* oa_unit_type_name(OaUnitType type);

// The register block of a unit, as absolute BAR 0 offsets (the OAM blocks with the media displacement).
struct Xe2OaRegisters {
  uint32_t control = 0;
  uint32_t debug = 0;            // masked
  uint32_t status = 0;
  uint32_t head = 0;
  uint32_t tail = 0;
  uint32_t buffer = 0;
  uint32_t context_control = 0;
  uint32_t mmio_trigger = 0;
};

struct Xe2OaUnit {
  uint32_t id = 0;               // the device-wide number (the units of the primary GT first, then the media GT's)
  OaUnitType type = OaUnitType::Oag;
  Gt gt = Gt::Primary;
  uint8_t gt_index = 0;          // the unit index within its GT (13.2.1 column "Unit index")
  Xe2OaRegisters regs;
  EngineMask engines = 0;        // the fused engines attached to it (may be 0: the unit still works)
};

inline constexpr uint32_t kMaxOaUnits = 5;   // OAG, MERT OA, OAM SAG, SCMI 0, SCMI 1

struct Xe2OaUnits {
  Xe2OaUnit units[kMaxOaUnits];
  uint32_t count = 0;
  ArrayView<const Xe2OaUnit> view() const { return ArrayView<const Xe2OaUnit>(units, count); }
  const Xe2OaUnit* find(uint32_t id) const { return id < count ? &units[id] : nullptr; }
};

// The units of a part: OAG (and MERT OA on a part with a MERT) on the primary GT, OAM SAG and SCMI 0 (and SCMI 1 on a discrete part)
// on the media GT. `engines`: the fused engines of both GTs (7.4); each is attached to the unit 13.2.1 gives it.
Xe2OaUnits oa_units(const Xe2Identity& identity, EngineMask engines);
// The unit index within the GT that 13.2.1 attaches an engine to. False for the copy engines and gsccs0 (attached to none).
[[nodiscard]] bool oa_engine_unit(const Xe2Identity& identity, EngineId engine, uint8_t* gt_index);
// Whether a unit takes a format (13.2.1 last column, and workaround 14026746987 on the MERT unit).
bool oa_unit_accepts(const Xe2OaUnit& unit, OaFormat format, const Xe2DeviceWorkarounds& workarounds);
// The engine a stream that is bound to no exec queue runs its batches on: the first engine attached to its unit, else the first engine
// of the same GT that has a unit (13.2.3 step 7 says "a kernel context of the unit's engine"; the fallback for a unit with no engines
// is Linux's choice, see the status file's gaps). False when the GT has no engine with a unit.
[[nodiscard]] bool oa_batch_engine(const Xe2OaUnits& units, const Xe2OaUnit& unit, EngineId* out);
// Workaround 14026633728: the MERT OA buffer must be local memory.
bool oa_buffer_in_local_memory(const Xe2OaUnit& unit, const Xe2DeviceWorkarounds& workarounds);

// The format value of a control register (13.2.2): the counter select in the unit's counter-select field (OAG 4:2; OAM, MERT, OAR
// and OAC 3:1), the B/C bit 9 and the counter-size bit 8.
uint32_t oa_format_control(OaFormat format, bool oag_layout);

// OABUFFER bits 5:3 and whether OA_DEBUG bit 12 is needed, for a buffer of `bytes` (a power of two from 128 KiB to 128 MiB). False
// for any other size.
[[nodiscard]] bool oa_buffer_size_field(uint64_t bytes, uint32_t* field, bool* large);
inline constexpr uint64_t kOaMinBufferBytes = 128u * 1024u;
inline constexpr uint64_t kOaMaxBufferBytes = 128u * 1024u * 1024u;
inline constexpr uint64_t kOaDefaultBufferBytes = 16u * 1024u * 1024u;
// The ring a stream uses (13.2.3 step 2): an OAG unit that samples on version 20 and later fills only whole reports.
uint64_t oa_ring_bytes(uint64_t buffer_bytes, uint32_t report_bytes, bool oag_sampling);
// The sampling period of exponent e (0 to 31): 2^(e+1) ticks of the reference clock, in nanoseconds. 0 for a bad exponent or clock.
uint64_t oa_period_ns(uint32_t exponent, uint32_t reference_hz);
inline constexpr uint32_t kOaMaxPeriodExponent = 31;

// --- 13.2.5 configuration registers

bool oa_register_allowed(uint32_t offset);

enum class OaConfigCheck : uint8_t {
  Ok,
  Empty,          // no registers
  OddLength,      // the pairs view does not hold whole (offset, value) pairs
  Unaligned,      // an offset that is not a multiple of 4
  NotAllowed,     // an offset outside 13.2.5
  LatencyBit,     // workaround 14026779378: SYS_MEM_LAT_MEASURE bit 31 on Crescent Island
};
const char* oa_config_check_name(OaConfigCheck check);
// Checks a configuration given as (offset, value) pairs. `bad_pair` (may be null) gets the index of the first refused pair.
[[nodiscard]] OaConfigCheck check_oa_config(ArrayView<const uint32_t> pairs, const Xe2DeviceWorkarounds& workarounds,
                                            uint32_t* bad_pair = nullptr);

// The batch of step 7: MI_LOAD_REGISTER_IMM commands of at most 126 registers each, in order, then MI_BATCH_BUFFER_END.
inline constexpr uint32_t kOaLriMaxRegisters = 126;
uint64_t oa_config_batch_dwords(uint64_t registers);
[[nodiscard]] bool build_oa_config_batch(ArrayView<const uint32_t> pairs, ArrayView<uint32_t> out, uint32_t* used);

// --- 13.2.2 report layout

inline constexpr uint32_t kOaReportHeaderBytes = 32;
inline constexpr uint32_t kOaReasonMmioTrigger = 1u << 6;   // report id bit 25

struct Xe2OaReportHeader {
  uint32_t report_id = 0;
  uint8_t reason = 0;            // report id bits 25:19
  uint64_t timestamp = 0;        // reference-clock ticks
  uint32_t context_id = 0;       // 0xFFFFFFFF: none
  uint64_t gpu_clock = 0;
  bool mmio_trigger() const { return (reason & kOaReasonMmioTrigger) != 0; }
};
// The 32-byte header of a report of `format`. False unless `report` is exactly one report of that format.
[[nodiscard]] bool decode_oa_report_header(ConstByteView report, OaFormat format, Xe2OaReportHeader* out);

// The counter banks 13.2.2 places: PEC (PEC64u64: 64 counters of 64 bits at byte 32), and the media formats' A (media), B and C.
enum class OaCounterBank : uint8_t { Pec, A, B, C };
// Counter `index` of `bank` in one whole report. False for a bank or index the format does not have, or for a PEC format other than
// PEC64u64 (13.2.2 gives no layout for them).
[[nodiscard]] bool oa_report_counter(ConstByteView report, OaFormat format, OaCounterBank bank, uint32_t index, uint64_t* out);

// OASTATUS bits 6, 2, 1, 0 as the user interface numbers them (DRM_XE_OASTATUS_*: bit 6 becomes bit 3).
uint32_t oa_status_to_uapi(uint32_t oastatus);

// --- streams

// Runs a batch on the GPU and waits for it to finish. `queue` is the stream's exec queue, or 0 for a kernel context of `engine`.
class IXe2OaBatchRunner {
 public:
  virtual ~IXe2OaBatchRunner() = default;
  [[nodiscard]] virtual bool run_batch(EngineId engine, uint64_t queue, ArrayView<const uint32_t> batch) = 0;
};

enum class OaStatus : uint8_t {
  Ok,
  BadArgument,      // no such unit, a bad buffer, size, exponent, or an engine that is not attached to the unit
  BadFormat,        // a format the unit does not take
  BadConfig,        // a configuration check_oa_config refuses
  Busy,             // the unit already has a stream
  NotOpen,          // no stream on the unit
  NoEngine,         // nothing on the unit's GT can run the stream's batches
  Forcewake,        // a well of the stream's GT did not acknowledge
  BatchFailed,      // the configuration or context batch did not run
  OutOfMemory,
  NoSpace,          // read: the output is smaller than one report while reports wait
  Stopped,          // read: the tail pointer is outside the ring (the unit stopped or was reset)
  DisableTimeout,   // OACONTROL bit 0 did not clear in 50 ms (the stream is disabled or closed anyway)
  Disabled,         // read on a disabled stream
};
const char* oa_status_name(OaStatus status);

struct Xe2OaStreamParams {
  uint32_t unit = 0;                     // Xe2OaUnit::id
  OaFormat format = OaFormat::Pec64u64;
  bool sample = true;                    // reports are wanted (DRM_XE_OA_PROPERTY_SAMPLE_OA)
  bool periodic = false;
  uint32_t period_exponent = 0;          // 0 to 31
  bool disabled = false;                 // open without enabling (DRM_XE_OA_PROPERTY_OA_DISABLED)
  uint64_t queue = 0;                    // the exec queue the stream is bound to (0: none)
  EngineId queue_engine = EngineId::Rcs0;   // with a queue: the engine it runs on (must be attached to the unit)
  uint32_t ggtt_address = 0;             // the buffer, 64-byte aligned, below 4 GiB
  ByteView buffer;                       // its CPU view, at least buffer_bytes long
  uint64_t buffer_bytes = kOaDefaultBufferBytes;
  ArrayView<const uint32_t> config;      // the metric configuration, (offset, value) pairs; copied by open()
};

struct Xe2OaRead {
  OaStatus status = OaStatus::Ok;
  uint64_t bytes = 0;                    // whole reports copied
  uint32_t oa_status = 0;                // the OASTATUS bits found and cleared by this read, user-interface numbering
};

class IntelXe2Oa {
 public:
  // `engines`: the fused engines (7.4). `reference_hz`: the GT reference clock (7.3), the OA timestamp frequency.
  IntelXe2Oa(IntelXe2Mmio& mmio, IntelXe2Forcewake& forcewake, driver::ITimeSource& time, allocators::IAllocator& allocator,
             IXe2OaBatchRunner& runner, const Xe2Identity& identity, EngineMask engines, uint32_t reference_hz);
  IntelXe2Oa(const IntelXe2Oa&) = delete;
  IntelXe2Oa& operator=(const IntelXe2Oa&) = delete;
  ~IntelXe2Oa();

  const Xe2OaUnits& units() const { return units_; }
  uint32_t timestamp_hz() const { return reference_hz_; }

  // At driver load (13.2.3, last paragraph): 0 in every unit's control register, OA_DEBUG bit 14 set. The caller holds the wells.
  void reset_units();

  // Steps 1 to 7, then 8 and 9 unless `params.disabled`. Everything done is undone on failure.
  [[nodiscard]] OaStatus open(const Xe2OaStreamParams& params);
  // Steps 8 and 9 (DRM_XE_OBSERVATION_IOCTL_ENABLE). Ok if already enabled.
  [[nodiscard]] OaStatus enable(uint32_t unit);
  // Clears the control register and waits for bit 0 (DRM_XE_OBSERVATION_IOCTL_DISABLE). Ok if already disabled.
  [[nodiscard]] OaStatus disable(uint32_t unit);
  // A new metric configuration on an open stream (DRM_XE_OBSERVATION_IOCTL_CONFIG, step 7 again).
  [[nodiscard]] OaStatus set_config(uint32_t unit, ArrayView<const uint32_t> config);
  // Bytes of complete reports waiting (step 10). 0 for a disabled or closed stream.
  uint64_t available(uint32_t unit);
  // Reading steps 1 to 6: whole reports into `out`; the rest stay for the next read.
  Xe2OaRead read(uint32_t unit, ByteView out);
  // The OASTATUS bits gathered by reads since the last call (DRM_XE_OBSERVATION_IOCTL_STATUS), then cleared.
  uint32_t take_status(uint32_t unit);
  // Closing: disable, OA_DEBUG bit 14, context counters off, RPM_CONFIG1 bit 9 (GT versions below 35), SQCNT1, the wells released.
  // The stream is closed even when a step fails; the first failure is returned.
  OaStatus close(uint32_t unit);
  bool is_open(uint32_t unit);
  bool is_enabled(uint32_t unit);
  uint64_t ring_bytes(uint32_t unit);

 private:
  struct Stream {
    bool open = false;
    bool enabled = false;
    bool wells = false;
    bool context_counters = false;
    OaFormat format = OaFormat::Pec64u64;
    bool sample = true;
    bool periodic = false;
    uint32_t exponent = 0;
    uint64_t queue = 0;
    EngineId engine = EngineId::Rcs0;   // the engine of its batches (the queue's or oa_batch_engine's)
    uint32_t ggtt = 0;
    ByteView buffer;
    uint64_t buffer_bytes = 0;
    uint32_t size_field = 0;
    bool large = false;
    uint32_t ring = 0;
    uint32_t report = 0;
    uint32_t head = 0;                  // offsets in the ring
    uint32_t tail = 0;
    uint32_t status = 0;                // gathered, user-interface numbering
  };

  uint32_t debug_value(const Stream& s) const;
  uint32_t control_mask(const Xe2OaUnit& unit) const;
  uint32_t control_value(const Xe2OaUnit& unit, const Stream& s) const;
  uint32_t gt_version(Gt gt) const;
  void rmw(uint32_t offset, uint32_t clear, uint32_t set);
  [[nodiscard]] OaStatus run_config(Stream& s, ArrayView<const uint32_t> pairs);
  [[nodiscard]] OaStatus context_counters(const Xe2OaUnit& unit, Stream& s, bool enable);
  void enable_locked(const Xe2OaUnit& unit, Stream& s);
  [[nodiscard]] OaStatus disable_locked(const Xe2OaUnit& unit, Stream& s);
  OaStatus teardown_locked(const Xe2OaUnit& unit, Stream& s);
  uint64_t available_locked(const Xe2OaUnit& unit, Stream& s, bool* stopped);
  uint32_t ring_taken(const Stream& s, uint32_t to, uint32_t from) const { return (to + s.ring - from) % s.ring; }
  bool report_landed(const Stream& s, uint32_t offset) const;
  void clear_report(Stream& s, uint32_t offset);
  void copy_report(const Stream& s, uint32_t offset, ByteView out) const;

  IntelXe2Mmio& mmio_;
  IntelXe2Forcewake& forcewake_;
  driver::ITimeSource& time_;
  allocators::IAllocator& allocator_;
  IXe2OaBatchRunner& runner_;
  const Xe2Identity identity_;
  const Xe2DeviceWorkarounds workarounds_;
  const Xe2OaUnits units_;
  const uint32_t reference_hz_;

  kernel::Mutex mutex_;
  Stream streams_[kMaxOaUnits];
};

}  // namespace hardware::intel_xe2
