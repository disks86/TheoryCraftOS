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

#include "HardwareTest/HardwareTestService.hpp"
#include "BootLog.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "HardwareTest/HardwareTestLog.hpp"
#include "Kernel/Delay.hpp"
#include "Media/ImageCodecs.hpp"
#if defined(__x86_64__)
#include "Hardware/IoPort.hpp"
#endif

namespace hardware_test {

namespace {

using bootlog::Entry;
using bootlog::Level;

constexpr uint32_t kChunkBytes = 1400;
constexpr uint64_t kConnectUs = 5000000, kRetryUs = 500000, kHeartbeatUs = 1000000, kDrainUs = 2000000, kPollUs = 20000;
constexpr uint64_t kPictureUs = 8000000;       // (no sign of life goes out meanwhile: shorter than the runner's --dead)
constexpr uint64_t kQuietUs = 15000000;        // a main thread with nothing to show for that long is looked at ...
constexpr uint32_t kMaxStackReports = 5;       // ... so many times at most

Service* g_service = nullptr;
uint32_t g_panic_restart_seconds = 0;   // (a copy a panic can read whatever state the rest is in)

// The whole of \hardware-test\request.txt on the firmware's volume `handle`, into `out`; the bytes read (0 if it cannot be read), or nothing
// if there is no such file.
Optional<uint64_t> read_request_file(efi::SystemTable* st, efi::Handle handle, ByteView out) {
  void* interface = nullptr;
  if (!handle || st->boot_services->handle_protocol(handle, &efi::kSimpleFileSystemGuid, &interface) != efi::kSuccess || !interface) return {};
  efi::File* root = nullptr;
  auto* volume = static_cast<efi::SimpleFileSystem*>(interface);
  if (volume->open_volume(volume, &root) != efi::kSuccess || !root) return {};
  static constexpr efi::Char16 kPath[] = u"\\hardware-test\\request.txt";
  efi::File* file = nullptr;
  Optional<uint64_t> result;
  if (root->open(root, &file, kPath, efi::kFileModeRead, 0) == efi::kSuccess && file) {
    uint64_t total = 0;
    while (total < out.size()) {
      efi::Uintn count = out.size() - total;
      if (file->read(file, &count, out.subview(total).data()) != efi::kSuccess || count == 0 || count > out.size() - total) break;
      total += count;
    }
    (void)file->close(file);
    result = total;
  }
  (void)root->close(root);
  return result;
}

// Sends all of `bytes`, waiting for room; false if the connection died or `until_us` came.
bool send_all(network::ITcpSocket& socket, ConstByteView bytes, uint64_t until_us) {
  while (!bytes.empty()) {
    const uint32_t sent = socket.send(bytes);
    bytes = bytes.subview(sent);
    if (bytes.empty()) break;
    if (socket.failed() || hardware::uptime_us() > until_us) [[unlikely]] return false;
    if (sent == 0) kernel::sleep_us(kPollUs);
  }
  return true;
}

// Waits until the socket is connected; false (with the socket given up) if it failed or `until_us` came.
bool wait_connected(network::ITcpSocket& socket, uint64_t until_us, const bool* stop) {
  while (!socket.is_connected()) {
    if (socket.failed() || __atomic_load_n(stop, __ATOMIC_ACQUIRE) || hardware::uptime_us() > until_us) [[unlikely]] {
      socket.abort();
      return false;
    }
    kernel::sleep_us(kPollUs);
  }
  return true;
}

// The screen as a PNG file; empty if it cannot be read back or memory ran out.
void take_picture(const hardware::IGraphicsProcessingUnit* screen, allocators::IAllocator& allocator, ByteBuffer* png) {
  if (!screen) return;
  media::Image image(allocator);
  if (!image.create(screen->width(), screen->height()) || !screen->read_screen(image.frame(0)) || !media::encode_png(image, 1, png)) [[unlikely]] png->clear();
}

}  // namespace

Service* service() { return g_service; }

Service::~Service() {
  stop_network();
  stop_file();
  if (g_service == this) g_service = nullptr;
}

void Service::read_request(efi::SystemTable* st, efi::Handle boot_volume) {
  uint8_t bytes[Request::kMaxFileBytes];
  const Optional<uint64_t> size = read_request_file(st, boot_volume, ByteView(bytes));
  if (!size) return;
  request_ = parse_request(StringView(ConstByteView(bytes).first(*size)));
  boot_disk_only_ = !request_ || request_->boot_disk_only;   // (a damaged request still means that the machine is somebody's)
  if (!request_) {
    Entry(Level::Warning, "Hardware test").text("the request on the boot volume is damaged: no test, and other disks are left alone");
    return;
  }
  restart_ = request_->restart_at_end;
  g_panic_restart_seconds = request_->panic_restart_seconds;
  g_service = this;
  start_capture();
  const network::Ipv4Address a = request_->host;
  Entry(Level::Info, "Hardware test").text("log to ").dec(a.octets[0]).text(".").dec(a.octets[1]).text(".").dec(a.octets[2]).text(".").dec(a.octets[3])
      .text(":").dec(request_->port).text(request_->boot_disk_only ? ", other disks left alone" : ", all disks mounted");
  if (const uint64_t ticks = hardware::tsc_ticks_per_us())   // (what the firmware took, as far as the processor counts it)
    Entry(Level::Info, "Hardware test").text("the kernel started ").dec(hardware::tsc_origin() / ticks / 1000).text(" ms after the processor's counter");
}

// A machine that hangs on somebody's desk has no debugger: it says itself where its main thread is (scripts/hil-run.py names the addresses).
void Service::watch_main_thread(uint64_t now) {
  const uint64_t log_end = g_log.end();
  const uint64_t rounds = __atomic_load_n(&main_rounds_, __ATOMIC_RELAXED);
  if (log_end != seen_log_ || rounds != seen_rounds_ || quiet_since_ == 0) {
    seen_log_ = log_end;
    seen_rounds_ = rounds;
    quiet_since_ = now;
    return;
  }
  if (now - quiet_since_ < kQuietUs || stack_reports_ >= kMaxStackReports) return;
  quiet_since_ = now;
  ++stack_reports_;
  kernel::CallStack stack;
  if (!kernel::sample_call_stack(main_thread_, image_low_, image_high_, 1000000, &stack)) {
    Entry(Level::Info, "Main thread").text("quiet for 15 s, with interrupts masked on its core");
    return;
  }
  const bool in_firmware = stack.at - image_low_ >= image_high_ - image_low_;
  Entry(Level::Info, "Main thread").text("quiet for 15 s, ").text(stack.on_core ? "running" : "waiting").text(in_firmware ? " in the firmware at " : " at ").hex(stack.at);
  constexpr uint32_t kPerLine = 6;
  for (uint32_t i = 0; i < stack.count; i += kPerLine) {
    Entry line(Level::Info, "Main thread");
    line.text("called from");
    for (uint32_t k = i; k < stack.count && k < i + kPerLine; ++k) line.text(" ").hex(stack.callers[k]);
  }
}

bool Service::start_network(network::IStackProvider& stacks, uint64_t image_low, uint64_t image_high) {
  if (!active() || network_thread_) return true;
  main_thread_ = kernel::current_thread();
  image_low_ = image_low;
  image_high_ = image_high;
  stacks_ = &stacks;
  stop_network_ = false;
  network_thread_ = kernel::spawn(network_main, this, "hardware-test");
  return network_thread_ != nullptr;
}

void Service::stop_network() {
  if (!network_thread_) return;
  __atomic_store_n(&stop_network_, true, __ATOMIC_RELEASE);
  kernel::join(network_thread_);
  network_thread_ = nullptr;
}

void Service::network_main(void* self) {
  Service& s = *static_cast<Service*>(self);
  uint64_t position = 0;
  while (!s.stopping()) {
    if (network::INetworkStack* stack = s.stacks_->route(network::IpAddress(s.request_->host))) s.run_connection(*stack, &position);
    if (!s.stopping()) kernel::sleep_us(kRetryUs);
  }
}

void Service::send_picture(network::INetworkStack& stack) {
  if (!allocator_) [[unlikely]] return;
  ByteBuffer png(*allocator_);
  take_picture(screen_, *allocator_, &png);
  const uint64_t give_up = hardware::uptime_us() + kPictureUs;
  SharedPointer<network::ITcpSocket> socket = stack.tcp_open();
  if (!socket || !socket->connect(request_->host, request_->port) || !wait_connected(*socket, give_up, &stop_network_)) [[unlikely]] return;
  FixedString<128> hello;
  if (!hello.append("TCOS-HARDWARE-PICTURE 1 ") || !hello.append(request_->token.view()) || !hello.push_back(' ') || !hello.append_uint(png.size()) ||
      !hello.push_back('\n') || !send_all(*socket, hello.view().bytes(), give_up) || !send_all(*socket, png.view(), give_up)) [[unlikely]] {
    socket->abort();
    return;
  }
  socket->close();
  while (socket->unsent_or_unacknowledged() && !socket->failed() && hardware::uptime_us() < give_up) kernel::sleep_us(kPollUs);
}

void Service::run_connection(network::INetworkStack& stack, uint64_t* position) {
  SharedPointer<network::ITcpSocket> socket = stack.tcp_open();
  if (!socket || !socket->connect(request_->host, request_->port)) return;
  const uint64_t give_up = hardware::uptime_us() + kConnectUs;
  if (!wait_connected(*socket, give_up, &stop_network_)) return;

  uint8_t chunk[kChunkBytes];
  uint64_t sent = *position;                       // (the log up to here was handed to the connection)
  uint64_t count = g_log.read(&sent, ByteView(chunk));   // (moves `sent` forward if the ring has gone round meanwhile)
  {
    FixedString<128> hello;
    if (!hello.append("TCOS-HARDWARE-TEST 1 ") || !hello.append(request_->token.view()) || !hello.push_back(' ') || !hello.append_uint(sent) ||
        !hello.push_back('\n') || !send_all(*socket, hello.view().bytes(), give_up)) {
      socket->abort();
      return;
    }
  }
  HostCommandReader commands;
  bool picture_wanted = false;
  uint64_t heartbeat = hardware::uptime_us();
  uint64_t drain_until = 0;                        // (set once the machine shuts down)
  uint64_t chunk_at = 0;                           // (how much of the chunk the connection took)
  while (!socket->failed() && !socket->peer_closed()) {
    if (stopping() && drain_until == 0) drain_until = hardware::uptime_us() + kDrainUs;
    if (chunk_at < count) {
      const uint32_t taken = socket->send(ConstByteView(chunk).subview(chunk_at, count - chunk_at));
      chunk_at += taken;
      sent += taken;
    }
    uint8_t in[64];
    const uint32_t received = socket->receive(ByteView(in));
    for (uint8_t b : ConstByteView(in).first(received)) {
      const HostCommand command = commands.take(char(b));
      if (command == HostCommand::None) continue;
      if (command == HostCommand::Picture) {
        picture_wanted = true;
        continue;
      }
      __atomic_store_n(&restart_, command == HostCommand::Restart, __ATOMIC_RELEASE);
      request_end();
    }
    if (chunk_at < count) {                        // (no room in the connection: the runner is slow, or gone)
      if (drain_until && hardware::uptime_us() > drain_until) break;
      kernel::sleep_us(kPollUs);
      continue;
    }
    if (picture_wanted) {
      picture_wanted = false;
      if (!stopping()) send_picture(stack);
    }
    uint64_t next = sent;
    const uint64_t more = g_log.read(&next, ByteView(chunk));
    if (next != sent) break;                       // (the ring went round: a new connection says from where it goes on)
    const uint64_t now = hardware::uptime_us();
    if (more == 0) {
      if (!stopping()) watch_main_thread(now);
      if (drain_until && (socket->unsent_or_unacknowledged() == 0 || now > drain_until)) {
        *position = sent;
        socket->close();
        while (socket->unsent_or_unacknowledged() && hardware::uptime_us() < drain_until) kernel::sleep_us(kPollUs);
        return;
      }
      if (now - heartbeat >= kHeartbeatUs) {
        const uint8_t alive[1] = {0};
        (void)socket->send(ConstByteView(alive));
        heartbeat = now;
      }
      kernel::sleep_us(kPollUs);
    }
    count = more;
    chunk_at = 0;
  }
  // Where the next connection goes on: what was not acknowledged is sent again (a heartbeat counted among it only means a byte sent twice, which
  // the position in the greeting lets the runner drop).
  const uint64_t unacknowledged = socket->unsent_or_unacknowledged();
  const uint64_t this_time = sent - *position;
  *position = sent - (unacknowledged < this_time ? unacknowledged : this_time);
  socket->abort();
}

bool Service::start_file(filesystem::IFileSystem& files) {
  if (!active() || file_thread_) return true;
  files_ = &files;
  stop_file_ = false;
  file_thread_ = kernel::spawn(file_main, this, "hardware-test-log");
  return file_thread_ != nullptr;
}

void Service::stop_file() {
  if (!file_thread_) return;
  __atomic_store_n(&stop_file_, true, __ATOMIC_RELEASE);
  kernel::join(file_thread_);
  file_thread_ = nullptr;
}

void Service::file_main(void* self) {
  Service& s = *static_cast<Service*>(self);
  UniquePointer<filesystem::IFile> file;
  if (s.files_->open_file(filesystem::layout::kHardwareTestLog, filesystem::OpenMode::CreateTruncate, &file) != filesystem::Status::Ok || !file) {
    Entry(Level::Warning, "Hardware test").text("no copy of the log on the boot volume: the file could not be made");
    return;
  }
  uint64_t position = 0, offset = 0;
  for (;;) {
    const bool last = __atomic_load_n(&s.stop_file_, __ATOMIC_ACQUIRE);
    uint8_t chunk[4096];
    bool wrote = false;
    while (const uint64_t count = g_log.read(&position, ByteView(chunk))) {
      uint64_t written = 0;
      if (file->write(offset, ConstByteView(chunk).first(count), &written) != filesystem::Status::Ok || written != count) {
        Entry(Level::Warning, "Hardware test").text("the copy of the log on the boot volume ends here: it could not be written");
        return;
      }
      position += count;
      offset += count;
      wrote = true;
    }
    if (wrote) (void)file->flush();   // (tried again with the next lines)
    if (last) return;
    for (uint32_t i = 0; i < 10 && !__atomic_load_n(&s.stop_file_, __ATOMIC_ACQUIRE); ++i) kernel::sleep_ms(100);
  }
}

void restart_after_panic() {
  if (g_panic_restart_seconds == 0) return;
  for (uint32_t i = 0; i < g_panic_restart_seconds; ++i) hardware::delay_spin_us(1000000);
#if defined(__x86_64__)
  // The reset control register every PC chipset has at 0xCF9 (full reset: bits 1, 2 and 3), then the keyboard controller's reset line.
  hardware::IoPort(0xCF9).write8(0x0A);
  hardware::delay_spin_us(1000);
  hardware::IoPort(0xCF9).write8(0x0E);
  hardware::delay_spin_us(100000);
  hardware::IoPort(0x64).write8(0xFE);
#endif
}

}  // namespace hardware_test
