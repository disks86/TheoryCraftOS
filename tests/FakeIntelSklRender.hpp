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

// Host tests only: a model of the Gen9 3D pipeline and of the blitter's XY_SRC_COPY_BLT, for the batches the 3D device
// (IntelSklGraphicsDevice) submits. It hooks FakeIntelSklRing's batches and does what the hardware does with them, written from
// docs/Hardware/Intel/Gen9Skylake.md 11 (and the Gen8 and Gen7 pipeline sections it refers to), the Commands and Structures companions
// (read through the generated field tables, IntelSklPackets.hpp and IntelSklStructures.hpp) and the payload layouts of
// docs/Hardware/Intel/ExecutionUnitIsa.md 11.12, not from the device:
//
//   - the batch is split into commands by their length rule (IntelSklCommandWalker); STATE_BASE_ADDRESS gives the surface, dynamic and
//     instruction bases; every pointer packet is an offset from its base, the constant buffers and vertex and index buffers are absolute
//     addresses (all resolved through the board's GGTT, which the PPGTT of the kernel address space mirrors);
//   - 3DSTATE_CONSTANT_xS takes effect only when the binding table pointers of the same stage follow it (11.6): a draw while a
//     constant packet is not committed is an error of the model;
//   - 3DPRIMITIVE with the 3DSTATE_VF_TOPOLOGY triangle list: the VF fetches each element of VERTEX_ELEMENTS from its VERTEX_BUFFER
//     (pitch, the step rate of 3DSTATE_VF_INSTANCING, the component controls, the VertexID / InstanceID of 3DSTATE_VF_SGVS; a fetch past
//     the buffer size reads zeros), eight vertices per SIMD8 VS thread with the payload of 11.12.1 (r1 the URB handles, the constants at
//     the dispatch start, then one register per component of each element); the VUE comes from the thread's URB writes (slot 1 the
//     position);
//   - setup: the perspective divide, the SF_CLIP_VIEWPORT transform, culling by 3DSTATE_RASTER (clockwise means a positive cross
//     product with y down), the drawing rectangle, the viewport extent and the scissor; pixel centres inside the triangle (no clipping:
//     a vertex with w <= 0 is an error of the model); the depth clip of ndc z outside 0 .. 1 when enabled, else a clamp to the
//     CC_VIEWPORT range;
//   - the early depth test against the Y-tiled D32 depth buffer (128-byte by 32-row tiles of 16-byte columns), the write when both
//     3DSTATE_WM_DEPTH_STENCIL and the depth buffer enable it;
//   - SIMD8 PS threads of two 2x2 subspans with the payload of 11.12.5 (r1 the subspans and the pixel mask, the perspective
//     barycentrics, source depth and W when 3DSTATE_PS_EXTRA asks, the constants at the dispatch start, the setup data of each
//     3DSTATE_SBE attribute from its SBE_SWIZ source slot: delta to vertex 1, delta to vertex 2, the vertex 0 value; flat attributes
//     with zero deltas);
//   - render target writes through the binding table to the RENDER_SURFACE_STATE (linear B8G8R8A8 or R8G8B8A8 unorm), with
//     BLEND_STATE entry `index` (factors, functions, write disables, the COLOR_CALC_STATE constant), 8-bit rounding to nearest;
//   - sampler messages are recorded (binding table index, sampler index, the surface state and SAMPLER_STATE they name); the EU model's
//     sampler answers with its parameters (the texture coordinates), so a test checks what is sampled, not the texels;
//   - on BCS0 XY_SRC_COPY_BLT between linear 32-bit surfaces (pitch in bytes).
// Lines and points, kills and computed depth are not modelled (an error of the model).
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <array>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "FakeIntelEuShaderMachine.hpp"
#include "FakeIntelSklBoard.hpp"
#include "FakeIntelSklRing.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuCompaction.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklBlitter.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPacket.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklStructures.hpp"

namespace drivertest {

class FakeIntelSklRender {
 public:
  static constexpr uint32_t kRcs = 0x2000, kBcs = 0x22000;

  struct Sample {
    uint32_t bti = 0, sampler = 0;
    uint64_t address = 0;          // the surface the binding table entry names
    uint32_t format = 0, width = 0, height = 0, pitch = 0;
    uint32_t min_filter = 0, mag_filter = 0, address_x = 0, address_y = 0;
    float border[4] = {};
  };
  struct Stats {
    uint32_t render_batches = 0, blit_batches = 0, draws = 0, triangles = 0, vs_threads = 0, ps_threads = 0, pixels = 0, depth_rejected = 0;
    uint32_t copies = 0, culled = 0, out_of_bounds = 0;
  };

  FakeIntelSklRender(FakeIntelSklBoard& board, FakeIntelSklRing& ring, const hardware::intel_eu::DeviceTraits& traits)
      : board_(board), ring_(ring), traits_(traits) {
    ring_.set_batch_hook([this](uint32_t base, uint64_t batch) { run(base, batch); });
  }
  ~FakeIntelSklRender() { ring_.set_batch_hook(nullptr); }

  uint32_t errors() const {
    std::lock_guard<std::mutex> g(m_);
    return errors_;
  }
  std::string first_error() const {
    std::lock_guard<std::mutex> g(m_);
    return first_error_;
  }
  Stats stats() const {
    std::lock_guard<std::mutex> g(m_);
    return stats_;
  }
  std::vector<Sample> samples() const {
    std::lock_guard<std::mutex> g(m_);
    return samples_;
  }
  // The DW0 of every command of the last render batch, in order.
  std::vector<uint32_t> last_commands() const {
    std::lock_guard<std::mutex> g(m_);
    return last_commands_;
  }
  // The dwords of the last command with this header (bits 31:16) in the last render batch; empty if none.
  std::vector<uint32_t> last_packet(uint32_t header) const {
    std::lock_guard<std::mutex> g(m_);
    auto it = last_packets_.find(header & 0xFFFF0000u);
    return it == last_packets_.end() ? std::vector<uint32_t>() : it->second;
  }
  void reset_stats() {
    std::lock_guard<std::mutex> g(m_);
    stats_ = Stats();
    samples_.clear();
  }

 private:
  using Field = hardware::intel_skl::packet::Field;
  using Machine = fake_intel_eu_shader::Machine;
  using Placed = fake_intel_eu_shader::Placed;

