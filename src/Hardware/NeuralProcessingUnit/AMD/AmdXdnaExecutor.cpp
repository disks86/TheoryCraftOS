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

#include "Hardware/NeuralProcessingUnit/AMD/AmdXdnaExecutor.hpp"
#include "Hardware/NeuralProcessingUnit/NpuMemory.hpp"
#include "Utility/AllocatedView.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware {

namespace {
constexpr uint32_t kColumns = 8;
constexpr uint32_t kCommandBytes = 4096;
constexpr uint32_t kTransaction = 3;      // what the instructions are (AIE2_EXEC_BUFFER_KERNEL_OP_TXN)
constexpr uint32_t kNotElf = 1;           // EXEC_NPU_TYPE_NON_ELF
constexpr uint32_t kArgumentWords = 5 + 2 * AmdXdnaExecutor::kMostArguments;

bool to_offset(uint32_t address, uint32_t base, uint32_t* offset) {
  if (address < base) [[unlikely]] return false;
  *offset = address - base;
  return true;
}
constexpr uint64_t round_up(uint64_t value, uint64_t unit) { return (value + unit - 1) / unit * unit; }
}  // namespace

AmdXdnaExecutor::AmdXdnaExecutor(AmdXdnaDevice& device, allocators::IAllocator& allocator, const IClock* clock)
    : device_(device), allocator_(allocator), clock_(clock), channel_(device.hw().bars(), clock) {}

AmdXdnaExecutor::~AmdXdnaExecutor() { stop(); }

void AmdXdnaExecutor::stop() {
  running_ = false;
  channel_.stop();
  if (has_context_ && device_.running() && device_.messages().destroy_context(context_) != AmdXdnaError::None) [[unlikely]] {
    memory_lost_ = true;
    heap_ = ArrayView<uint8_t>();
  }
  has_context_ = false;
  release_view(allocator_, heap_);
}

AmdXdnaError AmdXdnaExecutor::start(ArrayView<const ConstByteView> programs) {
  if (running_ || has_context_ || memory_lost_ || !device_.running()) [[unlikely]] return AmdXdnaError::BadState;
  const AmdXdnaModel model = device_.hw().layout().model;
  if ((model != AmdXdnaModel::Npu4 && model != AmdXdnaModel::Npu5 && model != AmdXdnaModel::Npu6) || device_.total_columns() != kColumns) return AmdXdnaError::Unsupported;
  if (programs.empty() || programs.size() > kMostPrograms) [[unlikely]] return AmdXdnaError::BadArgument;
  uint64_t size = 0;
  for (const ConstByteView p : programs) {
    if (p.empty() || p.size() > kHeapSize) [[unlikely]] return AmdXdnaError::BadArgument;
    size += round_up(p.size(), kPdiAlignment);
  }
  if (size + kCommandBytes + kMostInstructions > kHeapSize) [[unlikely]] return AmdXdnaError::BadArgument;
  command_offset_ = size, instructions_offset_ = size + kCommandBytes;
  // The firmware maps the heap as one piece; Linux gives it one aligned to its size.
  heap_ = allocate_device_view<uint8_t>(allocator_, kHeapSize, kHeapSize);
  if (heap_.empty()) [[unlikely]] return AmdXdnaError::NoMemory;
  failed_step_ = "create context";
  AmdXdnaContextRequest request;
  request.num_col = kColumns;
  AmdXdnaContext context;
  AmdXdnaError e = device_.messages().create_context(request, &context);
  if (e == AmdXdnaError::None) {
    context_ = context.id, has_context_ = true;
    failed_step_ = "open channel";
    e = open_channel(context);
  }
  if (e == AmdXdnaError::None) {
    failed_step_ = "map heap";
    e = device_.messages().map_host_buffer(context_, npu_bus_address(heap_.data()), kHeapSize, kHeapSize, false);
  }
  if (e == AmdXdnaError::DeviceStatus) last_status_ = device_.messages().last_status();
  if (e == AmdXdnaError::None) {
    failed_step_ = "configure programs";
    e = configure(programs);
  }
  if (e != AmdXdnaError::None) [[unlikely]] {
    stop();
    return e;
  }
  failed_step_ = "";
  programs_ = static_cast<uint32_t>(programs.size());
  running_ = true;
  return AmdXdnaError::None;
}

