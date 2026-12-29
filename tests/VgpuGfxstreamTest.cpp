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

// gfxstream (capset 3): the packet encoders of VgpuGfxstreamEncoding (GLES 1, GLES 2/3 and renderControl with the version-1 checksum, and
// Vulkan with sequence numbers, dropped command-buffer handles, big-endian optional pointers, strings and pNext chains) against byte
// sequences written here from docs/Hardware/Virtual/VirtioGpu.GfxstreamGl.md and VirtioGpu.HostProtocols.md section 2, the generated
// tables against rows of the documents, and the address-space-graphics transport (VgpuGfxstream) against tests/FakeVgpuDevice.hpp with the
// host model tests/FakeVgpuGfxstreamHost.hpp: open (capset checks, blob size, CONTEXT_CREATE, the configuration), small transfers (chunk
// cycling, the descriptor limit, doorbell), large transfers (mode 3, quarter pieces, wrap), replies, in_error, timeouts and close; plus
// truncation and bit flips of replies.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeVgpuDevice.hpp"
#include "FakeVgpuGfxstreamHost.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuGfxstream.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuProtocol.hpp"

using namespace hardware;
using namespace hardware::virtio_gpu;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Fake = FakeVgpuDevice;
using Host = FakeVgpuGfxstreamHost;
using R = VgpuGfxResult;
using S = VgpuGfxStatus;
constexpr uint64_t kWindow = 1024 * 1024;

std::vector<uint8_t> bytes(ConstByteView v) { return std::vector<uint8_t>(v.data(), v.data() + v.size()); }
std::vector<uint8_t> le(std::initializer_list<uint32_t> words) {
  std::vector<uint8_t> out;
  for (uint32_t w : words)
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(w >> (8 * i)));
  return out;
}
uint32_t reversed(uint32_t v) {
  uint32_t r = 0;
  for (int i = 0; i < 32; ++i) r |= ((v >> i) & 1u) << (31 - i);
  return r;
}

// ---------------------------------------------------------------- tables

void test_tables() {
  namespace gl = wire::gfx_gl;
  CHECK(gl::kRenderControlCount == 74 && gl::kGles1Count == 293 && gl::kGles2Count == 439);
  CHECK(gl::kRenderControlBase == 10000 && gl::kGles1Base == 1024 && gl::kGles2Base == 2048);
  // Rows of the document.
  const gl::Command* c = vgpu_gfx_gl_command(VgpuGfxApi::RenderControl, 10029);
  CHECK(c && StringView(c->name) == StringView("rcCreateSyncKHR") && StringView(c->signature) == StringView("4i44oo") && c->return_bytes == 0);
  c = vgpu_gfx_gl_command(VgpuGfxApi::RenderControl, 10034);
  CHECK(c && StringView(c->signature) == StringView("4444444D4") && c->return_bytes == 4 && c->flags == gl::kFlagFlushOnEncode);
  c = vgpu_gfx_gl_command(VgpuGfxApi::Gles2, 2060);
  CHECK(c && StringView(c->name) == StringView("glBufferData") && StringView(c->signature) == StringView("44I4"));
  c = vgpu_gfx_gl_command(VgpuGfxApi::Gles2, 2249);
  CHECK(c && StringView(c->signature) == StringView("44414i4") && c->flags == (gl::kFlagCustomDecoder | gl::kFlagNotApi));
  c = vgpu_gfx_gl_command(VgpuGfxApi::Gles1, 1111);
  CHECK(c && c->flags == gl::kFlagUnsupported);
  CHECK(vgpu_gfx_gl_command(VgpuGfxApi::Gles1, 1023) == nullptr && vgpu_gfx_gl_command(VgpuGfxApi::Gles1, 1317) == nullptr);
  CHECK(vgpu_gfx_gl_command(VgpuGfxApi::Gles2, 2487) == nullptr && vgpu_gfx_gl_command(VgpuGfxApi::RenderControl, 10074) == nullptr);
  for (uint32_t i = 0; i < gl::kGles2Count; ++i) CHECK(gl::kGles2[i].opcode == gl::kGles2Base + i);
  VgpuGfxApi api{};
  CHECK(vgpu_gfx_gl_api_of(1200, &api) && api == VgpuGfxApi::Gles1);
  CHECK(!vgpu_gfx_gl_api_of(1500, &api));
  CHECK(vgpu_gfx_gl_api_of(10073, &api) && api == VgpuGfxApi::RenderControl);
  CHECK(!vgpu_gfx_gl_api_of(20000, &api) && !vgpu_gfx_gl_api_of(5000, &api));
  // Vulkan.
  CHECK(wire::gfx_vk::kCommandCount == 386 && wire::gfx_vk::kFirstOld == 20000 && wire::gfx_vk::kFirst == 200000000);
  const wire::gfx_vk::Command* v = vgpu_gfx_vk_command(20000);
  CHECK(v && StringView(v->name) == StringView("vkCreateInstance") && !v->recording);
  v = vgpu_gfx_vk_command(20106);
  CHECK(v && StringView(v->name) == StringView("vkCmdDraw") && v->recording);
  CHECK(vgpu_gfx_vk_command(20001 - 2) == nullptr && vgpu_gfx_vk_command(0) == nullptr && vgpu_gfx_vk_command(UINT32_MAX) == nullptr);
  for (uint32_t i = 1; i < wire::gfx_vk::kCommandCount; ++i) CHECK(wire::gfx_vk::kCommands[i - 1].opcode < wire::gfx_vk::kCommands[i].opcode);
  for (const wire::gfx_vk::Command& k : wire::gfx_vk::kCommands) CHECK(vgpu_gfx_vk_command(k.opcode) == &k);
  // ASG layout.
  CHECK(wire::asg::Blob::kDataBuffer == 0x3000 && wire::asg::Ring::kWritePos == 8 && wire::asg::Ring::kReadPos == 0x40 &&
        wire::asg::Ring::kBuf == 0x80 && wire::asg::Ring::kState == 0x880 && wire::asg::Ring::kConfig == 0x884 && wire::asg::Ring::kBytes == 2308);
  CHECK(wire::asg::Config::kTransferMode == 0x10 && wire::asg::Config::kInError == 0x18 && wire::asg::kStateRendering == 4 &&
        wire::asg::kFeatureQueueSubmitWithCommands == 8);
}