  struct Vb {
    bool set = false;
    uint64_t address = 0, size = 0;
    uint32_t pitch = 0;
  };
  struct Ve {
    uint32_t buffer = 0, format = 0, offset = 0, comp[4] = {};
    bool valid = false, instanced = false;
    uint32_t step = 0;
  };
  struct State {
    uint64_t surface_base = 0, dynamic_base = 0, instruction_base = 0;
    bool vs_enable = false;
    uint64_t vs_ksp = 0;
    uint32_t vs_grf = 0, vs_read = 0;
    uint64_t ps_ksp = 0;
    uint32_t ps_grf = 0;
    bool ps_push = false, ps_simd8 = false, ps_valid = false, ps_depth = false, ps_w = false, ps_kills = false;
    uint32_t ps_computed_depth = 0, bary = 0;
    uint32_t sbe_count = 0, sbe_offset = 0, sbe_length = 0, sbe_flat = 0;
    uint32_t swiz[16] = {};
    uint32_t cull = 1, front_ccw = 0, scissor = 0, z_near_clip = 0, z_far_clip = 0;
    uint64_t sf_clip = 0, cc_viewport = 0, scissor_rect = 0, blend = 0, calc = 0;
    bool depth_test = false, depth_write = false;
    uint32_t depth_func = 0;
    uint32_t depth_type = 7, depth_pitch = 0, depth_width = 0, depth_height = 0;
    bool depth_buffer_write = false;
    uint64_t depth_address = 0;
    uint32_t const_len[2] = {}, bt[2] = {};
    uint64_t const_address[2] = {};
    bool const_pending[2] = {};
    uint64_t sampler = 0;
    Vb vb[64];
    Ve ve[34];
    uint32_t ve_count = 0;
    bool vid = false, iid = false;
    uint32_t vid_comp = 0, vid_elem = 0, iid_comp = 0, iid_elem = 0;
    uint32_t topology = 0;
    uint64_t ib_address = 0, ib_size = 0;
    uint32_t ib_format = 0;
    uint32_t dr_x0 = 0, dr_y0 = 0, dr_x1 = 0, dr_y1 = 0;
  };
  struct Vertex {
    float slot[32][4] = {};
    uint32_t slots = 0;
  };

  void fail(const char* why) {
    if (errors_++ == 0) first_error_ = why;
  }
  static float as_float(uint32_t bits) {
    float f;
    memcpy(&f, &bits, 4);
    return f;
  }
  static uint32_t as_bits(float f) {
    uint32_t b;
    memcpy(&b, &f, 4);
    return b;
  }
  uint8_t* at(uint64_t address, uint64_t bytes) { return board_.gtt_pointer(address, bytes); }
  uint32_t* words(uint64_t address, uint64_t dwords) { return reinterpret_cast<uint32_t*>(at(address, dwords * 4)); }
  uint64_t get(const uint32_t* p, uint32_t dwords, Field f) {
    uint64_t v = 0;
    if (!hardware::intel_skl::packet_get(ArrayView<const uint32_t>(p, dwords), f, &v)) fail("a field outside its packet");
    return v;
  }
  uint64_t get_address(const uint32_t* p, uint32_t dwords, Field f) { return get(p, dwords, f) << f.shift; }
  // A state structure in memory (`dwords` long at `address`); null and an error if unmapped.
  const uint32_t* structure(uint64_t address, uint32_t dwords) {
    const uint32_t* p = words(address, dwords);
    if (!p) fail("a state pointer to unmapped memory");
    return p;
  }

  // The longest mapped run from `address`, up to 1 MiB.
  ArrayView<const uint32_t> batch_view(uint64_t address) {
    for (uint64_t bytes = uint64_t{1} << 20; bytes >= 64; bytes /= 2) {
      if (const uint32_t* p = words(address, bytes / 4)) return ArrayView<const uint32_t>(p, bytes / 4);
    }
    return ArrayView<const uint32_t>();
  }

  void run(uint32_t base, uint64_t batch) {
    std::lock_guard<std::mutex> g(m_);
    if (base == kRcs) render(batch);
    else if (base == kBcs) blit(batch);
  }

  // ---------------------------------------------------------------- blitter

  void blit(uint64_t batch) {
    namespace hp = hardware::intel_skl::packet;
    using C = hardware::intel_skl::blt::XySrcCopyBlt;
    ++stats_.blit_batches;
    const ArrayView<const uint32_t> stream = batch_view(batch);
    hardware::intel_skl::IntelSklCommandWalker walker(stream, hp::kBlitter);
    hardware::intel_skl::WalkedCommand c;
    while (walker.next(&c)) {
      const uint32_t* p = stream.data() + c.offset;
      if (p[0] == 0x05000000u) return;
      if ((p[0] & 0xFFC00000u) != (C::kHeader & 0xFFC00000u)) continue;
      if (get(p, c.dwords, C::kColorDepth) != C::kColorDepthN32BitColor || get(p, c.dwords, C::kSrcTilingEnable) ||
          get(p, c.dwords, C::kDestTilingEnable)) {
        fail("a copy the model does not take (not linear 32-bit)");
        continue;
      }
      const uint32_t dx0 = get(p, c.dwords, C::kDestinationX1CoordinateLeft), dy0 = get(p, c.dwords, C::kDestinationY1CoordinateTop);
      const uint32_t dx1 = get(p, c.dwords, C::kDestinationX2CoordinateRight), dy1 = get(p, c.dwords, C::kDestinationY2CoordinateBottom);
      const uint32_t sx = get(p, c.dwords, C::kSourceX1CoordinateLeft), sy = get(p, c.dwords, C::kSourceY1CoordinateTop);
      const uint32_t dpitch = get(p, c.dwords, C::kDestinationPitchInDwords), spitch = get(p, c.dwords, C::kSourcePitchDoubleWordAlignedAndInDwords);
      const uint64_t dst = get(p, c.dwords, C::kDestinationBaseAddress), src = get(p, c.dwords, C::kSourceBaseAddress);
      if (dx1 <= dx0 || dy1 <= dy0) continue;
      for (uint32_t y = 0; y < dy1 - dy0; ++y) {
        uint8_t* to = at(dst + uint64_t{dy0 + y} * dpitch + uint64_t{dx0} * 4, uint64_t{dx1 - dx0} * 4);
        const uint8_t* from = at(src + uint64_t{sy + y} * spitch + uint64_t{sx} * 4, uint64_t{dx1 - dx0} * 4);
        if (!to || !from) {
          fail("a copy to or from unmapped memory");
          return;
        }
        memmove(to, from, uint64_t{dx1 - dx0} * 4);
      }
      ++stats_.copies;
    }
    if (walker.error() != hardware::intel_skl::WalkError::None) fail("a blitter batch the walker cannot split");
    else fail("a blitter batch without MI_BATCH_BUFFER_END");
  }

  // ---------------------------------------------------------------- render

  template <typename P>
  static bool is(uint32_t dw0) {
    return (dw0 & 0xFFFF0000u) == (P::kHeader & 0xFFFF0000u);
  }

