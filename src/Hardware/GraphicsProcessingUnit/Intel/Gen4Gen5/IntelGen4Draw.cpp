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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Draw.hpp"

namespace hardware::intel_gen4 {

namespace st = intel_eu::shader_target;

const char* draw_status_name(DrawStatus status) {
  static constexpr const char* kNames[] = {"ok", "bad argument", "unsupported", "too large", "out of memory", "state heap full", "batch full",
                                           "kernel refused"};
  const uint32_t i = static_cast<uint32_t>(status);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "unknown";
}

// --- GpuHeap ------------------------------------------------------------------------------------------------------------------------------

bool GpuHeap::take(uint32_t bytes, uint32_t alignment, uint32_t* gpu, ByteView* cpu) {
  if (alignment == 0 || (alignment & (alignment - 1)) != 0 || alignment > 4096 || bytes == 0) [[unlikely]] return false;
  const uint64_t start = (uint64_t{used_} + alignment - 1) & ~uint64_t{alignment - 1};
  if (start > cpu_.size() || bytes > cpu_.size() - start) [[unlikely]] return false;
  if (uint64_t{gpu_} + start + bytes > 0x100000000ull) [[unlikely]] return false;
  ByteView view = cpu_.subview(start, bytes);
  view.fill(0);
  used_ = static_cast<uint32_t>(start + bytes);
  *gpu = gpu_ + static_cast<uint32_t>(start);
  if (cpu) *cpu = view;
  return true;
}

namespace {

// Dwords stored little-endian into a byte view (the heap is GPU memory, not a dword array).
void store_dwords(ByteView view, ArrayView<const uint32_t> dwords) {
  uint64_t at = 0;
  for (uint32_t d : dwords) {
    view[at] = static_cast<uint8_t>(d);
    view[at + 1] = static_cast<uint8_t>(d >> 8);
    view[at + 2] = static_cast<uint8_t>(d >> 16);
    view[at + 3] = static_cast<uint8_t>(d >> 24);
    at += 4;
  }
}

}  // namespace

bool GpuHeap::put(ArrayView<const uint32_t> dwords, uint32_t alignment, uint32_t* gpu) {
  if (dwords.size() == 0 || dwords.size() > UINT32_MAX / 4) [[unlikely]] return false;
  ByteView view;
  if (!take(static_cast<uint32_t>(dwords.size() * 4), alignment, gpu, &view)) [[unlikely]] return false;
  store_dwords(view, dwords);
  return true;
}

// --- Program image ------------------------------------------------------------------------------------------------------------------------

namespace {

constexpr uint32_t kKernelAlignment = 64;   // 11.1

// Appends `code` at the next 64-byte offset of the image, followed by `padding` zero bytes the instruction prefetch may read.
bool append_kernel(ByteBuffer& image, ConstByteView code, uint32_t padding, uint32_t* offset) {
  const uint64_t start = (image.size() + kKernelAlignment - 1) & ~uint64_t{kKernelAlignment - 1};
  if (start > UINT32_MAX || !image.put_zeros(start - image.size())) [[unlikely]] return false;
  *offset = static_cast<uint32_t>(start);
  return image.append(code) && image.put_zeros(padding);
}

bool append_ff_kernel(ByteBuffer& image, const IntelGen4FfKernel& k, uint32_t* offset) {
  const uint64_t start = (image.size() + kKernelAlignment - 1) & ~uint64_t{kKernelAlignment - 1};
  if (start > UINT32_MAX || !image.put_zeros(start - image.size())) [[unlikely]] return false;
  *offset = static_cast<uint32_t>(start);
  for (uint64_t q : k.code.qwords)
    if (!image.put32(static_cast<uint32_t>(q)) || !image.put32(static_cast<uint32_t>(q >> 32))) [[unlikely]] return false;
  // The fixed-function kernels end with EOT; one instruction of padding covers the prefetch past it.
  return image.put_zeros(kKernelAlignment);
}

SfPrimitiveClass sf_class(DrawClass c) {
  return c == DrawClass::Points ? SfPrimitiveClass::Point : (c == DrawClass::Lines ? SfPrimitiveClass::Line : SfPrimitiveClass::Triangle);
}
intel_eu::ClipPrimitive clip_class(DrawClass c) {
  return c == DrawClass::Points ? intel_eu::ClipPrimitive::Point
                                : (c == DrawClass::Lines ? intel_eu::ClipPrimitive::Line : intel_eu::ClipPrimitive::Triangle);
}

}  // namespace

DrawStatus build_program(allocators::IAllocator& allocator, Group group, const ProgramDesc& desc, IntelGen4Program& out) {
  if (!desc.vertex || !desc.fragment) [[unlikely]] return DrawStatus::BadArgument;
  const gpu::ShaderMetadata& vm = desc.vertex->metadata;
  const gpu::ShaderMetadata& fm = desc.fragment->metadata;
  out.image.clear();
  out.group = group;
  out.primitive = desc.primitive;
  out.first_vertex_convention = desc.first_vertex_convention;
  out.d3d_depth = desc.d3d_depth;
  out.raster = desc.raster;
  const ProgramRaster& pr = desc.raster;
  if (desc.primitive != DrawClass::Triangles && (pr.wireframe || pr.depth_bias || pr.cull_front || pr.cull_back)) [[unlikely]]
    return DrawStatus::BadArgument;
  out.vs = VsStateDesc{};
  out.wm = WmStateDesc{};
  if (!apply_vertex_kernel(group, vm, out.vs)) [[unlikely]] return DrawStatus::BadArgument;
  if (!apply_pixel_kernel(group, fm, 0, out.wm)) [[unlikely]] return DrawStatus::BadArgument;
  out.vertex_elements = vm.target[st::kVertexElements];
  if (out.vertex_elements > kMaxVertexElements) [[unlikely]] return DrawStatus::TooLarge;
  // VertexID / InstanceID (11.5): the back end puts them in one element after the attributes.
  const uint32_t sgv = vm.target[st::kSgvElement];
  out.system_values = sgv != st::kNone;
  out.vertex_id_component = kNoComponent;
  out.instance_id_component = kNoComponent;
  out.attribute_elements = out.vertex_elements;
  if (out.system_values) {
    if (out.vertex_elements == 0 || sgv != out.vertex_elements - 1) [[unlikely]] return DrawStatus::BadArgument;
    const uint32_t vid = vm.target[st::kVertexIdComponent], iid = vm.target[st::kInstanceIdComponent];
    if ((vid != st::kNone && vid != 0) || (iid != st::kNone && iid > 3) || vid == iid) [[unlikely]] return DrawStatus::Unsupported;
    out.vertex_id_component = vid == st::kNone ? kNoComponent : static_cast<uint8_t>(vid);
    out.instance_id_component = iid == st::kNone ? kNoComponent : static_cast<uint8_t>(iid);
    out.attribute_elements = out.vertex_elements - 1;
  }
  // Which vertex input each attribute element is (the inputs' locations are their element numbers).
  for (uint8_t& e : out.element_input) e = 0;
  uint32_t mapped = 0;
  for (uint32_t i = 0; i < vm.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    const uint16_t location = vm.inputs[i].location;
    if (location == gpu::ShaderLink::kNoLocation) continue;
    if (location >= out.attribute_elements) [[unlikely]] return DrawStatus::BadArgument;
    out.element_input[location] = static_cast<uint8_t>(i);
    ++mapped;
  }
  if (mapped != out.attribute_elements) [[unlikely]] return DrawStatus::BadArgument;
  out.vs_constant_registers = vm.target[st::kConstantRegisters];
  out.fs_constant_registers = fm.target[st::kConstantRegisters];
  out.vs_constant_rows = vm.constant_rows;
  out.fs_constant_rows = fm.constant_rows;
  out.texture_binding_base = fm.target[st::kTextureBindingBase];
  out.render_target_mask = fm.target[st::kRenderTargetMask];
  out.fs_setup_inputs = fm.target[st::kSetupInputs];
  out.textures = fm.samplers_used ? 32u - static_cast<uint32_t>(__builtin_clz(fm.samplers_used)) : 0u;
  if (out.texture_binding_base + out.textures > kMaxBindingTableEntries) [[unlikely]] return DrawStatus::TooLarge;

  // The setup kernel linked to the two programs, and the clip kernel for the VUE (with the same flat slots).
  // A wireframe program's setup kernel gets lines from the clip kernel: it picks the class from the topology.
  SfKernelDesc sf;
  switch (link_setup(vm, fm, pr.wireframe ? SfPrimitiveClass::Any : sf_class(desc.primitive), sf)) {
    case LinkStatus::Ok: break;
    case LinkStatus::TooManyVaryings: return DrawStatus::TooLarge;
    default: return DrawStatus::BadArgument;
  }
  out.vue_slots = sf.vue_slots;
  if (vue_rows(out.vue_slots) > 5) [[unlikely]] return DrawStatus::TooLarge;   // vsize at most 5 rows (11.3)
  ClipKernelDesc clip;
  clip.primitive = clip_class(desc.primitive);
  clip.vue_slots = sf.vue_slots;
  clip.d3d_depth = desc.d3d_depth;
  clip.first_vertex_convention = desc.first_vertex_convention;
  clip.depth_clip = pr.depth_clip;
  clip.wireframe = pr.wireframe;
  clip.cull_front = pr.wireframe && pr.cull_front;
  clip.cull_back = pr.wireframe && pr.cull_back;
  clip.front_ccw = pr.front_ccw;
  clip.depth_bias = pr.depth_bias;
  out.clip_raster = clip_reads_raster(clip);
  out.clip_constant_registers = clip_constant_registers(clip);
  const uint32_t out_slots = sf_output_slots(sf);
  for (uint32_t s = 3; s < out_slots && s < kSfMaxVueSlots; ++s) {
    if (sf.slots[s] != SfInterpolation::Flat) continue;
    const uint32_t vue = sf.source[s] ? sf.source[s] : s;
    if (vue >= 3 && vue < sf.vue_slots && vue < 32) clip.flat_slots |= 1u << vue;
  }

  IntelGen4FfKernel sf_kernel(allocator), clip_kernel(allocator);
  KernelStatus ks = build_sf_kernel(allocator, group, sf, sf_kernel);
  if (ks == KernelStatus::OutOfMemory) [[unlikely]] return DrawStatus::OutOfMemory;
  if (ks != KernelStatus::Ok) [[unlikely]] return ks == KernelStatus::BadArgument ? DrawStatus::TooLarge : DrawStatus::Kernel;
  ks = build_clip_kernel(allocator, group, clip, clip_kernel);
  if (ks == KernelStatus::OutOfMemory) [[unlikely]] return DrawStatus::OutOfMemory;
  if (ks != KernelStatus::Ok) [[unlikely]] return ks == KernelStatus::BadArgument ? DrawStatus::TooLarge : DrawStatus::Kernel;
  // The setup output: 2 * attribute rows 512-bit rows (four 256-bit registers per pair of slots, the last one not written), at most 12.
  if (sf_kernel.attribute_rows == 0 || 2 * sf_kernel.attribute_rows > 12) [[unlikely]] return DrawStatus::TooLarge;
  // The windower reads two rows per setup input from the setup kernel's output (four per pair of slots).
  if (out.fs_setup_inputs > 2 * sf_kernel.attribute_rows) [[unlikely]] return DrawStatus::BadArgument;
  out.sf_grf = sf_kernel.grf_registers;
  out.sf_vertex_read_length = sf_kernel.vertex_read_length;
  out.sf_attribute_rows = sf_kernel.attribute_rows;
  out.clip_grf = clip_kernel.grf_registers;
  out.clip_vertex_read_length = clip_kernel.vertex_read_length;

  const uint32_t vs_pad = vm.target[st::kPrefetchPadding], fs_pad = fm.target[st::kPrefetchPadding];
  if (!append_kernel(out.image, desc.vertex->code.view(), vs_pad, &out.vs_offset) ||
      !append_kernel(out.image, desc.fragment->code.view(), fs_pad, &out.fs_offset) ||
      !append_ff_kernel(out.image, sf_kernel, &out.sf_offset) || !append_ff_kernel(out.image, clip_kernel, &out.clip_offset)) [[unlikely]]
    return DrawStatus::OutOfMemory;
  return DrawStatus::Ok;
}

// --- Draws ----------------------------------------------------------------------------------------------------------------------------------

DrawStatus IntelGen4DrawBuilder::begin_batch(const GpuHeap& heap, IntelMemCommandWriter& batch) {
  if ((heap.base() & 4095u) != 0 || heap.base() == 0) [[unlikely]] return fail(DrawStatus::BadArgument, "state heap base");
  BatchPrologue prologue;
  prologue.bases.general = 0;
  prologue.bases.surface = heap.base();
  prologue.bases.instruction = 0;
  prologue.statistics = false;
  const MemStatus st = emit_batch_prologue(gen_, prologue, batch);
  if (st == MemStatus::NoSpace) [[unlikely]] return fail(DrawStatus::NoSpace, "batch prologue");
  if (st != MemStatus::Ok) [[unlikely]] return fail(DrawStatus::BadArgument, "batch prologue");
  surface_base_ = heap.base();
  begun_ = true;
  failed_step_ = "";
  return DrawStatus::Ok;
}

namespace {

// Per-thread scratch of `bytes` for `threads` threads, 1 KiB aligned in the heap (11.10: the pointer holds bits 31:10).
bool place_scratch(GpuHeap& heap, uint32_t bytes, uint32_t threads, uint32_t* base) {
  *base = 0;
  if (bytes == 0) return true;
  if (threads == 0 || bytes > UINT32_MAX / threads) [[unlikely]] return false;
  return heap.take(bytes * threads, 1024, base, nullptr);
}

}  // namespace

DrawStatus IntelGen4DrawBuilder::place_state(const DrawState& d, GpuHeap& heap, StateBases bases) {
  const IntelGen4Program& p = *d.program;
  Placement& pl = placement_;
  const Features feats = features(group_, false);

  // URB (11.3) for the VUE, the setup output and the CURBE (11.4).
  // The clip kernel's raster constants (IntelGen4ClipKernel.hpp) go after the six fixed planes of the CURBE's clip part, as the planes
  // 6 to 9 (two registers; the read covers whole units).
  CurbeRequest creq;
  creq.wm_floats = p.fs_constant_registers * 8;
  creq.vs_floats = p.vs_constant_registers * 8;
  uint32_t raster[kClipRasterDwords] = {};
  if (p.clip_raster) {
    creq.user_clip = true;
    creq.user_planes = kClipRasterDwords / 4;
    ClipRasterInput ri;
    ri.m00 = d.viewport.m00;
    ri.m11 = d.viewport.m11;
    ri.m22 = d.viewport.m22;
    ri.m32 = d.viewport.m32;
    if (p.raster.depth_bias) {
      ri.constant = d.depth_bias.constant;
      ri.slope = d.depth_bias.slope;
      ri.clamp = d.depth_bias.clamp;
      ri.unorm_bits = d.depth_bias.unorm_bits;
    }
    if (!fill_clip_raster_constants(ri, ArrayView<uint32_t>(raster, kClipRasterDwords))) [[unlikely]] return fail(DrawStatus::BadArgument, "clip raster constants");
  }
  if (layout_curbe(creq, &pl.curbe_layout) != MemStatus::Ok) [[unlikely]] return fail(DrawStatus::TooLarge, "CURBE layout");
  if (p.clip_raster && pl.curbe_layout.read_length(pl.curbe_layout.clip_units) != p.clip_constant_registers) [[unlikely]]
    return fail(DrawStatus::Kernel, "clip constant layout");
  UrbSizes sizes;
  sizes.vs_rows = vue_rows(p.vue_slots);
  sizes.sf_rows = 2 * p.sf_attribute_rows;
  sizes.cs_rows = pl.curbe_layout.total_units;
  const MemStatus us = allocate_urb(group_, sizes, &pl.urb);
  if (us != MemStatus::Ok) [[unlikely]] return fail(us == MemStatus::NoSpace ? DrawStatus::TooLarge : DrawStatus::BadArgument, "URB");

  // CURBE contents: the push constants of each stage, zero past what was given.
  if (d.vs_constants.size() < p.vs_constant_rows * 4 || d.fs_constants.size() < p.fs_constant_rows * 4) [[unlikely]]
    return fail(DrawStatus::BadArgument, "constants");
  ByteView curbe_cpu;
  const uint32_t curbe_dwords = pl.curbe_layout.total_units * kCurbeFloatsPerUnit;
  if (!heap.take(curbe_dwords * 4, 64, &pl.curbe, &curbe_cpu)) [[unlikely]] return fail(DrawStatus::NoHeap, "CURBE");
  {
    uint32_t curbe[kCurbeMaxUnits * kCurbeFloatsPerUnit] = {};
    const ArrayView<const uint32_t> wm = d.fs_constants.first(d.fs_constants.size() < creq.wm_floats ? d.fs_constants.size() : creq.wm_floats);
    const ArrayView<const uint32_t> vs = d.vs_constants.first(d.vs_constants.size() < creq.vs_floats ? d.vs_constants.size() : creq.vs_floats);
    const ArrayView<const uint32_t> planes = p.clip_raster ? ArrayView<const uint32_t>(raster, kClipRasterDwords) : ArrayView<const uint32_t>();
    if (fill_curbe(pl.curbe_layout, wm, planes, vs, ArrayView<uint32_t>(curbe, curbe_dwords)) != MemStatus::Ok) [[unlikely]]
      return fail(DrawStatus::BadArgument, "CURBE fill");
    store_dwords(curbe_cpu, ArrayView<const uint32_t>(curbe, curbe_dwords));
  }

  uint32_t dwords[32] = {};
  const auto put_state = [&](uint32_t count, uint32_t alignment, uint32_t* where) {
    return heap.put(ArrayView<const uint32_t>(dwords, count), alignment, where);
  };

  // VS_STATE (11.6).
  {
    VsStateDesc vs = p.vs;
    if (!kernel_pointer(gen_, bases, d.program_address + p.vs_offset, &vs.kernel.start)) [[unlikely]] return fail(DrawStatus::BadArgument, "VS kernel pointer");
    const uint32_t threads = vs_thread_field(group_, pl.urb.nr_vs) + 1;
    if (!place_scratch(heap, vs.kernel.scratch_bytes, threads, &vs.kernel.scratch_base)) [[unlikely]] return fail(DrawStatus::NoHeap, "VS scratch");
    pl.vs_scratch = vs.kernel.scratch_base;
    vs.single_program_flow = vs.single_program_flow || gen_ == GenIndex::Ironlake;
    vs.constant_read_offset = pl.curbe_layout.read_offset(pl.curbe_layout.vs_start);
    vs.constant_read_length = p.vs_constant_registers;
    vs.statistics = d.statistics;
    for (uint32_t& w : dwords) w = 0;
    if (build_vs_state(group_, vs, pl.urb, ArrayView<uint32_t>(dwords, vs_state_dwords(gen_))) != MemStatus::Ok) [[unlikely]]
      return fail(DrawStatus::BadArgument, "VS_STATE");
    if (!put_state(vs_state_dwords(gen_), 32, &pl.vs)) [[unlikely]] return fail(DrawStatus::NoHeap, "VS_STATE");
  }

  // CLIP_STATE with the guard band (11.8).
  {
    for (uint32_t& w : dwords) w = 0;
    const GuardBand gb = compute_guard_band(d.viewport.m00, d.viewport.m11, d.viewport.m30, d.viewport.m31, d.fb_width, d.fb_height);
    if (build_clip_viewport(gb, ArrayView<uint32_t>(dwords, 4)) != MemStatus::Ok) [[unlikely]] return fail(DrawStatus::BadArgument, "CLIP_VIEWPORT");
    if (!put_state(4, 32, &pl.clip_viewport)) [[unlikely]] return fail(DrawStatus::NoHeap, "CLIP_VIEWPORT");
    ClipStateDesc clip;
    if (!kernel_pointer(gen_, bases, d.program_address + p.clip_offset, &clip.kernel.start)) [[unlikely]]
      return fail(DrawStatus::BadArgument, "clip kernel pointer");
    clip.kernel.grf_registers = p.clip_grf;
    clip.vue_slots = p.vue_slots;
    // Every triangle that is not rejected goes through the kernel when it carries out the rasterizer state (11.8: "clip non-rejected"
    // when the kernel must see every primitive).
    clip.mode = p.clip_raster ? ClipMode::ClipNonRejected : ClipMode::Normal;
    if (p.clip_raster) {
      clip.constant_read_offset = pl.curbe_layout.read_offset(pl.curbe_layout.clip_start);
      clip.constant_read_length = p.clip_constant_registers;
    }
    clip.user_planes = 0;
    clip.depth_clip = p.raster.depth_clip;
    clip.d3d_mode = p.d3d_depth;
    clip.clip_viewport = pl.clip_viewport;
    for (uint32_t& w : dwords) w = 0;
    if (build_clip_state(group_, clip, pl.urb, ArrayView<uint32_t>(dwords, clip_state_dwords(gen_))) != MemStatus::Ok) [[unlikely]]
      return fail(DrawStatus::BadArgument, "CLIP_STATE");
    if (!put_state(clip_state_dwords(gen_), 32, &pl.clip)) [[unlikely]] return fail(DrawStatus::NoHeap, "CLIP_STATE");
  }

  // SF_STATE with the viewport and the scissor (11.9).
  {
    for (uint32_t& w : dwords) w = 0;
    if (build_sf_viewport(d.viewport, ArrayView<uint32_t>(dwords, 8)) != MemStatus::Ok) [[unlikely]] return fail(DrawStatus::BadArgument, "SF_VIEWPORT");
    if (!put_state(8, 32, &pl.sf_viewport)) [[unlikely]] return fail(DrawStatus::NoHeap, "SF_VIEWPORT");
    SfStateDesc sf = d.raster;
    if (!kernel_pointer(gen_, bases, d.program_address + p.sf_offset, &sf.kernel.start)) [[unlikely]] return fail(DrawStatus::BadArgument, "setup kernel pointer");
    sf.kernel.grf_registers = p.sf_grf;
    sf.kernel.scratch_bytes = 0;
    sf.vertex_read_length = p.sf_vertex_read_length;
    sf.sf_viewport = pl.sf_viewport;
    sf.first_vertex_convention = p.first_vertex_convention;
    for (uint32_t& w : dwords) w = 0;
    if (build_sf_state(group_, sf, pl.urb, ArrayView<uint32_t>(dwords, sf_state_dwords(gen_))) != MemStatus::Ok) [[unlikely]]
      return fail(DrawStatus::BadArgument, "SF_STATE");
    if (!put_state(sf_state_dwords(gen_), 32, &pl.sf)) [[unlikely]] return fail(DrawStatus::NoHeap, "SF_STATE");
  }

  // COLOR_CALC_STATE and CC_VIEWPORT (11.11).
  {
    for (uint32_t& w : dwords) w = 0;
    if (build_cc_viewport(d.min_depth, d.max_depth, ArrayView<uint32_t>(dwords, 2)) != MemStatus::Ok) [[unlikely]]
      return fail(DrawStatus::BadArgument, "CC_VIEWPORT");
    if (!put_state(2, 32, &pl.cc_viewport)) [[unlikely]] return fail(DrawStatus::NoHeap, "CC_VIEWPORT");
    CcStateDesc cc = d.cc;
    cc.cc_viewport = pl.cc_viewport;
    cc.statistics = d.statistics;
    for (uint32_t& w : dwords) w = 0;
    if (build_cc_state(group_, cc, ArrayView<uint32_t>(dwords, cc_state_dwords(gen_))) != MemStatus::Ok) [[unlikely]]
      return fail(DrawStatus::BadArgument, "COLOR_CALC_STATE");
    if (!put_state(cc_state_dwords(gen_), 64, &pl.cc)) [[unlikely]] return fail(DrawStatus::NoHeap, "COLOR_CALC_STATE");
  }

  // WM_STATE (11.10) once the binding table and samplers are placed (it points at the samplers).
  {
    WmStateDesc wm = p.wm;
    uint32_t program = 0;
    if (!kernel_pointer(gen_, bases, d.program_address + p.fs_offset, &program)) [[unlikely]] return fail(DrawStatus::BadArgument, "pixel kernel pointer");
    wm.program = program;
    if (!place_scratch(heap, wm.scratch_bytes, feats.max_wm_threads, &wm.scratch_base)) [[unlikely]] return fail(DrawStatus::NoHeap, "WM scratch");
    pl.wm_scratch = wm.scratch_base;
    wm.ieee_float = true;
    wm.binding_table_entries = binding_entries(d);   // the table place_surfaces built
    wm.sampler_state = p.textures ? pl.samplers : 0u;
    wm.constant_read_offset = pl.curbe_layout.read_offset(pl.curbe_layout.wm_start);
    wm.constant_read_length = p.fs_constant_registers;
    // Setup URB entry read length = varying slots * 2 (11.10): the pixel kernel's setup inputs, two 256-bit rows each.
    wm.varying_slots = p.fs_setup_inputs;
    wm.depth_write = d.cc.depth_write;
    wm.stencil_write = d.cc.stencil && (d.cc.front.write_mask != 0 || (d.cc.two_sided && d.cc.back.write_mask != 0));
    wm.alpha_test = d.cc.alpha_test;
    wm.statistics = d.statistics;
    // Thread dispatch only when the kernel has an effect (11.10): a colour target it writes, depth, or discards.
    wm.writes_color = wm.writes_color && (d.has_color || !d.extra_colors.empty());
    for (uint32_t& w : dwords) w = 0;
    if (build_wm_state(group_, wm, ArrayView<uint32_t>(dwords, wm_state_dwords(gen_))) != MemStatus::Ok) [[unlikely]]
      return fail(DrawStatus::BadArgument, "WM_STATE");
    if (!put_state(wm_state_dwords(gen_), 32, &pl.wm)) [[unlikely]] return fail(DrawStatus::NoHeap, "WM_STATE");
  }
  return DrawStatus::Ok;
}

uint32_t IntelGen4DrawBuilder::binding_entries(const DrawState& d) {
  const IntelGen4Program& p = *d.program;
  const uint32_t targets = static_cast<uint32_t>(1u + d.extra_colors.size());
  const uint32_t textures = p.textures ? p.texture_binding_base + p.textures : 0u;
  return textures > targets ? textures : targets;
}

DrawStatus IntelGen4DrawBuilder::place_surfaces(const DrawState& d, GpuHeap& heap, StateBases bases) {
  const IntelGen4Program& p = *d.program;
  Placement& pl = placement_;
  const uint32_t sdw = surface_state_dwords(gen_);
  uint32_t dwords[16] = {};

  // The null surface for entries without a target (render target 0 when there is none, the unused targets before the textures).
  uint32_t null_surface = 0;
  if (build_null_surface(gen_, d.fb_width, d.fb_height, 1, ArrayView<uint32_t>(dwords, sdw)) != MemStatus::Ok) [[unlikely]]
    return fail(DrawStatus::BadArgument, "null surface");
  if (!heap.put(ArrayView<const uint32_t>(dwords, sdw), 32, &null_surface)) [[unlikely]] return fail(DrawStatus::NoHeap, "null surface");

  // The render targets take the entries below the kernel's texture base (11.12).
  const uint64_t targets = 1u + d.extra_colors.size();
  if (targets > kMaxRenderTargets || (p.textures && targets > p.texture_binding_base)) [[unlikely]] return fail(DrawStatus::BadArgument, "render targets");
  uint32_t entries[kMaxBindingTableEntries] = {};
  const uint32_t count = binding_entries(d);
  for (uint32_t i = 0; i < count; ++i) entries[i] = null_surface;
  for (uint32_t t = 0; t < targets; ++t) {
    if (t == 0 && !d.has_color) continue;
    RenderSurfaceDesc rt = t == 0 ? d.color : d.extra_colors[t - 1];
    rt.role = SurfaceRole::RenderTarget;
    for (uint32_t& w : dwords) w = 0;
    const MemStatus st = build_surface_state(gen_, rt, ArrayView<uint32_t>(dwords, sdw));
    if (st != MemStatus::Ok) [[unlikely]] return fail(st == MemStatus::Unsupported ? DrawStatus::Unsupported : DrawStatus::BadArgument, "render target");
    if (!heap.put(ArrayView<const uint32_t>(dwords, sdw), 32, &entries[t])) [[unlikely]] return fail(DrawStatus::NoHeap, "render target");
  }
  if (d.textures.size() < p.textures) [[unlikely]] return fail(DrawStatus::BadArgument, "textures");
  pl.samplers = 0;
  if (p.textures) {
    // SAMPLER_STATE array (4 dwords each, 32-byte aligned as a whole) after each texture's border colour.
    uint32_t samplers[16 * 4] = {};
    if (p.textures > 16) [[unlikely]] return fail(DrawStatus::Unsupported, "samplers");
    for (uint32_t t = 0; t < p.textures; ++t) {
      const DrawTexture& tex = d.textures[t];
      RenderSurfaceDesc s = tex.surface;
      s.role = SurfaceRole::Texture;
      for (uint32_t& w : dwords) w = 0;
      MemStatus st = build_surface_state(gen_, s, ArrayView<uint32_t>(dwords, sdw));
      if (st != MemStatus::Ok) [[unlikely]] return fail(st == MemStatus::Unsupported ? DrawStatus::Unsupported : DrawStatus::BadArgument, "texture surface");
      if (!heap.put(ArrayView<const uint32_t>(dwords, sdw), 32, &entries[p.texture_binding_base + t])) [[unlikely]]
        return fail(DrawStatus::NoHeap, "texture surface");
      uint32_t border[kBorderColorDwords] = {};
      st = build_border_color(gen_, tex.border[0], tex.border[1], tex.border[2], tex.border[3], BorderKind::Rgba,
                              ArrayView<uint32_t>(border, kBorderColorDwords));
      if (st != MemStatus::Ok) [[unlikely]] return fail(DrawStatus::BadArgument, "border colour");
      uint32_t border_address = 0;
      if (!heap.put(ArrayView<const uint32_t>(border, kBorderColorDwords), 32, &border_address)) [[unlikely]] return fail(DrawStatus::NoHeap, "border colour");
      SamplerDesc sd = tex.sampler;
      bool downgraded = false;
      st = fit_sampler_to_format(gen_, s.format, &sd, &downgraded);
      if (st != MemStatus::Ok) [[unlikely]] return fail(st == MemStatus::Unsupported ? DrawStatus::Unsupported : DrawStatus::BadArgument, "sampler format");
      if (!general_pointer(bases, border_address, 32, &sd.border_color)) [[unlikely]] return fail(DrawStatus::BadArgument, "border pointer");
      if (build_sampler_state(gen_, sd, ArrayView<uint32_t>(samplers + 4 * t, 4)) != MemStatus::Ok) [[unlikely]]
        return fail(DrawStatus::BadArgument, "SAMPLER_STATE");
    }
    if (!heap.put(ArrayView<const uint32_t>(samplers, 4 * p.textures), 32, &pl.samplers)) [[unlikely]] return fail(DrawStatus::NoHeap, "SAMPLER_STATE");
  }
  uint32_t table[kMaxBindingTableEntries] = {};
  if (build_binding_table(bases, ArrayView<const uint32_t>(entries, count), ArrayView<uint32_t>(table, count)) != MemStatus::Ok) [[unlikely]]
    return fail(DrawStatus::BadArgument, "binding table");
  if (!heap.put(ArrayView<const uint32_t>(table, count), 32, &pl.binding_table)) [[unlikely]] return fail(DrawStatus::NoHeap, "binding table");
  return DrawStatus::Ok;
}

DrawStatus IntelGen4DrawBuilder::emit_commands(const DrawState& d, StateBases bases, IntelMemCommandWriter& batch) {
  const IntelGen4Program& p = *d.program;
  const Placement& pl = placement_;
  // The commands go into a scratch writer first, so that a refusal leaves the batch as it was. The URB_FENCE erratum needs the batch
  // offset: the scratch's first dword lands at the batch's current count.
  uint32_t scratch[512] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(scratch)};
  const uint64_t at = batch.count();

