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

#include "Network/RemoteDesktop/RemoteSession.hpp"
#include "Network/RemoteDesktop/Rdp/RdpSession.hpp"
#include "Network/RemoteDesktop/Vnc/VncSession.hpp"

namespace network::remote {

UniquePointer<RemoteSession> make_session(allocators::IAllocator& allocator, Protocol protocol, const SessionEnvironment& environment, ISessionHost& host) {
  switch (protocol) {
    case Protocol::Rdp: return rdp::make_rdp_session(allocator, environment, host);
    case Protocol::Vnc: return make_vnc_session(allocator, environment, host);
  }
  return UniquePointer<RemoteSession>();
}

}  // namespace network::remote