  void render(uint64_t batch) {
    namespace hp = hardware::intel_skl::packet;
    namespace hs = hardware::intel_skl::state;
    ++stats_.render_batches;
    kernels_.clear();
    last_commands_.clear();
    last_packets_.clear();
    State s;
    const ArrayView<const uint32_t> stream = batch_view(batch);
    hardware::intel_skl::IntelSklCommandWalker walker(stream, hp::kRender);
    hardware::intel_skl::WalkedCommand c;
    while (walker.next(&c)) {
      const uint32_t* p = stream.data() + c.offset;
      const uint32_t n = c.dwords, dw0 = p[0];
      if (dw0 == 0x05000000u) return;
      last_commands_.push_back(dw0);
      last_packets_[dw0 & 0xFFFF0000u] = std::vector<uint32_t>(p, p + n);
      if (is<hp::StateBaseAddress>(dw0)) {
        using S = hp::StateBaseAddress;
        if (get(p, n, S::kSurfaceStateBaseAddressModifyEnable)) s.surface_base = get_address(p, n, S::kSurfaceStateBaseAddress);
        if (get(p, n, S::kDynamicStateBaseAddressModifyEnable)) s.dynamic_base = get_address(p, n, S::kDynamicStateBaseAddress);
        if (get(p, n, S::kInstructionBaseAddressModifyEnable)) s.instruction_base = get_address(p, n, S::kInstructionBaseAddress);
      } else if (is<hp::State3dDrawingRectangle>(dw0)) {
        using D = hp::State3dDrawingRectangle;
        s.dr_x0 = get(p, n, D::kClippedDrawingRectangleXMin);
        s.dr_y0 = get(p, n, D::kClippedDrawingRectangleYMin);
        s.dr_x1 = get(p, n, D::kClippedDrawingRectangleXMax);
        s.dr_y1 = get(p, n, D::kClippedDrawingRectangleYMax);
      } else if (is<hp::State3dVs>(dw0)) {
        using V = hp::State3dVs;
        s.vs_enable = get(p, n, V::kEnable) && get(p, n, V::kSimd8DispatchEnable);
        s.vs_ksp = get_address(p, n, V::kKernelStartPointer);
        s.vs_grf = get(p, n, V::kDispatchGrfStartRegisterForUrbData);
        s.vs_read = get(p, n, V::kVertexUrbEntryReadLength);
      } else if (is<hp::State3dPs>(dw0)) {
        using P = hp::State3dPs;
        s.ps_ksp = get_address(p, n, P::kKernelStartPointer0);
        s.ps_grf = get(p, n, P::kDispatchGrfStartRegisterForConstantSetupData0);
        s.ps_push = get(p, n, P::kPushConstantEnable);
        s.ps_simd8 = get(p, n, P::kN8PixelDispatchEnable);
      } else if (is<hp::State3dPsExtra>(dw0)) {
        using X = hp::State3dPsExtra;
        s.ps_valid = get(p, n, X::kPixelShaderValid);
        s.ps_depth = get(p, n, X::kPixelShaderUsesSourceDepth);
        s.ps_w = get(p, n, X::kPixelShaderUsesSourceW);
        s.ps_kills = get(p, n, X::kPixelShaderKillsPixel);
        s.ps_computed_depth = get(p, n, X::kPixelShaderComputedDepthMode);
      } else if (is<hp::State3dWm>(dw0)) {
        s.bary = get(p, n, hp::State3dWm::kBarycentricInterpolationMode);
      } else if (is<hp::State3dSbe>(dw0)) {
        using S = hp::State3dSbe;
        s.sbe_count = get(p, n, S::kNumberOfSfOutputAttributes);
        s.sbe_offset = get(p, n, S::kVertexUrbEntryReadOffset);
        s.sbe_length = get(p, n, S::kVertexUrbEntryReadLength);
        s.sbe_flat = get(p, n, S::kConstantInterpolationEnable);
        if (!get(p, n, S::kAttributeSwizzleEnable)) fail("3DSTATE_SBE without the attribute swizzle");
      } else if (is<hp::State3dSbeSwiz>(dw0)) {
        for (uint32_t i = 0; i < 16; ++i) {
          Field f{};
          if (!hardware::intel_skl::group_field(hp::State3dSbeSwiz::kGroup0, i, hp::State3dSbeSwiz::kG0Attribute, &f)) fail("SBE_SWIZ group");
          s.swiz[i] = get(p, n, f);
        }
      } else if (is<hp::State3dRaster>(dw0)) {
        using R = hp::State3dRaster;
        s.cull = get(p, n, R::kCullMode);
        s.front_ccw = get(p, n, R::kFrontWinding);
        s.scissor = get(p, n, R::kScissorRectangleEnable);
        s.z_near_clip = get(p, n, R::kViewportZNearClipTestEnable);
        s.z_far_clip = get(p, n, R::kViewportZFarClipTestEnable);
      } else if (is<hp::State3dViewportStatePointersSfClip>(dw0)) {
        s.sf_clip = s.dynamic_base + get_address(p, n, hp::State3dViewportStatePointersSfClip::kSfClipViewportPointer);
      } else if (is<hp::State3dViewportStatePointersCc>(dw0)) {
        s.cc_viewport = s.dynamic_base + get_address(p, n, hp::State3dViewportStatePointersCc::kCcViewportPointer);
      } else if (is<hp::State3dScissorStatePointers>(dw0)) {
        s.scissor_rect = s.dynamic_base + get_address(p, n, hp::State3dScissorStatePointers::kScissorRectPointer);
      } else if (is<hp::State3dBlendStatePointers>(dw0)) {
        s.blend = s.dynamic_base + get_address(p, n, hp::State3dBlendStatePointers::kBlendStatePointer);
      } else if (is<hp::State3dCcStatePointers>(dw0)) {
        s.calc = s.dynamic_base + get_address(p, n, hp::State3dCcStatePointers::kColorCalcStatePointer);
      } else if (is<hp::State3dWmDepthStencil>(dw0)) {
        using D = hp::State3dWmDepthStencil;
        s.depth_test = get(p, n, D::kDepthTestEnable);
        s.depth_write = get(p, n, D::kDepthBufferWriteEnable);
        s.depth_func = get(p, n, D::kDepthTestFunction);
      } else if (is<hp::State3dDepthBuffer>(dw0)) {
        using D = hp::State3dDepthBuffer;
        s.depth_type = get(p, n, D::kSurfaceType);
        s.depth_buffer_write = get(p, n, D::kDepthWriteEnable);
        s.depth_pitch = get(p, n, D::kSurfacePitch) + 1;
        s.depth_address = get_address(p, n, D::kSurfaceBaseAddress);
        s.depth_width = get(p, n, D::kWidth) + 1;
        s.depth_height = get(p, n, D::kHeight) + 1;
        if (s.depth_type != D::kSurfaceTypeSurftypeNull && get(p, n, D::kSurfaceFormat) != D::kSurfaceFormatD32Float) fail("a depth format the model does not take");
      } else if (is<hp::State3dConstantVs>(dw0) || is<hp::State3dConstantPs>(dw0)) {
        using B = hs::State3dConstantBody;
        const uint32_t stage = is<hp::State3dConstantPs>(dw0) ? 1 : 0;
        Field length{}, buffer{};
        if (!hardware::intel_skl::group_field(B::kGroup0, 0, B::kG0ReadLength, &length) || !hardware::intel_skl::group_field(B::kGroup1, 0, B::kG1Buffer, &buffer)) {
          fail("constant body group");
        }
        length.dword += 1;
        buffer.dword += 1;
        s.const_len[stage] = get(p, n, length);
        s.const_address[stage] = get_address(p, n, buffer);
        s.const_pending[stage] = true;
      } else if (is<hp::State3dBindingTablePointersVs>(dw0)) {
        s.bt[0] = get_address(p, n, hp::State3dBindingTablePointersVs::kPointerToVsBindingTable);
        s.const_pending[0] = false;
      } else if (is<hp::State3dBindingTablePointersPs>(dw0)) {
        s.bt[1] = get_address(p, n, hp::State3dBindingTablePointersPs::kPointerToPsBindingTable);
        s.const_pending[1] = false;
      } else if (is<hp::State3dSamplerStatePointersPs>(dw0)) {
        s.sampler = s.dynamic_base + get_address(p, n, hp::State3dSamplerStatePointersPs::kPointerToPsSamplerState);
      } else if (is<hp::State3dVertexBuffers>(dw0)) {
        using VB = hs::VertexBufferState;
        for (uint32_t at = 1; at + VB::kDwords <= n; at += VB::kDwords) {
          const uint32_t* e = p + at;
          const uint32_t index = get(e, VB::kDwords, VB::kVertexBufferIndex);
          if (!get(e, VB::kDwords, VB::kAddressModifyEnable)) fail("VERTEX_BUFFER_STATE without address modify enable");
          Vb& b = s.vb[index];
          b.set = true;
          b.address = get(e, VB::kDwords, VB::kBufferStartingAddress);
          b.size = get(e, VB::kDwords, VB::kBufferSize);
          b.pitch = get(e, VB::kDwords, VB::kBufferPitch);
        }
      } else if (is<hp::State3dVertexElements>(dw0)) {
        using VE = hs::VertexElementState;
        s.ve_count = 0;
        for (uint32_t at = 1; at + VE::kDwords <= n && s.ve_count < 34; at += VE::kDwords) {
          const uint32_t* e = p + at;
          Ve& v = s.ve[s.ve_count++];
          v.buffer = get(e, VE::kDwords, VE::kVertexBufferIndex);
          v.valid = get(e, VE::kDwords, VE::kValid);
          v.format = get(e, VE::kDwords, VE::kSourceElementFormat);
          v.offset = get(e, VE::kDwords, VE::kSourceElementOffset);
          v.comp[0] = get(e, VE::kDwords, VE::kComponent0Control);
          v.comp[1] = get(e, VE::kDwords, VE::kComponent1Control);
          v.comp[2] = get(e, VE::kDwords, VE::kComponent2Control);
          v.comp[3] = get(e, VE::kDwords, VE::kComponent3Control);
        }
      } else if (is<hp::State3dVfInstancing>(dw0)) {
        using I = hp::State3dVfInstancing;
        const uint32_t e = get(p, n, I::kVertexElementIndex);
        if (e < 34) {
          s.ve[e].instanced = get(p, n, I::kInstancingEnable);
          s.ve[e].step = get(p, n, I::kInstanceDataStepRate);
        }
      } else if (is<hp::State3dVfSgvs>(dw0)) {
        using G = hp::State3dVfSgvs;
        s.vid = get(p, n, G::kVertexidEnable);
        s.vid_comp = get(p, n, G::kVertexidComponentNumber);
        s.vid_elem = get(p, n, G::kVertexidElementOffset);
        s.iid = get(p, n, G::kInstanceidEnable);
        s.iid_comp = get(p, n, G::kInstanceidComponentNumber);
        s.iid_elem = get(p, n, G::kInstanceidElementOffset);
      } else if (is<hp::State3dVfTopology>(dw0)) {
        s.topology = get(p, n, hp::State3dVfTopology::kPrimitiveTopologyType);
      } else if (is<hp::State3dIndexBuffer>(dw0)) {
        using I = hp::State3dIndexBuffer;
        s.ib_format = get(p, n, I::kIndexFormat);
        s.ib_address = get(p, n, I::kBufferStartingAddress);
        s.ib_size = get(p, n, I::kBufferSize);
      } else if (is<hp::Primitive3d>(dw0)) {
        if (s.const_pending[0] || s.const_pending[1]) fail("a draw with constants the binding table pointers did not commit");
        draw(s, p, n);
      }
    }
    if (walker.error() != hardware::intel_skl::WalkError::None) fail("a render batch the walker cannot split");
    else fail("a render batch without MI_BATCH_BUFFER_END");
  }

