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

// Cisco Secure Desktop's host scan, answered without Cisco's scanner as openconnect's csd-post.sh does, but with this computer's real
// state (EndpointInfo.hpp). The ASA's side of it:
//
//   GET  /+CSCOE+/sdesktop/token.xml?ticket=T&stub=0   <hostscan><token>K</token></hostscan> (when the sign-in gave no token)
//   GET  /CACHE/sdesktop/data.xml                       <data><hostscan><field name=".." value="'File','10001','C:\x.exe'"/>...
//                                                       the files, registry entries and programs the policies look at
//   POST /+CSCOE+/sdesktop/scan.xml?reusebrowser=1      the report (text/xml, Cookie: sdesktop=K): one endpoint.* line per fact,
//                                                       answered <hostscan><status>TOKEN_SUCCESS</status></hostscan>
//   GET  the wait address (host-scan-wait-uri)          an HTML page that refreshes itself while the server weighs the report, then
//                                                       the sign-in starts again with the sdesktop cookie.
//
// The report lines are those csd-post.sh writes (endpoint.os.*, endpoint.device.*, endpoint.file[..], endpoint.registry[..] as the
// DAP attributes name them, endpoint.process[..]), each value what this computer has. It claims no antivirus, firewall or antispyware
// product (endpoint.av / .fw / .as are left out: there are none), no open ports and no Cisco scanner version.
#pragma once
#include "Network/Vpn/EndpointInfo.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"

namespace network::vpn::anyconnect {

// One thing data.xml asks about.
struct HostScanCheck {
  explicit HostScanCheck(allocators::IAllocator& a) : id(a), value(a) {}
  enum class Kind : uint8_t { File, Registry, Process, Other };
  Kind kind = Kind::Other;
  String id;      // the policy's name for it ("10001"), the key of its endpoint.* lines
  String value;   // the path, registry path or program name
};

struct HostScanData {
  explicit HostScanData(allocators::IAllocator& a) : allocator(a), checks(a) {}
  allocators::IAllocator& allocator;
  static constexpr uint32_t kMaxChecks = 1024;
  List<UniquePointer<HostScanCheck>> checks;
  uint32_t malformed = 0;   // <field>s whose value is not a list of quoted items (not answered)
  uint32_t dropped = 0;     // fields past kMaxChecks (not answered)
};

// Reads data.xml. False if the document is not <data> (garbage, an HTML page) or memory ran out. A <data> without <hostscan> has no
// checks.
[[nodiscard]] bool parse_host_scan_data(StringView xml, HostScanData* out);
// token.xml: the token in <hostscan><token>. False if there is none.
[[nodiscard]] bool parse_host_scan_token(StringView xml, String* token);
// scan.xml's answer: 1 for <status>TOKEN_SUCCESS</status>, 0 for another status (in *status), -1 if the answer has no <hostscan><status>.
int parse_host_scan_status(StringView xml, String* status);
// The wait address's answer is still the page that refreshes itself (not XML, with a meta http-equiv="refresh").
bool host_scan_wait_page(StringView body);

struct HostScanReportOptions {
  bool mac_addresses = true;   // endpoint.device.MAC[...] for each physical adapter
  uint64_t now = 0;            // seconds since 1970, for a file's lastmodified (0: no clock; only its timestamp is given)
};
struct HostScanReportStats {
  uint32_t files = 0, registry = 0, processes = 0;
  uint32_t present = 0;        // of those, how many are there
  uint32_t unanswered = 0;     // checks left out: an unknown kind, a name or value that cannot be written, or one that could not be checked
};

// The report for `data` from `endpoint`. False if memory ran out.
[[nodiscard]] bool build_host_scan_report(IEndpointInfo& endpoint, const HostScanData& data, const HostScanReportOptions& options, String* out,
                                          HostScanReportStats* stats);

}  // namespace network::vpn::anyconnect