// ---------------------------------------------------------------- checksum

void test_checksum() {
  CHECK(vgpu_gfx_reverse_bits(1) == 0x80000000u && vgpu_gfx_reverse_bits(0x12) == reversed(0x12));
  for (uint32_t v : {0u, 0xdeadbeefu, 0x00f0f00fu, 0xffffffffu, 12345u}) CHECK(vgpu_gfx_reverse_bits(v) == reversed(v));
  CHECK(vgpu_gfx_checksum_version(StringView("GL_A ANDROID_EMU_CHECKSUM_HELPER_v1 GL_B")) == 1);
  CHECK(vgpu_gfx_checksum_version(StringView("ANDROID_EMU_CHECKSUM_HELPER_v7")) == 1);
  CHECK(vgpu_gfx_checksum_version(StringView("ANDROID_EMU_CHECKSUM_HELPER_v0 x")) == 0);
  CHECK(vgpu_gfx_checksum_version(StringView("ANDROID_EMU_CHECKSUM_HELPER_vx ANDROID_EMU_CHECKSUM_HELPER_")) == 0);
  CHECK(vgpu_gfx_checksum_version(StringView("")) == 0);
  VgpuGfxChecksum c;
  CHECK(c.bytes() == 0 && !c.set_version(2) && c.set_version(1) && c.bytes() == 8);
}

// ---------------------------------------------------------------- GL encoder