  // The decoded kernel at an instruction-heap offset (cached for the batch).
  const std::vector<Placed>* kernel(uint64_t address) {
    auto it = kernels_.find(address);
    if (it != kernels_.end()) return &it->second;
    std::vector<Placed>& code = kernels_[address];
    const uint8_t* bytes = nullptr;
    uint64_t length = 64 * 1024;
    for (; length >= 64 && !(bytes = at(address, length)); length /= 2) {
    }
    if (!bytes) {
      fail("a kernel in unmapped memory");
      return &code;
    }
    const auto qword = [&](uint64_t o) {
      uint64_t v = 0;
      for (uint32_t i = 0; i < 8; ++i) v |= uint64_t(bytes[o + i]) << (8 * i);
      return v;
    };
    // Instructions up to the first word that does not decode (the zero prefetch padding after the kernel).
    for (uint64_t o = 0; o + 8 <= length;) {
      Placed placed;
      placed.offset = static_cast<uint32_t>(o);
      const uint64_t first = qword(o);
      hardware::intel_eu::Word128 w;
      if ((first >> 29) & 1u) {
        if (hardware::intel_eu::expand(traits_, first, w) != hardware::intel_eu::ExpandStatus::Ok) break;
        placed.size = 8;
      } else {
        if (o + 16 > length) break;
        w.qw[0] = first;
        w.qw[1] = qword(o + 8);
        placed.size = 16;
      }
      if (hardware::intel_eu::decode(traits_, w, placed.inst) != hardware::intel_eu::DecodeStatus::Ok) break;
      code.push_back(placed);
      o += placed.size;
    }
    if (code.empty()) fail("a kernel that does not decode");
    return &code;
  }

  bool run_kernel(Machine& m, uint64_t ksp, const char* what) {
    const std::vector<Placed>* code = kernel(ksp);
    if (code->empty()) return false;
    if (!m.run(code->data(), static_cast<uint32_t>(code->size()))) {
      fail(what);
      return false;
    }
    return true;
  }

  // The 128-bit element of one vertex: formats the device uses, as the VF delivers them (unorm to float, RGBA order).
  bool fetch(const Vb& b, uint64_t index, const Ve& e, uint32_t out[4], uint32_t* supplied) {
    uint32_t bytes = 0;
    switch (e.format) {
      case 0x000: bytes = 16, *supplied = 4; break;   // R32G32B32A32_FLOAT
      case 0x040: bytes = 12, *supplied = 3; break;   // R32G32B32_FLOAT
      case 0x085: bytes = 8, *supplied = 2; break;    // R32G32_FLOAT
      case 0x0d8: bytes = 4, *supplied = 1; break;    // R32_FLOAT
      case 0x0c7: case 0x0c0: bytes = 4, *supplied = 4; break;   // R8G8B8A8_UNORM, B8G8R8A8_UNORM
      default: fail("a vertex format the model does not take"); return false;
    }
    const uint64_t offset = index * b.pitch + e.offset;
    for (uint32_t c = 0; c < 4; ++c) out[c] = 0;
    if (offset + bytes > b.size) {
      ++stats_.out_of_bounds;
      return true;
    }
    const uint8_t* p = at(b.address + offset, bytes);
    if (!p) {
      fail("a vertex fetch from unmapped memory");
      return false;
    }
    if (e.format == 0x0c7 || e.format == 0x0c0) {
      const uint32_t r = e.format == 0x0c7 ? 0 : 2, bl = e.format == 0x0c7 ? 2 : 0;
      out[0] = as_bits(p[r] / 255.0f);
      out[1] = as_bits(p[1] / 255.0f);
      out[2] = as_bits(p[bl] / 255.0f);
      out[3] = as_bits(p[3] / 255.0f);
    } else {
      for (uint32_t c = 0; c < *supplied; ++c) memcpy(&out[c], p + 4 * c, 4);
    }
    return true;
  }

