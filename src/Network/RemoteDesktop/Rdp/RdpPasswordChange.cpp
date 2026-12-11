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

// An expired password, changed through the domain before the sign-in is tried again. Network Level Authentication refuses a password that
// has expired (the domain's KDC with KDC_ERR_KEY_EXPIRED, or the server with STATUS_PASSWORD_EXPIRED / STATUS_PASSWORD_MUST_CHANGE in its
// TSRequest's errorCode), and CredSSP has no way to change it on the server. Where a KDC of the user's realm can be reached, the user is
// asked for a new password and it is set through the realm's password service (kpasswd, KerberosClient::change_password), with the old
// password proving who asks; then the connection is made again with the new one. Where none can be, the user is told to change it on the
// remote computer (a server without NLA shows its own change screen once signed in with the old password).
#include "Network/Kerberos/ServerKdcTransport.hpp"
#include "Network/RemoteDesktop/Rdp/RdpSession.hpp"

namespace network::remote::rdp {

namespace {
constexpr char kChangeThere[] = "Your password has expired, and the domain cannot be reached to change it. Change it on the remote computer, then connect again.";
}

RdpSession::Step RdpSession::change_expired_password(kerberos::KrbStatus tried) {
  using kerberos::KrbStatus;
  // (no realm to ask, or no KDC of it answered when the sign-in tried Kerberos: not worth a new password typed in vain)
  const bool unreachable = tried == KrbStatus::NoRealm || tried == KrbStatus::NoKdc;
  if (unreachable || !kerberos_tickets_ || !environment().unix_seconds || !environment().network) {
    fail(SessionError::ServerDenied, kChangeThere);
    return Step::Failed;
  }
  kerberos::ServerKdcTransport kdc(*environment().network, [](void* self) { return static_cast<RdpSession*>(self)->cancelled(); }, this);
  String new_password(allocator()), refusal(allocator());
  for (uint32_t round = 0; round < 8; ++round) {
    if (!ask_new_password(refusal.view(), &new_password)) return Step::Failed;
    kerberos::KerberosClient client(allocator(), kdc, *environment().random, *kerberos_tickets_, environment().unix_seconds, environment().clock_context);
    const kerberos::KerberosIdentity identity{credentials().user.view(), credentials().domain.view(), credentials().password.view(), settings().host};
    kerberos::PasswordChangeOutcome outcome(allocator());
    const KrbStatus status = client.change_password(identity, new_password.view(), &outcome);
    if (status == KrbStatus::PasswordRejected) {
      // The domain refused the new one (its policy, most often): asked again, saying why.
      new_password.wipe();
      if (!refusal.assign(outcome.message.view())) [[unlikely]] {
        fail(SessionError::OutOfMemory);
        return Step::Failed;
      }
      continue;
    }
    if (status == KrbStatus::Ok) {
      // Signed in again with the new password, on a new connection (the tickets of the old one are no longer of use).
      const bool kept = credentials().password.assign(new_password.view());
      new_password.wipe();
      if (!kept) [[unlikely]] {
        fail(SessionError::OutOfMemory);
        return Step::Failed;
      }
      kerberos_tickets_->clear();
      fail(SessionError::AuthenticationFailed);   // (cleared by connect_and_run before the new connection)
      return Step::Reconnect;
    }
    new_password.wipe();
    switch (status) {
      case KrbStatus::WrongPassword:
        // The old password is not right after all: asked for again.
        kerberos_tickets_->clear();
        fail(SessionError::AuthenticationFailed);
        return Step::Retry;
      case KrbStatus::OutOfMemory:
        fail(SessionError::OutOfMemory);
        return Step::Failed;
      case KrbStatus::NoRealm:
      case KrbStatus::NoKdc:
      case KrbStatus::NoPasswordService:
      case KrbStatus::UnknownClient:
        // A local account of the server, or a domain that cannot be reached from here.
        fail(SessionError::ServerDenied, kChangeThere);
        return Step::Failed;
      case KrbStatus::ArmorRequired:
        fail(SessionError::ServerDenied,
             "Your password has expired. The domain takes only armored (FAST) requests, which need a domain-joined computer: change it there.");
        return Step::Failed;
      default: {
        String text(allocator());
        if (!text.assign("Your password has expired and could not be changed: ") || !text.append(kerberos::krb_status_name(status)) || !text.append("."))
            [[unlikely]] {
          fail(SessionError::OutOfMemory);
          return Step::Failed;
        }
        fail(SessionError::ServerDenied, text.view());
        return Step::Failed;
      }
    }
  }
  fail(SessionError::ServerDenied, kChangeThere);
  return Step::Failed;
}

}  // namespace network::remote::rdp