void test_gl_encoder() {
  DmaArena memory;
  VgpuGfxGlEncoder e(memory);
  VgpuGfxChecksum none;
  // glClear(0x4100): {2063, 12, mask}; no reply.
  CHECK(e.begin(VgpuGfxApi::Gles2, 2063) == R::Ok);
  CHECK(e.scalar(0x4100) == R::Ok);
  CHECK(e.finish(none) == R::Ok);
  CHECK(bytes(e.packet()) == le({2063, 12, 0x4100}));
  CHECK(e.reply_bytes() == 0);
  // glBufferData(target, 6, data, usage), and with NULL data (nullAllowed).
  CHECK(e.begin(VgpuGfxApi::Gles2, 2060) == R::Ok);
  const uint8_t six[6] = {1, 2, 3, 4, 5, 6};
  CHECK(e.scalar(0x8892) == R::Ok && e.scalar(6) == R::Ok && e.in(ConstByteView(six, 6)) == R::Ok && e.scalar(0x88e4) == R::Ok);
  CHECK(e.finish(none) == R::Ok);
  std::vector<uint8_t> want = le({2060, 30, 0x8892, 6, 6});
  want.insert(want.end(), six, six + 6);
  const std::vector<uint8_t> tail = le({0x88e4});
  want.insert(want.end(), tail.begin(), tail.end());
  CHECK(bytes(e.packet()) == want);
  CHECK(e.begin(VgpuGfxApi::Gles2, 2060) == R::Ok);
  CHECK(e.scalar(0x8892) == R::Ok && e.scalar(0) == R::Ok && e.null_pointer() == R::Ok && e.scalar(0x88e4) == R::Ok);
  CHECK(e.finish(none) == R::Ok && bytes(e.packet()) == le({2060, 24, 0x8892, 0, 0, 0x88e4}));
  // glVertexAttribPointerData: a 1-byte GLboolean without padding.
  CHECK(e.begin(VgpuGfxApi::Gles2, 2249) == R::Ok);
  const uint8_t two[2] = {9, 8};
  CHECK(e.scalar(1) == R::Ok && e.scalar(4) == R::Ok && e.scalar(0x1406) == R::Ok && e.scalar(1) == R::Ok && e.scalar(16) == R::Ok &&
        e.in(ConstByteView(two, 2)) == R::Ok && e.scalar(2) == R::Ok);
  CHECK(e.finish(none) == R::Ok);
  CHECK(e.packet().size() == 8 + 4 + 4 + 4 + 1 + 4 + 4 + 2 + 4 && e.packet()[20] == 1 && e.packet()[21] == 16);
  // glGetIntegerv: an out pointer is a count only; the reply is the buffer.
  CHECK(e.begin(VgpuGfxApi::Gles1, 1107) == R::Ok);
  CHECK(e.scalar(0x0d33) == R::Ok && e.out(4) == R::Ok && e.finish(none) == R::Ok);
  CHECK(bytes(e.packet()) == le({1107, 16, 0x0d33, 4}) && e.reply_bytes() == 4 && e.reply_buffers() == 4 && e.return_bytes() == 0);
  // rcCreateColorBuffer returns 4 bytes.
  CHECK(e.begin(VgpuGfxApi::RenderControl, 10012) == R::Ok);
  CHECK(e.scalar(640) == R::Ok && e.scalar(480) == R::Ok && e.scalar(0x1908) == R::Ok && e.finish(none) == R::Ok);
  CHECK(bytes(e.packet()) == le({10012, 20, 640, 480, 0x1908}) && e.reply_bytes() == 4 && e.return_bytes() == 4);
  // rcUpdateColorBufferDMA: the DMA buffer as a 64-bit address, no count word.
  CHECK(e.begin(VgpuGfxApi::RenderControl, 10034) == R::Ok);
  for (uint32_t v : {7u, 0u, 0u, 16u, 16u, 0x1908u, 0x1401u}) CHECK(e.scalar(v) == R::Ok);
  CHECK(e.dma(0x123456789abcull) == R::Ok && e.scalar(1024) == R::Ok && e.finish(none) == R::Ok);
  CHECK(bytes(e.packet()) == le({10034, 48, 7, 0, 0, 16, 16, 0x1908, 0x1401, 0x56789abc, 0x1234, 1024}));
  // A negative GLint (sign-extended) fits 4 bytes; a wider value does not.
  CHECK(e.begin(VgpuGfxApi::Gles2, 2063) == R::Ok && e.scalar(static_cast<uint64_t>(int64_t{-1})) == R::Ok && e.finish(none) == R::Ok);
  CHECK(bytes(e.packet()) == le({2063, 12, 0xffffffffu}));
  CHECK(e.begin(VgpuGfxApi::Gles2, 2063) == R::Ok && e.scalar(0x100000000ull) == R::WrongParameter);
  CHECK(e.finish(none) == R::Incomplete);
  // Wrong kinds, missing and extra parameters, unknown and unsupported commands.
  CHECK(e.begin(VgpuGfxApi::Gles2, 2063) == R::Ok && e.in(ConstByteView(six, 6)) == R::WrongParameter);
  CHECK(e.begin(VgpuGfxApi::Gles2, 2172) == R::Ok && e.scalar(0) == R::Ok && e.scalar(1) == R::Ok && e.null_pointer() == R::WrongParameter);
  CHECK(e.begin(VgpuGfxApi::Gles2, 2063) == R::Ok && e.finish(none) == R::Incomplete);
  CHECK(e.begin(VgpuGfxApi::Gles2, 2092) == R::Ok && e.scalar(1) == R::WrongParameter);
  CHECK(e.begin(VgpuGfxApi::Gles2, 2092) == R::Ok && e.finish(none) == R::Ok && bytes(e.packet()) == le({2092, 8}));
  CHECK(e.scalar(1) == R::Incomplete);   // finished
  CHECK(e.begin(VgpuGfxApi::Gles2, 2119) == R::Unsupported);
  CHECK(e.begin(VgpuGfxApi::Gles2, 1069) == R::UnknownCommand);
  CHECK(e.begin(VgpuGfxApi::RenderControl, 10034) == R::Ok && e.scalar(1) == R::Ok && e.dma(5) == R::WrongParameter);
  // rcSelectChecksumHelper, then packets with the version-1 checksum: {reversed size before it, counter}.
  VgpuGfxChecksum v1;
  CHECK(v1.set_version(1));
  CHECK(e.begin(VgpuGfxApi::Gles2, 2063) == R::Ok && e.scalar(0x100) == R::Ok && e.finish(v1) == R::Ok);
  CHECK(bytes(e.packet()) == le({2063, 20, 0x100, reversed(12), 0}));
  CHECK(e.begin(VgpuGfxApi::Gles2, 2092) == R::Ok && e.finish(v1) == R::Ok);
  CHECK(bytes(e.packet()) == le({2092, 16, reversed(8), 1}));
  CHECK(v1.packets() == 2);
  CHECK(e.begin(VgpuGfxApi::RenderControl, 10012) == R::Ok && e.scalar(1) == R::Ok && e.scalar(1) == R::Ok && e.scalar(1) == R::Ok &&
        e.finish(v1) == R::Ok);
  CHECK(e.reply_bytes() == 4 + 8);
}