  DrawStateBlock block;
  block.units.vs = pl.vs;
  block.units.gs_enable = false;
  block.units.clip_enable = true;
  block.units.clip = pl.clip;
  block.units.sf = pl.sf;
  block.units.wm = pl.wm;
  block.units.cc = pl.cc;
  block.binding.vs = 0;
  block.binding.ps = pl.binding_table;
  block.urb = pl.urb;
  block.curbe.valid = true;
  block.curbe.address = pl.curbe;
  block.curbe.units = pl.curbe_layout.total_units;
  block.curbe.kernel_reads_source_depth = p.wm.uses_source_depth;
  MemStatus st = emit_draw_state(group_, bases, block, at, w);
  if (st == MemStatus::Ok) st = emit_drawing_rectangle(gen_, d.fb_width, d.fb_height, w);
  if (st == MemStatus::Ok) {
    if (d.depth.present) {
      st = emit_depth_buffer(gen_, d.depth, w);
    } else {
      DepthBufferDesc none;
      none.present = false;
      st = emit_depth_buffer(gen_, none, w);
    }
  }
  if (st == MemStatus::Ok)
    st = emit_constant_color(gen_, d.constant_color[0], d.constant_color[1], d.constant_color[2], d.constant_color[3], w);
  if (st == MemStatus::Ok) st = emit_vertex_buffers(gen_, d.vertex_buffers, w);
  if (st == MemStatus::Ok) {
    if (d.attributes.size() < p.attribute_elements) [[unlikely]] return fail(DrawStatus::BadArgument, "vertex attributes");
    VertexElementsRequest req;
    req.attributes = d.attributes.first(p.attribute_elements);
    if (p.system_values) {
      bool listed = false;
      for (const VertexBuffer& b : d.vertex_buffers) listed = listed || (b.index == d.system_buffer && !b.per_instance);
      if (!listed) [[unlikely]] return fail(DrawStatus::BadArgument, "system-value buffer");
      req.system_values = true;
      req.system_from_buffer = true;
      req.system_buffer = d.system_buffer;
      req.vertex_id_component = p.vertex_id_component;
      req.instance_id_component = p.instance_id_component;
    }
    st = emit_vertex_elements(gen_, req, w);
  }
  if (st == MemStatus::Ok && d.indexed) st = emit_index_buffer(gen_, d.index, w);
  if (st == MemStatus::Ok) {
    Primitive prim = d.primitive;
    prim.indexed = d.indexed;
    st = emit_primitive(gen_, prim, w);
  }
  if (st == MemStatus::NoSpace) [[unlikely]] return fail(DrawStatus::NoSpace, "draw commands");
  if (st != MemStatus::Ok) [[unlikely]] return fail(st == MemStatus::Unsupported ? DrawStatus::Unsupported : DrawStatus::BadArgument, "draw commands");
  // Checked first: a failed emit would mark the caller's writer failed, and the batch must stay usable after NoSpace.
  if (!batch.room(w.count())) [[unlikely]] return fail(DrawStatus::NoSpace, "batch");
  if (!batch.emit(w.written())) [[unlikely]] return fail(DrawStatus::NoSpace, "batch");
  return DrawStatus::Ok;
}

