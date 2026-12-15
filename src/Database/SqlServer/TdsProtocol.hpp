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

// The numbers of SQL Server's protocol, TDS 7.4 (the open specification [MS-TDS]): what kinds of message there are, what the pieces of an answer are
// called, and what the types of columns are. A message (a login, a batch of SQL, an answer) travels in packets of at most the size that both sides agreed
// on, each with a header of eight bytes: type, status, length (big endian, with the header), process id, number, window. Inside, numbers are little endian
// and text is UTF-16.
#pragma once
#include <stdint.h>

namespace database::sqlserver {

constexpr uint16_t kDefaultPort = 1433;

constexpr uint32_t kTds72 = 0x72090002;   // SQL Server 2005: the oldest whose answers have this shape
constexpr uint32_t kTds74 = 0x74000004;   // SQL Server 2012 and later

constexpr uint32_t kTds80 = 0x08000000;   // the same inside TLS from the first byte ("strict"), SQL Server 2022 and later
constexpr const char* kTds80Alpn = "tds/8.0";

// SQL Server Browser: the service that knows the ports of a machine's instances, over UDP ([MC-SQLR]).
constexpr uint16_t kBrowserPort = 1434;
constexpr uint8_t kBrowserAskInstance = 0x04, kBrowserAnswer = 0x05;

constexpr uint32_t kPacketHeader = 8;
constexpr uint32_t kInitialPacketSize = 4096;   // until the server says otherwise
constexpr uint32_t kWantedPacketSize = 8000;
constexpr uint32_t kMinPacketSize = 512, kMaxPacketSize = 32767;

// The type byte of a packet.
namespace packet {
constexpr uint8_t kBatch = 0x01, kRpc = 0x03, kAnswer = 0x04, kAttention = 0x06, kLogin = 0x10, kPrelogin = 0x12, kSspiMessage = 0x11;
constexpr uint8_t kEndOfMessage = 0x01;   // in the status byte
}  // namespace packet

// What an answer is made of: a byte that says what comes, and then that.
namespace token {
constexpr uint8_t kReturnStatus = 0x79, kColumns = 0x81, kAltColumns = 0x88, kTableName = 0xA4, kColumnInfo = 0xA5, kOrder = 0xA9, kError = 0xAA, kInfo = 0xAB,
                  kReturnValue = 0xAC, kLoginAck = 0xAD, kFeatureAck = 0xAE, kRow = 0xD1, kNullRow = 0xD2, kAltRow = 0xD3, kEnvironment = 0xE3, kSessionState = 0xE4,
                  kSspi = 0xED, kFederatedInfo = 0xEE, kDone = 0xFD, kDoneProcedure = 0xFE, kDoneInProcedure = 0xFF;
}  // namespace token

// The status of a DONE token.
namespace done {
constexpr uint32_t kMore = 0x0001, kError = 0x0002, kCount = 0x0010, kAttention = 0x0020, kServerError = 0x0100;
}  // namespace done

// What an ENVCHANGE token says has changed.
namespace environment {
constexpr uint8_t kDatabase = 1, kPacketSize = 4, kCollation = 7, kBeginTransaction = 8, kCommitTransaction = 9, kRollbackTransaction = 10, kTransactionEnded = 17, kRouting = 20;
}  // namespace environment

// The types of columns and parameters.
namespace type {
constexpr uint8_t kNull = 0x1F, kInt1 = 0x30, kBit = 0x32, kInt2 = 0x34, kInt4 = 0x38, kSmallDateTime = 0x3A, kReal = 0x3B, kMoney = 0x3C, kDateTime = 0x3D, kFloat = 0x3E,
                  kSmallMoney = 0x7A, kInt8 = 0x7F;                                                                              // always the same size, never NULL
constexpr uint8_t kGuid = 0x24, kIntN = 0x26, kDate = 0x28, kTime = 0x29, kDateTime2 = 0x2A, kDateTimeOffset = 0x2B, kDecimal = 0x37, kNumeric = 0x3F, kBitN = 0x68, kDecimalN = 0x6A,
                  kNumericN = 0x6C, kFloatN = 0x6D, kMoneyN = 0x6E, kDateTimeN = 0x6F, kOldVarBinary = 0x25, kOldVarChar = 0x27, kOldBinary = 0x2D, kOldChar = 0x2F;   // a length byte
constexpr uint8_t kVarBinary = 0xA5, kVarChar = 0xA7, kBinary = 0xAD, kChar = 0xAF, kNVarChar = 0xE7, kNChar = 0xEF;             // two length bytes, or in chunks (the (max) types)
constexpr uint8_t kImage = 0x22, kText = 0x23, kVariant = 0x62, kNText = 0x63, kUdt = 0xF0, kXml = 0xF1;
}  // namespace type

}  // namespace database::sqlserver
