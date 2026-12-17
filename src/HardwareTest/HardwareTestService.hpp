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

#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "Hardware/GraphicsProcessingUnit/IGraphicsProcessingUnit.hpp"
#include "HardwareTest/HardwareTestRequest.hpp"
#include "Kernel/Thread.hpp"
#include "Network/NetworkStackSet.hpp"
#include "Utility/Optional.hpp"
#include "uefi.hpp"

namespace hardware_test {

// The kernel's side of a test on a real machine (scripts/hil-run.py, docs/HardwareTesting.md). A request file on the boot volume turns it on;
// then the log goes to the runner over TCP as soon as the network is up (all of it, from the first line), and to a file on the boot volume once
// the disks are, for a machine whose network does not work.
//
// The connection: the machine connects and sends "TCOS-HARDWARE-TEST 1 <token> <position>\n", then the log from that position on, with a NUL byte
// once a second while it is alive (so the runner tells a quiet machine from a dead one). The runner may send a HostCommand line. A lost
// connection is made again, from the last byte the runner acknowledged. The machine closes it in order when it shuts down.
//
// The command "picture" is answered on a second connection: "TCOS-HARDWARE-PICTURE 1 <token> <bytes>\n" and a PNG file of that size, read back from
// the screen's own memory (0 bytes if that cannot be done). It comes from the thread that sends the log, so a hung desktop can be seen too.
class Service {
 public:
  Service() = default;
  ~Service();
  Service(const Service&) = delete;
  Service& operator=(const Service&) = delete;

  // Reads the request from the volume the kernel was loaded from, through the firmware, and starts to capture the log. Once, at the very start.
  void read_request(efi::SystemTable* st, efi::Handle boot_volume);
  bool active() const { return request_.has_value(); }
  const Optional<Request>& request() const { return request_; }
  // Whether no disk but the one the system was started from may be mounted. Also when there is a request but it is damaged.
  bool boot_disk_only() const { return boot_disk_only_; }

  // The network is up (DHCP may still be running): starts the thread that sends the log. The stacks must outlive stop_network().
  // Called by the main thread, whose call stack is logged whenever neither the log nor main_thread_alive() moved for kQuietUs; [image_low, image_high) is the kernel's image.
  [[nodiscard]] bool start_network(network::IStackProvider& stacks, uint64_t image_low, uint64_t image_high);
  // The screen that pictures are taken of, and memory for them. Before start_network(); both must outlive stop_network().
  void set_screen(const hardware::IGraphicsProcessingUnit* screen, allocators::IAllocator& allocator) { screen_ = screen; allocator_ = &allocator; }
  void main_thread_alive() { __atomic_fetch_add(&main_rounds_, 1, __ATOMIC_RELAXED); }   // (the desktop's loop, every round)
  // Sends what is left (for two seconds at most) and closes the connection.
  void stop_network();

  // The disks are mounted: starts the thread that copies the log to layout::kHardwareTestLog every second.
  [[nodiscard]] bool start_file(filesystem::IFileSystem& files);
  void stop_file();

  // The test is over (it ended by itself, or the runner said so): the machine is to shut down as the request says.
  void request_end() { __atomic_store_n(&end_requested_, true, __ATOMIC_RELEASE); }
  bool end_requested() const { return __atomic_load_n(&end_requested_, __ATOMIC_ACQUIRE); }
  bool restart_at_end() const { return __atomic_load_n(&restart_, __ATOMIC_ACQUIRE); }

 private:
  static void network_main(void* self);
  static void file_main(void* self);
  // One connection, from connecting to its end; *position is where the next one goes on.
  void run_connection(network::INetworkStack& stack, uint64_t* position);
  void watch_main_thread(uint64_t now);
  // Sends a picture of the screen over a connection of its own.
  void send_picture(network::INetworkStack& stack);
  bool stopping() const { return __atomic_load_n(&stop_network_, __ATOMIC_ACQUIRE); }

  Optional<Request> request_;
  const hardware::IGraphicsProcessingUnit* screen_ = nullptr;
  allocators::IAllocator* allocator_ = nullptr;
  network::IStackProvider* stacks_ = nullptr;
  filesystem::IFileSystem* files_ = nullptr;
  kernel::Thread* network_thread_ = nullptr;
  kernel::Thread* file_thread_ = nullptr;
  kernel::Thread* main_thread_ = nullptr;
  uint64_t image_low_ = 0, image_high_ = 0;
  uint64_t main_rounds_ = 0;       // atomic
  uint64_t seen_rounds_ = 0, seen_log_ = 0, quiet_since_ = 0;   // (the network thread's)
  uint32_t stack_reports_ = 0;
  bool stop_network_ = false;
  bool stop_file_ = false;
  bool end_requested_ = false;
  bool restart_ = true;
  bool boot_disk_only_ = false;
};

// The machine's service (null: no test was asked for), for code far from kernel_main.
Service* service();

// The end of a panic, when everything was said: with a test under way, waits as long as the request says (the runner takes a picture of the
// screen meanwhile) and restarts the machine by its reset register, so that one without remote power control can be used again. Returns at once otherwise.
void restart_after_panic();

}  // namespace hardware_test
