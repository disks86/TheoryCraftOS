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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiFecs.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiMaster.hpp"

namespace hardware::nv_fermi {
namespace {

// Falcon registers (offsets from the falcon base, 8.1).
constexpr uint32_t kIrqClear = 0x004, kIrqMaskClear = 0x014, kInterfaceEnable = 0x048, kCpuCtl = 0x100, kDmaCtl = 0x10c, kHwcfg = 0x108,
                   kCpuCtlAlias = 0x130, kImemControl = 0x180, kImemData = 0x184, kImemTag = 0x188, kDmemControl = 0x1c0,
                   kDmemData = 0x1c4;
constexpr uint32_t kPortWrite = 0x01000000, kPortRead = 0x02000000;

// FECS host interface (8.3).
constexpr uint32_t kFifoData = 0x409500, kFifoCommand = 0x409504;
constexpr uint32_t kScratch0 = 0x409800, kScratch1 = 0x409804, kScratch2 = 0x409808, kScratch4 = 0x409810, kScratch5 = 0x409814,
                   kScratch7 = 0x40981c, kScratchClear0 = 0x409840;
constexpr uint32_t kIntrUpAck = 0x409c20;
constexpr uint32_t kFecsReset = 0x409614;

uint32_t word_at(ConstByteView bytes, uint64_t word) {
  uint32_t value = 0;
  for (uint32_t b = 0; b < 4; ++b) {
    const uint64_t at = word * 4 + b;
    value |= at < bytes.size() ? uint32_t{bytes[at]} << (8 * b) : 0u;
  }
  return value;
}
uint64_t word_count(ConstByteView bytes) { return (bytes.size() + 3) / 4; }

// The falcon library's start (8.2 NVIDIA step 2): CPUCTL_ALIAS when CPUCTL bit 6 says it is in use, else CPUCTL.
void falcon_start(driver::IRegisterSpace& bar0, uint32_t base) {
  const bool alias = (bar0.read32(base + kCpuCtl) & 0x40u) != 0;
  bar0.write32(base + (alias ? kCpuCtlAlias : kCpuCtl), 2);
}

void append_hex2(FixedString<64>& text, uint32_t value) {
  constexpr char kDigits[] = "0123456789abcdef";
  (void)text.push_back(kDigits[(value >> 4) & 0xf]);
  (void)text.push_back(kDigits[value & 0xf]);
}

}  // namespace

NvFermiFalconLimits nvf_falcon_limits(driver::IRegisterSpace& bar0, uint32_t base) {
  const uint32_t hwcfg = bar0.read32(base + kHwcfg);
  return {(hwcfg & 0x1ffu) << 8, (hwcfg & 0x3fe00u) >> 1};
}

NvFermiStatus nvf_falcon_upload_code(driver::IRegisterSpace& bar0, uint32_t base, ConstByteView code) {
  if (code.empty()) [[unlikely]] return NvFermiStatus::BadArgument;
  const NvFermiFalconLimits limits = nvf_falcon_limits(bar0, base);
  if (word_count(code) * 4 > limits.code_bytes) [[unlikely]] return NvFermiStatus::NoSpace;
  bar0.write32(base + kImemControl, kPortWrite);
  for (uint64_t i = 0; i < word_count(code); ++i) {
    if ((i & 63) == 0) bar0.write32(base + kImemTag, static_cast<uint32_t>(i >> 6));
    bar0.write32(base + kImemData, word_at(code, i));
  }
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_falcon_upload_data(driver::IRegisterSpace& bar0, uint32_t base, ConstByteView data, bool zero_fill) {
  if (data.empty()) [[unlikely]] return NvFermiStatus::BadArgument;
  const NvFermiFalconLimits limits = nvf_falcon_limits(bar0, base);
  if (word_count(data) * 4 > limits.data_bytes) [[unlikely]] return NvFermiStatus::NoSpace;
  bar0.write32(base + kDmemControl, kPortWrite);
  for (uint64_t i = 0; i < word_count(data); ++i) bar0.write32(base + kDmemData, word_at(data, i));
  if (zero_fill) {
    for (uint64_t i = word_count(data); i < limits.data_bytes / 4; ++i) bar0.write32(base + kDmemData, 0);
  }
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_csdata_upload(driver::IRegisterSpace& bar0, uint32_t base, uint32_t table, uint32_t register_base, tables::Lists lists) {
  // First pass: the registers are in range, and how many words the runs take.
  uint64_t words = 0;
  {
    bool open = false;
    uint64_t previous = 0, run_length = 0;
    for (const tables::List* list : lists) {
      for (const tables::Row& row : list->rows) {
        for (uint32_t i = 0; i < row.count; ++i) {
          const uint64_t reg = uint64_t{row.address} + uint64_t{i} * row.stride;
          if (reg < register_base || reg - register_base >= (uint64_t{1} << 26)) [[unlikely]] return NvFermiStatus::BadArgument;
          if (open && reg == previous + 4 && run_length < 32) {
            ++run_length;
          } else {
            open = true;
            run_length = 1;
            ++words;
          }
          previous = reg;
        }
      }
    }
  }
  if (words == 0) return NvFermiStatus::Ok;

  const uint32_t limit = nvf_falcon_limits(bar0, base).data_bytes;
  bar0.write32(base + kDmemControl, kPortRead + table);
  const uint32_t first = bar0.read32(base + kDmemData);
  const uint32_t second = bar0.read32(base + kDmemData);
  uint32_t star = first > second ? first : second;
  // The firmware's table must point inside DMEM, with room for the words and the new end.
  if ((star & 3u) != 0 || star > limit) [[unlikely]] return NvFermiStatus::DeviceError;
  if (words * 4 > limit - star) [[unlikely]] return NvFermiStatus::NoSpace;
  bar0.write32(base + kDmemControl, kPortWrite + star);

  bool open = false;
  uint32_t run_first = 0, run_length = 0, previous = 0;
  for (const tables::List* list : lists) {
    for (const tables::Row& row : list->rows) {
      for (uint32_t i = 0; i < row.count; ++i) {
        const uint32_t reg = static_cast<uint32_t>(uint64_t{row.address} + uint64_t{i} * row.stride - register_base);
        if (open && reg == previous + 4 && run_length < 32) {
          ++run_length;
        } else {
          if (open) {
            bar0.write32(base + kDmemData, (run_length - 1) << 26 | run_first);
            star += 4;
          }
          open = true;
          run_first = reg;
          run_length = 1;
        }
        previous = reg;
      }
    }
  }
  bar0.write32(base + kDmemData, (run_length - 1) << 26 | run_first);   // the last word: `star` stays on it
  bar0.write32(base + kDmemControl, kPortWrite + 4 + table);
  bar0.write32(base + kDmemData, star + 4);
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_ctx_read_nvidia_firmware(driver::IFirmwareSource& source, uint16_t chipset, NvFermiNvidiaFirmware* out, FixedString<64>* missing) {
  struct Part {
    const char* suffix;
    ByteBuffer* buffer;
  };
  const Part parts[] = {{"fuc409c", &out->fecs_code}, {"fuc409d", &out->fecs_data}, {"fuc41ac", &out->gpccs_code}, {"fuc41ad", &out->gpccs_data}};
  for (const Part& part : parts) {
    FixedString<64> prefixed, plain;
    const bool named = prefixed.assign("nouveau/nv") && (append_hex2(prefixed, chipset), true) && prefixed.push_back('_') &&
                       prefixed.append(part.suffix) && plain.assign("nouveau/") && plain.append(part.suffix);
    if (!named) [[unlikely]] return NvFermiStatus::BadArgument;
    const StringView names[] = {prefixed.view(), plain.view()};
    if (!source.read_first(names, *part.buffer)) {
      if (missing != nullptr) (void)missing->assign(prefixed.view());
      return NvFermiStatus::NoFirmware;   // (not installed: an ordinary outcome, the built-in firmware is used instead)
    }
  }
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_ctx_load(const NvFermiChip& chip, NvFermiCtxFirmware firmware, const NvFermiCtxImages& images, driver::IRegisterSpace& bar0,
                           driver::ITimeSource& time, NvFermiCtxInfo* out) {
  *out = NvFermiCtxInfo{};
  out->firmware = firmware;
  if (images.fecs_code.empty() || images.fecs_data.empty() || images.gpccs_code.empty() || images.gpccs_data.empty()) [[unlikely]] {
    return NvFermiStatus::BadArgument;
  }
  if (firmware == NvFermiCtxFirmware::BuiltIn && chip.lists == nullptr) [[unlikely]] return NvFermiStatus::BadArgument;
  const NvFermiFalconLimits fecs = nvf_falcon_limits(bar0, kNvfFecsBase), gpccs = nvf_falcon_limits(bar0, kNvfGpccsBroadcastBase);
  if (word_count(images.fecs_code) * 4 > fecs.code_bytes || word_count(images.fecs_data) * 4 > fecs.data_bytes ||
      word_count(images.gpccs_code) * 4 > gpccs.code_bytes || word_count(images.gpccs_data) * 4 > gpccs.data_bytes) [[unlikely]] {
    return NvFermiStatus::NoSpace;
  }

  nvf_firmware_gate(bar0, false);
  // (The sizes were checked above: the uploads cannot fail.)
  (void)nvf_falcon_upload_data(bar0, kNvfFecsBase, images.fecs_data, false);
  (void)nvf_falcon_upload_code(bar0, kNvfFecsBase, images.fecs_code);
  (void)nvf_falcon_upload_data(bar0, kNvfGpccsBroadcastBase, images.gpccs_data, false);
  (void)nvf_falcon_upload_code(bar0, kNvfGpccsBroadcastBase, images.gpccs_code);
  nvf_firmware_gate(bar0, true);

  if (firmware == NvFermiCtxFirmware::BuiltIn) {
    const tables::ChipLists& lists = *chip.lists;
    struct Upload {
      uint32_t base, table, register_base;
      tables::Lists lists;
    };
    const Upload uploads[] = {{kNvfFecsBase, 0x000, 0x000000, lists.golden[0]},
                              {kNvfGpccsBroadcastBase, 0x000, 0x418000, lists.golden[1]},
                              {kNvfGpccsBroadcastBase, 0x000, 0x418000, lists.golden[3]},
                              {kNvfGpccsBroadcastBase, 0x004, 0x419800, lists.golden[4]},
                              {kNvfGpccsBroadcastBase, 0x008, 0x41be00, lists.golden[5]}};
    for (const Upload& u : uploads) {
      const NvFermiStatus status = nvf_csdata_upload(bar0, u.base, u.table, u.register_base, u.lists);
      if (status != NvFermiStatus::Ok) [[unlikely]] return status;
    }
    bar0.write32(kNvfFecsBase + kDmaCtl, 0);
    bar0.write32(kNvfFecsBase + kCpuCtl, 2);
    if (!bar0.poll32(kScratch0, 0x80000000u, 0x80000000u, time, kNvfWaitUs, kNvfPollIntervalUs)) [[unlikely]] return NvFermiStatus::Timeout;
    out->context_bytes = bar0.read32(kScratch1);
    return out->context_bytes != 0 ? NvFermiStatus::Ok : NvFermiStatus::DeviceError;
  }

  bar0.write32(kScratch0, 0);
  bar0.write32(kNvfGpccsBroadcastBase + kDmaCtl, 0);
  bar0.write32(kNvfFecsBase + kDmaCtl, 0);
  falcon_start(bar0, kNvfGpccsBroadcastBase);
  falcon_start(bar0, kNvfFecsBase);
  if (!bar0.poll32(kScratch0, 1, 1, time, kNvfWaitUs, kNvfPollIntervalUs)) [[unlikely]] return NvFermiStatus::Timeout;
  NvFermiFecs fecs_if(bar0, time, firmware);
  NvFermiStatus status = fecs_if.set_watchdog(0x7fffffffu);
  if (status == NvFermiStatus::Ok) status = fecs_if.nvidia_command(NvFermiFecsCommand::DiscoverImageSize, 0, &out->context_bytes);
  if (status == NvFermiStatus::Ok) status = fecs_if.nvidia_command(NvFermiFecsCommand::DiscoverZcullImageSize, 0, &out->zcull_bytes);
  if (status == NvFermiStatus::Ok) status = fecs_if.nvidia_command(NvFermiFecsCommand::DiscoverPmImageSize, 0, &out->pm_bytes);
  return status;
}

// ---- NvFermiFecs ----

NvFermiStatus NvFermiFecs::send(uint32_t command, uint32_t data) {
  bar0_.write32(kFifoData, data);
  bar0_.write32(kFifoCommand, command);
  return NvFermiStatus::Ok;
}

NvFermiStatus NvFermiFecs::builtin_command(NvFermiFecsCommand command, uint32_t argument, NvFermiFecsError* error) {
  if (error != nullptr) *error = NvFermiFecsError::None;
  if (firmware_ != NvFermiCtxFirmware::BuiltIn) [[unlikely]] return NvFermiStatus::Unsupported;
  if (command != NvFermiFecsCommand::BindChannel && command != NvFermiFecsCommand::SaveChannel) [[unlikely]] return NvFermiStatus::Unsupported;
  const uint32_t error_before = bar0_.read32(kScratch5);
  bar0_.write32(kScratchClear0, 0x80000000u);
  (void)send(static_cast<uint32_t>(command), argument);
  if (bar0_.poll32(kScratch0, 0x80000000u, 0x80000000u, time_, kNvfWaitUs, kNvfPollIntervalUs)) return NvFermiStatus::Ok;
  const uint32_t error_after = bar0_.read32(kScratch5);
  if (error_after != error_before && error_after != 0) [[unlikely]] {
    if (error != nullptr) *error = last_error();
    return NvFermiStatus::DeviceError;
  }
  return NvFermiStatus::Timeout;
}

NvFermiStatus NvFermiFecs::bind_channel(uint64_t instance) {
  if ((instance & 0xfffu) != 0 || instance >= (uint64_t{1} << 40)) [[unlikely]] return NvFermiStatus::BadArgument;
  const uint32_t value = 0x80000000u | static_cast<uint32_t>(instance >> 12);
  if (firmware_ == NvFermiCtxFirmware::BuiltIn) return builtin_command(NvFermiFecsCommand::BindChannel, value);
  return nvidia_command(NvFermiFecsCommand::BindPointer, value);
}

NvFermiStatus NvFermiFecs::golden_save(uint64_t instance) {
  if ((instance & 0xfffu) != 0 || instance >= (uint64_t{1} << 40)) [[unlikely]] return NvFermiStatus::BadArgument;
  return nvidia_command(NvFermiFecsCommand::WfiGoldenSave, 0x80000000u | static_cast<uint32_t>(instance >> 12));
}

NvFermiStatus NvFermiFecs::set_reglist_bind_instance(uint32_t value) {
  return nvidia_command(NvFermiFecsCommand::SetReglistBindInstance, value);
}

NvFermiStatus NvFermiFecs::set_reglist_virtual_address(uint64_t address) {
  if ((address & 0xffu) != 0 || (address >> 8) > 0xffffffffu) [[unlikely]] return NvFermiStatus::BadArgument;
  return nvidia_command(NvFermiFecsCommand::SetReglistVirtualAddress, static_cast<uint32_t>(address >> 8));
}

NvFermiStatus NvFermiFecs::nvidia_command(NvFermiFecsCommand command, uint32_t data, uint32_t* result) {
  if (result != nullptr) *result = 0;
  if (firmware_ != NvFermiCtxFirmware::Nvidia) [[unlikely]] return NvFermiStatus::Unsupported;
  const uint32_t code = static_cast<uint32_t>(command);
  uint32_t last = 0;
  switch (command) {
    case NvFermiFecsCommand::BindPointer:
    case NvFermiFecsCommand::WfiGoldenSave: {
      // Done / failed bits: 4 / 5 for BIND_POINTER, 0 / 1 for WFI_GOLDEN_SAVE.
      const uint32_t done = command == NvFermiFecsCommand::BindPointer ? 0x10u : 0x01u, failed = done << 1;
      bar0_.update32(kScratch0, done | failed, 0);
      (void)send(code, data);
      const bool came = driver::IRegisterSpace::poll(time_, kNvfWaitUs, kNvfPollIntervalUs, [&] {
        last = bar0_.read32(kScratch0);
        return (last & (done | failed)) != 0;
      });
      if (!came) [[unlikely]] return NvFermiStatus::Timeout;
      return (last & failed) != 0 ? NvFermiStatus::DeviceError : NvFermiStatus::Ok;
    }
    case NvFermiFecsCommand::HaltPipeline:
    case NvFermiFecsCommand::StopCtxsw:
    case NvFermiFecsCommand::StartCtxsw: {
      bar0_.write32(kScratch1, 0xffffffffu);
      bar0_.write32(kScratch0, 0);
      (void)send(code, 0xffffffffu);
      const bool came = driver::IRegisterSpace::poll(time_, kNvfWaitUs, kNvfPollIntervalUs, [&] {
        last = bar0_.read32(kScratch1);
        return last == 1 || last == 2;
      });
      if (!came) [[unlikely]] return NvFermiStatus::Timeout;
      return last == 2 ? NvFermiStatus::DeviceError : NvFermiStatus::Ok;
    }
    case NvFermiFecsCommand::DiscoverImageSize:
    case NvFermiFecsCommand::DiscoverZcullImageSize:
    case NvFermiFecsCommand::DiscoverPmImageSize:
    case NvFermiFecsCommand::DiscoverReglistImageSize: {
      bar0_.write32(kScratch0, 0);
      (void)send(code, command == NvFermiFecsCommand::DiscoverReglistImageSize ? 1u : 0u);
      const bool came = driver::IRegisterSpace::poll(time_, kNvfWaitUs, kNvfPollIntervalUs, [&] {
        last = bar0_.read32(kScratch0);
        return last != 0;
      });
      if (!came) [[unlikely]] return NvFermiStatus::Timeout;
      if (result != nullptr) *result = last;
      return NvFermiStatus::Ok;
    }
    case NvFermiFecsCommand::SetWatchdogTimeout:
      return send(code, data);
    case NvFermiFecsCommand::SetReglistBindInstance:
    case NvFermiFecsCommand::SetReglistVirtualAddress: {
      bar0_.write32(kScratch4, data);
      bar0_.write32(kScratch0, 0);
      (void)send(code, 1);
      if (!bar0_.poll32(kScratch0, 0xffffffffu, 1, time_, kNvfWaitUs, kNvfPollIntervalUs)) [[unlikely]] return NvFermiStatus::Timeout;
      return NvFermiStatus::Ok;
    }
    case NvFermiFecsCommand::BindChannel:
    case NvFermiFecsCommand::SaveChannel:
      break;
  }
  return NvFermiStatus::BadArgument;
}

NvFermiStatus NvFermiFecs::pause_ctxsw() {
  if (firmware_ != NvFermiCtxFirmware::Nvidia) [[unlikely]] return NvFermiStatus::Unsupported;
  if (pause_depth_ == 0) {
    const NvFermiStatus status = nvidia_command(NvFermiFecsCommand::StopCtxsw, 0xffffffffu);
    if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  }
  ++pause_depth_;
  return NvFermiStatus::Ok;
}

NvFermiStatus NvFermiFecs::resume_ctxsw() {
  if (firmware_ != NvFermiCtxFirmware::Nvidia) [[unlikely]] return NvFermiStatus::Unsupported;
  if (pause_depth_ == 0) [[unlikely]] return NvFermiStatus::BadArgument;
  if (pause_depth_ == 1) {
    const NvFermiStatus status = nvidia_command(NvFermiFecsCommand::StartCtxsw, 0xffffffffu);
    if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  }
  --pause_depth_;
  return NvFermiStatus::Ok;
}

void NvFermiFecs::reset() {
  bar0_.write32(kFecsReset, 0x00000070u);
  time_.delay_us(10);
  bar0_.update32(kFecsReset, 0x700u, 0x700u);
  time_.delay_us(10);
  (void)bar0_.read32(kFecsReset);
}

bool NvFermiFecs::load_in_progress() {
  if (firmware_ == NvFermiCtxFirmware::BuiltIn) return (bar0_.read32(kScratch7) & 0x40u) != 0;
  return (bar0_.read32(kScratch2) & 0x00080000u) != 0;
}

NvFermiFecsError NvFermiFecs::last_error(uint32_t* command) {
  const uint32_t value = bar0_.read32(kScratch5);
  if (command != nullptr) *command = value >> 16;
  switch (value & 0xffffu) {
    case 1: return NvFermiFecsError::BadCommand;
    case 2: return NvFermiFecsError::CommandOverflow;
    case 3: return NvFermiFecsError::BadFirmwareMethod;
    default: return NvFermiFecsError::None;
  }
}

// ---- Recovery (7.7) ----

NvFermiStatus nvf_gr_reset_recover(const NvFermiChip& chip, const NvFermiGrRecovery& recovery, driver::IRegisterSpace& bar0,
                                   driver::ITimeSource& time, NvFermiCtxInfo* info, bool* halt_failed) {
  *info = NvFermiCtxInfo{};
  if (halt_failed != nullptr) *halt_failed = false;
  if (recovery.topology == nullptr || recovery.zbc == nullptr) [[unlikely]] return NvFermiStatus::BadArgument;

  bar0.update32(0x400500, 1, 0);
  if (recovery.init.firmware == NvFermiCtxFirmware::Nvidia) {
    NvFermiFecs fecs(bar0, time, NvFermiCtxFirmware::Nvidia);
    if (fecs.halt_pipeline() != NvFermiStatus::Ok && halt_failed != nullptr) *halt_failed = true;
  }
  constexpr uint32_t kFalcons[] = {kNvfFecsBase, kNvfGpccsBroadcastBase};
  for (uint32_t base : kFalcons) {
    bar0.update32(base + kInterfaceEnable, 3, 0);
    bar0.write32(base + kIrqMaskClear, 0xffffffffu);
    bar0.write32(base + kIrqClear, 0xffffffffu);
  }
  bar0.write32(0x400100, 0xffffffffu);
  bar0.write32(kIntrUpAck, 0xffffffffu);
  nvf_pmc_reset(bar0, nvf_unit_enable_bit(NvFermiUnit::Pgraph));

  NvFermiStatus status = nvf_gr_init_hw(chip, *recovery.topology, *recovery.zbc, recovery.init, bar0, time);
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  status = nvf_ctx_load(chip, recovery.init.firmware, recovery.images, bar0, time, info);
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  if (recovery.context_bytes != 0 && info->context_bytes != recovery.context_bytes) [[unlikely]] return NvFermiStatus::DeviceError;
  return NvFermiStatus::Ok;
}

}  // namespace hardware::nv_fermi
