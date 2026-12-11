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
// The values of the PC/SC interface as Windows defines them (winscard.h, winsmcrd.h, scarderr.h): the return codes, the protocols, the
// share modes and dispositions, the card states of SCardStatus, the reader state bits of SCardGetStatusChange and the attribute ids of
// SCardGetAttrib. The resource manager (SmartCardManager.hpp) and the Remote Desktop smart-card redirection (MS-RDPESC) both
// speak in them, so a code passes from one to the other unchanged.
#pragma once
#include <stdint.h>

namespace smartcard {

// Return codes (scarderr.h). Every function of the resource manager returns one of these, or a Win32 error code where Windows does.
namespace scard {
constexpr uint32_t kSuccess = 0x00000000, kInternalError = 0x80100001, kCancelled = 0x80100002, kInvalidHandle = 0x80100003,
                   kInvalidParameter = 0x80100004, kInvalidTarget = 0x80100005, kNoMemory = 0x80100006, kWaitedTooLong = 0x80100007,
                   kInsufficientBuffer = 0x80100008, kUnknownReader = 0x80100009, kTimeout = 0x8010000A, kSharingViolation = 0x8010000B,
                   kNoSmartcard = 0x8010000C, kUnknownCard = 0x8010000D, kCantDispose = 0x8010000E, kProtoMismatch = 0x8010000F,
                   kNotReady = 0x80100010, kInvalidValue = 0x80100011, kSystemCancelled = 0x80100012, kCommError = 0x80100013,
                   kUnknownError = 0x80100014, kInvalidAtr = 0x80100015, kNotTransacted = 0x80100016, kReaderUnavailable = 0x80100017,
                   kShutdown = 0x80100018, kPciTooSmall = 0x80100019, kReaderUnsupported = 0x8010001A, kDuplicateReader = 0x8010001B,
                   kCardUnsupported = 0x8010001C, kNoService = 0x8010001D, kServiceStopped = 0x8010001E, kUnexpected = 0x8010001F,
                   kIccInstallation = 0x80100020, kIccCreateOrder = 0x80100021, kUnsupportedFeature = 0x80100022, kDirNotFound = 0x80100023,
                   kFileNotFound = 0x80100024, kNoDir = 0x80100025, kNoFile = 0x80100026, kNoAccess = 0x80100027, kWriteTooMany = 0x80100028,
                   kBadSeek = 0x80100029, kInvalidChv = 0x8010002A, kUnknownResMng = 0x8010002B, kNoSuchCertificate = 0x8010002C,
                   kCertificateUnavailable = 0x8010002D, kNoReadersAvailable = 0x8010002E, kCommDataLost = 0x8010002F, kNoKeyContainer = 0x80100030,
                   kServerTooBusy = 0x80100031, kPinCacheExpired = 0x80100032, kNoPinCache = 0x80100033, kReadOnlyCard = 0x80100034,
                   kUnsupportedCard = 0x80100065, kUnresponsiveCard = 0x80100066, kUnpoweredCard = 0x80100067, kResetCard = 0x80100068,
                   kRemovedCard = 0x80100069, kSecurityViolation = 0x8010006A, kWrongChv = 0x8010006B, kChvBlocked = 0x8010006C, kEof = 0x8010006D,
                   kCancelledByUser = 0x8010006E, kCardNotAuthenticated = 0x8010006F, kCacheItemNotFound = 0x80100070, kCacheItemStale = 0x80100071,
                   kCacheItemTooBig = 0x80100072;
// Win32 codes Windows answers with where no SCARD_ code fits.
constexpr uint32_t kErrorInvalidFunction = 0x00000001, kErrorNotSupported = 0x00000032, kErrorInvalidParameter = 0x00000057;
}  // namespace scard

// SCARD_SCOPE_*.
constexpr uint32_t kScopeUser = 0, kScopeTerminal = 1, kScopeSystem = 2;
// SCARD_PROTOCOL_*.
constexpr uint32_t kProtocolUndefined = 0, kProtocolT0 = 1, kProtocolT1 = 2, kProtocolRaw = 0x00010000, kProtocolDefault = 0x80000000;
constexpr uint32_t kProtocolOptimal = 0;
// SCARD_SHARE_*.
constexpr uint32_t kShareExclusive = 1, kShareShared = 2, kShareDirect = 3;
// SCARD_LEAVE_CARD ... SCARD_EJECT_CARD (disposition and initialization).
constexpr uint32_t kLeaveCard = 0, kResetCard = 1, kUnpowerCard = 2, kEjectCard = 3;
// SCardStatus's dwState.
constexpr uint32_t kStateUnknown = 0, kAbsent = 1, kPresent = 2, kSwallowed = 3, kPowered = 4, kNegotiable = 5, kSpecific = 6;
// SCARD_READERSTATE dwCurrentState / dwEventState bits (the upper 16 bits of dwEventState count the card events of the reader).
constexpr uint32_t kStateUnaware = 0x0000, kStateIgnore = 0x0001, kStateChanged = 0x0002, kStateUnknownBit = 0x0004, kStateUnavailable = 0x0008,
                   kStateEmpty = 0x0010, kStatePresent = 0x0020, kStateAtrMatch = 0x0040, kStateExclusive = 0x0080, kStateInUse = 0x0100,
                   kStateMute = 0x0200, kStateUnpowered = 0x0400;
constexpr uint32_t kInfinite = 0xFFFFFFFF;
// The pseudo reader whose state changes when a reader comes or goes.
constexpr const char* kPnpNotification = "\\\\?PnP?\\Notification";
// The reader groups every reader is in.
constexpr const char* kAllReaders = "SCard$AllReaders";
constexpr const char* kDefaultReaders = "SCard$DefaultReaders";
constexpr const char* kLocalReaders = "SCard$LocalReaders";
constexpr const char* kSystemReaders = "SCard$SystemReaders";
// SCARD_READER_TYPE_* (SCardGetDeviceTypeId).
constexpr uint32_t kReaderTypeSerial = 0x01, kReaderTypeParallel = 0x02, kReaderTypeKeyboard = 0x04, kReaderTypeScsi = 0x08, kReaderTypeIde = 0x10,
                   kReaderTypeUsb = 0x20, kReaderTypePcmcia = 0x40, kReaderTypeTpm = 0x80, kReaderTypeVendor = 0xF0;

// SCARD_ATTR_* (winsmcrd.h): class << 16 | tag.
namespace attr {
constexpr uint32_t kVendorName = 0x00010100, kVendorIfdType = 0x00010101, kVendorIfdVersion = 0x00010102, kVendorIfdSerialNo = 0x00010103,
                   kChannelId = 0x00020110, kAsyncProtocolTypes = 0x00030120, kDefaultClk = 0x00030121, kMaxClk = 0x00030122,
                   kDefaultDataRate = 0x00030123, kMaxDataRate = 0x00030124, kMaxIfsd = 0x00030125, kSyncProtocolTypes = 0x00030126,
                   kPowerMgmtSupport = 0x00040131, kUserToCardAuthDevice = 0x00050140, kUserAuthInputDevice = 0x00050142,
                   kCharacteristics = 0x00060150, kCurrentProtocolType = 0x00080201, kCurrentClk = 0x00080202, kCurrentF = 0x00080203,
                   kCurrentD = 0x00080204, kCurrentN = 0x00080205, kCurrentW = 0x00080206, kCurrentIfsc = 0x00080207, kCurrentIfsd = 0x00080208,
                   kCurrentBwt = 0x00080209, kCurrentCwt = 0x0008020A, kCurrentEbcEncoding = 0x0008020B, kExtendedBwt = 0x0008020C,
                   kIccPresence = 0x00090300, kIccInterfaceStatus = 0x00090301, kCurrentIoState = 0x00090302, kAtrString = 0x00090303,
                   kIccTypePerAtr = 0x00090304, kEscReset = 0x0007A000, kEscCancel = 0x0007A003, kEscAuthRequest = 0x0007A005, kMaxInput = 0x0007A007,
                   kDeviceUnit = 0x7FFF0001, kDeviceInUse = 0x7FFF0002, kDeviceFriendlyNameA = 0x7FFF0003, kDeviceSystemNameA = 0x7FFF0004,
                   kDeviceFriendlyNameW = 0x7FFF0005, kDeviceSystemNameW = 0x7FFF0006, kSupressT1IfsRequest = 0x7FFF0007;
}  // namespace attr

// SCardControl codes: SCARD_CTL_CODE(n) = CTL_CODE(FILE_DEVICE_SMARTCARD, n, METHOD_BUFFERED, FILE_ANY_ACCESS).
constexpr uint32_t scard_ctl_code(uint32_t function) { return (0x31u << 16) | (function << 2); }
namespace ioctl {
constexpr uint32_t kPower = scard_ctl_code(1), kGetAttribute = scard_ctl_code(2), kSetAttribute = scard_ctl_code(3), kConfiscate = scard_ctl_code(4),
                   kTransmit = scard_ctl_code(5), kEject = scard_ctl_code(6), kSwallow = scard_ctl_code(7), kIsPresent = scard_ctl_code(10),
                   kIsAbsent = scard_ctl_code(11), kSetProtocol = scard_ctl_code(12), kGetState = scard_ctl_code(14), kGetLastError = scard_ctl_code(15),
                   kGetPerfCntr = scard_ctl_code(16);
// PC/SC part 10: CM_IOCTL_GET_FEATURE_REQUEST, and the features it lists (FEATURE_* tags).
constexpr uint32_t kGetFeatureRequest = scard_ctl_code(3400);
constexpr uint32_t kCcidEscape = scard_ctl_code(3500);   // (pcsc-lite's IOCTL_SMARTCARD_VENDOR_IFD_EXCHANGE, the code FEATURE_CCID_ESC_COMMAND names)
constexpr uint32_t kVerifyPinDirect = scard_ctl_code(3506), kModifyPinDirect = scard_ctl_code(3507), kIfdPinProperties = scard_ctl_code(3510);
constexpr uint8_t kFeatureVerifyPinDirect = 0x06, kFeatureModifyPinDirect = 0x07, kFeatureIfdPinProperties = 0x0A, kFeatureCcidEscCommand = 0x13;
}  // namespace ioctl

// The card's ATR is at most 33 bytes; MS-RDPESC and SCARD_READERSTATE carry 36.
constexpr uint32_t kMaxAtr = 33, kReaderStateAtrBytes = 36;

}  // namespace smartcard