  // Runs the VS on up to eight vertices (`index`: the vertex indices, `instance` the instance number).
  bool shade_vertices(const State& s, const uint64_t* index, uint32_t count, uint32_t instance, uint32_t start_instance, Vertex* out) {
    namespace vc = hardware::intel_skl::enums::VertexComponentControl3d;
    Machine m(hardware::intel_eu::Generation::Gen9);
    m.dispatch = (1u << count) - 1;
    for (uint32_t c = 0; c < 8; ++c) m.set_dword(1, c, 0x100 + c);
    const uint32_t cregs = s.const_len[0];
    if (cregs != 0) {
      const uint32_t* constants = words(s.const_address[0], cregs * 8);
      if (!constants) {
        fail("VS constants in unmapped memory");
        return false;
      }
      for (uint32_t r = 0; r < cregs; ++r)
        for (uint32_t d = 0; d < 8; ++d) m.set_dword(s.vs_grf + r, d, constants[r * 8 + d]);
    }
    const uint32_t elements = s.ve_count < 2 * s.vs_read ? s.ve_count : 2 * s.vs_read;
    for (uint32_t v = 0; v < count; ++v) {
      for (uint32_t k = 0; k < elements; ++k) {
        const Ve& e = s.ve[k];
        uint32_t value[4] = {}, supplied = 0;
        if (e.valid) {
          const Vb& b = s.vb[e.buffer];
          if (!b.set) {
            fail("an element of a vertex buffer that is not set");
            return false;
          }
          const uint64_t at_index = e.instanced ? uint64_t{start_instance} + (e.step ? instance / e.step : 0) : index[v];
          if (!fetch(b, at_index, e, value, &supplied)) return false;
        }
        uint32_t final[4];
        for (uint32_t c = 0; c < 4; ++c) {
          switch (e.comp[c]) {
            case vc::kStoreSrc:
              if (!e.valid || c >= supplied) fail("a component stored from a source that does not supply it");
              final[c] = value[c];
              break;
            case vc::kStore0: final[c] = 0; break;
            case vc::kStore1Fp: final[c] = as_bits(1.0f); break;
            case vc::kStore1Int: final[c] = 1; break;
            default: final[c] = 0; break;
          }
        }
        if (s.vid && s.vid_elem == k) final[s.vid_comp] = static_cast<uint32_t>(index[v]);
        if (s.iid && s.iid_elem == k) final[s.iid_comp] = instance;
        for (uint32_t c = 0; c < 4; ++c) m.set_dword(s.vs_grf + cregs + 4 * k + c, v, final[c]);
      }
    }
    ++stats_.vs_threads;
    if (!run_kernel(m, s.instruction_base + s.vs_ksp, "the VS kernel failed in the EU model")) return false;
    for (uint32_t i = 0; i < m.urb_count; ++i) {
      const fake_intel_eu_shader::UrbWrite& u = m.urb[i];
      if (u.handle < 0x100 || u.handle >= 0x100 + count || u.slot >= 32) {
        fail("a URB write outside the thread's entries");
        continue;
      }
      Vertex& vx = out[u.handle - 0x100];
      for (uint32_t c = 0; c < 4; ++c) vx.slot[u.slot][c] = u.v[c];
      vx.slots = u.slot + 1 > vx.slots ? u.slot + 1 : vx.slots;
    }
    return true;
  }

  // The Y-tiled address of byte column `xb`, row `y` of a surface of `pitch` bytes.
  static uint64_t tile_y(uint32_t pitch, uint32_t xb, uint32_t y) {
    const uint64_t tile = uint64_t{y / 32} * (pitch / 128) + xb / 128;
    return tile * 4096 + ((xb % 128) / 16) * 512 + (y % 32) * 16 + xb % 16;
  }
  float* depth_at(const State& s, uint32_t x, uint32_t y) {
    if (x >= s.depth_width || y >= s.depth_height) return nullptr;
    return reinterpret_cast<float*>(at(s.depth_address + tile_y(s.depth_pitch, x * 4, y), 4));
  }
  static bool compare(uint32_t func, float a, float b) {
    switch (func) {
      case 0: return true;    // Always
      case 1: return false;   // Never
      case 2: return a < b;
      case 3: return a == b;
      case 4: return a <= b;
      case 5: return a > b;
      case 6: return a != b;
      case 7: return a >= b;
    }
    return false;
  }

  struct Target {
    bool null = true;
    uint64_t address = 0;
    uint32_t format = 0, width = 0, height = 0, pitch = 0;
  };
  bool surface(const State& s, uint32_t bti, Target* t) {
    namespace hs = hardware::intel_skl::state;
    using S = hs::RenderSurfaceState;
    const uint32_t* table = structure(s.surface_base + s.bt[1], bti + 1);
    if (!table) return false;
    const uint64_t offset = get_address(table + bti, 1, hs::BindingTableState::kSurfaceStatePointer);
    const uint32_t* rss = structure(s.surface_base + offset, S::kDwords);
    if (!rss) return false;
    t->null = get(rss, S::kDwords, S::kSurfaceType) == S::kSurfaceTypeSurftypeNull;
    t->address = get_address(rss, S::kDwords, S::kSurfaceBaseAddress);
    t->format = get(rss, S::kDwords, S::kSurfaceFormat);
    t->width = get(rss, S::kDwords, S::kWidth) + 1;
    t->height = get(rss, S::kDwords, S::kHeight) + 1;
    t->pitch = get(rss, S::kDwords, S::kSurfacePitch) + 1;
    if (!t->null && get(rss, S::kDwords, S::kTileMode) != S::kTileModeLinear) fail("a tiled colour surface");
    return true;
  }

  static uint8_t unorm8(float v) {
    v = v > 0.0f ? (v < 1.0f ? v : 1.0f) : 0.0f;
    return static_cast<uint8_t>(floorf(v * 255.0f + 0.5f));
  }

  // One blend factor (3D_Color_Buffer_Blend_Factor) for channel c.
  static float factor(uint32_t f, uint32_t c, const float src[4], const float dst[4], const float constant[4]) {
    switch (f) {
      case 0x01: return 1.0f;
      case 0x02: return src[c];
      case 0x03: return src[3];
      case 0x04: return dst[3];
      case 0x05: return dst[c];
      case 0x06: return c == 3 ? 1.0f : (src[3] < 1.0f - dst[3] ? src[3] : 1.0f - dst[3]);
      case 0x07: return constant[c];
      case 0x08: return constant[3];
      case 0x11: return 0.0f;
      case 0x12: return 1.0f - src[c];
      case 0x13: return 1.0f - src[3];
      case 0x14: return 1.0f - dst[3];
      case 0x15: return 1.0f - dst[c];
      case 0x17: return 1.0f - constant[c];
      case 0x18: return 1.0f - constant[3];
    }
    return -1000.0f;   // a factor the model does not take
  }
  static float combine(uint32_t func, float s, float d, float sf, float df) {
    switch (func) {
      case 0: return s * sf + d * df;
      case 1: return s * sf - d * df;
      case 2: return d * df - s * sf;
      case 3: return s < d ? s : d;
      case 4: return s > d ? s : d;
    }
    return -1000.0f;
  }