void test_gl_reply() {
  DmaArena memory;
  VgpuGfxGlEncoder e(memory);
  VgpuGfxChecksum v1;
  CHECK(v1.set_version(1));
  // rcCreateSyncKHR: two 8-byte out buffers, void: reply 16 + checksum.
  CHECK(e.begin(VgpuGfxApi::RenderControl, 10029) == R::Ok);
  const uint8_t attribs[8] = {};
  CHECK(e.scalar(0x3144) == R::Ok && e.in(ConstByteView(attribs, 8)) == R::Ok && e.scalar(2) == R::Ok && e.scalar(1) == R::Ok &&
        e.out(8) == R::Ok && e.out(8) == R::Ok && e.finish(v1) == R::Ok);
  CHECK(e.reply_bytes() == 24 && e.return_bytes() == 0);
  std::vector<uint8_t> reply(16, 0x11);
  std::vector<uint8_t> sum = le({reversed(16), 0});
  reply.insert(reply.end(), sum.begin(), sum.end());
  VgpuGfxGlReply r;
  CHECK(r.parse(e, v1, ConstByteView(reply.data(), reply.size())) == R::Ok);
  CHECK(r.buffers().size() == 16 && r.buffers()[15] == 0x11 && v1.replies() == 1);
  // The next reply must carry counter 1: the same bytes again are a mismatch.
  CHECK(r.parse(e, v1, ConstByteView(reply.data(), reply.size())) == R::BadReply);
  // Truncated replies and every bit flip of a good one are refused.
  VgpuGfxChecksum fresh;
  CHECK(fresh.set_version(1));
  for (size_t n = 0; n < reply.size(); ++n) CHECK(r.parse(e, fresh, ConstByteView(reply.data(), n)) == R::BadReply);
  CHECK(fresh.replies() == 0);
  for (size_t bit = 16 * 8; bit < reply.size() * 8; ++bit) {
    VgpuGfxChecksum c;
    CHECK(c.set_version(1));
    std::vector<uint8_t> f = reply;
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    CHECK(r.parse(e, c, ConstByteView(f.data(), f.size())) == R::BadReply);
  }
  // Without the checksum, a return value.
  VgpuGfxChecksum none;
  CHECK(e.begin(VgpuGfxApi::RenderControl, 10000) == R::Ok && e.finish(none) == R::Ok && e.reply_bytes() == 4);
  const std::vector<uint8_t> version = le({4});
  CHECK(r.parse(e, none, ConstByteView(version.data(), 4)) == R::Ok && r.return_value() == 4);
}

// ---------------------------------------------------------------- Vulkan encoder

