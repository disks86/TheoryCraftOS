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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreKfdSmi.hpp"

namespace hardware::amd_core {

namespace k = uapi::kfd;
using namespace uapi_err;

namespace {

constexpr uint32_t kLineMax = k::kKfdSmiEventMsgSize - 1;   // the terminating NUL of the reference's buffer is not sent

// Builds one event line, cutting it at kLineMax bytes.
class LineText {
 public:
  explicit LineText(KfdSmiLine& line) : line_(line) { line_.length = 0; }

  void ch(char c) {
    if (line_.length < kLineMax) line_.text[line_.length++] = c;
  }
  // %s: up to `limit` characters, stopping at a NUL.
  void str(StringView s, uint32_t limit) {
    uint32_t n = 0;
    for (const char c : s) {
      if (c == '\0' || n == limit) break;
      ch(c);
      ++n;
    }
  }
  // %x, %lx, %llx
  void hex(uint64_t value) {
    char digits[16];
    uint32_t n = 0;
    do {
      const uint32_t d = static_cast<uint32_t>(value & 0xF);
      digits[n++] = static_cast<char>(d < 10 ? '0' + d : 'a' + d - 10);
      value >>= 4;
    } while (value != 0);
    while (n != 0) ch(digits[--n]);
  }
  // %u of the magnitude
  void unsigned_decimal(uint64_t value) {
    char digits[20];
    uint32_t n = 0;
    do {
      digits[n++] = static_cast<char>('0' + value % 10);
      value /= 10;
    } while (value != 0);
    while (n != 0) ch(digits[--n]);
  }
  // %d, %lld
  void decimal(int64_t value) {
    // The magnitude in unsigned arithmetic, so INT64_MIN does not overflow.
    const uint64_t magnitude = value < 0 ? 0 - static_cast<uint64_t>(value) : static_cast<uint64_t>(value);
    if (value < 0) ch('-');
    unsigned_decimal(magnitude);
  }