  void write_pixel(const State& s, const Target& t, uint32_t index, uint32_t x, uint32_t y, const float rgba[4]) {
    namespace hs = hardware::intel_skl::state;
    if (t.null) return;
    if (x >= t.width || y >= t.height) {
      fail("a pixel outside its target");
      return;
    }
    if (t.format != 0x0c0 && t.format != 0x0c7) {
      fail("a target format the model does not take");
      return;
    }
    uint32_t* word = words(t.address + uint64_t{y} * t.pitch + uint64_t{x} * 4, 1);
    if (!word) {
      fail("a target in unmapped memory");
      return;
    }
    const bool bgra = t.format == 0x0c0;
    const uint32_t old = *word;
    const uint8_t bytes[4] = {static_cast<uint8_t>(old), static_cast<uint8_t>(old >> 8), static_cast<uint8_t>(old >> 16), static_cast<uint8_t>(old >> 24)};
    float dst[4] = {(bgra ? bytes[2] : bytes[0]) / 255.0f, bytes[1] / 255.0f, (bgra ? bytes[0] : bytes[2]) / 255.0f, bytes[3] / 255.0f};
    float out[4] = {rgba[0], rgba[1], rgba[2], rgba[3]};
    using B = hs::BlendState;
    using E = hs::BlendStateEntry;
    const uint32_t* blend = structure(s.blend, B::kDwords + (index + 1) * E::kDwords);
    const uint32_t* calc = structure(s.calc, hs::ColorCalcState::kDwords);
    if (!blend || !calc) return;
    const uint32_t* e = blend + B::kDwords + index * E::kDwords;
    float src[4];
    for (uint32_t c = 0; c < 4; ++c) src[c] = get(e, E::kDwords, E::kPreBlendColorClampEnable) ? (rgba[c] < 0 ? 0 : rgba[c] > 1 ? 1 : rgba[c]) : rgba[c];
    if (get(e, E::kDwords, E::kColorBufferBlendEnable)) {
      const float constant[4] = {as_float(calc[2]), as_float(calc[3]), as_float(calc[4]), as_float(calc[5])};
      const uint32_t sc = get(e, E::kDwords, E::kSourceBlendFactor), dc = get(e, E::kDwords, E::kDestinationBlendFactor);
      const uint32_t sa = get(e, E::kDwords, E::kSourceAlphaBlendFactor), da = get(e, E::kDwords, E::kDestinationAlphaBlendFactor);
      const uint32_t fc = get(e, E::kDwords, E::kColorBlendFunction), fa = get(e, E::kDwords, E::kAlphaBlendFunction);
      const bool independent = get(blend, B::kDwords, B::kIndependentAlphaBlendEnable);
      for (uint32_t c = 0; c < 4; ++c) {
        const bool alpha = c == 3;
        const uint32_t sfv = alpha && independent ? sa : sc, dfv = alpha && independent ? da : dc, fv = alpha && independent ? fa : fc;
        const float sf = factor(sfv, c, src, dst, constant), df = factor(dfv, c, src, dst, constant);
        if (sf < -100.0f || df < -100.0f) fail("a blend factor the model does not take");
        out[c] = combine(fv, src[c], dst[c], sf, df);
        if (out[c] < -100.0f) fail("a blend function the model does not take");
      }
    } else {
      for (uint32_t c = 0; c < 4; ++c) out[c] = src[c];
    }
    const bool disable[4] = {get(e, E::kDwords, E::kWriteDisableRed) != 0, get(e, E::kDwords, E::kWriteDisableGreen) != 0,
                             get(e, E::kDwords, E::kWriteDisableBlue) != 0, get(e, E::kDwords, E::kWriteDisableAlpha) != 0};
    uint8_t channel[4];
    for (uint32_t c = 0; c < 4; ++c) channel[c] = disable[c] ? static_cast<uint8_t>(dst[c] * 255.0f + 0.5f) : unorm8(out[c]);
    const uint8_t b0 = bgra ? channel[2] : channel[0], b2 = bgra ? channel[0] : channel[2];
    *word = uint32_t{b0} | uint32_t{channel[1]} << 8 | uint32_t{b2} << 16 | uint32_t{channel[3]} << 24;
  }

  void record_samples(const State& s, const Machine& m) {
    namespace hs = hardware::intel_skl::state;
    using SS = hs::SamplerState;
    for (uint32_t i = 0; i < m.sampler_count; ++i) {
      Sample out;
      out.bti = m.sampler[i].bti;
      out.sampler = m.sampler[i].sampler;
      Target t;
      if (!surface(s, out.bti, &t)) continue;
      out.address = t.address;
      out.format = t.format;
      out.width = t.width;
      out.height = t.height;
      out.pitch = t.pitch;
      const uint32_t* st = structure(s.sampler + uint64_t{out.sampler} * SS::kDwords * 4, SS::kDwords);
      if (!st) continue;
      out.min_filter = get(st, SS::kDwords, SS::kMinModeFilter);
      out.mag_filter = get(st, SS::kDwords, SS::kMagModeFilter);
      out.address_x = get(st, SS::kDwords, SS::kTcxAddressControlMode);
      out.address_y = get(st, SS::kDwords, SS::kTcyAddressControlMode);
      const uint32_t* border = structure(s.dynamic_base + get_address(st, SS::kDwords, SS::kBorderColorPointer), 4);
      if (border)
        for (uint32_t c = 0; c < 4; ++c) out.border[c] = as_float(border[c]);
      bool seen = false;
      for (const Sample& o : samples_) seen = seen || (o.bti == out.bti && o.sampler == out.sampler && o.address == out.address);
      if (!seen) samples_.push_back(out);
    }
  }

  struct Pixel {
    uint32_t x, y;
    float l[3];          // screen-space barycentrics
    float b1, b2;        // perspective barycentrics of vertices 1 and 2
    float z, w;
  };