void test_vk_encoder() {
  DmaArena memory;
  VgpuGfxVkEncoder e(memory);
  // Without features: {opcode, size} then the parameters; vkCmdDraw carries its command buffer.
  CHECK(e.begin(20106) == R::Ok && e.command_buffer(0x1122334455667788ull) == R::Ok);
  CHECK(e.u32(3) == R::Ok && e.u32(1) == R::Ok && e.u32(0) == R::Ok && e.u32(0) == R::Ok && e.finish() == R::Ok);
  CHECK(bytes(e.packet()) == le({20106, 32, 0x55667788, 0x11223344, 3, 1, 0, 0}));
  // With QUEUE_SUBMIT_WITH_COMMANDS: vkCmd* without seqno and without its handle; other calls with the counter.
  e.set_features(wire::asg::kFeatureQueueSubmitWithCommands);
  CHECK(e.begin(20106) == R::Ok && e.command_buffer(0x1122334455667788ull) == R::Ok);
  CHECK(e.u32(3) == R::Ok && e.u32(1) == R::Ok && e.u32(0) == R::Ok && e.u32(0) == R::Ok && e.finish() == R::Ok);
  CHECK(bytes(e.packet()) == le({20106, 24, 3, 1, 0, 0}));
  const uint32_t seq = e.next_seqno();
  CHECK(e.begin(20018) == R::Ok && e.handle(0xaa) == R::Ok && e.u32(0) == R::Ok && e.optional(false) == R::Ok && e.handle(0) == R::Ok &&
        e.finish() == R::Ok);
  CHECK(bytes(e.packet()) == le({20018, 40, seq, 0xaa, 0, 0, 0, 0, 0, 0}));
  CHECK(e.next_seqno() == seq + 1);
  CHECK(e.begin(20018) == R::Ok && e.finish() == R::Ok && e.packet()[8] == static_cast<uint8_t>(seq + 1));
  // Optional pointers and strings big-endian; pNext chains with a big-endian size.
  e.set_features(0);
  CHECK(e.begin(20000) == R::Ok);
  CHECK(e.optional(true) == R::Ok);
  CHECK(e.string(StringView("app")) == R::Ok);
  CHECK(e.string(StringView(), false) == R::Ok);
  const StringView layers[2] = {StringView("a"), StringView("bc")};
  CHECK(e.string_array(ArrayView<const StringView>(layers, 2)) == R::Ok);
  CHECK(e.begin_extension(1000) == R::Ok && e.u32(7) == R::Ok && e.end_chain() == R::Ok && e.end_extension() == R::Ok && e.end_chain() == R::Ok);
  CHECK(e.finish() == R::Ok);
  const std::vector<uint8_t> p = bytes(e.packet());
  const std::vector<uint8_t> want = {
      0x20, 0x4e, 0, 0, static_cast<uint8_t>(p.size()), 0, 0, 0,   // opcode 20000, size
      0, 0, 0, 0, 0, 0, 0, 1,                                        // optional: present
      0, 0, 0, 3, 'a', 'p', 'p',                                     // string
      0, 0, 0, 0,                                                    // NULL string
      0, 0, 0, 2, 0, 0, 0, 1, 'a', 0, 0, 0, 2, 'b', 'c',              // string array
      0, 0, 0, 12, 0xe8, 3, 0, 0, 7, 0, 0, 0, 0, 0, 0, 0,             // extension {size 12, sType 1000, member 7, its chain's end}
      0, 0, 0, 0,                                                    // the chain's end
  };
  CHECK(p == want);
  // Refusals.
  CHECK(e.begin(12345) == R::UnknownCommand);
  CHECK(e.begin(20106) == R::Ok && e.u32(1) == R::WrongParameter);         // a recording call starts with its command buffer
  CHECK(e.begin(20106) == R::Ok && e.finish() == R::Incomplete);
  CHECK(e.begin(20000) == R::Ok && e.command_buffer(1) == R::WrongParameter);
  CHECK(e.begin(20000) == R::Ok && e.begin_extension(1) == R::Ok && e.finish() == R::Incomplete);   // unterminated extension
  CHECK(e.begin(20000) == R::Ok && e.end_extension() == R::Incomplete);
}

// ---------------------------------------------------------------- transport

std::vector<uint8_t> vk_capset(uint32_t ring, uint32_t buffer, uint32_t alignment) {
  std::vector<uint8_t> c(120, 0);
  c[0] = 1;
  memcpy(&c[4], &ring, 4);
  memcpy(&c[8], &buffer, 4);
  memcpy(&c[0x14], &alignment, 4);
  return c;
}

