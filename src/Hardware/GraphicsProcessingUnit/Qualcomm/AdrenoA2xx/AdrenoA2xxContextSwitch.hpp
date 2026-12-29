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

// Context save and restore in the ring (docs/Hardware/Qualcomm/AdrenoA2xx.ContextSwitch.md, sections 2-9): the per-context state buffer, the
// command buffers built once per context (register save and restore with CP_LOAD_CONSTANT_CONTEXT shadowing or, without shadow writes, one
// CP_REG_TO_MEM per dword; the instruction-store save and restore with CP_IM_STORE / CP_IM_LOAD and the shader-base fixup; the GMEM save and restore
// with their own programs; the TP0_CHICKEN restore), and the ring sequences that run them when the GPU switches from one context to another,
// with the switch workarounds of section 9.
//
//   gpustate    one buffer per context, 8 KiB aligned: ALU constant image (0x0000), context register image (0x2000), the command area (0x3000,
//               12 KiB, or 36 KiB without shadow writes), the fetch constant image (on the next 8 KiB boundary), the three shader images.
//               The command area starts with the quad's vertices and texture coordinates; the command buffers follow it.
//   save        register save IB (two CP_WAIT_FOR_IDLE, shadowing stopped, the separate registers, booleans and loop constants copied into the
//               restore IB's payload); the shader save IB and the fixup IB if the context ran since its last save; the GMEM save IB and the
//               TP0_CHICKEN restore IB if it keeps GMEM, else the draw workaround (A225 PC cache, A20x/A220 CP_SET_SHADER_BASES).
//   restore     the CP_NOP marker and CP_MEM_WRITE of the context id; the GMEM restore and TP0_CHICKEN restore IBs if GMEM was saved; the register
//               restore IB (shadowing on again); the shader restore IB if shaders were saved; on A20x CP_SET_BIN_BASE_OFFSET.
//
// CP_LOAD_CONSTANT_CONTEXT for the registers is [image base, shadow << 24 | CP_REG(first range), first count, then CP_REG(start), count for every
// other range]: with the first range at 0x2000 this is the companion's [base, 1 << 24 | 4 << 16, ...]. CP_REG_TO_MEM of one register is written as
// KGSL writes it, [register, address] (CNT 0).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxInternal.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxPackets.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::adreno_a2xx {

// --- The state buffer (2) ---
inline constexpr uint32_t kGpustateAlignment = 0x2000;   // CP_LOAD_CONSTANT_CONTEXT takes an 8 KiB-aligned base
inline constexpr uint32_t kAluShadowOffset = 0x0000, kAluShadowBytes = 0x2000;
inline constexpr uint32_t kRegisterShadowOffset = 0x2000, kRegisterShadowBytes = 0x1000;
inline constexpr uint32_t kCommandAreaOffset = 0x3000, kCommandAreaBytes = 0x3000, kCommandAreaBytesNoShadow = 0x9000;
inline constexpr uint32_t kFetchShadowBytes = 768;
inline constexpr uint32_t kShaderShadowAlignment = 32;
inline constexpr uint32_t kShaderStages = 3;   // vertex, pixel, shared
struct ContextLayout {
  bool shadow_writes = true;
  uint32_t command_bytes = 0;         // the command area at kCommandAreaOffset
  uint32_t fetch_shadow = 0;          // 0x6000 (0xc000 without shadow writes)
  uint32_t shader_shadow = 0;         // the vertex image; pixel and shared follow it, shader_shadow_bytes apart
  uint32_t shader_shadow_bytes = 0;   // istore instructions x 3 x 4
  uint32_t total_bytes = 0;
};
ContextLayout context_layout(const ChipInfo& chip, bool shadow_writes);
constexpr uint32_t shader_shadow_offset(const ContextLayout& layout, ShaderStage stage) {
  return layout.shader_shadow + static_cast<uint32_t>(stage) * layout.shader_shadow_bytes;
}

