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
// The numbers of Oracle's network protocol: TNS, which carries packets, and TTC, the messages inside of its data packets. What is here is what a server from
// 12.1 (the first with 32-bit packet lengths) to 23ai needs. Oracle publishes neither; the numbers are those that its own open source drivers use.
#pragma once
#include <stdint.h>

namespace database::oracle {

constexpr uint16_t kDefaultPort = 1521;
constexpr uint32_t kPacketHeader = 8;

// The kinds of packets.
namespace packet {
constexpr uint8_t kConnect = 1, kAccept = 2, kRefuse = 4, kRedirect = 5, kData = 6, kResend = 11, kMarker = 12, kControl = 14;
// Flags in the header.
constexpr uint8_t kAfterRedirect = 0x04, kTlsRenegotiation = 0x08;
// Flags before the body of a data packet.
constexpr uint16_t kEndOfFile = 0x0040, kEndOfResponse = 0x2000;
// What a marker says.
constexpr uint8_t kBreak = 1, kReset = 2, kInterrupt = 3;
// What a control packet says.
constexpr uint16_t kNotification = 8, kNoOutOfBand = 9;
}  // namespace packet

// The versions of TNS.
constexpr uint16_t kTnsWanted = 319, kTnsMinimum = 300, kTnsLongLengths = 315, kTnsSecondFlags = 318, kTnsEndOfResponse = 319;
constexpr uint32_t kSduSize = 8192;
constexpr uint32_t kMaxPacket = 2u << 20;   // (a packet is never longer than the size agreed on, at most 2 MiB)
// What a server offers when it accepts a connection.
constexpr uint8_t kNativeEncryptionRequired = 0x10;
constexpr uint32_t kAcceptFastAuth = 0x10000000, kAcceptEndOfResponse = 0x02000000;

// The kinds of messages.
namespace message {
constexpr uint8_t kProtocol = 1, kDataTypes = 2, kFunction = 3, kError = 4, kRowHeader = 6, kRowData = 7, kParameter = 8, kStatus = 9, kIoVector = 11, kLobData = 14, kWarning = 15,
                  kDescribe = 16, kPiggyback = 17, kFlushOutBinds = 19, kBitVector = 21, kServerPiggyback = 23, kImplicitResults = 27, kEndOfResponse = 29, kToken = 33, kFastAuth = 34;
}  // namespace message

// The functions a client can call.
namespace function {
constexpr uint8_t kFetch = 5, kLogoff = 9, kCommit = 14, kRollback = 15, kExecute = 94, kLob = 96, kCloseCursors = 105, kAuthenticate = 115, kStartSession = 118, kPing = 147;
}  // namespace function

// What both sides can do grows with the "field version".
namespace version {
constexpr uint8_t k12_1 = 7, k12_2 = 8, k12_2_1 = 9, k18_1_1 = 11, k19_1_1 = 13, k20_1 = 14, k23_1 = 17, k23_1_1 = 18, k23_1_3 = 20, k23_4 = 24;
constexpr uint8_t kNewest = k23_4;
}  // namespace version

// How a user logs in.
namespace mode {
constexpr uint32_t kLogon = 1, kSysDba = 0x20, kSysOper = 0x40, kWithPassword = 0x100, kSysAsm = 0x400000, kSysBackup = 0x1000000, kSysDg = 0x2000000, kSysKm = 0x4000000, kSysRac = 0x8000000;
}  // namespace mode

// The types of columns and parameters.
namespace type {
constexpr uint8_t kVarchar = 1, kNumber = 2, kLong = 8, kRowid = 11, kDate = 12, kRaw = 23, kLongRaw = 24, kChar = 96, kBinaryFloat = 100, kBinaryDouble = 101, kCursor = 102, kObject = 109,
                  kClob = 112, kBlob = 113, kBfile = 114, kJson = 119, kVector = 127, kTimestamp = 180, kTimestampTz = 181, kIntervalYm = 182, kIntervalDs = 183, kUrowid = 208,
                  kTimestampLtz = 231, kBoolean = 252;
}  // namespace type

// The character sets that matter here, by Oracle's numbers.
namespace charset {
constexpr uint16_t kUtf8Old = 871, kUtf8 = 873, kUtf16 = 2000;
constexpr uint8_t kDatabaseForm = 1, kNationalForm = 2;   // whether text is in the database's set or in the national one (NVARCHAR2 and the like)
}  // namespace charset

// What to do with a statement (the options of kExecute).
namespace option {
constexpr uint32_t kParse = 0x1, kBind = 0x8, kDefine = 0x10, kExecute = 0x20, kFetch = 0x40, kCommit = 0x100, kPlsqlBind = 0x400, kNotPlsql = 0x8000;
constexpr uint32_t kImplicitResults = 0x8000;   // (in the second word of flags)
}  // namespace option

// Operations on large objects.
namespace lob {
constexpr uint32_t kLength = 0x1, kRead = 0x2, kWrite = 0x40, kFileOpen = 0x100, kCreateTemporary = 0x110, kFreeTemporary = 0x111, kFileClose = 0x200, kArray = 0x80000;
constexpr uint32_t kReadOnly = 11, kSessionDuration = 10;
constexpr uint32_t kPrefetch = 0x2000000;   // in the description of a column: send the contents with the row
}  // namespace lob

// Bits in the answer to a call.
constexpr uint32_t kTransactionOpen = 0x2;
constexpr uint8_t kCompiledWithErrors = 0x20;

// Errors that mean something to the driver.
constexpr uint32_t kNoDataFound = 1403, kInterrupted = 1013;

}  // namespace database::oracle
