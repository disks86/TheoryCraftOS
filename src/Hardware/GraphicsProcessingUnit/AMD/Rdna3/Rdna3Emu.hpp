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

// An emulator of RDNA 3 (graphics 11) wave32 shader waves: the encodings Rdna3Isa.hpp assembles and the instructions the TGSI compiler
// (Rdna3Compiler.hpp) emits, 32 lanes at a time under EXEC, so that compiled shaders can be run and checked on the host. The environment supplies
// what a wave gets from outside: memory (constants, descriptors, vertex buffers, the attribute ring), the parameters lds_param_load reads,
// texture sampling, and it takes the exports.
//
// Semantics follow the AMD "RDNA3 Instruction Set Architecture" guide and LLVM's / Mesa's (ACO) descriptions of the same instructions:
//   - single precision denormals are flushed (the graphics default of MODE), min / max of a NaN and a number is the number (IEEE mode off);
//     v_rcp / v_rsq / v_sqrt / v_exp / v_log are the exact functions (the hardware is within 1 ulp); v_sin / v_cos take turns (1.0 = 2 pi);
//     v_fma_f32 and the VINTERP steps are fused (one rounding).
//   - lds_param_load gives lane k of each quad the primitive's P0, P10, P20 for k = 0, 1, 2 (lane 3: a NaN, nothing defines it);
//     v_interp_p10_f32 D = S0[quad lane 1] * S1 + S2[quad lane 0], v_interp_p2_f32 D = S0[quad lane 2] * S1 + S2 (ACO lowers them to
//     v_fma_f32 with those DPP quad permutes; the cross-lane reads ignore EXEC, which is why the loads must run in whole quad mode).
//   - buffer addressing with the descriptor's swizzle (element size and index stride) and the graphics 11 out-of-range rules (OOB_SELECT).
//   - implicit derivatives (image_sample, image_sample_b) are the coarse ones of the quad: lane 1 - lane 0 and lane 2 - lane 0 of the address
//     registers, read whatever EXEC is (a helper lane that did not run the code that set them gives what was there).
//   - the counters: an SMEM result can be read after s_waitcnt lgkmcnt(0); a vector memory load's after vmcnt has dropped below it (in order);
//     an lds_param_load's after expcnt (s_waitcnt, s_waitcnt_expcnt or VINTERP's wait field); an export's source registers must not be
//     written before expcnt says it is done. An instruction that touches a register still in flight stops the wave with Status::Hazard.
// Anything else (another encoding, opcode, an operand form the hardware refuses, a register range past the file) stops it with
// Status::BadInstruction; the code is never read past its end.
#pragma once

#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Rdna3/Rdna3Isa.hpp"

namespace rdna3 {

constexpr uint32_t kWaveSize = 32;

// An image instruction's request for one lane, with its address registers taken apart: the coordinates of the dimension (for a cube the face
// coordinates and the face, for an array the layer last), the bias (image_sample_b) and the level of detail (image_sample_l), and for the
// implicit-derivative forms the quad's derivatives of the coordinates.
struct SampleRequest {
  Mimg op = Mimg::image_sample;
  Dim dim = Dim::D2;
  ArrayView<const uint32_t> image;     // the T# (8 dwords)
  ArrayView<const uint32_t> sampler;   // the S# (4 dwords)
  uint32_t dmask = 0;
  uint32_t coord_count = 0;
  float coords[3] = {};
  float bias = 0.0f, lod = 0.0f;
  bool derivatives = false;
  float ddx[3] = {}, ddy[3] = {};
  uint32_t lane = 0;
};

class IEnvironment {
 public:
  // Memory by GPU address. False if the address is not mapped (the wave stops with Status::MemoryFault).
  virtual bool load32(uint64_t address, uint32_t* value) = 0;
  virtual bool store32(uint64_t address, uint32_t value) = 0;
  // lds_param_load: channel `chan` of parameter `attr` of the primitive that quad `quad` (lanes 4q .. 4q + 3) belongs to, as the hardware puts
  // it in the LDS: P0 (the first vertex's value), P10 = P1 - P0, P20 = P2 - P0. `m0` is M0 as the shader set it (the primitive mask and the
  // parameters' place in the LDS).
  virtual void param_load(uint32_t m0, uint32_t attr, uint32_t chan, uint32_t quad, float out[3]) = 0;
  // An image instruction for one lane; the four components of the result (the instruction keeps those of its dmask).
  virtual void sample(const SampleRequest& request, float result[4]) = 0;
  // An export: the target as in the instruction (mrt0.. 0.., mrtz 8, pos0.. 12.., prim 20), `enable` the component mask, values[lane][4] the
  // registers named (0 for disabled components), `lanes` the lanes that export (EXEC), `done` the done bit.
  virtual void export_data(uint32_t target, uint32_t enable, const uint32_t (&values)[kWaveSize][4], uint32_t lanes, bool done) = 0;