namespace {

// The topologies of each program class (the setup and clip kernels are built for one).
bool topology_of_class(DrawClass c, uint32_t topology) {
  namespace pt = enums::PrimTopoType3d;
  switch (c) {
    case DrawClass::Triangles:
      return topology == pt::kTrilist || topology == pt::kTristrip || topology == pt::kTrifan || topology == pt::kTristripReverse ||
             topology == pt::kRectlist;
    case DrawClass::Lines: return topology == pt::kLinelist || topology == pt::kLinestrip;
    case DrawClass::Points: return topology == pt::kPointlist;
  }
  return false;
}

}  // namespace

DrawStatus IntelGen4DrawBuilder::draw(const DrawState& d, GpuHeap& heap, IntelMemCommandWriter& batch) {
  failed_step_ = "";
  if (!begun_ || heap.base() != surface_base_) [[unlikely]] return fail(DrawStatus::BadArgument, "batch not begun with this heap");
  if (!d.program || d.program->group != group_ || (d.program_address & 63u) != 0 || d.program_address == 0) [[unlikely]]
    return fail(DrawStatus::BadArgument, "program");
  if (d.fb_width == 0 || d.fb_height == 0 || d.fb_width > kMaxSurfaceSize || d.fb_height > kMaxSurfaceSize) [[unlikely]]
    return fail(DrawStatus::BadArgument, "framebuffer size");
  if (!topology_of_class(d.program->primitive, d.primitive.topology)) [[unlikely]] return fail(DrawStatus::BadArgument, "topology of another class");
  if (d.primitive.vertex_count == 0) return DrawStatus::Ok;   // nothing to draw (3DPRIMITIVE with no vertex is legal but useless)
  const StateBases bases{0, surface_base_, 0};
  placement_ = Placement{};
  // The samplers are referenced by WM_STATE: place the surfaces first.
  // A refused draw gives its heap space back and leaves the batch as it was.
  const uint32_t mark = heap.used();
  DrawStatus s = place_surfaces(d, heap, bases);
  if (s == DrawStatus::Ok) s = place_state(d, heap, bases);
  if (s == DrawStatus::Ok) s = emit_commands(d, bases, batch);
  if (s != DrawStatus::Ok) [[unlikely]] heap.rewind(mark);
  return s;
}

}  // namespace hardware::intel_gen4