  void shade_pixels(const State& s, const Vertex* v[3], const std::vector<Pixel>& pixels) {
    namespace hs = hardware::intel_skl::state;
    // Subspans (2x2, keyed by their top-left pixel) in the order they were found; two per SIMD8 thread.
    std::vector<uint64_t> order;
    std::map<uint64_t, std::array<int32_t, 4>> subspans;
    for (uint32_t i = 0; i < pixels.size(); ++i) {
      const uint64_t key = (uint64_t{pixels[i].y & ~1u} << 32) | (pixels[i].x & ~1u);
      auto it = subspans.find(key);
      if (it == subspans.end()) {
        order.push_back(key);
        it = subspans.emplace(key, std::array<int32_t, 4>{-1, -1, -1, -1}).first;
      }
      it->second[(pixels[i].x & 1) | ((pixels[i].y & 1) << 1)] = static_cast<int32_t>(i);
    }
    const uint32_t cregs = s.ps_push ? s.const_len[1] : 0;
    const uint32_t* constants = cregs ? words(s.const_address[1], cregs * 8) : nullptr;
    if (cregs && !constants) {
      fail("PS constants in unmapped memory");
      return;
    }
    uint32_t next = 2;
    const uint32_t bary_reg = next;
    if (s.bary & 1u) next += 2;
    if (s.bary & ~1u) fail("a barycentric mode the model does not take");
    const uint32_t depth_reg = next;
    if (s.ps_depth) next += 1;
    const uint32_t w_reg = next;
    if (s.ps_w) next += 1;
    if (s.ps_grf < next) fail("the PS dispatch start overlaps the fixed payload");
    const uint32_t setup = s.ps_grf + cregs;
    for (uint32_t first = 0; first < order.size(); first += 2) {
      Machine m(hardware::intel_eu::Generation::Gen9);
      int32_t lane[8];
      uint32_t mask = 0;
      for (uint32_t h = 0; h < 2; ++h) {
        const bool present = first + h < order.size();
        const uint64_t key = present ? order[first + h] : 0;
        const int32_t* sub = present ? subspans[key].data() : nullptr;
        m.set_word(1, 4 + 2 * h, static_cast<uint16_t>(key & 0xFFFF));
        m.set_word(1, 5 + 2 * h, static_cast<uint16_t>(key >> 32));
        for (uint32_t k = 0; k < 4; ++k) {
          lane[4 * h + k] = present ? sub[k] : -1;
          mask |= lane[4 * h + k] >= 0 ? 1u << (4 * h + k) : 0u;
        }
      }
      m.dispatch = mask;
      m.set_dword(1, 7, mask);
      for (uint32_t c = 0; c < 8; ++c) {
        if (lane[c] < 0) continue;
        const Pixel& p = pixels[static_cast<uint32_t>(lane[c])];
        if (s.bary & 1u) {
          m.set_fl(bary_reg, c, p.b1);
          m.set_fl(bary_reg + 1, c, p.b2);
        }
        if (s.ps_depth) m.set_fl(depth_reg, c, p.z);
        if (s.ps_w) m.set_fl(w_reg, c, p.w);
      }
      for (uint32_t r = 0; r < cregs; ++r)
        for (uint32_t d = 0; d < 8; ++d) m.set_dword(s.ps_grf + r, d, constants[r * 8 + d]);
      for (uint32_t a = 0; a < s.sbe_count; ++a) {
        using A = hs::SfOutputAttributeDetail;
        const uint32_t detail = s.swiz[a];
        const bool override_all = ((detail >> A::kComponentOverrideX.shift) & 0xF) == 0xF;
        const uint32_t slot = 2 * s.sbe_offset + ((detail >> A::kSourceAttribute.shift) & 0x1F);
        if (!override_all && slot >= 2 * (s.sbe_offset + s.sbe_length)) fail("an attribute outside the SBE read length");
        for (uint32_t c = 0; c < 4; ++c) {
          float a0 = 0, a1 = 0, a2 = 0;
          if (!override_all) {
            a0 = v[0]->slot[slot][c], a1 = v[1]->slot[slot][c], a2 = v[2]->slot[slot][c];
            if ((s.sbe_flat >> a) & 1u) a1 = a2 = a0;
          }
          const uint32_t reg = setup + 2 * a + c / 2, dw = 4 * (c % 2);
          m.set_fl(reg, dw, a1 - a0);
          m.set_fl(reg, dw + 1, a2 - a0);
          m.set_fl(reg, dw + 3, a0);
        }
      }
      ++stats_.ps_threads;
      if (!run_kernel(m, s.instruction_base + s.ps_ksp, "the PS kernel failed in the EU model")) return;
      record_samples(s, m);
      for (uint32_t i = 0; i < m.rt_count; ++i) {
        const fake_intel_eu_shader::RtWrite& rt = m.rt[i];
        if (rt.null_target) continue;
        if (rt.channel >= 8 || lane[rt.channel] < 0) {
          fail("a render target write for a channel that was not dispatched");
          continue;
        }
        if (rt.bti >= 8) {
          fail("a render target write outside the targets' binding table entries");
          continue;
        }
        Target t;
        if (!surface(s, rt.bti, &t)) continue;
        const Pixel& p = pixels[static_cast<uint32_t>(lane[rt.channel])];
        write_pixel(s, t, rt.index, p.x, p.y, rt.rgba);
        ++stats_.pixels;
      }
    }
  }

