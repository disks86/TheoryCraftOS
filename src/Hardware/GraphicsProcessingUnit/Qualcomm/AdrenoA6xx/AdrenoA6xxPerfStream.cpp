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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxPerfStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxFile.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::adreno_a6xx {

using adreno_cs::uapi::Err;

namespace {

constexpr uint32_t kCounterStride = 2;            // 64-bit counters: low, high
constexpr uint64_t kNameBytes = 16;
constexpr uint64_t kNrCountablesOffset = 16;      // drm_msm_perfcntr_group::nr_countables
constexpr uint64_t kMaxReadWaitUs = 1'000'000;    // a blocked reader looks again at least this often

// The kernel's groups: the table's, without RBBM; CP and SP without their counter 0 (the header says why).
struct KernelGroups {
  PerfKernelGroup group[perfcntr::kKernelGroups] = {};
};
constexpr KernelGroups kernel_groups() {
  KernelGroups out;
  uint32_t n = 0;
  for (uint32_t i = 0; i < kPerfGroupCount; ++i) {
    const perf::GroupId id = static_cast<perf::GroupId>(i);
    if (id == perf::GroupId::Rbbm) continue;
    const bool reserved_zero = id == perf::GroupId::Cp || id == perf::GroupId::Sp;
    out.group[n].id = id;
    out.group[n].first = reserved_zero ? 1 : 0;
    out.group[n].count = static_cast<uint8_t>(perf::kGroups[i].counters - (reserved_zero ? 1 : 0));
    ++n;
  }
  return out;
}
constexpr KernelGroups kKernelGroupTable = kernel_groups();
static_assert(kKernelGroupTable.group[0].id == perf::GroupId::Cp && kKernelGroupTable.group[0].count == 13, "CP offers counters 1-13");

uint64_t period_us(uint64_t period_ns) {
  const uint64_t us = period_ns / 1000 + (period_ns % 1000 != 0);
  return us == 0 ? 1 : us;
}

// Little-endian stores into the FIFO, byte by byte through the mask (the FIFO is a power of two; a value may cross its end).
void fifo_put(ByteView fifo, uint64_t* head, uint64_t value, uint32_t bytes) {
  const uint64_t mask = fifo.size() - 1;
  for (uint32_t i = 0; i < bytes; ++i) fifo[(*head + i) & mask] = static_cast<uint8_t>(value >> (8 * i));
  *head = (*head + bytes) & mask;
}

}  // namespace

const PerfKernelGroup* perf_kernel_group(uint32_t index) {
  return index < perfcntr::kKernelGroups ? &kKernelGroupTable.group[index] : nullptr;
}

Optional<uint32_t> perf_kernel_group_by_name(ArrayView<const char> name) {
  uint64_t length = 0;
  while (length < name.size() && length < kNameBytes && name[length] != 0) ++length;
  const StringView wanted(name.data(), length);
  for (uint32_t i = 0; i < perfcntr::kKernelGroups; ++i) {
    if (StringView(perf::kGroups[static_cast<uint32_t>(kKernelGroupTable.group[i].id)].name).equals(wanted)) return i;
  }
  return {};
}

AdrenoA6xxPerfcntrs::AdrenoA6xxPerfcntrs(allocators::IAllocator& allocator, IAdrenoA6xxPerfDevice& device)
    : allocator_(allocator), device_(device), reservations_(allocator) {}

AdrenoA6xxPerfcntrs::~AdrenoA6xxPerfcntrs() {
  UniquePointer<Stream> stream;
  {
    kernel::ScopedMutex guard(mutex_);
    stream = static_cast<UniquePointer<Stream>&&>(stream_);
    __atomic_store_n(&stream_open_, false, __ATOMIC_RELEASE);
  }
  end_stream(stream);
}

uint32_t AdrenoA6xxPerfcntrs::available_locked(uint32_t group, bool stream) const {
  const uint32_t count = kKernelGroupTable.group[group].count;
  if (!stream) return count - (stream_ ? stream_->counters[group] : 0u);
  uint32_t reserved = 0;
  for (const Reservation& r : reservations_) reserved = r.counters[group] > reserved ? r.counters[group] : reserved;
  return count - reserved;
}

Err AdrenoA6xxPerfcntrs::configure(uint32_t context_id, ConstByteView args, bool perfmon_capable, IAdrenoA6xxUserMemory& user, IAdrenoA6xxSync* sync,
                                   int32_t* value) {
  *value = 0;
  const Optional<adreno_cs::uapi::PerfcntrConfig> parsed = adreno_cs::uapi::parse_perfcntr_config(args);
  if (!parsed) [[unlikely]] return Err::Inval;
  const adreno_cs::uapi::PerfcntrConfig& c = *parsed;
  const bool streaming = (c.flags & perfcntr::kFlagStream) != 0;
  // Checks that need neither the lock nor user memory.
  if ((c.flags & ~(perfcntr::kFlagStream | perfcntr::kFlagUpdate)) != 0) [[unlikely]] return Err::Inval;
  if (c.nr_groups != 0 && c.group_stride == 0) [[unlikely]] return Err::Inval;
  if (c.nr_groups > perfcntr::kKernelGroups) [[unlikely]] return Err::Inval;
  if (c.nr_groups != 0 && c.groups == 0) [[unlikely]] return Err::Inval;
  if (streaming) {
    if (!perfmon_capable) [[unlikely]] return Err::Perm;
    if (c.nr_groups == 0 || c.period_ns == 0 || c.bufsz_shift > perfcntr::kMaxBufferShift) [[unlikely]] return Err::Inval;
  } else if (c.period_ns != 0 || c.bufsz_shift != 0) [[unlikely]] {
    return Err::Inval;
  }

  Reservation reservation;
  reservation.context_id = context_id;
  UniquePointer<Stream> pending;
  if (streaming) {
    pending = UniquePointer<Stream>::make(allocator_, allocator_, *this);
    if (!pending || !pending->order.reserve(c.nr_groups)) [[unlikely]] return Err::NoMem;
    pending->period_ns = c.period_ns;
  }

  // Everything that touches the shared state, under the lock; the device is asked to program the selects after it (lock order: the device's first).
  const Err result = [&]() -> Err {
    kernel::ScopedMutex guard(mutex_);
    if (streaming && stream_) [[unlikely]] return Err::Busy;
    uint64_t sample_bytes = perfcntr::kSampleHeaderBytes;
    bool seen[perfcntr::kKernelGroups] = {};
    Err deferred = Err::Ok;
    const uint64_t copy = c.group_stride < perfcntr::kGroupBytes ? c.group_stride : perfcntr::kGroupBytes;
    for (uint32_t i = 0; i < c.nr_groups; ++i) {
      const uint64_t offset = uint64_t{i} * c.group_stride;
      if (offset > UINT64_MAX - c.groups) [[unlikely]] return Err::Fault;
      const uint64_t address = c.groups + offset;
      uint8_t raw[perfcntr::kGroupBytes] = {};
      if (!user.read(address, ByteView(raw, copy))) [[unlikely]] return Err::Fault;
      const Optional<adreno_cs::uapi::PerfcntrGroup> group = adreno_cs::uapi::parse_perfcntr_group(ConstByteView(raw, sizeof(raw)));
      if (!group) [[unlikely]] return Err::Inval;
      const adreno_cs::uapi::PerfcntrGroup& g = *group;
      if (g.pad != 0) [[unlikely]] return Err::Inval;
      const Optional<uint32_t> index = perf_kernel_group_by_name(ArrayView<const char>(g.name, sizeof(g.name)));
      if (!index) [[unlikely]] return Err::Inval;
      const uint32_t idx = *index;
      if (seen[idx]) [[unlikely]] return Err::Inval;
      if (g.nr_countables > kKernelGroupTable.group[idx].count) [[unlikely]] return Err::Inval;
      if (streaming ? (g.nr_countables != 0 && g.countables == 0) : g.countables != 0) [[unlikely]] return Err::Inval;
      const uint32_t available = available_locked(idx, streaming);
      if (g.nr_countables > available) [[unlikely]] {
        // Reported once every group was looked at, so that UPDATE answers for all of them.
        deferred = Err::TooBig;
        if (c.flags & perfcntr::kFlagUpdate) {
          ByteWriter patch(ByteView(raw, sizeof(raw)).subview(kNrCountablesOffset, 4));
          patch.le32(available);
          if (!user.write(address, ConstByteView(raw, copy))) [[unlikely]] return Err::Fault;
        }
      }
      seen[idx] = true;
      reservation.counters[idx] = static_cast<uint8_t>(g.nr_countables);
      if (streaming) {
        uint8_t bytes[4 * 24] = {};   // the largest group (SP) has 23 kernel counters
        const uint64_t length = uint64_t{g.nr_countables} * 4;
        if (length > sizeof(bytes)) [[unlikely]] return Err::Inval;
        if (length != 0 && !user.read(g.countables, ByteView(bytes, length))) [[unlikely]] return Err::Fault;
        ByteReader in(ConstByteView(bytes, length));
        for (uint32_t k = 0; k < g.nr_countables; ++k) {
          if (!pending->countables.push_back(in.le32())) [[unlikely]] return Err::NoMem;
        }
        if (!pending->order.push_back(static_cast<uint8_t>(idx))) [[unlikely]] return Err::NoMem;
        pending->counters[idx] = static_cast<uint8_t>(g.nr_countables);
        sample_bytes += length * 2;   // 64 bits per countable
      }
    }
    if (deferred != Err::Ok) [[unlikely]] return deferred;

    if (!streaming) {
      for (Reservation& r : reservations_) {
        if (r.context_id == context_id) {
          r = reservation;
          return Err::Ok;
        }
      }
      if (!reservations_.push_back(reservation)) [[unlikely]] return Err::NoMem;
      return Err::Ok;
    }

    // A buffer must hold one period's sample with a byte to spare (a full FIFO is one byte short of its size).
    const uint64_t fifo_bytes = uint64_t{1} << c.bufsz_shift;
    if (fifo_bytes <= sample_bytes) [[unlikely]] return Err::Inval;
    if (!pending->fifo.put_zeros(fifo_bytes)) [[unlikely]] return Err::NoMem;
    pending->period_bytes = sample_bytes;
    pending->id = next_stream_id_;
    if (sync == nullptr) [[unlikely]] return msm_errno::kMFile;
    int32_t fd = -1;
    const Err opened = sync->open_perf_stream(*this, pending->id, &fd);
    if (opened != Err::Ok) [[unlikely]] return opened;
    ++next_stream_id_;
    pending->sel_fence = ++sel_seqno_;
    pending->next_due_us = device_.perf_time().now_us() + period_us(pending->period_ns);
    stream_ = static_cast<UniquePointer<Stream>&&>(pending);
    __atomic_store_n(&stream_open_, true, __ATOMIC_RELEASE);
    // The sampling thread waits a period before it first asks the device, so it may start under the lock.
    stream_->thread = kernel::spawn(&AdrenoA6xxPerfcntrs::thread_main, stream_.get(), "adreno-a6xx-perf");
    *value = fd;
    return Err::Ok;
  }();
  if (result == Err::Ok && streaming) device_.perf_reprogram();
  return result;
}


void AdrenoA6xxPerfcntrs::release_file(uint32_t context_id) {
  kernel::ScopedMutex guard(mutex_);
  for (uint64_t i = 0; i < reservations_.count(); ++i) {
    if (reservations_[i].context_id == context_id) {
      (void)reservations_.remove_at(i);
      return;
    }
  }
}

// ------------------------------------------------------------------------------------------------------------------------------- the stream

void AdrenoA6xxPerfcntrs::end_stream(UniquePointer<Stream>& stream) {
  if (!stream) return;
  // Without the lock: the thread may be waiting for the device's lock, whose holder may be waiting for this one.
  stream->stop.set();
  if (stream->thread != nullptr) (void)kernel::join(stream->thread, 0);
  stream->thread = nullptr;
  stream->readable.notify_all();
  stream.reset();
}

void AdrenoA6xxPerfcntrs::stream_release(uint64_t id) {
  UniquePointer<Stream> stream;
  {
    kernel::ScopedMutex guard(mutex_);
    if (!stream_ || stream_->id != id) [[unlikely]] return;
    stream = static_cast<UniquePointer<Stream>&&>(stream_);
    __atomic_store_n(&stream_open_, false, __ATOMIC_RELEASE);
    // A select programming still in the ring must not match any later stream.
    ++sel_seqno_;
  }
  end_stream(stream);
}

void AdrenoA6xxPerfcntrs::thread_main(void* context) {
  // The thread's own stream: it outlives the thread (end_stream joins before freeing it). The period and the first due time were set before
  // the thread was started and do not change.
  Stream* stream = static_cast<Stream*>(context);
  AdrenoA6xxPerfcntrs& self = stream->owner;
  driver::ITimeSource& time = self.device_.perf_time();
  const uint64_t period = period_us(stream->period_ns);
  uint64_t due = stream->next_due_us;
  for (;;) {
    const uint64_t now = time.now_us();
    if (stream->stop.wait(due > now ? due - now : 1)) return;
    self.device_.perf_sample();
    // As a periodic timer that is late: the missed periods are skipped, not caught up.
    const uint64_t after = time.now_us();
    due += period;
    if (due <= after) due = after + period;
  }
}

void AdrenoA6xxPerfcntrs::pump_polled() {
  {
    kernel::ScopedMutex guard(mutex_);
    if (!stream_ || stream_->thread != nullptr) return;
    const uint64_t now = device_.perf_time().now_us();
    if (now < stream_->next_due_us) return;
    stream_->next_due_us = now + period_us(stream_->period_ns);
  }
  device_.perf_sample();
}

uint64_t AdrenoA6xxPerfcntrs::fifo_count_locked() const {
  return (stream_->head - stream_->tail) & (stream_->fifo.size() - 1);
}

Err AdrenoA6xxPerfcntrs::stream_read(uint64_t id, ByteView out, bool nonblock, uint64_t* bytes) {
  *bytes = 0;
  for (;;) {
    pump_polled();
    uint64_t wait_us = 0;
    {
      kernel::ScopedMutex guard(mutex_);
      if (!stream_ || stream_->id != id) [[unlikely]] return Err::Inval;
      Stream& s = *stream_;
      const uint64_t count = fifo_count_locked();
      if (count != 0) {
        // One contiguous run, from the tail to the data's end or the FIFO's end (as Linux's read).
        const uint64_t to_end = s.fifo.size() - s.tail;
        uint64_t n = count < to_end ? count : to_end;
        n = n < out.size() ? n : out.size();
        if (n == 0) return perfcntr::kAgain;
        (void)out.copy_from(s.fifo.view().subview(s.tail, n));
        s.tail = (s.tail + n) & (s.fifo.size() - 1);
        *bytes = n;
        return Err::Ok;
      }
      if (nonblock) return perfcntr::kAgain;
      const uint64_t period = period_us(s.period_ns);
      wait_us = period < kMaxReadWaitUs ? period : kMaxReadWaitUs;
      if (s.thread != nullptr) {
        // Woken by the next sample (or the period passing: a lost wake-up costs one period, never the read).
        (void)s.readable.wait(mutex_, wait_us);
        continue;
      }
    }
    // Polled: wait for the next sample to be due.
    device_.perf_time().delay_us(wait_us);
  }
}

bool AdrenoA6xxPerfcntrs::stream_readable(uint64_t id) {
  pump_polled();
  kernel::ScopedMutex guard(mutex_);
  return stream_ && stream_->id == id && fifo_count_locked() != 0;
}

// ------------------------------------------------------------------------------------------------------------------------------- the device

bool AdrenoA6xxPerfcntrs::emit_selects_locked(List<uint32_t>& out, uint64_t fence_address) {
  kernel::ScopedMutex guard(mutex_);
  if (!stream_) return false;
  Stream& s = *stream_;
  s.sel_fence = ++sel_seqno_;
  s.seqno = 0;
  const uint64_t start = out.count();
  adreno_cs::StreamWriter writer(adreno_cs::Generation::A6xx, out);
  uint64_t at = 0;
  for (const uint8_t group : s.order) {
    const PerfKernelGroup& kg = kKernelGroupTable.group[group];
    const uint32_t n = s.counters[group];
    if (n == 0) continue;
    // The stream's counters are the group's last n (user space allocates from the first).
    const uint32_t base = kg.first + kg.count - n;
    writer.write_registers(perf::kGroups[static_cast<uint32_t>(kg.id)].select_reg + base, s.countables.view().subview(at, n));
    at += n;
  }
  writer.packet(adreno_cs::op::kCpMemWrite, {static_cast<uint32_t>(fence_address), static_cast<uint32_t>(fence_address >> 32), s.sel_fence});
  if (!writer.ok()) [[unlikely]] {
    while (out.count() > start) (void)out.remove_at(out.count() - 1);
    return false;
  }
  return true;
}

void AdrenoA6xxPerfcntrs::power_lost_locked() {
  kernel::ScopedMutex guard(mutex_);
  if (!stream_) return;
  stream_->sel_fence = ++sel_seqno_;
  stream_->seqno = 0;
}

void AdrenoA6xxPerfcntrs::sample_locked(driver::IRegisterSpace& gpu, uint64_t timestamp, uint32_t fence) {
  kernel::ScopedMutex guard(mutex_);
  if (!stream_) return;
  Stream& s = *stream_;
  // The CP has not run the select programming yet: what the counters hold is not what was asked for.
  if (fence != s.sel_fence) return;
  const uint64_t space = s.fifo.size() - 1 - fifo_count_locked();
  if (s.period_bytes > space) {
    // The reader fell behind: this period is lost, which the next sample's sequence number 0 tells.
    s.seqno = 0;
    return;
  }
  ByteView fifo = s.fifo.writable_view();
  uint64_t head = s.head;
  fifo_put(fifo, &head, timestamp, 8);
  fifo_put(fifo, &head, s.seqno++, 4);
  fifo_put(fifo, &head, 0, 4);
  for (const uint8_t group : s.order) {
    const PerfKernelGroup& kg = kKernelGroupTable.group[group];
    const uint32_t n = s.counters[group];
    const uint32_t base = kg.first + kg.count - n;
    const uint32_t counter0 = perf::kGroups[static_cast<uint32_t>(kg.id)].counter_reg;
    for (uint32_t j = 0; j < n; ++j) {
      const uint64_t low = uint64_t{counter0 + (base + j) * kCounterStride} * 4;
      const uint64_t value = (gpu.read(low, 4) & 0xffffffffu) | (gpu.read(low + 4, 4) & 0xffffffffu) << 32;
      fifo_put(fifo, &head, value, 8);
    }
  }
  s.head = head;
  s.readable.notify_all();
}

uint32_t AdrenoA6xxPerfcntrs::stream_counters(uint32_t kernel_group) const {
  kernel::ScopedMutex guard(mutex_);
  return stream_ && kernel_group < perfcntr::kKernelGroups ? stream_->counters[kernel_group] : 0u;
}

uint32_t AdrenoA6xxPerfcntrs::reserved_counters(uint32_t kernel_group) const {
  kernel::ScopedMutex guard(mutex_);
  if (kernel_group >= perfcntr::kKernelGroups) [[unlikely]] return 0;
  uint32_t reserved = 0;
  for (const Reservation& r : reservations_) reserved = r.counters[kernel_group] > reserved ? r.counters[kernel_group] : reserved;
  return reserved;
}

uint32_t AdrenoA6xxPerfcntrs::sequence() const {
  kernel::ScopedMutex guard(mutex_);
  return stream_ ? stream_->seqno : 0u;
}

uint64_t AdrenoA6xxPerfcntrs::stream_id() const {
  kernel::ScopedMutex guard(mutex_);
  return stream_ ? stream_->id : 0u;
}

}  // namespace hardware::adreno_a6xx