struct Rig {
  DmaArena memory;
  Fake fake{memory};
  FakeDriverTime time;
  FakeInterruptLines lines;
  VgpuMmioTransport mmio{fake.mmio()};
  std::vector<uint8_t> window = std::vector<uint8_t>(kWindow + 65536);
  Optional<VgpuDevice> device;
  Optional<VgpuResources> resources;
  Optional<VgpuContexts> contexts;
  Optional<VgpuBlobs> blobs;
  Optional<VgpuCapsets> capsets;
  Optional<VgpuGfxstream> stream;
  Host host{fake};
  explicit Rig(std::vector<uint8_t> caps = vk_capset(0x3000, 65536, 0x10000), uint64_t features = Fake::kVirgl | Fake::kBlob | Fake::kContextInit,
               bool with_window = true) {
    fake.offered |= features;
    if (!caps.empty()) fake.capsets.push_back({3, 0, caps});
    if (with_window) {
      fake.shm_base = (reinterpret_cast<uint64_t>(window.data()) + 65535) & ~uint64_t{65535};
      fake.shm_length = kWindow;
    }
  }
  bool start() {
    VgpuDevice::Settings s;
    s.allocator = &memory;
    s.time = &time;
    s.interrupts = &lines;
    device.emplace(mmio, s);
    if (mmio.probe() != VgpuMmioTransport::Probe::Ok || !device.value().start()) return false;
    resources.emplace(device.value().control(), memory, &device.value().resource_ids());
    contexts.emplace(device.value(), memory);
    blobs.emplace(device.value(), resources.value(), contexts.value(), memory);
    capsets.emplace(device.value(), memory);
    stream.emplace(device.value(), capsets.value(), contexts.value(), blobs.value(), fake.mapper(), memory);
    return blobs.value().initialize();
  }
  VgpuGfxstream& s() { return stream.value(); }
};

bool clean(Rig& rig) {
  bool ok = true;
  for (const std::string& s : rig.fake.violations()) {
    printf("  device model: %s\n", s.c_str());
    ok = false;
  }
  for (const std::string& s : rig.host.violations()) {
    printf("  host model: %s\n", s.c_str());
    ok = false;
  }
  return ok;
}

void test_open() {
  {
    Rig rig;
    CHECK(rig.start());
    CHECK(rig.s().open(StringView("vk")) == S::Ok);
    CHECK(rig.s().buffer_size() == 65536 && rig.s().flush_interval() == 16384);
    CHECK(rig.host.creates() == 1 && rig.host.resource() == rig.s().resource());
    const auto contexts = rig.fake.contexts();
    CHECK(contexts.size() == 1);
    if (!contexts.empty()) CHECK(contexts.begin()->second.capset == 3);
    // The blob: 0x3000 + 65536 rounded up to 64 KiB.
    const std::vector<Fake::Submit> subs = rig.fake.submits();
    CHECK(!subs.empty() && subs[0].stream.size() == 8);
    if (!subs.empty()) CHECK(subs[0].stream == le({0x1001, rig.s().resource()}));
    CHECK(rig.fake.count(wire::kCmdResourceMapBlob) == 1);
    CHECK(rig.s().open(StringView("again")) == S::BadRequest);
    rig.s().close();
    CHECK(rig.fake.contexts().empty() && rig.fake.count(wire::kCmdResourceUnref) == 1);
    CHECK(clean(rig));
  }
  {
    Rig rig(vk_capset(0x3000, 65536, 0), Fake::kVirgl | Fake::kBlob);   // no CONTEXT_INIT
    CHECK(rig.start());
    CHECK(rig.s().open(StringView("vk")) == S::Unsupported);
  }
  {
    Rig rig(vk_capset(0x3000, 65536, 0), Fake::kVirgl | Fake::kBlob | Fake::kContextInit, false);   // no window
    CHECK(rig.start());
    CHECK(rig.s().open(StringView("vk")) == S::Unsupported);
  }
  {
    Rig rig{std::vector<uint8_t>()};   // no capset 3
    CHECK(rig.start());
    CHECK(rig.s().open(StringView("vk")) == S::Unsupported);
  }
  for (const std::vector<uint8_t>& bad : {vk_capset(0x2000, 65536, 0), vk_capset(0x3000, 65000, 0), vk_capset(0x3000, 0, 0),
                                          vk_capset(0x3000, 65536, 3000), std::vector<uint8_t>(16, 0)}) {
    Rig rig(bad);
    CHECK(rig.start());
    CHECK(rig.s().open(StringView("vk")) == S::BadHost);
    CHECK(rig.fake.count(wire::kCmdCtxCreate) == 0);
  }
  // The host's configuration must fit: buffer_size a power of two within the capset's, at least two chunks.
  const uint32_t configs[][2] = {{65536, 65536}, {131072, 16384}, {65536, 0}, {65535, 16384}, {65536, 24576}};
  for (const auto& c : configs) {
    Rig rig;
    rig.host.buffer_size = c[0];
    rig.host.flush_interval = c[1];
    CHECK(rig.start());
    CHECK(rig.s().open(StringView("vk")) == S::BadHost);
    CHECK(rig.fake.contexts().empty());
  }
  {
    Rig rig;
    rig.host.in_error = true;
    CHECK(rig.start());
    CHECK(rig.s().open(StringView("vk")) == S::Failed);
    CHECK(!rig.s().is_open() && rig.fake.contexts().empty());
  }
}