// --- What is switched (1, 4) ---
struct RegisterRange {
  uint16_t first = 0, last = 0;   // inclusive
};
// The context register ranges of section 4 for the chip (A20x, A220, A225).
ArrayView<const RegisterRange> switched_register_ranges(const ChipInfo& chip);
inline constexpr uint32_t kGprManagementInitial = 0x00040400;    // SQ_GPR_MANAGEMENT before the first save
inline constexpr uint32_t kVscFirst = 0x0c01, kVscLast = 0x0c1d;  // A22x: A220_VSC_BIN_SIZE .. VSC_PIPE_DATA_LENGTH_7
inline constexpr uint32_t kVscRegisters = kVscLast - kVscFirst + 1;
inline constexpr uint32_t kAluConstantRegister = 0x4000, kFetchConstantRegister = 0x4800, kBooleanConstantRegister = 0x4900,
                          kLoopConstantRegister = 0x4908;
inline constexpr uint32_t kBooleanDwords = 8, kLoopDwords = 56;
inline constexpr uint32_t kShadowEnable = 1u << 24;              // CP_LOAD_CONSTANT_CONTEXT dword 2: keep the image current
inline constexpr uint32_t kForceMismatch = 1u;                    // CP_LOAD_CONSTANT_CONTEXT base bit 0 (without shadow writes)
constexpr uint32_t cp_reg(uint32_t reg) { return 4u << 16 | ((reg - kContextRegisterFirst) & 0x7FFu); }

// --- GMEM shadow (8) ---
struct GmemShadowSize {
  uint32_t width = 0, height = 0;   // pixels; pitch = width
  uint32_t bytes = 0;               // width x height x 4
};
// 64 x 64, then height and width doubled alternately until width x height >= GMEM bytes / 4: 128 KiB 128 x 256, 256 KiB 256 x 256, 512 KiB 256 x 512.
// Empty for 0 or a size above 16 MiB.
[[nodiscard]] Optional<GmemShadowSize> gmem_shadow_size(uint32_t gmem_bytes);
// KGSL's bytes per pixel and texture format of a COLORX format (empty for the formats its table lacks: 2_3_3 and 8_8_8).
[[nodiscard]] Optional<uint32_t> colorx_bytes_per_pixel(uint32_t colorx);
[[nodiscard]] Optional<uint32_t> colorx_texture_format(uint32_t colorx);
inline constexpr uint32_t kGmemShadowFormat = 5;   // COLORX_8_8_8_8: GMEM is saved as one 32-bit surface whatever was rendered

// --- The GMEM copy state (8) ---
inline constexpr uint32_t kQuadFetchDword = 69;    // CP_SET_CONSTANT fetch dwords 69-71: slot 11, sub-slot 2 (70-71) holds the quad
inline constexpr uint32_t kQuadSlot = 11, kQuadSubSlot = 2, kTexcoordSubSlot = 1;
inline constexpr uint32_t kQuadBytes = 0x30;       // 3 vertices of (x, y, 0, 1)
inline constexpr uint32_t kTexcoordBytes = 24;     // 3 vertices of (s, t)
inline constexpr uint32_t kSaveProgramCntlA22x = 0x10018001, kSaveProgramCntlA20x = 0x10010001, kRestoreProgramCntl = 0x10030002;
inline constexpr uint32_t kCopyContextMisc = 8;
inline constexpr uint32_t kCopyVteCntl = 0x0B00;
inline constexpr uint32_t kCopyScModeCntl = 0x00080240;
inline constexpr uint32_t kCopyColorControl = 0x0C20;
inline constexpr uint32_t kCopyClipCntl = 0x00010000;
inline constexpr uint32_t kCopyScissorMax = 0x1FFF | 0x1FFFu << 16;
inline constexpr uint32_t kWindowOffsetDisable = 0x80000000u;
inline constexpr uint32_t kCopyDestInfoBase = 0x0003C008;
inline constexpr uint32_t kModeEdramCopy = 6, kModeColorDepth = 4;
inline constexpr uint32_t kInvalidateShaders = 0x3F00, kInvalidatePrograms = 0x300;
inline constexpr uint32_t kContextMarker = 0x2EADBEEF;
// The A225 PC-cache workaround: after this many switches without a draw (a GMEM save draws), one empty draw.
inline constexpr uint32_t kA225SwitchesBeforeDraw = 50;
inline constexpr uint32_t kA225DummyInitiator = 1u << 14;