  void triangle(const State& s, const Vertex* v[3]) {
    namespace hs = hardware::intel_skl::state;
    using V = hs::SfClipViewport;
    const uint32_t* vp = structure(s.sf_clip, V::kDwords);
    const uint32_t* cc = structure(s.cc_viewport, hs::CcViewport::kDwords);
    if (!vp || !cc) return;
    const float m00 = as_float(vp[0]), m11 = as_float(vp[1]), m22 = as_float(vp[2]), m30 = as_float(vp[3]), m31 = as_float(vp[4]), m32 = as_float(vp[5]);
    const float vx0 = as_float(vp[12]), vx1 = as_float(vp[13]), vy0 = as_float(vp[14]), vy1 = as_float(vp[15]);
    const float min_depth = as_float(cc[0]), max_depth = as_float(cc[1]);
    float X[3], Y[3], Z[3], W[3], nz[3];
    for (uint32_t i = 0; i < 3; ++i) {
      if (v[i]->slots < 2) {
        fail("a vertex without a position");
        return;
      }
      const float* pos = v[i]->slot[1];
      if (!(pos[3] > 0.0f)) {
        fail("a vertex with w <= 0 (the model does not clip)");
        return;
      }
      W[i] = pos[3];
      X[i] = m00 * (pos[0] / pos[3]) + m30;
      Y[i] = m11 * (pos[1] / pos[3]) + m31;
      nz[i] = pos[2] / pos[3];
      Z[i] = m22 * nz[i] + m32;
    }
    const float area = (X[1] - X[0]) * (Y[2] - Y[0]) - (X[2] - X[0]) * (Y[1] - Y[0]);
    if (area == 0.0f) return;
    const bool clockwise = area > 0.0f;
    const bool front = s.front_ccw ? !clockwise : clockwise;
    const bool culled = s.cull == 0 || (s.cull == 2 && front) || (s.cull == 3 && !front);
    if (culled) {
      ++stats_.culled;
      return;
    }
    ++stats_.triangles;
    // The pixels that can be drawn: the drawing rectangle, the viewport extent, the scissor.
    float x0 = static_cast<float>(s.dr_x0), y0 = static_cast<float>(s.dr_y0), x1 = static_cast<float>(s.dr_x1) + 1, y1 = static_cast<float>(s.dr_y1) + 1;
    x0 = x0 > vx0 ? x0 : vx0, y0 = y0 > vy0 ? y0 : vy0;
    x1 = x1 < vx1 + 1 ? x1 : vx1 + 1, y1 = y1 < vy1 + 1 ? y1 : vy1 + 1;
    if (s.scissor) {
      using R = hs::ScissorRect;
      const uint32_t* r = structure(s.scissor_rect, R::kDwords);
      if (!r) return;
      const float sx0 = static_cast<float>(get(r, R::kDwords, R::kScissorRectangleXMin)), sy0 = static_cast<float>(get(r, R::kDwords, R::kScissorRectangleYMin));
      const float sx1 = static_cast<float>(get(r, R::kDwords, R::kScissorRectangleXMax)) + 1, sy1 = static_cast<float>(get(r, R::kDwords, R::kScissorRectangleYMax)) + 1;
      x0 = x0 > sx0 ? x0 : sx0, y0 = y0 > sy0 ? y0 : sy0, x1 = x1 < sx1 ? x1 : sx1, y1 = y1 < sy1 ? y1 : sy1;
    }
    float bx0 = fminf(X[0], fminf(X[1], X[2])), bx1 = fmaxf(X[0], fmaxf(X[1], X[2]));
    float by0 = fminf(Y[0], fminf(Y[1], Y[2])), by1 = fmaxf(Y[0], fmaxf(Y[1], Y[2]));
    bx0 = fmaxf(bx0, x0), by0 = fmaxf(by0, y0), bx1 = fminf(bx1, x1), by1 = fminf(by1, y1);
    if (bx1 <= bx0 || by1 <= by0) return;
    const bool has_depth = s.depth_type != hardware::intel_skl::packet::State3dDepthBuffer::kSurfaceTypeSurftypeNull;
    std::vector<Pixel> pixels;
    for (int32_t py = static_cast<int32_t>(floorf(by0)); py < static_cast<int32_t>(ceilf(by1)); ++py) {
      for (int32_t px = static_cast<int32_t>(floorf(bx0)); px < static_cast<int32_t>(ceilf(bx1)); ++px) {
        const float cx = px + 0.5f, cy = py + 0.5f;
        if (cx < x0 || cx >= x1 || cy < y0 || cy >= y1) continue;
        const float e0 = (X[2] - X[1]) * (cy - Y[1]) - (cx - X[1]) * (Y[2] - Y[1]);
        const float e1 = (X[0] - X[2]) * (cy - Y[2]) - (cx - X[2]) * (Y[0] - Y[2]);
        const float e2 = (X[1] - X[0]) * (cy - Y[0]) - (cx - X[0]) * (Y[1] - Y[0]);
        Pixel p;
        p.x = static_cast<uint32_t>(px), p.y = static_cast<uint32_t>(py);
        p.l[0] = e0 / area, p.l[1] = e1 / area, p.l[2] = e2 / area;
        if (p.l[0] < 0 || p.l[1] < 0 || p.l[2] < 0) continue;
        const float q = p.l[0] / W[0] + p.l[1] / W[1] + p.l[2] / W[2];
        p.b1 = (p.l[1] / W[1]) / q;
        p.b2 = (p.l[2] / W[2]) / q;
        p.w = 1.0f / q;
        const float ndc_z = p.l[0] * nz[0] + p.l[1] * nz[1] + p.l[2] * nz[2];
        if ((s.z_near_clip && ndc_z < 0.0f) || (s.z_far_clip && ndc_z > 1.0f)) continue;
        float z = p.l[0] * Z[0] + p.l[1] * Z[1] + p.l[2] * Z[2];
        z = z < min_depth ? min_depth : z > max_depth ? max_depth : z;
        p.z = z;
        if (has_depth && s.depth_test) {
          float* d = depth_at(s, p.x, p.y);
          if (!d) {
            fail("a pixel outside the depth buffer");
            continue;
          }
          if (!compare(s.depth_func, z, *d)) {
            ++stats_.depth_rejected;
            continue;
          }
          if (s.depth_write && s.depth_buffer_write) *d = z;
        }
        pixels.push_back(p);
      }
    }
    if (!pixels.empty()) shade_pixels(s, v, pixels);
  }

  void draw(const State& s, const uint32_t* p, uint32_t n) {
    namespace hp = hardware::intel_skl::packet;
    using P = hp::Primitive3d;
    ++stats_.draws;
    if (!s.vs_enable || !s.ps_valid || !s.ps_simd8) {
      fail("a draw without an enabled SIMD8 VS and PS");
      return;
    }
    if (s.ps_kills || s.ps_computed_depth) {
      fail("a PS that kills or computes depth (not modelled)");
      return;
    }
    if (s.topology != hardware::intel_skl::enums::PrimTopoType3d::kTrilist) {
      fail("a topology the model does not take");
      return;
    }
    const bool indexed = get(p, n, P::kVertexAccessType) != 0;
    const uint32_t count = get(p, n, P::kVertexCountPerInstance), start = get(p, n, P::kStartVertexLocation);
    const uint32_t instances = get(p, n, P::kInstanceCount), start_instance = get(p, n, P::kStartInstanceLocation);
    const int32_t base_vertex = static_cast<int32_t>(get(p, n, P::kBaseVertexLocation));
    std::vector<uint64_t> indices(count);
    for (uint32_t i = 0; i < count; ++i) {
      if (!indexed) {
        indices[i] = uint64_t{start} + i;
        continue;
      }
      const uint32_t unit = s.ib_format == hp::State3dIndexBuffer::kIndexFormatDword ? 4 : 2;
      const uint64_t offset = (uint64_t{start} + i) * unit;
      if (offset + unit > s.ib_size) {
        ++stats_.out_of_bounds;
        indices[i] = 0;
        continue;
      }
      const uint8_t* b = at(s.ib_address + offset, unit);
      if (!b) {
        fail("an index buffer in unmapped memory");
        return;
      }
      uint32_t value = 0;
      memcpy(&value, b, unit);
      indices[i] = static_cast<uint64_t>(static_cast<int64_t>(value) + base_vertex);
    }
    std::vector<Vertex> vertices(count);
    for (uint32_t inst = 0; inst < instances; ++inst) {
      for (uint32_t i = 0; i < count; i += 8) {
        const uint32_t group = count - i < 8 ? count - i : 8;
        for (uint32_t k = 0; k < group; ++k) vertices[i + k] = Vertex();
        if (!shade_vertices(s, indices.data() + i, group, inst, start_instance, vertices.data() + i)) return;
      }
      for (uint32_t t = 0; t + 3 <= count; t += 3) {
        const Vertex* v[3] = {&vertices[t], &vertices[t + 1], &vertices[t + 2]};
        triangle(s, v);
      }
    }
  }

  FakeIntelSklBoard& board_;
  FakeIntelSklRing& ring_;
  hardware::intel_eu::DeviceTraits traits_;
  mutable std::mutex m_;
  uint32_t errors_ = 0;
  std::string first_error_;
  Stats stats_;
  std::vector<Sample> samples_;
  std::vector<uint32_t> last_commands_;
  std::map<uint32_t, std::vector<uint32_t>> last_packets_;
  std::map<uint64_t, std::vector<Placed>> kernels_;
};

}  // namespace drivertest