void test_small_transfers() {
  Rig rig;
  CHECK(rig.start());
  CHECK(rig.s().open(StringView("vk")) == S::Ok);
  std::vector<uint8_t> sent;
  // Ten writes of different sizes: chunks cycle (0, 16384, 32768, 49152, 0, ...), each one descriptor.
  for (uint32_t i = 0; i < 10; ++i) {
    std::vector<uint8_t> d(100 + i * 1000);
    for (size_t k = 0; k < d.size(); ++k) d[k] = static_cast<uint8_t>(i * 31 + k);
    CHECK(rig.s().write(ConstByteView(d.data(), d.size())) == S::Ok);
    sent.insert(sent.end(), d.begin(), d.end());
  }
  CHECK(rig.host.received() == sent);
  CHECK(rig.host.descriptors() == 10);
  // A full chunk is still a small transfer.
  std::vector<uint8_t> full(16384, 0x77);
  CHECK(rig.s().write(ConstByteView(full.data(), full.size())) == S::Ok && rig.host.descriptors() == 11 && rig.host.large_bytes() == 0);
  // Every doorbell is a CONTEXT_PING of the stream's resource on ring 0.
  for (const Fake::Submit& sub : rig.fake.submits()) CHECK(sub.ring == 0 && sub.stream.size() == 8);
  CHECK(rig.host.pings() == rig.s().pings() && rig.s().pings() > 0);
  CHECK(rig.s().write(ConstByteView()) == S::Ok);
  // A host that is RENDERING is not pinged.
  rig.host.state = wire::asg::kStateRendering;
  const uint8_t one[1] = {5};
  CHECK(rig.s().write(ConstByteView(one, 1)) == S::Ok);   // the ping after this write leaves the state RENDERING
  const uint32_t pings = rig.s().pings();
  CHECK(rig.s().write(ConstByteView(one, 1)) == S::Ok && rig.s().pings() == pings);
  CHECK(clean(rig));
}

void test_descriptor_limit_and_timeout() {
  Rig rig;
  CHECK(rig.start());
  CHECK(rig.s().open(StringView("vk")) == S::Ok);
  rig.host.consume = false;   // the host takes nothing: three descriptors (chunks - 1) fit, the fourth waits and times out
  const uint8_t d[4] = {1, 2, 3, 4};
  CHECK(rig.s().write(ConstByteView(d, 4)) == S::Ok);
  CHECK(rig.s().write(ConstByteView(d, 4)) == S::Ok);
  CHECK(rig.s().write(ConstByteView(d, 4)) == S::Ok);
  CHECK(rig.s().write(ConstByteView(d, 4)) == S::Timeout);
  rig.host.consume = true;
  CHECK(rig.s().write(ConstByteView(d, 4)) == S::Ok);
  CHECK(rig.host.received().size() == 16);
  // The host fails the stream: every operation ends with Failed.
  rig.host.in_error = true;
  CHECK(rig.s().write(ConstByteView(d, 4)) == S::Ok);   // (the ping after it brings the error)
  CHECK(rig.s().write(ConstByteView(d, 4)) == S::Failed);
  uint8_t out[4];
  CHECK(rig.s().read(ByteView(out, 4)) == S::Failed);
  rig.s().close();
  CHECK(rig.s().write(ConstByteView(d, 4)) == S::NotOpen);
  CHECK(clean(rig));
}

