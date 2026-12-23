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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Program.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Operands.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3StageRegisters.hpp"

namespace hardware::adreno_ir3 {
namespace {

using stage_reg::RegField;
namespace sr = stage_reg;

constexpr RegField kNoField{0, 0};

// The program registers of one stage (section 5.4, the per-stage offset table) and the CNTL_0 fields whose place differs by stage.
struct StageRegisters {
  uint32_t cntl0, config, instr_size, base, pc_offset, pvt_param, pvt_base, pvt_size, pvt_stack;
  uint32_t const_config_a6, const_config_a7;
  RegField threadsize, rr_mode, early_preamble, merged_regs;   // bits == 0: the stage has no such field
};

constexpr StageRegisters kStages[kStageCount] = {
    {sr::kSpVsCntl0, sr::kSpVsConfig, sr::kSpVsInstrSize, sr::kSpVsBase, sr::kSpVsProgramCounterOffset, sr::kSpVsPvtMemParam,
     sr::kSpVsPvtMemBase, sr::kSpVsPvtMemSize, sr::kSpVsPvtMemStackOffset, sr::kSpVsConstConfigA6, sr::kSpVsConstConfigA7p, kNoField,
     kNoField, sr::kSpVsCntl0_Earlypreamble, sr::kSpVsCntl0_Mergedregs},
    {sr::kSpHsCntl0, sr::kSpHsConfig, sr::kSpHsInstrSize, sr::kSpHsBase, sr::kSpHsProgramCounterOffset, sr::kSpHsPvtMemParam,
     sr::kSpHsPvtMemBase, sr::kSpHsPvtMemSize, sr::kSpHsPvtMemStackOffset, sr::kSpHsConstConfigA6, sr::kSpHsConstConfigA7p, kNoField,
     kNoField, sr::kSpHsCntl0_Earlypreamble, kNoField},
    {sr::kSpDsCntl0, sr::kSpDsConfig, sr::kSpDsInstrSize, sr::kSpDsBase, sr::kSpDsProgramCounterOffset, sr::kSpDsPvtMemParam,
     sr::kSpDsPvtMemBase, sr::kSpDsPvtMemSize, sr::kSpDsPvtMemStackOffset, sr::kSpDsConstConfigA6, sr::kSpDsConstConfigA7p, kNoField,
     kNoField, sr::kSpDsCntl0_Earlypreamble, kNoField},
    {sr::kSpGsCntl0, sr::kSpGsConfig, sr::kSpGsInstrSize, sr::kSpGsBase, sr::kSpGsProgramCounterOffset, sr::kSpGsPvtMemParam,
     sr::kSpGsPvtMemBase, sr::kSpGsPvtMemSize, sr::kSpGsPvtMemStackOffset, sr::kSpGsConstConfigA6, sr::kSpGsConstConfigA7p, kNoField,
     kNoField, sr::kSpGsCntl0_Earlypreamble, kNoField},
    {sr::kSpPsCntl0, sr::kSpPsConfig, sr::kSpPsInstrSize, sr::kSpPsBase, sr::kSpPsProgramCounterOffset, sr::kSpPsPvtMemParam,
     sr::kSpPsPvtMemBase, sr::kSpPsPvtMemSize, sr::kSpPsPvtMemStackOffset, sr::kSpPsConstConfigA6, sr::kSpPsConstConfigA7p,
     sr::kSpPsCntl0_Threadsize, kNoField, sr::kSpPsCntl0_Earlypreamble, sr::kSpPsCntl0_Mergedregs},
    {sr::kSpCsCntl0, sr::kSpCsConfig, sr::kSpCsInstrSize, sr::kSpCsBase, sr::kSpCsProgramCounterOffset, sr::kSpCsPvtMemParam,
     sr::kSpCsPvtMemBase, sr::kSpCsPvtMemSize, sr::kSpCsPvtMemStackOffset, sr::kSpCsConstConfigA6, sr::kSpCsConstConfigA7p,
     sr::kSpCsCntl0_Threadsize, sr::kSpCsCntl0_Computerrmodeen, sr::kSpCsCntl0_Earlypreamble, sr::kSpCsCntl0_Mergedregs},
};

// The fields every stage has in the same place, taken from the VS register and checked against the others.
constexpr RegField kThreadmode = sr::kSpVsCntl0_Threadmode;
constexpr RegField kHalfFootprint = sr::kSpVsCntl0_Halfregfootprint;
constexpr RegField kFullFootprint = sr::kSpVsCntl0_Fullregfootprint;
constexpr RegField kBranchstack = sr::kSpVsCntl0_Branchstack;
constexpr bool same(RegField a, RegField b) { return a.shift == b.shift && a.bits == b.bits; }
static_assert(same(kFullFootprint, sr::kSpPsCntl0_Fullregfootprint) && same(kFullFootprint, sr::kSpCsCntl0_Fullregfootprint) &&
              same(kFullFootprint, sr::kSpHsCntl0_Fullregfootprint) && same(kFullFootprint, sr::kSpGsCntl0_Fullregfootprint));
static_assert(same(kHalfFootprint, sr::kSpPsCntl0_Halfregfootprint) && same(kBranchstack, sr::kSpCsCntl0_Branchstack) &&
              same(kBranchstack, sr::kSpDsCntl0_Branchstack) && same(kThreadmode, sr::kSpPsCntl0_Threadmode));
static_assert(same(sr::kSpVsConfig_Nuav, sr::kSpCsConfig_Nuav) && same(sr::kSpVsConfig_Ntex, sr::kSpCsConfig_Ntex) &&
              same(sr::kSpVsConfig_BindlessUbo, sr::kSpPsConfig_BindlessUbo));
static_assert(same(sr::kSpVsPvtMemParam_Memsizeperitem, sr::kSpCsPvtMemParam_Memsizeperitem) &&
              same(sr::kSpVsPvtMemSize_Totalpvtmemsize, sr::kSpPsPvtMemSize_Totalpvtmemsize) &&
              same(sr::kSpVsPvtMemStackOffset_Offset, sr::kSpCsPvtMemStackOffset_Offset));
static_assert(same(sr::kSpVsConstConfigA6_Constlen, sr::kSpCsConstConfigA7p_Constlen) &&
              same(sr::kSpVsConstConfigA6_Enabled, sr::kSpPsConstConfigA7p_Enabled));

constexpr uint32_t kFullMask = 0xffffffffu;

// Places `value` into `field` of `*reg`; false when it does not fit.
[[nodiscard]] bool put(RegField field, uint64_t value, uint32_t* reg) {
  if (!field.fits(value)) [[unlikely]] return false;
  *reg |= static_cast<uint32_t>(field.place(value));
  return true;
}

[[nodiscard]] bool write(AdrenoIr3StateSink& sink, uint32_t offset, uint32_t value, uint32_t mask = kFullMask) {
  return sink.write_register(offset, value, mask);
}

[[nodiscard]] bool write64(AdrenoIr3StateSink& sink, uint32_t offset, uint64_t value) {
  return sink.write_register(offset, static_cast<uint32_t>(value), kFullMask) &&
         sink.write_register(offset + 1, static_cast<uint32_t>(value >> 32), kFullMask);
}

constexpr bool is_a6xx(const ChipInfo& chip) { return chip.generation == Generation::A6xx; }
constexpr bool is_a6xx_gen4(const ChipInfo& chip) { return chip.sub == SubGeneration::A6xxGen4; }

// The compute THREADSIZE value: as asked on chips with double wave size; THREAD128 (1) on the others (section 11.3.5).
[[nodiscard]] bool compute_threadsize(const ChipInfo& chip, bool double_wave, uint32_t* value) {
  if (!chip.has(kFeatureDoubleWave)) {
    if (double_wave) [[unlikely]] return false;
    *value = 1;
    return true;
  }
  *value = double_wave ? 1 : 0;
  return true;
}

constexpr bool regid_vec3_ok(uint8_t id) { return id == kRegNotUsed || static_cast<uint32_t>(id) + 2 < kRegSharedFirst; }

// The size of one direct-constant packet's data, in vec4: the payload buffer lives on the stack.
constexpr uint32_t kConstChunkVec4 = 32;

}  // namespace

const char* program_status_name(ProgramStatus status) {
  static constexpr const char* kNames[] = {"ok", "wrong generation", "field overflow", "misaligned", "not supported", "bad argument",
                                           "sink refused"};
  const uint8_t index = static_cast<uint8_t>(status);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

// --- per-stage program registers ------------------------------------------------------------------------------------------------------

ProgramStatus stage_cntl0(const ChipInfo& chip, const StageProgram& program, uint32_t* value) {
  if (chip.generation < Generation::A6xx) [[unlikely]] return ProgramStatus::WrongGeneration;
  if (static_cast<uint32_t>(program.stage) >= kStageCount) [[unlikely]] return ProgramStatus::BadArgument;
  const StageRegisters& regs = kStages[static_cast<uint32_t>(program.stage)];
  uint32_t reg = 0;
  if (!put(kThreadmode, program.single_thread_mode ? 1 : 0, &reg) || !put(kHalfFootprint, program.half_footprint, &reg) ||
      !put(kFullFootprint, program.full_footprint, &reg) || !put(kBranchstack, branch_stack_field(chip, program.branch_depth), &reg))
      [[unlikely]] {
    return ProgramStatus::FieldOverflow;
  }
  if (regs.merged_regs.bits != 0 && chip.has(kFeatureMergedRegisters)) reg |= static_cast<uint32_t>(regs.merged_regs.place(1));
  if (program.early_preamble) {
    if (!chip.has(kFeatureEarlyPreamble)) [[unlikely]] return ProgramStatus::NotSupported;
    reg |= static_cast<uint32_t>(regs.early_preamble.place(1));
  }
  if (program.stage == Stage::Fragment) {
    if (program.double_wave && !chip.has(kFeatureDoubleWave)) [[unlikely]] return ProgramStatus::NotSupported;
    reg |= static_cast<uint32_t>(regs.threadsize.place(program.double_wave ? 1 : 0));
  } else if (program.stage == Stage::Compute) {
    uint32_t threadsize = 0;
    if (!compute_threadsize(chip, program.double_wave, &threadsize)) [[unlikely]] return ProgramStatus::NotSupported;
    reg |= static_cast<uint32_t>(regs.threadsize.place(threadsize));
    reg |= static_cast<uint32_t>(regs.rr_mode.place(program.compute_round_robin ? 1 : 0));
  } else if (program.double_wave || program.compute_round_robin) [[unlikely]] {
    return ProgramStatus::BadArgument;   // geometry stages have no double wave size and no round-robin mode
  }
  *value = reg;
  return ProgramStatus::Ok;
}

ProgramStatus write_stage_program(const ChipInfo& chip, const StageProgram& program, AdrenoIr3StateSink& sink) {
  uint32_t cntl0 = 0;
  const ProgramStatus status = stage_cntl0(chip, program, &cntl0);
  if (status != ProgramStatus::Ok) [[unlikely]] return status;
  const StageRegisters& regs = kStages[static_cast<uint32_t>(program.stage)];

  if (program.instrlen == 0) [[unlikely]] return ProgramStatus::BadArgument;
  if (program.entry_offset >= static_cast<uint64_t>(program.instrlen) * chip.instruction_align) [[unlikely]] return ProgramStatus::BadArgument;
  if ((program.code_address & 127) != 0) [[unlikely]] return ProgramStatus::Misaligned;

  uint32_t config = 0;
  if (!put(sr::kSpVsConfig_BindlessTex, program.bindless_tex, &config) || !put(sr::kSpVsConfig_BindlessSamp, program.bindless_samp, &config) ||
      !put(sr::kSpVsConfig_BindlessUav, program.bindless_uav, &config) || !put(sr::kSpVsConfig_BindlessUbo, program.bindless_ubo, &config) ||
      !put(sr::kSpVsConfig_Enabled, 1, &config) || !put(sr::kSpVsConfig_Ntex, program.ntex, &config) ||
      !put(sr::kSpVsConfig_Nsamp, program.nsamp, &config) || !put(sr::kSpVsConfig_Nuav, program.nuav, &config)) [[unlikely]] {
    return ProgramStatus::FieldOverflow;
  }

  const PrivateMemory& pvt = program.private_memory;
  const bool has_private = pvt.per_fiber_bytes != 0;
  if (has_private && (program.private_address == 0 || (program.private_address & 31) != 0)) [[unlikely]] return ProgramStatus::Misaligned;
  if (!has_private && program.private_address != 0) [[unlikely]] return ProgramStatus::BadArgument;
  uint32_t pvt_param = 0, pvt_size = 0, pvt_stack = 0;
  if (!put(sr::kSpVsPvtMemParam_Memsizeperitem, pvt.mem_size_per_item, &pvt_param) ||
      !put(sr::kSpVsPvtMemParam_Hwstacksizeperthread, program.hw_stack_size, &pvt_param) ||
      !put(sr::kSpVsPvtMemSize_Totalpvtmemsize, pvt.total_pvt_mem_size, &pvt_size) ||
      !put(sr::kSpVsPvtMemSize_Perwavememlayout, pvt.per_wave_layout ? 1 : 0, &pvt_size) ||
      !put(sr::kSpVsPvtMemStackOffset_Offset, pvt.stack_offset, &pvt_stack)) [[unlikely]] {
    return ProgramStatus::FieldOverflow;
  }

  if ((program.constlen & 3) != 0) [[unlikely]] return ProgramStatus::BadArgument;
  uint32_t const_config = 0;
  if (!put(sr::kSpVsConstConfigA6_Constlen, program.constlen >> 2, &const_config) || !put(sr::kSpVsConstConfigA6_Enabled, 1, &const_config))
      [[unlikely]] {
    return ProgramStatus::FieldOverflow;
  }
  const uint32_t const_config_offset = is_a6xx(chip) ? regs.const_config_a6 : regs.const_config_a7;

  const bool ok = write(sink, regs.cntl0, cntl0) && write(sink, regs.config, config) && write(sink, regs.instr_size, program.instrlen) &&
                  write64(sink, regs.base, program.code_address) && write(sink, regs.pc_offset, program.entry_offset) &&
                  write(sink, regs.pvt_param, pvt_param) && write64(sink, regs.pvt_base, program.private_address) &&
                  write(sink, regs.pvt_size, pvt_size) && write(sink, regs.pvt_stack, pvt_stack) &&
                  write(sink, const_config_offset, const_config);
  return ok ? ProgramStatus::Ok : ProgramStatus::SinkRefused;
}

// --- HS / GS CNTL_1 ---------------------------------------------------------------------------------------------------------------------

Optional<uint32_t> hs_cntl1(const HullLocalMemory& input) {
  const uint64_t cp = input.control_points, out = input.output_vertices, vs_out = input.vs_output_dwords;
  if (cp == 0 || out == 0 || vs_out == 0 || cp > 32 || out > 32) [[unlikely]] return {};
  const uint64_t patch_bytes = cp * vs_out * 4;
  if (patch_bytes > 16384) [[unlikely]] return {};   // not even one patch fits a wave's local memory
  const uint64_t by_memory = 16384 / patch_bytes;
  const uint64_t divisor = input.tess_use_shared ? out : (cp > out ? cp : out);
  const uint64_t by_fibers = 64 / divisor;
  const uint64_t patches = by_memory < by_fibers ? by_memory : by_fibers;
  const uint64_t units = (patches * patch_bytes + 255) / 256;
  if (units > 0xff) [[unlikely]] return {};   // [7:0]
  return static_cast<uint32_t>(units);
}

Optional<uint32_t> gs_cntl1(uint32_t previous_output_dwords) {
  if (previous_output_dwords == 0) [[unlikely]] return {};
  return previous_output_dwords == 64 ? 63u : previous_output_dwords > 64 ? 64u : previous_output_dwords;
}

// --- compute registers ------------------------------------------------------------------------------------------------------------------

ProgramStatus write_compute_registers(const ChipInfo& chip, const ComputeRegisters& compute, AdrenoIr3StateSink& sink) {
  if (chip.generation < Generation::A6xx) [[unlikely]] return ProgramStatus::WrongGeneration;
  if (!regid_vec3_ok(compute.work_group_id_regid) || !regid_vec3_ok(compute.local_id_regid)) [[unlikely]] return ProgramStatus::BadArgument;
  const Optional<uint32_t> shared = shared_size_field(chip, compute.shared_bytes);
  const Optional<uint32_t> ram_mode = constant_ram_mode(chip, compute.constlen);
  if (!shared.has_value() || !ram_mode.has_value()) [[unlikely]] return ProgramStatus::FieldOverflow;
  uint32_t threadsize = 0;
  if (!compute_threadsize(chip, compute.double_wave, &threadsize)) [[unlikely]] return ProgramStatus::NotSupported;

  uint32_t cntl1 = 0;
  if (!put(sr::kSpCsCntl1_SharedSize, *shared, &cntl1) || !put(sr::kSpCsCntl1_Constantrammode, *ram_mode, &cntl1)) [[unlikely]] {
    return ProgramStatus::FieldOverflow;
  }
  // Work-group id and local id; Mesa writes 0xfc into the work-group size and offset ids (section 11.3.5).
  const uint32_t ids = static_cast<uint32_t>(sr::kSpCsWieCntl0_Wgidconstid.place(compute.work_group_id_regid) |
                                             sr::kSpCsWieCntl0_Wgsizeconstid.place(kRegNotUsed) |
                                             sr::kSpCsWieCntl0_Wgoffsetconstid.place(kRegNotUsed) |
                                             sr::kSpCsWieCntl0_Localidregid.place(compute.local_id_regid));
  static_assert(same(sr::kSpCsWieCntl0_Wgidconstid, sr::kSpCsConstConfig0_Wgidconstid) &&
                same(sr::kSpCsWieCntl0_Localidregid, sr::kSpCsConstConfig0_Localidregid));

  bool ok = write(sink, sr::kSpCsCntl1, cntl1);
  if (is_a6xx(chip)) {
    const uint32_t wge = static_cast<uint32_t>(sr::kSpCsWgeCntlA6_Linearlocalidregid.place(kRegNotUsed) |
                                               sr::kSpCsWgeCntlA6_Threadsize.place(threadsize));
    ok = ok && write(sink, sr::kSpCsConstConfig0, ids) && write(sink, sr::kSpCsWgeCntlA6, wge);
    if (is_a6xx_gen4(chip)) {
      const uint32_t wie1 = static_cast<uint32_t>(sr::kSpCsWieCntl1A6_Linearlocalidregid.place(kRegNotUsed) |
                                                  sr::kSpCsWieCntl1A6_Threadsize.place(threadsize));
      uint32_t ctrl1 = 0;
      if (!put(sr::kHlsqCsCtrlReg1_SharedSize, *shared, &ctrl1) || !put(sr::kHlsqCsCtrlReg1_Constantrammode, *ram_mode, &ctrl1)) [[unlikely]] {
        return ProgramStatus::FieldOverflow;
      }
      ok = ok && write(sink, sr::kSpCsWieCntl0, ids) && write(sink, sr::kSpCsWieCntl1A6, wie1) && write(sink, sr::kHlsqCsCtrlReg1, ctrl1);
    }
  } else {
    const uint32_t wie1 = static_cast<uint32_t>(sr::kSpCsWieCntl1A7p_Linearlocalidregid.place(kRegNotUsed) |
                                                sr::kSpCsWieCntl1A7p_Threadsize.place(threadsize));
    const uint32_t wge = static_cast<uint32_t>(sr::kSpCsWgeCntlA7p_Linearlocalidregid.place(kRegNotUsed) |
                                               sr::kSpCsWgeCntlA7p_Threadsize.place(threadsize));
    ok = ok && write(sink, sr::kSpCsWieCntl0, ids) && write(sink, sr::kSpCsWieCntl1A7p, wie1) && write(sink, sr::kSpCsWgeCntlA7p, wge);
    if (chip.generation == Generation::A7xx) {
      ok = ok && write(sink, sr::kSpPsWaveCntlA7, static_cast<uint32_t>(sr::kSpPsWaveCntlA7_Threadsize.place(0)),
                       static_cast<uint32_t>(sr::kSpPsWaveCntlA7_Threadsize.mask()));
    }
  }
  return ok ? ProgramStatus::Ok : ProgramStatus::SinkRefused;
}

// --- bindless bases ---------------------------------------------------------------------------------------------------------------------

ProgramStatus write_bindless_base(const ChipInfo& chip, bool compute, uint32_t set, uint64_t address, uint32_t desc_size,
                                  AdrenoIr3StateSink& sink) {
  if (chip.generation < Generation::A6xx) [[unlikely]] return ProgramStatus::WrongGeneration;
  const uint32_t sets = is_a6xx(chip) ? sr::kSpCsBindlessBaseDescriptorA6Count : sr::kSpCsBindlessBaseDescriptorA7pCount;
  if (set >= sets || desc_size > 3) [[unlikely]] return ProgramStatus::BadArgument;
  if ((address & 63) != 0) [[unlikely]] return ProgramStatus::Misaligned;
  const uint64_t value = address | desc_size;
  bool ok = false;
  if (is_a6xx(chip)) {
    const uint32_t sp = compute ? sr::kSpCsBindlessBaseDescriptorA6 : sr::kSpGfxBindlessBaseDescriptorA6;
    const uint32_t hlsq = compute ? sr::kHlsqCsBindlessBaseDescriptor : sr::kHlsqBindlessBaseDescriptor;
    ok = write64(sink, sp + set * sr::kSpCsBindlessBaseDescriptorA6Stride, value) &&
         write64(sink, hlsq + set * sr::kHlsqCsBindlessBaseDescriptorStride, value);
  } else {
    const uint32_t sp = compute ? sr::kSpCsBindlessBaseDescriptorA7p : sr::kSpGfxBindlessBaseDescriptorA7p;
    ok = write64(sink, sp + set * sr::kSpCsBindlessBaseDescriptorA7pStride, value);
  }
  return ok ? ProgramStatus::Ok : ProgramStatus::SinkRefused;
}

// --- load state -------------------------------------------------------------------------------------------------------------------------

Optional<uint32_t> load_state6_dword0(uint32_t dst_off, StateType6 type, StateSource6 source, uint8_t block, uint32_t num_unit) {
  if (dst_off >= (1u << 14) || num_unit >= (1u << 10) || block >= 16 || static_cast<uint8_t>(type) > 3 || static_cast<uint8_t>(source) > 3)
      [[unlikely]] {
    return {};
  }
  return dst_off | (static_cast<uint32_t>(type) << 14) | (static_cast<uint32_t>(source) << 16) | (static_cast<uint32_t>(block) << 18) |
         (num_unit << 22);
}

Optional<UboDescriptor> ubo_descriptor(uint64_t address, uint32_t size_vec4) {
  if ((address >> 49) != 0 || size_vec4 >= (1u << 15)) [[unlikely]] return {};
  UboDescriptor d;
  d.dword0 = static_cast<uint32_t>(address);
  d.dword1 = static_cast<uint32_t>(address >> 32) | (size_vec4 << 17);
  return d;
}

ProgramStatus write_constants(const ChipInfo& chip, Stage stage, uint32_t offset_vec4, uint32_t constlen, ArrayView<const uint32_t> dwords,
                              AdrenoIr3StateSink& sink) {
  if (chip.generation < Generation::A6xx) [[unlikely]] return ProgramStatus::WrongGeneration;
  if (static_cast<uint32_t>(stage) >= kStageCount) [[unlikely]] return ProgramStatus::BadArgument;
  const uint64_t total_vec4 = (static_cast<uint64_t>(dwords.size()) + 3) / 4;
  // Nothing at or above constlen: the values past it are not loaded (section 10 step 3).
  const uint64_t room = constlen > offset_vec4 ? constlen - offset_vec4 : 0;
  const uint64_t count = total_vec4 < room ? total_vec4 : room;
  uint32_t payload[3 + kConstChunkVec4 * 4];
  for (uint64_t done = 0; done < count;) {
    const uint32_t chunk = static_cast<uint32_t>(count - done < kConstChunkVec4 ? count - done : kConstChunkVec4);
    const uint64_t dst = offset_vec4 + done;
    const Optional<uint32_t> dword0 =
        load_state6_dword0(static_cast<uint32_t>(dst > 0xffffffffu ? 0xffffffffu : dst), StateType6::Constants, StateSource6::Direct,
                           state_block6_shader(stage), chunk);
    if (!dword0.has_value()) [[unlikely]] return ProgramStatus::FieldOverflow;
    payload[0] = *dword0;
    payload[1] = 0;   // the source address of a direct load is unused (the packet always carries dwords 1-2)
    payload[2] = 0;
    for (uint32_t i = 0; i < chunk * 4; ++i) {
      const uint64_t index = done * 4 + i;
      payload[3 + i] = index < dwords.size() ? dwords[static_cast<uint32_t>(index)] : 0;   // a short last vec4 is padded with zeroes
    }
    if (!sink.load_state(load_state6_opcode(stage), ArrayView<const uint32_t>(payload, 3 + chunk * 4))) [[unlikely]] {
      return ProgramStatus::SinkRefused;
    }
    done += chunk;
  }
  return ProgramStatus::Ok;
}

ProgramStatus write_shader_load(const ChipInfo& chip, const ShaderLoad& load, AdrenoIr3StateSink& sink) {
  if (chip.generation < Generation::A6xx) [[unlikely]] return ProgramStatus::WrongGeneration;
  if (static_cast<uint32_t>(load.stage) >= kStageCount || load.instrlen == 0) [[unlikely]] return ProgramStatus::BadArgument;
  if ((load.code_address & 127) != 0) [[unlikely]] return ProgramStatus::Misaligned;
  const bool preamble_loads_constants = chip.has(kFeatureA7xxGen3);
  if (preamble_loads_constants && !load.immediates.empty()) [[unlikely]] return ProgramStatus::NotSupported;

  if (is_a6xx(chip)) {
    const uint32_t units = load.instrlen < chip.instruction_cache_units ? load.instrlen : chip.instruction_cache_units;
    const Optional<uint32_t> dword0 =
        load_state6_dword0(0, StateType6::Shader, StateSource6::Indirect, state_block6_shader(load.stage), units);
    if (!dword0.has_value()) [[unlikely]] return ProgramStatus::FieldOverflow;
    const uint32_t payload[3] = {*dword0, static_cast<uint32_t>(load.code_address), static_cast<uint32_t>(load.code_address >> 32)};
    if (!sink.load_state(load_state6_opcode(load.stage), ArrayView<const uint32_t>(payload, 3))) [[unlikely]] return ProgramStatus::SinkRefused;
  }

  if (!load.immediates.empty()) {
    const ProgramStatus status = write_constants(chip, load.stage, load.immediates_offset, load.constlen, load.immediates, sink);
    if (status != ProgramStatus::Ok) [[unlikely]] return status;
  }

  if (load.const_data_vec4 != 0) {
    const uint64_t address = load.code_address + load.const_offset;
    if (address < load.code_address || (load.const_offset & 15) != 0) [[unlikely]] return ProgramStatus::Misaligned;
    const Optional<UboDescriptor> descriptor = ubo_descriptor(address, load.const_data_vec4);
    // The UBO descriptor goes to the stage's shader state block (as Mesa loads it; the document names no other block for UBOs).
    const Optional<uint32_t> dword0 =
        load_state6_dword0(load.const_data_ubo, StateType6::Ubo, StateSource6::Direct, state_block6_shader(load.stage), 1);
    if (!descriptor.has_value() || !dword0.has_value()) [[unlikely]] return ProgramStatus::FieldOverflow;
    const uint32_t payload[5] = {*dword0, 0, 0, descriptor->dword0, descriptor->dword1};
    if (!sink.load_state(load_state6_opcode(load.stage), ArrayView<const uint32_t>(payload, 5))) [[unlikely]] return ProgramStatus::SinkRefused;
  }
  return ProgramStatus::Ok;
}

ProgramStatus write_shared_constants(const ChipInfo& chip, bool compute, uint32_t dst_dword, ArrayView<const uint32_t> dwords,
                                     AdrenoIr3StateSink& sink) {
  // A7xx and later have no hardware shared constants (they use SP_SHARED_CONSTANT_GFX and stsc instead, section 5.3).
  if (!is_a6xx(chip)) [[unlikely]] return ProgramStatus::NotSupported;
  // c504-c511: 8 vec4 = 32 dwords; DST_OFF a multiple of 16 dwords.
  if (dwords.empty() || (dst_dword & 15) != 0) [[unlikely]] return ProgramStatus::BadArgument;
  if (dst_dword >= 32 || dwords.size() > 32 - dst_dword) [[unlikely]] return ProgramStatus::FieldOverflow;
  const RegField update_bit = compute ? sr::kSpUpdateCntlA6_CsSharedConst : sr::kSpUpdateCntlA6_GfxSharedConst;
  const uint32_t count = static_cast<uint32_t>(dwords.size());
  const Optional<uint32_t> dword0 = load_state6_dword0(dst_dword, compute ? StateType6::Ubo : StateType6::Constants, StateSource6::Direct,
                                                       kStateBlock6Uav, count);
  if (!dword0.has_value()) [[unlikely]] return ProgramStatus::FieldOverflow;
  uint32_t payload[3 + 32];
  payload[0] = *dword0;
  payload[1] = 0;
  payload[2] = 0;
  for (uint32_t i = 0; i < count; ++i) payload[3 + i] = dwords[i];
  // The order of section 5.3: the shared-constant bit of SP_UPDATE_CNTL only acts while HLSQ_SHARED_CONSTS is enabled.
  const bool ok = write(sink, sr::kSpUpdateCntlA6, static_cast<uint32_t>(update_bit.place(1))) &&
                  write(sink, sr::kHlsqSharedConsts, static_cast<uint32_t>(sr::kHlsqSharedConsts_Enable.place(1))) &&
                  write(sink, sr::kSpModeCntl, static_cast<uint32_t>(sr::kSpModeCntl_SharedConstsEnable.place(1)),
                        static_cast<uint32_t>(sr::kSpModeCntl_SharedConstsEnable.mask())) &&
                  sink.load_state(compute ? kOpLoadState6Frag : kOpLoadState6, ArrayView<const uint32_t>(payload, 3 + count));
  return ok ? ProgramStatus::Ok : ProgramStatus::SinkRefused;
}

ProgramStatus write_shared_constant_store(const ChipInfo& chip, uint32_t first_dword, ArrayView<const uint32_t> dwords,
                                          AdrenoIr3StateSink& sink) {
  if (chip.generation < Generation::A7xx) [[unlikely]] return ProgramStatus::NotSupported;
  const bool a8xx = chip.generation == Generation::A8xx;
  const uint32_t base = a8xx ? kSpSharedConstantGfxA8 : kSpSharedConstantGfxA7;
  const uint32_t count = a8xx ? kSpSharedConstantGfxA8Count : kSpSharedConstantGfxA7Count;
  if (dwords.empty()) [[unlikely]] return ProgramStatus::BadArgument;
  if (first_dword >= count || dwords.size() > count - first_dword) [[unlikely]] return ProgramStatus::FieldOverflow;
  uint32_t offset = base + first_dword;
  for (const uint32_t value : dwords) {
    if (!write(sink, offset++, value)) [[unlikely]] return ProgramStatus::SinkRefused;
  }
  return ProgramStatus::Ok;
}

ProgramStatus write_constant_demotion(const ChipInfo& chip, bool enable, AdrenoIr3StateSink& sink) {
  if (chip.generation < Generation::A6xx) [[unlikely]] return ProgramStatus::WrongGeneration;
  const RegField field = sr::kSpModeCntl_ConstantDemotionEnable;
  return write(sink, sr::kSpModeCntl, static_cast<uint32_t>(field.place(enable ? 1 : 0)), static_cast<uint32_t>(field.mask()))
             ? ProgramStatus::Ok
             : ProgramStatus::SinkRefused;
}

ProgramStatus write_output_const_alias(const ChipInfo& chip, const uint8_t (&rt_component_masks)[8], AdrenoIr3StateSink& sink) {
  if (!chip.has(kFeatureA7xxGen3)) [[unlikely]] return ProgramStatus::NotSupported;
  static constexpr RegField kRt[8] = {sr::kSpPsOutputConstMask_Rt0, sr::kSpPsOutputConstMask_Rt1, sr::kSpPsOutputConstMask_Rt2,
                                      sr::kSpPsOutputConstMask_Rt3, sr::kSpPsOutputConstMask_Rt4, sr::kSpPsOutputConstMask_Rt5,
                                      sr::kSpPsOutputConstMask_Rt6, sr::kSpPsOutputConstMask_Rt7};
  uint32_t mask = 0;
  for (uint32_t rt = 0; rt < 8; ++rt) {
    if (!put(kRt[rt], rt_component_masks[rt], &mask)) [[unlikely]] return ProgramStatus::FieldOverflow;
  }
  const uint32_t cntl = static_cast<uint32_t>(sr::kSpPsOutputConstCntl_Enabled.place(mask != 0 ? 1 : 0));
  return write(sink, sr::kSpPsOutputConstCntl, cntl) && write(sink, sr::kSpPsOutputConstMask, mask) ? ProgramStatus::Ok
                                                                                                   : ProgramStatus::SinkRefused;
}

ProgramStatus write_legacy_shader_load(const ChipInfo& chip, Stage stage, uint64_t code_address, uint32_t instrlen, AdrenoIr3StateSink& sink) {
  if (chip.generation >= Generation::A6xx) [[unlikely]] return ProgramStatus::WrongGeneration;
  if (static_cast<uint32_t>(stage) >= kStageCount || instrlen == 0) [[unlikely]] return ProgramStatus::BadArgument;
  if (instrlen >= (1u << 10)) [[unlikely]] return ProgramStatus::FieldOverflow;
  if ((code_address & 31) != 0) [[unlikely]] return ProgramStatus::Misaligned;
  const bool has_high = chip.generation == Generation::A5xx;
  if (!has_high && (code_address >> 32) != 0) [[unlikely]] return ProgramStatus::FieldOverflow;

  uint32_t payload[3];
  uint32_t count = 2;
  if (chip.generation == Generation::A3xx) {
    // adreno_state_block: VS shader 4, GS shader 5, FS shader 6, compute shader 7. SS_INDIRECT = 4.
    uint32_t block = 0;
    switch (stage) {
      case Stage::Vertex: block = 4; break;
      case Stage::Geometry: block = 5; break;
      case Stage::Fragment: block = 6; break;
      case Stage::Compute: block = 7; break;
      default: return ProgramStatus::BadArgument;   // A3xx has no tessellation stages
    }
    payload[0] = (4u << 16) | (block << 19) | (instrlen << 22);
  } else {
    // a4xx_state_block SB4_xS_SHADER = 8 + stage, SS4_INDIRECT = 2.
    payload[0] = (2u << 16) | (static_cast<uint32_t>(8 + static_cast<uint32_t>(stage)) << 18) | (instrlen << 22);
  }
  payload[1] = static_cast<uint32_t>(code_address) | 0u;   // STATE_TYPE[1:0] = 0 (shader); the address supplies bits 31:2
  if (has_high) payload[count++] = static_cast<uint32_t>(code_address >> 32);
  return sink.load_state(kOpLoadState, ArrayView<const uint32_t>(payload, count)) ? ProgramStatus::Ok : ProgramStatus::SinkRefused;
}

}  // namespace hardware::adreno_ir3
