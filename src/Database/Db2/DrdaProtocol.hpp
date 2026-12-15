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

// The numbers of DRDA, the protocol of IBM's Db2 (the Open Group's standard "DRDA, Version 5": volume 1 says who sends what when, volume 2 how columns and
// rows are described, volume 3 what the messages are called). Everything that is said is an object: two bytes of length, two of "code point" (which object it
// is), and its content, often more objects. Commands and their answers travel in "DSS" segments, each with a header of six bytes: length, 0xD0, kind, and a
// number that says which command an answer is for. Lengths are big endian; the numbers in rows are as the side that sends them has them.
#pragma once
#include <stdint.h>

namespace database::db2 {

constexpr uint16_t kDefaultPort = 50000;

constexpr uint32_t kDssHeader = 6;
constexpr uint32_t kMaxSegment = 32767;       // the longest DSS, or piece of one
constexpr uint8_t kDssMagic = 0xD0;

// The fourth byte of a DSS header.
namespace dss {
constexpr uint8_t kCommand = 1, kReply = 2, kObject = 3, kKindMask = 0x0F;
constexpr uint8_t kChained = 0x40;            // another DSS follows
constexpr uint8_t kSameNumber = 0x10;         // and it has the same number as this one
}  // namespace dss

// --- Code points
namespace cp {
// The start of a session.
constexpr uint16_t kExcsat = 0x1041, kExcsatRd = 0x1443, kAccSec = 0x106D, kAccSecRd = 0x14AC, kSecChk = 0x106E, kSecChkRm = 0x1219, kAccRdb = 0x2001, kAccRdbRm = 0x2201;
constexpr uint16_t kExtNam = 0x115E, kSrvNam = 0x116D, kSrvRlsLv = 0x115A, kMgrLvlLs = 0x1404, kSrvClsNm = 0x1147;
constexpr uint16_t kAgent = 0x1403, kSqlAm = 0x2407, kCmnTcpIp = 0x1474, kRdb = 0x240F, kSecMgr = 0x1440, kUnicodeMgr = 0x1C08;   // the "managers" whose levels are agreed on
constexpr uint16_t kSecMec = 0x11A2, kSecChkCd = 0x11A4, kSecTkn = 0x11DC, kEncAlg = 0x1909, kEncKeyLen = 0x190A, kUsrId = 0x11A0, kPassword = 0x11A1;
constexpr uint16_t kRdbNam = 0x2110, kRdbAccCl = 0x210F, kPrdId = 0x112E, kTypDefNam = 0x002F, kTypDefOvr = 0x0035, kCrrTkn = 0x2135, kRdbIntTkn = 0x2103;
constexpr uint16_t kCcsidSbc = 0x119C, kCcsidDbc = 0x119D, kCcsidMbc = 0x119E;
// Commands.
constexpr uint16_t kBgnBnd = 0x2002, kBndSqlStt = 0x2004, kClsQry = 0x2005, kCntQry = 0x2006, kDscSqlStt = 0x2008, kEndBnd = 0x2009, kExcSqlStt = 0x200B, kOpnQry = 0x200C, kPrpSqlStt = 0x200D,
                   kRdbCmm = 0x200E, kRdbRllBck = 0x200F, kGetNxtChk = 0x2015, kIntRdbRqs = 0x2003;
// What goes with commands and answers.
constexpr uint16_t kSqlDta = 0x2412, kSqlDtaRd = 0x2413, kSqlStt = 0x2414, kSqlCard = 0x2408, kSqlDard = 0x2411, kSqlCinRd = 0x240B, kSqlRslRd = 0x240E, kQryDsc = 0x241A, kQryDta = 0x241B,
                   kExtDta = 0x146C, kFdoDsc = 0x0010, kFdoDta = 0x147A, kMonitorRd = 0x1C00, kPiggyBack = 0xC000;
// Parameters.
constexpr uint16_t kPkgNamCt = 0x2112, kPkgNamCsn = 0x2113, kPkgSnLst = 0x2139, kRtnSqlDa = 0x2116, kTypSqlDa = 0x2146, kRdbCmtOk = 0x2105, kOutExp = 0x2111, kQryBlkSz = 0x2114,
                   kMaxBlkExt = 0x2141, kMaxRslCnt = 0x2140, kRslSetFlg = 0x2142, kQryInsId = 0x215B, kQryClsImp = 0x215D, kRtnExtDta = 0x2148, kDynDtaFmt = 0x214B, kFrePrvRef = 0x214C,
                   kGetNxtLen = 0x214E, kGetNxtRef = 0x214F, kEndRef = 0x2163, kLstChk = 0x2164, kPkgIsoLvl = 0x2124, kMaxSctNbr = 0x2127, kQryBlkCtl = 0x2132;
constexpr uint16_t kSvrCod = 0x1149, kPrcCnvCd = 0x113F, kSynErrCd = 0x114A, kCodPnt = 0x000C, kRscNam = 0x112D, kRsnCod = 0x1127, kSrvDgn = 0x1153;
// Reply messages.
constexpr uint16_t kMgrLvlRm = 0x1210, kMgrDepRm = 0x1218, kCmdAthRm = 0x121C, kAgnPrmRm = 0x1232, kRscLmtRm = 0x1233, kPrcCnvRm = 0x1245, kCmdCmpRm = 0x124B, kSyntaxRm = 0x124C,
                   kCmdNspRm = 0x1250, kPrmNspRm = 0x1251, kValNspRm = 0x1252, kObjNspRm = 0x1253, kCmdChkRm = 0x1254, kTrgNspRm = 0x125F, kQryNopRm = 0x2202, kRdbNacRm = 0x2204,
                   kOpnQryRm = 0x2205, kPkgBnaRm = 0x2206, kRdbAccRm = 0x2207, kBgnBndRm = 0x2208, kPkgBpaRm = 0x2209, kDscInvRm = 0x220A, kEndQryRm = 0x220B, kEndUowRm = 0x220C, kAbnUowRm = 0x220D,
                   kDtaMchRm = 0x220E, kQryPopRm = 0x220F, kRdbNfnRm = 0x2211, kOpnQflRm = 0x2212, kSqlErrRm = 0x2213, kEndDtaRm = 0x2214, kRdbUpdRm = 0x2218, kRslSetRm = 0x2219, kRdbAflRm = 0x221A,
                   kCmdVltRm = 0x221D, kCmmRqsRm = 0x2225, kRdbAthRm = 0x22CB;
}  // namespace cp

constexpr uint8_t kTrue = 0xF1, kFalse = 0xF0;   // (the digits 1 and 0 in EBCDIC)

// How bad what a reply message reports is (SVRCOD).
namespace severity {
constexpr uint16_t kInfo = 0, kWarning = 4, kError = 8, kSevere = 16, kAccessDamage = 20, kPermanentDamage = 24, kSessionDamage = 32;
}  // namespace severity

// The ways to log in (SECMEC).
namespace secmec {
constexpr uint16_t kPlain = 3;                // user and password as they are
constexpr uint16_t kUserOnly = 4;             // the server believes who the client says it is
constexpr uint16_t kEncryptedPassword = 7;    // the user as it is, the password encrypted
constexpr uint16_t kEncryptedBoth = 9;        // both encrypted
constexpr uint16_t kKerberos = 11, kPlugin = 15;
}  // namespace secmec

constexpr uint16_t kEncryptDes = 1, kEncryptAes = 2;      // ENCALG
constexpr uint16_t kUnicode = 1208;                       // the CCSID of UTF-8

// --- The types of values in rows (FD:OCA's "environmental" types). An odd number is the type before it that can be NULL: a byte then says whether it is.
namespace fd {
constexpr uint8_t kInteger = 0x02, kSmall = 0x04, kOneByte = 0x06, kFloat16 = 0x08, kDouble = 0x0A, kReal = 0x0C, kPacked = 0x0E, kZoned = 0x10, kNumericText = 0x12, kResultLocator = 0x14,
                  kBigInt = 0x16, kBlobLocator = 0x18, kClobLocator = 0x1A, kDbClobLocator = 0x1C, kRowId = 0x1E, kDate = 0x20, kTime = 0x22, kTimestamp = 0x24, kFixedBytes = 0x26,
                  kBytes = 0x28, kLongBytes = 0x2A, kBytesToNul = 0x2C, kTextToNul = 0x2E, kChar = 0x30, kVarChar = 0x32, kLongVarChar = 0x34, kGraphic = 0x36, kVarGraphic = 0x38,
                  kLongVarGraphic = 0x3A, kMixedChar = 0x3C, kMixedVarChar = 0x3E, kMixedLong = 0x40, kMixedToNul = 0x42, kPascalBytes = 0x44, kPascalText = 0x46, kPascalMixed = 0x48,
                  kDataLink = 0x4C, kMixedDataLink = 0x4E, kDecFloat = 0xBA, kBoolean = 0xBE, kBinary = 0xC0, kVarBinary = 0xC2, kXml = 0xC6, kBlob = 0xC8, kClob = 0xCA, kDbClob = 0xCC,
                  kMixedClob = 0xCE, kXmlText = 0xF4, kXmlInternal = 0xF6, kXmlTextExternal = 0xF8;
constexpr uint8_t kMayBeNull = 1;
// The first byte of the place holder of a large object that is nine bytes long.
constexpr uint8_t kInline = 1, kExternal = 2, kReference = 3;
}  // namespace fd

// --- The types of columns as Db2's catalog and SQLDA number them (SQLTYPE). Odd: can be NULL.
namespace sqltype {
constexpr uint16_t kDate = 384, kTime = 388, kTimestamp = 392, kDataLink = 396, kBlob = 404, kClob = 408, kDbClob = 412, kVarChar = 448, kChar = 452, kLongVarChar = 456, kTextToNul = 460,
                   kVarGraphic = 464, kGraphic = 468, kLongVarGraphic = 472, kPascalText = 476, kFloat = 480, kDecimal = 484, kZoned = 488, kBigInt = 492, kInteger = 496, kSmallInt = 500,
                   kNumeric = 504, kRowId = 904, kVarBinary = 908, kBinary = 912, kBlobLocator = 960, kClobLocator = 964, kDbClobLocator = 968, kXml = 988, kDecFloat = 996, kBoolean = 2436,
                   kTimestampZone = 2448;
}  // namespace sqltype

}  // namespace database::db2
