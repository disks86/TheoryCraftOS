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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalcon.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::nv_falcon {
namespace {

// PMC_ENABLE (0x000200) holds the enable bits of every engine of the GPU, and each falcon changes its own bits with a read-modify-write:
// two falcons reset at once on different threads would otherwise lose one of the writes and leave an engine disabled (or enabled). One lock
// for all GPUs: the update is two register accesses, taken only on a reset.
kernel::Mutex g_pmc_mutex;

constexpr uint32_t kAutoIncrementWrite = 1u << 24;   // IMEMC / DMEMC / EMEMC bit 24
constexpr uint32_t kAutoIncrementRead = 1u << 25;    // DMEMC / EMEMC bit 25
constexpr uint32_t kImemSecure = 1u << 28;
constexpr uint32_t kStartCpu = 1u << 1;              // CPUCTL / CPUCTL_ALIAS STARTCPU
constexpr uint32_t kTranscfgMask = 0x10007;          // the bits a physical DMA set-up updates in TRANSCFG (section 6)
constexpr uint32_t kTranscfgPhysical = 1u << 2;
constexpr uint32_t kFbifCtlOffset = reg::kFbifCtl - reg::kFbifTranscfgBase;   // FBIF_CTL relative to the FB interface base
constexpr uint32_t kDmaSize256 = 6u << 8;            // DMATRFCMD SIZE: log2(256) - 2
constexpr uint32_t kBcrValid = 1u << 0, kBcrRiscv = 1u << 4, kBcrBrfetch = 1u << 8;
constexpr uint32_t kBindRequested = 5, kBindIdle = 0;
constexpr uint32_t kIcdReadStatus3 = 0x30e;          // ICD_CMD: opcode 0xe RSTAT, index 3 (7.2)
constexpr uint32_t kSec2IntrVector = 0x3e0;          // GA102 SEC2 interrupt vector (Falcon.md sections 4 and 14; not in the register table)

// The little-endian word `index` of `bytes`, with the bytes past the end as zero (a trailing partial word is written zero-filled).
uint32_t word_at(ConstByteView bytes, uint64_t index) {
  uint32_t word = 0;
  const uint64_t first = index * 4;
  for (uint32_t i = 0; i < 4; ++i) {
    uint8_t byte = 0;
    (void)bytes.try_get(first + i, &byte);   // (a byte past the end stays 0)
    word |= uint32_t{byte} << (8 * i);
  }
  return word;
}

// Stores the low bytes of `word` at word `index` of `out`, as far as `out` reaches (a trailing partial word keeps its low bytes).
void store_word(ByteView out, uint64_t index, uint32_t word) {
  const uint64_t first = index * 4;
  for (uint32_t i = 0; i < 4 && first + i < out.size(); ++i) out[first + i] = static_cast<uint8_t>(word >> (8 * i));
}

constexpr uint64_t round_up_256(uint64_t bytes) { return (bytes + (kBlockBytes - 1)) & ~uint64_t{kBlockBytes - 1}; }

// Whether [address, address + bytes) lies inside a memory of `limit` bytes, without wrapping.
constexpr bool fits(uint64_t address, uint64_t bytes, uint64_t limit) { return address <= limit && bytes <= limit - address; }

}  // namespace

const char* nv_falcon_exception_name(uint8_t cause) {
  switch (cause) {
    case 0x00: return "TRAP0";
    case 0x01: return "TRAP1";
    case 0x02: return "TRAP2";
    case 0x03: return "TRAP3";
    case 0x08: return "ILL_INS";
    case 0x09: return "INV_INS";
    case 0x0a: return "MISS_INS";
    case 0x0b: return "DHIT_INS";
    case 0x0d: return "SP_OVERFLOW";
    case 0x0f: return "BRKPT_INS";
    case 0x10: return "DMEM_MISS_INS";
    case 0x11: return "DMEM_DHIT_INS";
    case 0x12: return "DMEM_PAFAULT_INS";
    case 0x13: return "DMEM_PERMISSION_INS";
    case 0x15: return "BROM_CALL_INS";
    case 0x16: return "KMEM_VIOLATION_INS";
    case 0x17: return "BMEM_PERMISSION_INS";
    default: return "unknown";
  }
}

NvFalconStatus NvFalcon::check_ready() const { return probed_ ? NvFalconStatus::Ok : NvFalconStatus::NotProbed; }

NvFalconStatus NvFalcon::wait(uint32_t offset, uint32_t bits, uint32_t expected, uint64_t timeout_us, uint64_t interval_us) {
  uint32_t last = 0;
  const bool done = poll(offset, bits, expected, timeout_us, interval_us, &last);
  // All-ones is never a falcon register's value: the device is gone, even when those bits happen to match.
  if (last == 0xffffffffu) [[unlikely]] return NvFalconStatus::DeviceLost;
  if (done) return NvFalconStatus::Ok;
  if (nv_falcon_priv_error(last)) [[unlikely]] return NvFalconStatus::PrivBlocked;
  return NvFalconStatus::Timeout;
}

// --- Capabilities

NvFalconStatus NvFalcon::probe() {
  NvFalconCapabilities caps;
  if (!config_.version0) {
    const uint32_t hwcfg1 = read(reg::kHwcfg1);
    if (hwcfg1 == 0xffffffffu) [[unlikely]] return NvFalconStatus::DeviceLost;
    if (nv_falcon_priv_error(hwcfg1)) [[unlikely]] return NvFalconStatus::PrivBlocked;
    caps.version = static_cast<uint8_t>(reg::kHwcfg1_CoreRev.take(hwcfg1));
    caps.security_model = static_cast<uint8_t>(reg::kHwcfg1_SecurityModel.take(hwcfg1));
    caps.subversion = static_cast<uint8_t>(reg::kHwcfg1_CoreRevSubversion.take(hwcfg1));
    caps.imem_ports = static_cast<uint8_t>(reg::kHwcfg1_ImemPorts.take(hwcfg1));
    caps.dmem_ports = static_cast<uint8_t>(reg::kHwcfg1_DmemPorts.take(hwcfg1));
    caps.secret = caps.security_model != 0;
  } else {
    caps.secret = config_.secret_v0;   // version 0: only SEC at 0x087000 has a secret key (section 1)
  }
  const uint32_t hwcfg = read(reg::kHwcfg);
  if (hwcfg == 0xffffffffu) [[unlikely]] return NvFalconStatus::DeviceLost;
  if (nv_falcon_priv_error(hwcfg)) [[unlikely]] return NvFalconStatus::PrivBlocked;
  caps.imem_bytes = reg::kHwcfg_ImemSize.take(hwcfg) * kBlockBytes;
  caps.dmem_bytes = reg::kHwcfg_DmemSize.take(hwcfg) * kBlockBytes;
  capabilities_ = caps;
  probed_ = true;
  return NvFalconStatus::Ok;
}

// --- Reset (7.1)

void NvFalcon::reset_prepare() {
  if (!config_.reset_prep) return;
  // Poll reset_ready for up to 150 us and continue whatever it says: on some parts it never sets (16).
  (void)poll(reg::kHwcfg2, reg::kHwcfg2_ResetReady.mask(), reg::kHwcfg2_ResetReady.mask(), kResetReadyTimeoutUs, 1);
}

NvFalconStatus NvFalcon::wait_scrubbing() {
  if (config_.scrub == NvFalconScrub::None) return NvFalconStatus::Ok;
  (void)mask(reg::kMailbox0, 0, 0);   // the dummy read-modify-write that precedes the wait (7.1 step 2.4)
  constexpr uint32_t kScrubbing = 0x6;      // DMACTL bits 2:1: DMEM and IMEM scrubbing
  switch (config_.scrub) {
    case NvFalconScrub::Legacy: return wait(reg::kDmactl, kScrubbing, 0, kScrubLegacyTimeoutUs, kLongPollUs);
    case NvFalconScrub::Dmactl: return wait(reg::kDmactl, kScrubbing, 0, kScrubDmactlTimeoutUs, kShortPollUs);
    case NvFalconScrub::Hwcfg2: return wait(reg::kHwcfg2, reg::kHwcfg2_MemScrubbing.mask(), 0, kScrubHwcfg2TimeoutUs, kShortPollUs);
    case NvFalconScrub::None: break;
  }
  return NvFalconStatus::Ok;
}

NvFalconStatus NvFalcon::engine_reset() {
  if (!config_.engine_reset) [[unlikely]] return NvFalconStatus::Unsupported;
  reset_prepare();
  (void)mask(reg::kEngine, reg::kEngine_Reset.mask(), reg::kEngine_Reset.mask());
  time_.delay_us(kEngineResetDelayUs);
  (void)mask(reg::kEngine, reg::kEngine_Reset.mask(), 0);
  return wait_scrubbing();
}

NvFalconStatus NvFalcon::select_falcon_core() {
  if (!config_.core_select) return NvFalconStatus::Ok;   // before GA102 there is no core to select
  if (config_.falcon2 == 0) [[unlikely]] return NvFalconStatus::Unsupported;
  const uint32_t bcr = read2(reg::kP2BcrCtrl);
  if (bcr == 0xffffffffu) [[unlikely]] return NvFalconStatus::DeviceLost;
  // A priv error means BCR_CTRL is locked, and RM then takes the RISC-V core as selected: the falcon core cannot be had (7.1).
  if (nv_falcon_priv_error(bcr)) [[unlikely]] return NvFalconStatus::PrivBlocked;
  if ((bcr & kBcrRiscv) == 0) return NvFalconStatus::Ok;
  write2(reg::kP2BcrCtrl, 0);
  uint32_t last = 0;
  if (bar0_.poll32(uint64_t{config_.base} + config_.falcon2 + reg::kP2BcrCtrl, kBcrValid, kBcrValid, time_, kCoreSelectTimeoutUs, kShortPollUs, &last)) {
    return NvFalconStatus::Ok;
  }
  if (last == 0xffffffffu) [[unlikely]] return NvFalconStatus::DeviceLost;
  return NvFalconStatus::Timeout;
}

void NvFalcon::pmc_enable(bool on) {
  kernel::ScopedMutex guard(g_pmc_mutex);
  if (config_.pmc_enable != 0) (void)bar0_.update32(reg::kPmcEnable, config_.pmc_enable, on ? config_.pmc_enable : 0);
  if (config_.reset_register != 0) (void)bar0_.update32(config_.reset_register, 1, on ? 1 : 0);
}

bool NvFalcon::pmc_enabled() {
  bool enabled = true;
  if (config_.pmc_enable != 0) enabled &= (bar0_.read32(reg::kPmcEnable) & config_.pmc_enable) == config_.pmc_enable;
  if (config_.reset_register != 0) enabled &= (bar0_.read32(config_.reset_register) & 1) != 0;
  return enabled;
}

void NvFalcon::write_rm() { write(reg::kRm, bar0_.read32(reg::kPmcBoot0)); }

NvFalconStatus NvFalcon::disable() {
  NvFalconStatus status = select_falcon_core();
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  (void)mask(reg::kItfen, 0x3, 0);
  write(reg::kIrqmclr, 0xffffffffu);
  if (config_.pmc_enable != 0 || config_.reset_register != 0) {
    reset_prepare();
    pmc_enable(false);
  }
  if (config_.engine_reset) {
    status = engine_reset();
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  }
  return NvFalconStatus::Ok;
}

NvFalconStatus NvFalcon::enable() {
  NvFalconStatus status;
  if (config_.engine_reset) {
    status = engine_reset();
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  }
  status = select_falcon_core();
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  pmc_enable(true);
  status = wait_scrubbing();
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  write_rm();
  return NvFalconStatus::Ok;
}

NvFalconStatus NvFalcon::reset() {
  const NvFalconStatus status = disable();
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  return enable();
}

NvFalconStatus NvFalcon::reset_into_riscv() {
  if (!config_.riscv || !config_.riscv_ga102_layout || config_.falcon2 == 0) [[unlikely]] return NvFalconStatus::Unsupported;
  const NvFalconStatus status = engine_reset();
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  write2(reg::kP2BcrCtrl, kBcrValid | kBcrRiscv | kBcrBrfetch);
  return NvFalconStatus::Ok;
}

bool NvFalcon::riscv_active() {
  if (!config_.riscv || config_.falcon2 == 0) return false;
  const uint32_t value = config_.riscv_ga102_layout ? read2(reg::kP2RiscvCpuctlGa102) : read2(reg::kP2RiscvCoreSwitchRiscvStatusTu102);
  if (value == 0xffffffffu || nv_falcon_priv_error(value)) return false;
  return config_.riscv_ga102_layout ? (value & (1u << 7)) != 0 : (value & 1u) != 0;
}

bool NvFalcon::riscv_halted() {
  if (!config_.riscv || !config_.riscv_ga102_layout || config_.falcon2 == 0) return false;
  const uint32_t value = read2(reg::kP2RiscvCpuctlGa102);
  if (value == 0xffffffffu || nv_falcon_priv_error(value)) return false;
  return (value & (1u << 4)) != 0;
}

// --- PIO (section 6)

NvFalconStatus NvFalcon::imem_write(uint32_t address, ConstByteView code, uint32_t tag, bool secure, uint8_t port, bool pad) {
  NvFalconStatus status = check_ready();
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if (capabilities_.version < 3) [[unlikely]] return NvFalconStatus::Unsupported;   // version 0..2: legacy_upload()
  const uint8_t ports = capabilities_.imem_ports ? capabilities_.imem_ports : 1;
  if ((address & (kBlockBytes - 1)) != 0 || port >= ports) [[unlikely]] return NvFalconStatus::BadArgument;
  if (code.empty()) return NvFalconStatus::Ok;
  const uint64_t padded = round_up_256(code.size());
  if (!fits(address, padded, capabilities_.imem_bytes)) [[unlikely]] return NvFalconStatus::OutOfRange;
  const uint64_t blocks = padded / kBlockBytes;
  if (tag > 0xffffu || blocks - 1 > 0xffffu - tag) [[unlikely]] return NvFalconStatus::BadArgument;   // IMEMT holds 16 bits
  const uint32_t control_offset = reg::kImemc + reg::kImemPortStride * port;
  write(control_offset, kAutoIncrementWrite | (secure ? kImemSecure : 0) | address);
  const uint64_t words = pad ? padded / 4 : (code.size() + 3) / 4;
  for (uint64_t word = 0; word < words; ++word) {
    if ((word & (kBlockBytes / 4 - 1)) == 0) write(reg::kImemt + reg::kImemPortStride * port, static_cast<uint32_t>(tag + word / (kBlockBytes / 4)));
    write(reg::kImemd + reg::kImemPortStride * port, word_at(code, word));
  }
  return NvFalconStatus::Ok;
}

NvFalconStatus NvFalcon::data_port(uint32_t address, uint64_t bytes, uint8_t port, uint32_t* control, uint32_t* data, uint32_t* offset) const {
  NvFalconStatus status = check_ready();
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if ((address & 3) != 0) [[unlikely]] return NvFalconStatus::BadArgument;
  const uint8_t ports = capabilities_.dmem_ports ? capabilities_.dmem_ports : 1;
  if (port >= ports) [[unlikely]] return NvFalconStatus::BadArgument;
  if (address >= kEmemAddress) {
    if (!config_.emem) [[unlikely]] return NvFalconStatus::Unsupported;
    // EMEMC addresses bytes with 16 bits (bits 15:8 block, 7:2 word): the window is at most 64 KiB; HWCFG does not report its size.
    const uint32_t emem_offset = address - kEmemAddress;
    if (!fits(emem_offset, bytes, 0x10000)) [[unlikely]] return NvFalconStatus::OutOfRange;
    *control = reg::kEmemc + reg::kEmemPortStride * port;
    *data = reg::kEmemd + reg::kEmemPortStride * port;
    *offset = emem_offset;
    return NvFalconStatus::Ok;
  }
  if (!fits(address, bytes, capabilities_.dmem_bytes)) [[unlikely]] return NvFalconStatus::OutOfRange;
  *control = reg::kDmemc + reg::kDmemPortStride * port;
  *data = reg::kDmemd + reg::kDmemPortStride * port;
  *offset = address;
  return NvFalconStatus::Ok;
}

NvFalconStatus NvFalcon::dmem_write(uint32_t address, ConstByteView bytes, uint8_t port) {
  uint32_t control = 0, data = 0, offset = 0;
  // (the range is checked on the whole words written: a trailing partial word still writes four bytes)
  const NvFalconStatus status = data_port(address, (bytes.size() + 3) & ~uint64_t{3}, port, &control, &data, &offset);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if (bytes.empty()) return NvFalconStatus::Ok;
  write(control, kAutoIncrementWrite | offset);
  const uint64_t words = (bytes.size() + 3) / 4;
  for (uint64_t i = 0; i < words; ++i) write(data, word_at(bytes, i));
  return NvFalconStatus::Ok;
}

NvFalconStatus NvFalcon::dmem_read(uint32_t address, ByteView out, uint8_t port) {
  uint32_t control = 0, data = 0, offset = 0;
  const NvFalconStatus status = data_port(address, (out.size() + 3) & ~uint64_t{3}, port, &control, &data, &offset);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if (out.empty()) return NvFalconStatus::Ok;
  write(control, kAutoIncrementRead | offset);
  const uint64_t words = (out.size() + 3) / 4;
  for (uint64_t i = 0; i < words; ++i) store_word(out, i, read(data));
  return NvFalconStatus::Ok;
}

NvFalconStatus NvFalcon::dmem_zero_from(uint32_t from, uint8_t port) {
  NvFalconStatus status = check_ready();
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if ((from & 3) != 0 || port != 0) [[unlikely]] return NvFalconStatus::BadArgument;
  if (from > capabilities_.dmem_bytes) [[unlikely]] return NvFalconStatus::OutOfRange;
  if (from == capabilities_.dmem_bytes) return NvFalconStatus::Ok;
  if (capabilities_.version < 3) [[unlikely]] return NvFalconStatus::Unsupported;   // version 0..2: legacy_upload(zero_fill_to)
  write(reg::kDmemc, kAutoIncrementWrite | from);
  for (uint32_t at = from; at < capabilities_.dmem_bytes; at += 4) write(reg::kDmemd, 0);
  return NvFalconStatus::Ok;
}

NvFalconStatus NvFalcon::legacy_upload(bool code, ConstByteView data, uint32_t zero_fill_to) {
  NvFalconStatus status = check_ready();
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if (capabilities_.version >= 3) [[unlikely]] return NvFalconStatus::Unsupported;   // version 3+ has IMEMC/DMEMC
  if ((zero_fill_to & 3) != 0) [[unlikely]] return NvFalconStatus::BadArgument;
  const uint64_t limit = code ? capabilities_.imem_bytes : capabilities_.dmem_bytes;
  const uint64_t words = (data.size() + 3) / 4;
  const uint64_t total = zero_fill_to / 4 > words ? zero_fill_to / 4 : words;
  if (!fits(0, total * 4, limit)) [[unlikely]] return NvFalconStatus::OutOfRange;
  write(reg::kUpload, code ? 0x00100000u : 0u);
  for (uint64_t i = 0; i < words; ++i) write(reg::kUploadData, word_at(data, i));
  for (uint64_t i = words; i < total; ++i) write(reg::kUploadData, 0);
  return NvFalconStatus::Ok;
}

// --- DMA (section 6)

void NvFalcon::enable_physical_dma(uint8_t index, NvFalconDmaTarget target) {
  (void)mask(config_.fbif + kFbifCtlOffset, reg::kFbifCtl_AllowPhysNoCtx.mask(), reg::kFbifCtl_AllowPhysNoCtx.mask());
  write(reg::kDmactl, 0);
  (void)mask(config_.fbif + 4u * (index & 7u), kTranscfgMask, kTranscfgPhysical | static_cast<uint32_t>(target));
}

NvFalconStatus NvFalcon::dma_load(const NvFalconDmaLoad& load) {
  NvFalconStatus status = check_ready();
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if (load.dma_index > 7 || (load.set_dmtag && load.imem) || (load.secure && !load.imem)) [[unlikely]] return NvFalconStatus::BadArgument;
  if (load.bytes == 0) return NvFalconStatus::Ok;
  const uint64_t rounded = round_up_256(load.bytes);
  if (!fits(load.source_offset, rounded, load.source.size())) [[unlikely]] return NvFalconStatus::BadArgument;
  if ((load.falcon_address & (kBlockBytes - 1)) != 0 || (load.tag & (kBlockBytes - 1)) != 0) [[unlikely]] return NvFalconStatus::BadArgument;
  if (!fits(load.falcon_address, rounded, load.imem ? capabilities_.imem_bytes : capabilities_.dmem_bytes)) [[unlikely]] {
    return NvFalconStatus::OutOfRange;
  }
  if (load.tag > UINT32_MAX - rounded) [[unlikely]] return NvFalconStatus::BadArgument;   // FBOFFS of the last chunk must fit
  const uint64_t source = driver::dma_bus_address(load.source.data()) + load.source_offset;
  if (source < load.tag) [[unlikely]] return NvFalconStatus::BadArgument;
  const uint64_t base = source - load.tag;
  if ((base & (kBlockBytes - 1)) != 0 || (base >> 49) != 0) [[unlikely]] return NvFalconStatus::BadArgument;
  // Version 3 falcons have no DMATRFBASE1 (the offset is UC_STATUS there): their sources must lie below 2^40.
  if (capabilities_.version <= 3 && (base >> 40) != 0) [[unlikely]] return NvFalconStatus::BadArgument;

  const uint32_t command = kDmaSize256 | (load.imem ? reg::kDmatrfcmd_Imem.mask() : 0) | (load.secure ? reg::kDmatrfcmd_Sec.place(1) : 0) |
                           reg::kDmatrfcmd_Ctxdma.place(load.dma_index) | (load.set_dmtag ? reg::kDmatrfcmd_SetDmtag.mask() : 0);
  // Writing the DMATRF* registers while the queue is full corrupts the queued transfer: wait for room first (NVIDIA RM).
  status = wait(reg::kDmatrfcmd, reg::kDmatrfcmd_Full.mask(), 0, kDmaChunkTimeoutUs, kLongPollUs);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  write(reg::kDmatrfbase, static_cast<uint32_t>(base >> 8));
  if (capabilities_.version > 3) write(reg::kDmatrfbase1, static_cast<uint32_t>(base >> 40));
  for (uint64_t at = 0; at < rounded; at += kBlockBytes) {
    status = wait(reg::kDmatrfcmd, reg::kDmatrfcmd_Full.mask(), 0, kDmaChunkTimeoutUs, kLongPollUs);
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
    write(reg::kDmatrfmoffs, static_cast<uint32_t>(load.falcon_address + at));
    write(reg::kDmatrffboffs, static_cast<uint32_t>(load.tag + at));
    write(reg::kDmatrfcmd, command);
    status = wait(reg::kDmatrfcmd, reg::kDmatrfcmd_Idle.mask(), reg::kDmatrfcmd_Idle.mask(), kDmaChunkTimeoutUs, kLongPollUs);
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  }
  return NvFalconStatus::Ok;
}

// --- Instance binding (7.2)

uint32_t NvFalcon::bind_state() {
  if (config_.bind_state == NvFalconBindState::Icd) {
    write(reg::kIcdCmd, kIcdReadStatus3);
    return reg::kBindState_BindStat.take(read(reg::kIcdRdata));
  }
  return reg::kBindState_BindStat.take(read(reg::kBindState));
}

NvFalconStatus NvFalcon::wait_bind_state(uint32_t state, bool with_interrupt) {
  const bool ok = driver::IRegisterSpace::poll(time_, kBindTimeoutUs, kShortPollUs, [&] {
    if (with_interrupt && (read(reg::kIrqstat) & reg::kIrqCtxsw) == 0) return false;
    return bind_state() == state;
  });
  if (ok) return NvFalconStatus::Ok;
  return read(reg::kIrqstat) == 0xffffffffu ? NvFalconStatus::DeviceLost : NvFalconStatus::Timeout;
}

NvFalconStatus NvFalcon::bind_instance(NvFalconInstanceTarget target, uint64_t address) {
  if ((address & 0xfff) != 0 || (address >> 12) > reg::kNxtctx_Inst.mask()) [[unlikely]] return NvFalconStatus::BadArgument;
  const uint32_t value = reg::kNxtctx_Valid.mask() | reg::kNxtctx_Target.place(static_cast<uint32_t>(target)) | static_cast<uint32_t>(address >> 12);
  (void)mask(reg::kItfen, reg::kItfen_Ctxen.mask(), reg::kItfen_Ctxen.mask());
  if (config_.pmu_bind) {
    // The PMU's DMA indices: UCODE and PHYS_VID physical video memory, VIRT virtual, then coherent and non-coherent system memory.
    static constexpr uint32_t kPmuIndices[5] = {4, 0, 4, 5, 6};
    for (uint32_t i = 0; i < 5; ++i) write(config_.fbif + 4 * i, kPmuIndices[i]);
    (void)mask(reg::kDebug1, reg::kDebug1_CtxswMode.mask(), reg::kDebug1_CtxswMode.mask());
    write(reg::kPmuNewInstblk, value);
  } else {
    (void)mask(config_.fbif + 4, 0x7, 0);   // DMA index 1 (VIRT) becomes virtual
    write(reg::kNxtctx, value);
    (void)mask(reg::kDebug1, reg::kDebug1_CtxswMode.mask(), reg::kDebug1_CtxswMode.mask());
    (void)mask(reg::kEngctl, reg::kEngctl_SwitchContext.mask(), reg::kEngctl_SwitchContext.mask());
  }
  NvFalconStatus status = wait_bind_state(kBindRequested, config_.bind_interrupt);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  write(reg::kIrqsclr, reg::kIrqCtxsw);
  (void)mask(reg::kCtxack, reg::kCtxack_LoadAck.mask(), reg::kCtxack_LoadAck.mask());
  return wait_bind_state(kBindIdle, false);
}

// --- Boot (7.5)

void NvFalcon::start_cpu(bool force_cpuctl) {
  if (!force_cpuctl && (read(reg::kCpuctl) & reg::kCpuctl_AliasEn.mask()) != 0) {
    write(reg::kCpuctlAlias, kStartCpu);
  } else {
    write(reg::kCpuctl, kStartCpu);
  }
}

NvFalconStatus NvFalcon::boot(const NvFalconBoot& request, NvFalconBootResult* result) {
  write(reg::kMailbox0, request.has_mailbox0 ? request.mailbox0 : kMailboxSentinel);
  if (request.has_mailbox1) write(reg::kMailbox1, request.mailbox1);
  write(reg::kBootvec, request.boot_vector);
  start_cpu(request.force_cpuctl);
  if (!request.wait) return NvFalconStatus::Ok;
  const NvFalconStatus status = wait(reg::kCpuctl, reg::kCpuctl_Halted.mask(), reg::kCpuctl_Halted.mask(), request.timeout_us, kLongPollUs);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  NvFalconBootResult outcome;
  outcome.mailbox0 = read(reg::kMailbox0);
  outcome.mailbox1 = read(reg::kMailbox1);
  if (request.irqsclr != 0) write(reg::kIrqsclr, request.irqsclr);
  if (result) *result = outcome;
  if (request.check_mailbox0 && outcome.mailbox0 != request.expected_mailbox0) [[unlikely]] return NvFalconStatus::FirmwareError;
  return NvFalconStatus::Ok;
}

// --- Debug

void NvFalcon::read_trace(NvFalconTrace* out) {
  if (!out) [[unlikely]] return;
  out->sctl = read(reg::kSctl);
  const uint32_t index = read(reg::kTraceidx);
  out->count = 0;
  if (index == 0xffffffffu || nv_falcon_priv_error(index)) [[unlikely]] return;
  const uint32_t count = reg::kTraceidx_Maxidx.take(index);
  for (uint32_t i = 0; i < count; ++i) {
    write(reg::kTraceidx, i);
    out->pc[i] = reg::kTracepc_Pc.take(read(reg::kTracepc));
  }
  out->count = count;
}

NvFalconException NvFalcon::read_exception() {
  const uint32_t exci = read(reg::kExci);
  NvFalconException exception;
  exception.pc = reg::kExci_Expc.take(exci) | (reg::kExci_ExpcHigh.take(exci) << 20);
  exception.cause = static_cast<uint8_t>(reg::kExci_Excause.take(exci));
  return exception;
}

NvFalconExternalError NvFalcon::read_external_error(bool clear) {
  NvFalconExternalError error;
  const uint32_t status = read(reg::kExterrstat);
  if (status == 0xffffffffu || nv_falcon_priv_error(status) || reg::kExterrstat_Valid.take(status) == 0) return error;
  error.valid = true;
  error.address = read(reg::kExterraddr);
  error.pc = reg::kExterrstat_Pc.take(status);
  error.status = static_cast<uint8_t>(reg::kExterrstat_Stat.take(status));
  if (clear) write(reg::kExterrstat, 0);
  return error;
}

bool NvFalcon::debug_mode() {
  if (config_.debug_register == 0) return false;
  const uint32_t value = bar0_.read32(config_.debug_register);
  if (value == 0xffffffffu || nv_falcon_priv_error(value)) return false;
  return (value & (1u << 20)) != 0;
}

// --- Interrupts (14)

uint32_t NvFalcon::interrupt_pending() {
  const uint32_t status = read(reg::kIrqstat);
  if (status == 0xffffffffu || nv_falcon_priv_error(status)) return 0;
  if (riscv_active()) {
    const uint32_t mask_offset = config_.riscv_ga102_layout ? reg::kP2RiscvIrqmaskGa102 : reg::kP2RiscvIrqmaskTu102;
    const uint32_t dest_offset = config_.riscv_ga102_layout ? reg::kP2RiscvIrqdestGa102 : reg::kP2RiscvIrqdestTu102;
    const uint32_t irq_mask = read2(mask_offset), irq_dest = read2(dest_offset);
    if (nv_falcon_priv_error(irq_mask) || nv_falcon_priv_error(irq_dest)) return 0;
    return status & irq_mask & irq_dest;
  }
  const uint32_t dest = read(reg::kIrqdest);
  if (nv_falcon_priv_error(dest)) return 0;
  // Bits 15:0 of IRQDEST pick the host, bits 31:16 its non-stall line: keep what reaches the host's normal interrupt. The lines above 15
  // are routed through IRQDEST2 and are not used by GPU falcons (Falcon.Registers.md), so only bits 15:0 are considered.
  return status & dest & ~(dest >> 16) & 0xffffu;
}

NvFalconStatus NvFalcon::interrupt_vector(uint8_t* out) {
  if (!out) [[unlikely]] return NvFalconStatus::BadArgument;
  if (config_.engine != NvFalconEngine::Sec2 || !config_.riscv_ga102_layout) [[unlikely]] return NvFalconStatus::Unsupported;
  const uint32_t value = read(kSec2IntrVector);
  if (value == 0xffffffffu) [[unlikely]] return NvFalconStatus::DeviceLost;
  if (nv_falcon_priv_error(value)) [[unlikely]] return NvFalconStatus::PrivBlocked;
  *out = static_cast<uint8_t>(value);
  return NvFalconStatus::Ok;
}

uint32_t NvFalcon::service_interrupts(INvFalconInterruptHandler& handler) {
  const uint32_t pending = interrupt_pending();
  if (pending == 0) return 0;
  if (pending & reg::kIrqSwgen0) {
    handler.on_message();
    write(reg::kIrqsclr, reg::kIrqSwgen0);
  }
  if (pending & reg::kIrqHalt) {
    NvFalconTrace trace;
    read_trace(&trace);
    handler.on_halt(trace);
    write(reg::kIrqsclr, reg::kIrqHalt);
  }
  const uint32_t other = pending & ~(reg::kIrqSwgen0 | reg::kIrqHalt);
  if (other != 0) {
    handler.on_other(other);
    write(reg::kIrqsclr, other);
  }
  // Only after every cause was handled: a retrigger with a cause still set fires again at once (14).
  if (config_.retrigger) write(reg::kIntrRetrigger, 1);
  return pending;
}

}  // namespace hardware::nv_falcon