AmdXdnaError AmdXdnaExecutor::open_channel(const AmdXdnaContext& context) {
  const AmdXdnaLayout& layout = device_.hw().layout();
  const AmdXdnaQueueInfo &to = context.x2i[0], &from = context.i2x[0];
  AmdXdnaChannelConfig c;
  c.ring_bar = layout.sram_bar, c.reg_bar = layout.mbox_bar;
  c.x2i.size = to.buf_size, c.i2x.size = from.buf_size;
  if (!to_offset(to.head_addr, layout.mbox_dev_addr, &c.x2i.head_reg) || !to_offset(to.tail_addr, layout.mbox_dev_addr, &c.x2i.tail_reg) ||
      !to_offset(to.buf_addr, layout.sram_dev_addr, &c.x2i.start) || !to_offset(from.head_addr, layout.mbox_dev_addr, &c.i2x.head_reg) ||
      !to_offset(from.tail_addr, layout.mbox_dev_addr, &c.i2x.tail_reg) || !to_offset(from.buf_addr, layout.sram_dev_addr, &c.i2x.start) ||
      c.i2x.head_reg > UINT32_MAX - 4) [[unlikely]]
    return AmdXdnaError::BadChannel;
  c.has_irq_reg = true, c.irq_reg = c.i2x.head_reg + 4;
  c.msix = context.msix;
  return channel_.start(c);
}

AmdXdnaError AmdXdnaExecutor::configure(ArrayView<const ConstByteView> programs) {
  uint8_t request[4 + 4 * kMostPrograms] = {}, response[4] = {};
  ByteWriter w{ByteView(request)};
  w.le32(static_cast<uint32_t>(programs.size()));
  uint64_t at = 0;
  for (const ConstByteView p : programs) {
    const ByteView place = heap_.subview(at, p.size());
    if (!place.copy_from(p)) [[unlikely]] return AmdXdnaError::BadArgument;
    npu_flush_cache(place);
    w.le32(static_cast<uint32_t>((kHeapAddress + at) / kPdiAlignment));  // (and function 0 in the bits above)
    at += round_up(p.size(), kPdiAlignment);
  }
  const AmdXdnaError e = channel_.call(static_cast<uint32_t>(AmdXdnaOpcode::ConfigureUnits), ConstByteView(request), ByteView(response));
  if (e != AmdXdnaError::None) [[unlikely]] return e;
  last_status_ = ByteReader(ConstByteView(response)).le32();
  return last_status_ == 0 ? AmdXdnaError::None : AmdXdnaError::DeviceStatus;
}

AmdXdnaError AmdXdnaExecutor::run(uint32_t program, ConstByteView instructions, ArrayView<const uint64_t> arguments) {
  if (!running_) [[unlikely]] return AmdXdnaError::BadState;
  if (program >= programs_ || instructions.empty() || instructions.size() % 4 != 0 || instructions.size() > kMostInstructions || arguments.size() > kMostArguments) [[unlikely]]
    return AmdXdnaError::BadArgument;
  const uint64_t start = clock_ ? clock_->now_us() : 0;
  const AmdXdnaError e = execute(program, instructions, arguments);
  if (clock_) __atomic_fetch_add(&busy_us_, clock_->now_us() - start, __ATOMIC_RELAXED);
  if (e != AmdXdnaError::None) [[unlikely]] {
    failed_step_ = "run";
    stop();
  }
  return e;
}

AmdXdnaError AmdXdnaExecutor::execute(uint32_t program, ConstByteView instructions, ArrayView<const uint64_t> arguments) {
  const ByteView code = heap_.subview(instructions_offset_, instructions.size());
  if (!code.copy_from(instructions)) [[unlikely]] return AmdXdnaError::BadArgument;
  npu_flush_cache(code);
  // A command list with one command. Firmware with the "NPU command" feature has a longer form of the entry (cmd_chain_slot_npu) and of the message.
  const bool npu_command = device_.has_feature(AmdXdnaFeature::NpuCommand);
  const ByteView command = heap_.subview(command_offset_, kCommandBytes);
  ByteWriter w(command);
  if (npu_command) {
    w.le32(kNotElf);
    w.zeros(3 * 8 + 4 * 4);  // instruction, save and restore buffers, their sizes and the property count: for other types
  }
  w.le32(program);
  w.le32(kArgumentWords);
  w.le64(kTransaction);
  w.le64(kHeapAddress + instructions_offset_);
  w.le32(static_cast<uint32_t>(instructions.size() / 4));
  for (uint32_t i = 0; i < kMostArguments; ++i) w.le64(i < arguments.size() ? arguments[i] : 0);
  const uint32_t length = static_cast<uint32_t>(w.position());
  npu_flush_cache(command.first(length));

  uint8_t request[24] = {}, response[12] = {};
  ByteWriter m{ByteView(request)};
  if (npu_command) m.zeros(8);
  m.le64(kHeapAddress + command_offset_);
  m.le32(length);
  m.le32(1);
  const AmdXdnaError e = channel_.call(static_cast<uint32_t>(npu_command ? AmdXdnaOpcode::ExecuteNpuList : AmdXdnaOpcode::ExecuteList), ConstByteView(request), ByteView(response));
  if (e != AmdXdnaError::None) [[unlikely]] return e;
  ByteReader r{ConstByteView(response)};
  const uint32_t status = r.le32();
  r.skip(4);  // which command failed: there is one
  const uint32_t command_status = r.le32();
  if (status == 0) return AmdXdnaError::None;
  last_status_ = command_status ? command_status : status;
  return AmdXdnaError::DeviceStatus;
}

}  // namespace hardware