// The four programs of the GMEM copies, assembled with isa::ProgramBuilder:
//   save_vs     R1 = the quad vertex (fetch slot 11.2, 32_32_32_32_FLOAT), exported as the position and parameter 0 (VS_REGS 1)
//   save_ps     colour 0 = (1, 1, 1, 1) by an export with both write masks (no register): the copy ignores it
//   restore_vs  R1 = the quad vertex, R2 = its texture coordinate (fetch slot 11.1, 32_32_FLOAT), position R1, parameter 0 = R2 (VS_REGS 2)
//   restore_ps  R0 = texture 0 at R0.xy (point filters, base map, 2D), colour 0 = R0 (PS_REGS 0)
class ContextSwitchPrograms {
 public:
  explicit ContextSwitchPrograms(allocators::IAllocator& allocator)
      : save_vs(allocator), save_ps(allocator), restore_vs(allocator), restore_ps(allocator), allocator_(allocator) {}
  [[nodiscard]] isa::ProgramError build();
  bool built() const { return built_; }
  ShaderProgram save_vs, save_ps, restore_vs, restore_ps;

 private:
  allocators::IAllocator& allocator_;
  bool built_ = false;
};

// --- The command buffers of one context ---
struct IbRef {
  uint32_t address = 0;
  uint32_t dwords = 0;
};
struct ContextCommands {
  IbRef register_save, shader_save, fixup, register_restore, shader_restore, chicken_restore, gmem_save, gmem_restore;
  uint32_t quad_address = 0, texcoord_address = 0;
  bool gmem = false;   // the GMEM IBs exist
};
enum class ContextBuildError : uint8_t {
  None,
  BadArgument,    // a base not 8 KiB aligned, a buffer smaller than the layout, programs not built, a GMEM shadow address not dword aligned
  OutOfMemory,
  TooLarge,       // the command buffers do not fit the command area
};
struct ContextBuildOptions {
  uint32_t gmem_shadow_address = 0;   // 0: no GMEM save and restore
};
// Builds every command buffer of a context into `gpustate` (the CPU view of the whole buffer at GPU address `gpustate_address`, zeroed by the
// caller) and fills `out`. The images start zero; SQ_GPR_MANAGEMENT starts at kGprManagementInitial.
[[nodiscard]] ContextBuildError build_context_commands(allocators::IAllocator& allocator, const ChipInfo& chip, const ContextLayout& layout,
                                                       uint32_t gpustate_address, ByteView gpustate, const ContextSwitchPrograms& programs,
                                                       const ContextBuildOptions& options, ContextCommands& out);

// --- The ring sequences (5, 6, 9) ---
// What a context's switches remember (kept by the owner of the context, changed by the emitters).
struct ContextSwitchState {
  bool ran_since_save = false;   // a job ran in the context since its last save: its shaders may have changed
  bool shaders_saved = false;    // the shader restore IB holds a program
  bool gmem_saved = false;       // the GMEM shadow holds the context's GMEM
};
struct SwitchEnvironment {
  bool protection = false;          // the microcode has protected mode (it is turned off around the IBs that need it)
  uint32_t scratch_address = 0;     // A225 workaround: the dummy draw's index address (any readable GPU address)
  uint32_t context_id_address = 0;  // restore: where CP_MEM_WRITE puts the context id
};
// Save of the context being left (section 5). `save_shaders`, `preserve_gmem`: the context's options. `switches_without_draw`: the GPU's A225
// counter.
void emit_context_save(StreamWriter& out, const ChipInfo& chip, const ContextCommands& commands, const SwitchEnvironment& environment,
                       bool save_shaders, bool preserve_gmem, ContextSwitchState& state, uint32_t& switches_without_draw);
// Restore of the context being entered (section 6). `bin_base_offset`: A20x CP_SET_BIN_BASE_OFFSET.
void emit_context_restore(StreamWriter& out, const ChipInfo& chip, const ContextCommands& commands, const SwitchEnvironment& environment,
                          uint32_t context_id, uint32_t bin_base_offset, const ContextSwitchState& state);

}  // namespace hardware::adreno_a2xx
