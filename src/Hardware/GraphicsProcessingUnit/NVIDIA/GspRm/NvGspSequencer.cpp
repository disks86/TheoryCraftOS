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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspSequencer.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspBytes.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspLayouts.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspRegisters.hpp"

namespace hardware::nv_gsp {
namespace {

using S = NvGspSequencerStatus;
namespace Q = r535::rpc_run_cpu_sequencer_v17_00;   // the same in 570.144

// Payload words per opcode (8.10), indexed by opcode.
constexpr uint8_t kPayloadWords[] = {2, 3, 5, 1, 2, 0, 0, 0, 0};
constexpr uint32_t kOpcodeCount = sizeof(kPayloadWords);

}  // namespace

const char* nv_gsp_sequencer_status_name(NvGspSequencerStatus status) {
  switch (status) {
    case S::Ok: return "ok";
    case S::Malformed: return "malformed program";
    case S::PollTimeout: return "register poll timed out";
    case S::HaltTimeout: return "GSP did not halt";
    case S::FalconFailed: return "falcon reset failed";
    case S::ResumeHandoff: return "resume hand-off not signalled";
    case S::ResumeBooter: return "booter failed on resume";
    case S::ResumeNotActive: return "GSP RISC-V not active after resume";
  }
  return "unknown";
}

NvGspSequencerResult nv_gsp_run_sequencer(ConstByteView payload, const NvGspSequencerContext& context, driver::IRegisterSpace& bar0, driver::ITimeSource& time) {
  NvGspSequencerResult result;
  // SEC2 is needed only by CORE_RESUME (booter chips); FMC chips have no SEC2 step and pass none.
  if (payload.size() < Q::kCommandBuffer || !context.gsp) [[unlikely]] {
    result.status = S::Malformed;
    return result;
  }
  const uint32_t buffer_words = get32(payload, Q::kBufferSizeDWord);
  const uint32_t used_words = get32(payload, Q::kCmdIndex);
  for (uint32_t i = 0; i < 8; ++i) result.reg_save_area[i] = get32(payload, Q::kRegSaveArea + 4 * i);
  const uint64_t room_words = (payload.size() - Q::kCommandBuffer) / 4;
  if (used_words > buffer_words || used_words > room_words) [[unlikely]] {
    result.status = S::Malformed;
    return result;
  }
  const ConstByteView program = payload.subview(Q::kCommandBuffer, uint64_t{used_words} * 4);
  const uint64_t bar0_length = bar0.length();
  auto word = [&](uint32_t index) { return get32(program, uint64_t{index} * 4); };
  auto register_ok = [&](uint32_t address) { return (address & 3) == 0 && bar0_length >= 4 && address <= bar0_length - 4; };
  NvGspFalcon& gsp = *context.gsp;

  uint32_t at = 0;
  while (at < used_words) {
    const uint32_t opcode = word(at);
    if (opcode >= kOpcodeCount || used_words - at - 1 < kPayloadWords[opcode]) [[unlikely]] {
      result.status = S::Malformed;
      return result;
    }
    const uint32_t p = at + 1;
    at = p + kPayloadWords[opcode];
    ++result.commands;
    switch (static_cast<NvGspSeqOpcode>(opcode)) {
      case NvGspSeqOpcode::RegWrite: {
        const uint32_t address = word(p);
        if (!register_ok(address)) [[unlikely]] {
          result.status = S::Malformed;
          return result;
        }
        bar0.write32(address, word(p + 1));
        break;
      }
      case NvGspSeqOpcode::RegModify: {
        const uint32_t address = word(p);
        if (!register_ok(address)) [[unlikely]] {
          result.status = S::Malformed;
          return result;
        }
        bar0.write32(address, (bar0.read32(address) & ~word(p + 1)) | word(p + 2));
        break;
      }
      case NvGspSeqOpcode::RegPoll: {
        const uint32_t address = word(p), mask = word(p + 1), value = word(p + 2), timeout = word(p + 3);
        if (!register_ok(address)) [[unlikely]] {
          result.status = S::Malformed;
          return result;
        }
        const uint64_t limit = timeout ? timeout : kSequencerPollDefaultUs;
        if (!driver::IRegisterSpace::poll(time, limit, kSequencerPollIntervalUs, [&] { return (bar0.read32(address) & mask) == value; })) [[unlikely]] {
          result.status = S::PollTimeout;
          result.error = word(p + 4);
          return result;
        }
        break;
      }
      case NvGspSeqOpcode::DelayUs:
        // The program is untrusted: a corrupted value must not stall the boot for up to 71 minutes of busy-waiting.
        if (word(p) > kSequencerMaxDelayUs) [[unlikely]] {
          result.status = S::Malformed;
          return result;
        }
        time.delay_us(word(p));
        break;
      case NvGspSeqOpcode::RegStore: {
        const uint32_t address = word(p), index = word(p + 1);
        if (!register_ok(address) || index >= 8) [[unlikely]] {
          result.status = S::Malformed;
          return result;
        }
        result.reg_save_area[index] = bar0.read32(address);
        break;
      }
      case NvGspSeqOpcode::CoreReset:
        if (gsp.reset() != NvGspFalconStatus::Ok) [[unlikely]] {
          result.status = S::FalconFailed;
          return result;
        }
        gsp.allow_physical_dma();   // FBIF_CTL bit 7, DMACTL = 0
        break;
      case NvGspSeqOpcode::CoreStart:
        gsp.start();
        break;
      case NvGspSeqOpcode::CoreWaitForHalt:
        if (gsp.wait_halted(kSequencerHaltUs) != NvGspFalconStatus::Ok) [[unlikely]] {
          result.status = S::HaltTimeout;
          return result;
        }
        break;
      case NvGspSeqOpcode::CoreResume: {
        if (context.sec2 == nullptr) [[unlikely]] {   // CORE_RESUME on a chip without the booter
          result.status = S::Malformed;
          return result;
        }
        NvGspFalcon& sec2 = *context.sec2;
        if (gsp.reset_into_riscv() != NvGspFalconStatus::Ok) [[unlikely]] {
          result.status = S::FalconFailed;
          return result;
        }
        gsp.write(reg::kFalconMailbox0, static_cast<uint32_t>(context.libos_address));
        gsp.write(reg::kFalconMailbox1, static_cast<uint32_t>(context.libos_address >> 32));
        sec2.start();   // SEC2 holds booter_load, loaded with the suspend/resume metadata (15.3)
        if (!bar0.poll32(reg::kBsiSecureScratch14, reg::kBsiScratch14Stage3Handoff, reg::kBsiScratch14Stage3Handoff, time, kSequencerHandoffUs,
                         kSequencerPollIntervalUs)) [[unlikely]] {
          result.status = S::ResumeHandoff;
          return result;
        }
        const uint32_t booter = sec2.read(reg::kFalconMailbox0);
        if (booter != 0) [[unlikely]] {
          result.status = S::ResumeBooter;
          result.error = booter;
          return result;
        }
        gsp.write(reg::kFalconOs, context.app_version);
        if (!gsp.riscv_active()) [[unlikely]] {
          result.status = S::ResumeNotActive;
          return result;
        }
        break;
      }
    }
  }
  return result;
}

}  // namespace hardware::nv_gsp