 private:
  KfdSmiLine& line_;
};

// "<event> "
LineText begin(KfdSmiLine& line, uint32_t event) {
  LineText t(line);
  t.hex(event);
  t.ch(' ');
  return t;
}

// "<ns> -<pid> "
void time_and_pid(LineText& t, int64_t ns, int32_t pid) {
  t.decimal(ns);
  t.ch(' ');
  t.ch('-');
  t.decimal(pid);
  t.ch(' ');
}

// "@<address>(<size>) " with the size in hexadecimal (%lx) or the node (%x): both print the same way.
void at(LineText& t, uint64_t address, uint64_t in_parentheses) {
  t.ch('@');
  t.hex(address);
  t.ch('(');
  t.hex(in_parentheses);
  t.ch(')');
  t.ch(' ');
}

// The line's characters as bytes: char and uint8_t have the same size and alignment 1, and the view lives no longer than the line.
ConstByteView bytes_of(const KfdSmiLine& line) {
  return ConstByteView(reinterpret_cast<const uint8_t*>(line.text), line.length);
}

}  // namespace

// --- lines (KFD_EVENT_FMT_*) ---------------------------------------------------------------------------------------------------------

KfdSmiLine kfd_smi_line_gpu_reset(bool post_reset, uint32_t reset_seq_num, StringView cause) {
  KfdSmiLine line;
  LineText t = begin(line, post_reset ? k::kfd_smi_event::kKfdSmiEventGpuPostReset : k::kfd_smi_event::kKfdSmiEventGpuPreReset);
  t.hex(reset_seq_num);   // "%x %s\n"
  t.ch(' ');
  t.str(cause, kKfdSmiResetCauseChars);
  t.ch('\n');
  return line;
}

KfdSmiLine kfd_smi_line_thermal_throttle(uint64_t bitmask, uint64_t counter) {
  KfdSmiLine line;
  LineText t = begin(line, k::kfd_smi_event::kKfdSmiEventThermalThrottle);
  t.hex(bitmask);   // "%llx:%llx\n"
  t.ch(':');
  t.hex(counter);
  t.ch('\n');
  return line;
}

KfdSmiLine kfd_smi_line_vm_fault(uint32_t pid, StringView task_name) {
  KfdSmiLine line;
  LineText t = begin(line, k::kfd_smi_event::kKfdSmiEventVmfault);
  t.hex(pid);   // "%x:%s\n"
  t.ch(':');
  t.str(task_name, kKfdSmiTaskNameChars);
  t.ch('\n');
  return line;
}

KfdSmiLine kfd_smi_line_page_fault_start(int64_t ns, int32_t pid, uint64_t address, uint32_t node, bool write_fault) {
  KfdSmiLine line;
  LineText t = begin(line, k::kfd_smi_event::kKfdSmiEventPageFaultStart);
  time_and_pid(t, ns, pid);   // "%lld -%d @%lx(%x) %c\n"
  at(t, address, node);
  t.ch(write_fault ? 'W' : 'R');
  t.ch('\n');
  return line;
}

KfdSmiLine kfd_smi_line_page_fault_end(int64_t ns, int32_t pid, uint64_t address, uint32_t node, bool migrated) {
  KfdSmiLine line;
  LineText t = begin(line, k::kfd_smi_event::kKfdSmiEventPageFaultEnd);
  time_and_pid(t, ns, pid);   // "%lld -%d @%lx(%x) %c\n"
  at(t, address, node);
  t.ch(migrated ? 'M' : 'U');
  t.ch('\n');
  return line;
}

KfdSmiLine kfd_smi_line_migrate_start(int64_t ns, int32_t pid, uint64_t start, uint64_t end, uint32_t from, uint32_t to,
                                      uint32_t prefetch_loc, uint32_t preferred_loc, uint32_t trigger) {
  KfdSmiLine line;
  LineText t = begin(line, k::kfd_smi_event::kKfdSmiEventMigrateStart);
  time_and_pid(t, ns, pid);   // "%lld -%d @%lx(%lx) %x->%x %x:%x %d\n"
  at(t, start, end - start);
  t.hex(from);
  t.ch('-');
  t.ch('>');
  t.hex(to);
  t.ch(' ');
  t.hex(prefetch_loc);
  t.ch(':');
  t.hex(preferred_loc);
  t.ch(' ');
  t.decimal(static_cast<int32_t>(trigger));
  t.ch('\n');
  return line;
}

KfdSmiLine kfd_smi_line_migrate_end(int64_t ns, int32_t pid, uint64_t start, uint64_t end, uint32_t from, uint32_t to,
                                    uint32_t trigger, int32_t error_code) {
  KfdSmiLine line;
  LineText t = begin(line, k::kfd_smi_event::kKfdSmiEventMigrateEnd);
  time_and_pid(t, ns, pid);   // "%lld -%d @%lx(%lx) %x->%x %d %d\n"
  at(t, start, end - start);
  t.hex(from);
  t.ch('-');
  t.ch('>');
  t.hex(to);
  t.ch(' ');
  t.decimal(static_cast<int32_t>(trigger));
  t.ch(' ');
  t.decimal(error_code);
  t.ch('\n');
  return line;
}

KfdSmiLine kfd_smi_line_queue_eviction(int64_t ns, int32_t pid, uint32_t node, uint32_t trigger) {
  KfdSmiLine line;
  LineText t = begin(line, k::kfd_smi_event::kKfdSmiEventQueueEviction);
  time_and_pid(t, ns, pid);   // "%lld -%d %x %d\n"
  t.hex(node);
  t.ch(' ');
  t.decimal(static_cast<int32_t>(trigger));
  t.ch('\n');
  return line;
}

KfdSmiLine kfd_smi_line_queue_restore(int64_t ns, int32_t pid, uint32_t node, bool rescheduled) {
  KfdSmiLine line;
  LineText t = begin(line, k::kfd_smi_event::kKfdSmiEventQueueRestore);
  time_and_pid(t, ns, pid);   // "%lld -%d %x %c\n"
  t.hex(node);
  t.ch(' ');
  t.ch(rescheduled ? 'R' : '0');
  t.ch('\n');
  return line;
}

KfdSmiLine kfd_smi_line_unmap_from_gpu(int64_t ns, int32_t pid, uint64_t address, uint64_t last, uint32_t node, uint32_t trigger) {
  KfdSmiLine line;
  LineText t = begin(line, k::kfd_smi_event::kKfdSmiEventUnmapFromGpu);
  time_and_pid(t, ns, pid);   // "%lld -%d @%lx(%lx) %x %d\n"
  at(t, address, last - address + 1);
  t.hex(node);
  t.ch(' ');
  t.decimal(static_cast<int32_t>(trigger));
  t.ch('\n');
  return line;
}

KfdSmiLine kfd_smi_line_process(bool start, uint32_t pid, StringView task_name) {
  KfdSmiLine line;
  LineText t = begin(line, start ? k::kfd_smi_event::kKfdSmiEventProcessStart : k::kfd_smi_event::kKfdSmiEventProcessEnd);
  t.hex(pid);   // "%x %s\n"
  t.ch(' ');
  t.str(task_name, kKfdSmiTaskNameChars);
  t.ch('\n');
  return line;
}

// --- clients -------------------------------------------------------------------------------------------------------------------------

AmdCoreKfdSmi::AmdCoreKfdSmi(allocators::IAllocator& allocator, uint32_t node)
    : allocator_(allocator), node_(node), clients_(allocator) {}

AmdCoreKfdSmi::Client* AmdCoreKfdSmi::find(uint64_t id) {
  for (Client& c : clients_) {
    if (c.id == id) return &c;
  }
  return nullptr;
}

const AmdCoreKfdSmi::Client* AmdCoreKfdSmi::find(uint64_t id) const {
  for (const Client& c : clients_) {
    if (c.id == id) return &c;
  }
  return nullptr;
}

Optional<uint64_t> AmdCoreKfdSmi::open(uint32_t tgid, bool privileged) {
  kernel::ScopedMutex hold(lock_);
  Client* c = clients_.emplace(allocator_);
  if (c == nullptr) [[unlikely]] return {};
  if (!c->fifo.put_zeros(kKfdSmiFifoBytes)) [[unlikely]] {
    (void)clients_.erase(c);
    return {};
  }
  c->id = next_id_++;
  c->tgid = tgid;
  c->privileged = privileged;
  return c->id;
}

bool AmdCoreKfdSmi::release(uint64_t client) {
  kernel::ScopedMutex hold(lock_);
  Client* c = find(client);
  if (c == nullptr) [[unlikely]] return false;
  return clients_.erase(c);
}

int64_t AmdCoreKfdSmi::write(uint64_t client, ConstByteView bytes) {
  if (bytes.size() < 8) [[unlikely]] return kEfault;
  uint64_t events = 0;
  for (uint32_t i = 0; i < 8; ++i) events |= static_cast<uint64_t>(bytes[i]) << (8 * i);
  kernel::ScopedMutex hold(lock_);
  Client* c = find(client);
  if (c == nullptr) [[unlikely]] return kEbadf;
  c->events = events;
  return 8;
}

int64_t AmdCoreKfdSmi::read(uint64_t client, ByteView out) {
  kernel::ScopedMutex hold(lock_);
  Client* c = find(client);
  if (c == nullptr) [[unlikely]] return kEbadf;
  const uint64_t limit = out.size() < kKfdSmiFifoBytes ? out.size() : kKfdSmiFifoBytes;
  const uint32_t count = c->used < limit ? c->used : static_cast<uint32_t>(limit);
  if (count == 0) return kEagain;   // nothing waiting (or a zero-byte read), not an error of the device
  ByteView ring = c->fifo.writable_view();
  // Two pieces: up to the ring's end, then from its start.
  const uint32_t first = count < kKfdSmiFifoBytes - c->head ? count : kKfdSmiFifoBytes - c->head;
  (void)out.subview(0, first).copy_from(ring.subview(c->head, first));
  (void)out.subview(first, count - first).copy_from(ring.subview(0, count - first));
  c->head = (c->head + count) % kKfdSmiFifoBytes;
  c->used -= count;
  return count;
}

bool AmdCoreKfdSmi::readable(uint64_t client) const {
  kernel::ScopedMutex hold(lock_);
  const Client* c = find(client);
  return c != nullptr && c->used != 0;
}

Optional<uint64_t> AmdCoreKfdSmi::mask(uint64_t client) const {
  kernel::ScopedMutex hold(lock_);
  const Client* c = find(client);
  if (c == nullptr) [[unlikely]] return {};
  return c->events;
}

uint32_t AmdCoreKfdSmi::client_count() const {
  kernel::ScopedMutex hold(lock_);
  return static_cast<uint32_t>(clients_.count());
}

uint32_t AmdCoreKfdSmi::reset_seq_num() const {
  kernel::ScopedMutex hold(lock_);
  return reset_seq_num_;
}

bool AmdCoreKfdSmi::sees(const Client& client, uint32_t tgid, uint32_t event) {
  const bool own = tgid == 0 || client.tgid == tgid;
  const bool all = client.privileged && (client.events & kfd_smi_event_mask(k::kfd_smi_event::kKfdSmiEventAllProcess)) != 0;
  return (own | all) && (client.events & kfd_smi_event_mask(event)) != 0;
}

void AmdCoreKfdSmi::post(uint32_t tgid, uint32_t event, const KfdSmiLine& line) {
  // (lock_ held)
  for (Client& c : clients_) {
    if (!sees(c, tgid, event)) continue;
    if (kKfdSmiFifoBytes - c.used < line.length) continue;   // no room for the whole line: dropped
    ByteView ring = c.fifo.writable_view();
    const uint32_t tail = (c.head + c.used) % kKfdSmiFifoBytes;
    const uint32_t first = line.length < kKfdSmiFifoBytes - tail ? line.length : kKfdSmiFifoBytes - tail;
    const ConstByteView bytes = bytes_of(line);
    (void)ring.subview(tail, first).copy_from(bytes.first(first));
    (void)ring.subview(0, line.length - first).copy_from(bytes.subview(first, line.length - first));
    c.used += line.length;
  }
}

// --- events --------------------------------------------------------------------------------------------------------------------------

void AmdCoreKfdSmi::gpu_reset(bool post_reset, StringView cause) {
  kernel::ScopedMutex hold(lock_);
  if (!post_reset) ++reset_seq_num_;
  post(0, post_reset ? k::kfd_smi_event::kKfdSmiEventGpuPostReset : k::kfd_smi_event::kKfdSmiEventGpuPreReset,
       kfd_smi_line_gpu_reset(post_reset, reset_seq_num_, cause));
}

void AmdCoreKfdSmi::thermal_throttle(uint64_t bitmask, uint64_t counter) {
  kernel::ScopedMutex hold(lock_);
  post(0, k::kfd_smi_event::kKfdSmiEventThermalThrottle, kfd_smi_line_thermal_throttle(bitmask, counter));
}

void AmdCoreKfdSmi::vm_fault(KfdSmiTask task, StringView task_name) {
  if (task.pid == 0) return;   // a retry fault of the kernel itself
  kernel::ScopedMutex hold(lock_);
  post(task.tgid, k::kfd_smi_event::kKfdSmiEventVmfault, kfd_smi_line_vm_fault(static_cast<uint32_t>(task.pid), task_name));
}

void AmdCoreKfdSmi::page_fault_start(KfdSmiTask task, int64_t fault_ns, uint64_t address, bool write_fault) {
  kernel::ScopedMutex hold(lock_);
  post(task.tgid, k::kfd_smi_event::kKfdSmiEventPageFaultStart, kfd_smi_line_page_fault_start(fault_ns, task.pid, address, node_, write_fault));
}

void AmdCoreKfdSmi::page_fault_end(KfdSmiTask task, int64_t ns, uint64_t address, bool migrated) {
  kernel::ScopedMutex hold(lock_);
  post(task.tgid, k::kfd_smi_event::kKfdSmiEventPageFaultEnd, kfd_smi_line_page_fault_end(ns, task.pid, address, node_, migrated));
}

void AmdCoreKfdSmi::migrate_start(KfdSmiTask task, int64_t ns, uint64_t start, uint64_t end, uint32_t from, uint32_t to,
                                  uint32_t prefetch_loc, uint32_t preferred_loc, uint32_t trigger) {
  kernel::ScopedMutex hold(lock_);
  post(task.tgid, k::kfd_smi_event::kKfdSmiEventMigrateStart,
       kfd_smi_line_migrate_start(ns, task.pid, start, end, from, to, prefetch_loc, preferred_loc, trigger));
}

void AmdCoreKfdSmi::migrate_end(KfdSmiTask task, int64_t ns, uint64_t start, uint64_t end, uint32_t from, uint32_t to,
                                uint32_t trigger, int32_t error_code) {
  kernel::ScopedMutex hold(lock_);
  post(task.tgid, k::kfd_smi_event::kKfdSmiEventMigrateEnd, kfd_smi_line_migrate_end(ns, task.pid, start, end, from, to, trigger, error_code));
}

void AmdCoreKfdSmi::queue_eviction(KfdSmiTask task, int64_t ns, uint32_t trigger) {
  kernel::ScopedMutex hold(lock_);
  post(task.tgid, k::kfd_smi_event::kKfdSmiEventQueueEviction, kfd_smi_line_queue_eviction(ns, task.pid, node_, trigger));
}

void AmdCoreKfdSmi::queue_restore(KfdSmiTask task, int64_t ns, bool rescheduled) {
  kernel::ScopedMutex hold(lock_);
  post(task.tgid, k::kfd_smi_event::kKfdSmiEventQueueRestore, kfd_smi_line_queue_restore(ns, task.pid, node_, rescheduled));
}

void AmdCoreKfdSmi::unmap_from_gpu(KfdSmiTask task, int64_t ns, uint64_t address, uint64_t last, uint32_t trigger) {
  kernel::ScopedMutex hold(lock_);
  post(task.tgid, k::kfd_smi_event::kKfdSmiEventUnmapFromGpu, kfd_smi_line_unmap_from_gpu(ns, task.pid, address, last, node_, trigger));
}

void AmdCoreKfdSmi::process(KfdSmiTask task, bool start, StringView task_name) {
  kernel::ScopedMutex hold(lock_);
  post(task.tgid, start ? k::kfd_smi_event::kKfdSmiEventProcessStart : k::kfd_smi_event::kKfdSmiEventProcessEnd,
       kfd_smi_line_process(start, static_cast<uint32_t>(task.pid), task_name));
}

// --- SMI_EVENTS ----------------------------------------------------------------------------------------------------------------------

int kfd_ioctl_smi_events(ByteView args, IKfdSmiFiles& files, uint32_t tgid, bool privileged) {
  namespace f = k::kfd_ioctl_smi_events_args;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  AmdCoreKfdSmi* node = files.node(static_cast<uint32_t>(uapi_get(args, f::gpuid).value_or(0)));
  if (node == nullptr) [[unlikely]] return kEinval;
  const Optional<uint64_t> client = node->open(tgid, privileged);
  if (!client.has_value()) [[unlikely]] return kEnomem;
  const int fd = files.install(*node, *client);
  if (fd < 0) [[unlikely]] {
    (void)node->release(*client);
    return fd;
  }
  (void)uapi_put(args, f::anon_fd, static_cast<uint32_t>(fd));
  return 0;
}

}  // namespace hardware::amd_core