 protected:
  IEnvironment() = default;
  ~IEnvironment() = default;
};

enum class Status : uint8_t { Running, Done, BadInstruction, MemoryFault, StepLimit, BadBranch, Hazard };

class Wave {
 public:
  Wave() { reset(kWaveSize); }
  // The state a shader starts from: registers zero, SCC clear, EXEC the first `lanes` lanes, nothing in flight.
  void reset(uint32_t lanes);

  // s0 .. s105, VCC (106, 107), M0 (125), EXEC (126; 127 is EXEC_HI, which wave32 does not use). Code 124 is NULL (reads 0, writes vanish).
  uint32_t sgpr[128] = {};
  uint32_t vgpr[256][kWaveSize] = {};
  bool scc = false;
  uint32_t pc = 0;                          // in dwords
  uint64_t steps = 0;
  Status status = Status::Running;
  const char* problem = nullptr;            // what stopped the wave, when it was not Done (a static string)

  uint32_t exec() const { return sgpr[kCodeExecLo]; }
  uint32_t vcc() const { return sgpr[kCodeVccLo]; }
  uint32_t m0() const { return sgpr[kCodeM0]; }
  float vgpr_f(uint32_t reg, uint32_t lane) const;
  void set_vgpr_f(uint32_t reg, uint32_t lane, float value);

  // Runs from `pc` until s_endpgm or a problem; `max_steps` bounds the instructions executed.
  Status run(ArrayView<const uint32_t> code, IEnvironment& env, uint64_t max_steps = 1000000);
  // One instruction.
  Status step(ArrayView<const uint32_t> code, IEnvironment& env);

 private:
  enum Counter : uint8_t { kVm, kLgkm, kExp };
  // A load (or an export's sources) in flight: registers [first, first + count) of the scalar or the vector file.
  struct Pending {
    uint8_t counter = 0;
    bool scalar = false;
    bool source = false;   // registers an export is still reading: only a write to them is a hazard, another read is not
    uint16_t first = 0, count = 0;
  };
  static constexpr uint32_t kMaxPending = 64;

  Status fail(Status s, const char* why) {
    status = s;
    problem = why;
    return s;
  }
  // operands
  [[nodiscard]] bool scalar_src(uint32_t code, uint32_t literal, uint32_t* out) const;    // a source that is the same for every lane
  [[nodiscard]] bool put_sdst(uint32_t code, uint32_t value);
  [[nodiscard]] bool sgpr_range_ok(uint32_t first, uint32_t count) const { return first < 106 && count <= 106 - first; }
  [[nodiscard]] bool vgpr_range_ok(uint32_t first, uint32_t count) const { return first < 256 && count <= 256 - first; }
  // the counters
  void track(Counter counter, bool scalar, uint32_t first, uint32_t count, bool source = false);
  void wait(Counter counter, uint32_t allowed);
  // Registers still in flight: for a write (`writing`), any load into them or export reading them; for a read, only a load into them.
  [[nodiscard]] bool busy(bool scalar, uint32_t first, uint32_t count, bool writing = true) const;
  [[nodiscard]] bool code_busy(uint32_t code, uint32_t count = 1) const;   // a 9 bit operand (an SGPR or a VGPR) read while still being loaded

  Status exec_sop1(uint32_t w, uint32_t literal);
  Status exec_sop2(uint32_t w, uint32_t literal);
  Status exec_sopk(uint32_t w);
  Status exec_sopc(uint32_t w, uint32_t literal);
  Status exec_sopp(uint32_t w, uint32_t code_size);
  Status exec_smem(uint32_t w0, uint32_t w1, IEnvironment& env);
  Status exec_valu(uint32_t w0, uint32_t w1, uint32_t literal);
  Status exec_ldsdir(uint32_t w, IEnvironment& env);
  Status exec_vinterp(uint32_t w0, uint32_t w1);
  Status exec_exp(uint32_t w0, uint32_t w1, IEnvironment& env);
  Status exec_mubuf(uint32_t w0, uint32_t w1, IEnvironment& env);
  Status exec_mimg(uint32_t w0, uint32_t w1, IEnvironment& env);

  Pending pending_[kMaxPending] = {};
  uint32_t pending_count_ = 0;
};

}  // namespace rdna3
