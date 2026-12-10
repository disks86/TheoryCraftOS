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

// What a VPN server's endpoint check (Cisco Secure Desktop's host scan) is told about this computer: its system, its name, its network
// adapters, and whether the files, registry entries and programs the server asks about are there. Every answer is what this computer
// really has; nothing is claimed that is not there (no antivirus, firewall or other security product: this system has none of them).
//
// SystemEndpointInfo answers from the system: the files from the file system (a Windows path names what Windows programs see, C: being
// /Windows; a POSIX path what Linux programs see, under /Linux), the registry and the running programs through hooks the kernel sets
// (main.cpp), the adapters from the network stacks.
#pragma once
#include "FileSystem/IFileSystem.hpp"
#include "Hardware/NetworkInterface/NetworkTypes.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"

namespace network {
class NetworkStackSet;
}

namespace network::vpn {

// The system as it names itself to a host scan. The kernel has no release number, so there is no version beyond the name.
constexpr const char* kEndpointSystemName = "TheoryCraftOS";
// The node name the system gives its programs (uname's nodename for Linux programs; Windows programs see it upper case).
constexpr const char* kEndpointHostName = "tcos";
#if defined(__x86_64__)
constexpr const char* kEndpointArchitecture = "x86_64";
#elif defined(__aarch64__)
constexpr const char* kEndpointArchitecture = "aarch64";
#elif defined(__riscv)
constexpr const char* kEndpointArchitecture = "riscv64";
#else
constexpr const char* kEndpointArchitecture = "unknown";
#endif

// What a check of a file found.
struct EndpointFile {
  bool exists = false;
  uint64_t size = 0;
  uint64_t modified = 0;      // seconds since 1970 (0: the file system keeps no time)
  bool has_crc32 = false;     // (only for files up to kMaxChecksummedFile bytes)
  uint32_t crc32 = 0;         // of the contents (the CRC-32 of zlib)
  static constexpr uint64_t kMaxChecksummedFile = 16ull << 20;
};

// What a check of a registry entry found. A path names a key, or a value (its last part) in the key before it.
struct EndpointRegistry {
  explicit EndpointRegistry(allocators::IAllocator& a) : text(a) {}
  enum class Kind : uint8_t { Missing, Key, Number, Text, Other };
  Kind kind = Kind::Missing;
  uint64_t number = 0;        // REG_DWORD / REG_QWORD
  String text;                // REG_SZ / REG_EXPAND_SZ (UTF-8)
};

class IEndpointInfo {
 public:
  virtual StringView system_name() const = 0;
  virtual StringView architecture() const = 0;
  virtual StringView host_name() const = 0;
  // The adapters' MAC addresses (the physical ones, not a VPN's), at most out.size(); returns how many were written.
  virtual uint32_t mac_addresses(ArrayView<hardware::MacAddress> out) const = 0;
  // Whether the file at `path` (as the server names it: "C:\Windows\notepad.exe", "%ProgramFiles%\...", "/etc/hosts") exists, and
  // what it is. False if it could not be checked (memory ran out, no file system): then nothing may be said about it.
  [[nodiscard]] virtual bool file(StringView path, EndpointFile* out) = 0;
  // The same for a registry key or value ("HKEY_LOCAL_MACHINE\SOFTWARE\Vendor\Product\Version", "HKLM\..."). False if it could not
  // be checked.
  [[nodiscard]] virtual bool registry(StringView path, EndpointRegistry* out) = 0;
  // Whether a program called `name` ("notepad.exe", "sshd") is running. False in *running only when it is known not to be; the
  // function returns false if it could not be checked.
  [[nodiscard]] virtual bool process(StringView name, bool* running) = 0;

 protected:
  IEndpointInfo() = default;
  ~IEndpointInfo() = default;
};

// The roots of the Windows registry a path may start with.
enum class EndpointRegistryRoot : uint8_t { ClassesRoot, CurrentUser, LocalMachine, Users };

// The kernel's answers SystemEndpointInfo cannot reach from here (the registry of Windows programs, the list of running programs).
struct EndpointHooks {
  // Whether key `key` (backslash-separated, without the root) exists under `root`. Null: the registry cannot be checked.
  bool (*registry_key_exists)(void* context, EndpointRegistryRoot root, StringView key) = nullptr;
  // Value `name` of that key: true with its type (REG_*) and data if it exists.
  bool (*registry_value)(void* context, EndpointRegistryRoot root, StringView key, StringView name, uint32_t* type, ByteBuffer* data) = nullptr;
  // Whether a running program has `name` (any case). Null: the programs cannot be checked.
  bool (*process_running)(void* context, StringView name) = nullptr;
  void* context = nullptr;
};

class SystemEndpointInfo final : public IEndpointInfo {
 public:
  // `files` (null: no file system), `stacks` (null: no adapters) and `windows_environment` (the variables Windows programs start with,
  // "NAME=value": process::default_environment) must outlive it.
  SystemEndpointInfo(allocators::IAllocator& allocator, filesystem::IFileSystem* files, const NetworkStackSet* stacks,
                     ArrayView<const StringView> windows_environment, const EndpointHooks& hooks)
      : allocator_(allocator), files_(files), stacks_(stacks), environment_(windows_environment), hooks_(hooks) {}

  StringView system_name() const override { return kEndpointSystemName; }
  StringView architecture() const override { return kEndpointArchitecture; }
  StringView host_name() const override { return kEndpointHostName; }
  uint32_t mac_addresses(ArrayView<hardware::MacAddress> out) const override;
  [[nodiscard]] bool file(StringView path, EndpointFile* out) override;
  [[nodiscard]] bool registry(StringView path, EndpointRegistry* out) override;
  [[nodiscard]] bool process(StringView name, bool* running) override;

 private:
  allocators::IAllocator& allocator_;
  filesystem::IFileSystem* files_;
  const NetworkStackSet* stacks_;
  ArrayView<const StringView> environment_;
  EndpointHooks hooks_;
};

// Where the file a host scan names is on this system: a Windows path ("C:\...", "%SystemRoot%\..." with `windows_environment`'s
// variables) under /Windows, an absolute POSIX path under /Linux ("~/" being Linux programs' home, /root). *found is false for a path
// that cannot name anything here (another drive, an unknown variable, a relative path, "..", a network path). False if memory ran out.
[[nodiscard]] bool endpoint_system_path(StringView path, ArrayView<const StringView> windows_environment, String* out, bool* found);
// A registry path split into its root and key ("HKLM\SOFTWARE\A" -> LocalMachine, "SOFTWARE\A"). False if it starts with no known root.
[[nodiscard]] bool split_registry_path(StringView path, EndpointRegistryRoot* root, StringView* key);

}  // namespace network::vpn