void test_large_transfers() {
  Rig rig;
  CHECK(rig.start());
  CHECK(rig.s().open(StringView("vk")) == S::Ok);
  const uint8_t small[3] = {1, 2, 3};
  CHECK(rig.s().write(ConstByteView(small, 3)) == S::Ok);
  // 100000 bytes: quarter pieces (16384) through the large ring, wrapping the 64 KiB buffer.
  std::vector<uint8_t> big(100000);
  for (size_t k = 0; k < big.size(); ++k) big[k] = static_cast<uint8_t>(k * 13 + 5);
  CHECK(rig.s().write(ConstByteView(big.data(), big.size())) == S::Ok);
  CHECK(rig.host.large_bytes() == 100000);
  std::vector<uint8_t> want(small, small + 3);
  want.insert(want.end(), big.begin(), big.end());
  CHECK(rig.host.received() == want);
  // transfer_mode is back to 1 and transfer_size was the whole transfer; a second one works too.
  CHECK(rig.s().write(ConstByteView(big.data(), 40000)) == S::Ok && rig.host.large_bytes() == 140000);
  CHECK(rig.s().write(ConstByteView(small, 3)) == S::Ok && rig.host.received().size() == 3 + 140000 + 3);
  // A host that stops consuming in the middle: Timeout, and transfer_mode is reset.
  rig.host.consume = false;
  CHECK(rig.s().write(ConstByteView(big.data(), big.size())) == S::Timeout);
  CHECK(clean(rig));
}

void test_replies() {
  Rig rig;
  CHECK(rig.start());
  CHECK(rig.s().open(StringView("vk")) == S::Ok);
  DmaArena memory;
  // renderControl with the checksum: rcCreateColorBuffer returns the handle.
  VgpuGfxChecksum v1;
  CHECK(v1.set_version(1));
  VgpuGfxGlEncoder e(memory);
  CHECK(e.begin(VgpuGfxApi::RenderControl, 10012) == R::Ok && e.scalar(64) == R::Ok && e.scalar(64) == R::Ok && e.scalar(0x1908) == R::Ok &&
        e.finish(v1) == R::Ok);
  std::vector<uint8_t> reply = le({42, reversed(4), 0});
  rig.host.reply(reply);
  VgpuGfxGlReply r;
  CHECK(rig.s().gl_call(e, v1, &r) == S::Ok);
  CHECK(r.return_value() == 42);
  CHECK(rig.host.received() == bytes(e.packet()));
  // A command without a reply does not read.
  CHECK(e.begin(VgpuGfxApi::Gles2, 2092) == R::Ok && e.finish(v1) == R::Ok);
  CHECK(rig.s().gl_call(e, v1, &r) == S::Ok);
  // A reply with a bad checksum kills the stream.
  CHECK(e.begin(VgpuGfxApi::RenderControl, 10000) == R::Ok && e.finish(v1) == R::Ok);
  rig.host.reply(le({4, reversed(4), 7}));
  CHECK(rig.s().gl_call(e, v1, &r) == S::BadHost);
  CHECK(rig.s().write(ConstByteView(reply.data(), 4)) == S::Failed);
  rig.s().close();
  // Vulkan: a reply larger than the buffer arrives in parts.
  CHECK(rig.s().open(StringView("vk")) == S::Ok);
  VgpuGfxVkEncoder vk(memory);
  CHECK(vk.begin(20000) == R::Ok && vk.optional(false) == R::Ok && vk.finish() == R::Ok);
  std::vector<uint8_t> big(70000);
  for (size_t k = 0; k < big.size(); ++k) big[k] = static_cast<uint8_t>(k ^ 0x5a);
  rig.host.reply(big);
  CHECK(rig.s().vk_call(vk, 70000) == S::Ok);
  CHECK(rig.s().reply_view().size() == 70000 && bytes(rig.s().reply_view()) == big);
  // No reply comes: Timeout.
  CHECK(rig.s().vk_call(vk, 4) == S::Timeout);
  CHECK(clean(rig));
}

}  // namespace

int main() {
  test_tables();
  test_checksum();
  test_gl_encoder();
  test_gl_reply();
  test_vk_encoder();
  test_open();
  test_small_transfers();
  test_descriptor_limit_and_timeout();
  test_large_transfers();
  test_replies();
  if (g_failed) {
    printf("VgpuGfxstreamTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("VgpuGfxstreamTest: all passed\n");
  return 0;
}
