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

// Byte layouts of the falcon firmware structures of docs/Hardware/Nvidia/Falcon.Structures.md, generated from its tables by
// generate_tables.py beside this file: do not edit. One namespace per structure: kSize, and for every field its offset k<Field>
// with its size k<Field>Bytes, or for a field of an array of structures the offset in element 0 and the element stride.
// All fields are little-endian.
#pragma once
#include <stdint.h>

namespace hardware::nv_falcon::layout {

namespace WprHeader {
inline constexpr uint32_t kSize = 20;
inline constexpr uint32_t kFalconId = 0x0, kFalconIdBytes = 4;
inline constexpr uint32_t kLsbOffset = 0x4, kLsbOffsetBytes = 4;
inline constexpr uint32_t kBootstrapOwner = 0x8, kBootstrapOwnerBytes = 4;
inline constexpr uint32_t kLazyBootstrap = 0xc, kLazyBootstrapBytes = 4;
inline constexpr uint32_t kStatus = 0x10, kStatusBytes = 4;
}  // namespace WprHeader

namespace WprHeaderV1 {
inline constexpr uint32_t kSize = 24;
inline constexpr uint32_t kFalconId = 0x0, kFalconIdBytes = 4;
inline constexpr uint32_t kLsbOffset = 0x4, kLsbOffsetBytes = 4;
inline constexpr uint32_t kBootstrapOwner = 0x8, kBootstrapOwnerBytes = 4;
inline constexpr uint32_t kLazyBootstrap = 0xc, kLazyBootstrapBytes = 4;
inline constexpr uint32_t kBinVersion = 0x10, kBinVersionBytes = 4;
inline constexpr uint32_t kStatus = 0x14, kStatusBytes = 4;
}  // namespace WprHeaderV1

namespace WprHeaderV2 {
inline constexpr uint32_t kSize = 32;
inline constexpr uint32_t kHdrIdentifier = 0x0, kHdrIdentifierBytes = 2;
inline constexpr uint32_t kHdrVersion = 0x2, kHdrVersionBytes = 2;
inline constexpr uint32_t kHdrSize = 0x4, kHdrSizeBytes = 4;
inline constexpr uint32_t kWprFalconId = 0x8, kWprFalconIdBytes = 4;
inline constexpr uint32_t kWprLsbOffset = 0xc, kWprLsbOffsetBytes = 4;
inline constexpr uint32_t kWprBootstrapOwner = 0x10, kWprBootstrapOwnerBytes = 4;
inline constexpr uint32_t kWprLazyBootstrap = 0x14, kWprLazyBootstrapBytes = 4;
inline constexpr uint32_t kWprBinVersion = 0x18, kWprBinVersionBytes = 4;
inline constexpr uint32_t kWprStatus = 0x1c, kWprStatusBytes = 4;
}  // namespace WprHeaderV2

namespace LsfSignature {
inline constexpr uint32_t kSize = 76;
inline constexpr uint32_t kPrdKeys = 0x0, kPrdKeysBytes = 32;
inline constexpr uint32_t kDbgKeys = 0x20, kDbgKeysBytes = 32;
inline constexpr uint32_t kBPrdPresent = 0x40, kBPrdPresentBytes = 4;
inline constexpr uint32_t kBDbgPresent = 0x44, kBDbgPresentBytes = 4;
inline constexpr uint32_t kFalconId = 0x48, kFalconIdBytes = 4;
}  // namespace LsfSignature

namespace LsfSignatureV1 {
inline constexpr uint32_t kSize = 192;
inline constexpr uint32_t kPrdKeys = 0x0, kPrdKeysBytes = 32;
inline constexpr uint32_t kDbgKeys = 0x20, kDbgKeysBytes = 32;
inline constexpr uint32_t kBPrdPresent = 0x40, kBPrdPresentBytes = 4;
inline constexpr uint32_t kBDbgPresent = 0x44, kBDbgPresentBytes = 4;
inline constexpr uint32_t kFalconId = 0x48, kFalconIdBytes = 4;
inline constexpr uint32_t kSupportsVersioning = 0x4c, kSupportsVersioningBytes = 4;
inline constexpr uint32_t kVersion = 0x50, kVersionBytes = 4;
inline constexpr uint32_t kDepmapCount = 0x54, kDepmapCountBytes = 4;
inline constexpr uint32_t kDepmap = 0x58, kDepmapBytes = 88;
inline constexpr uint32_t kKdf = 0xb0, kKdfBytes = 16;
}  // namespace LsfSignatureV1

namespace LsbHeaderTail {
inline constexpr uint32_t kSize = 48;
inline constexpr uint32_t kUcodeOff = 0x0, kUcodeOffBytes = 4;
inline constexpr uint32_t kUcodeSize = 0x4, kUcodeSizeBytes = 4;
inline constexpr uint32_t kDataSize = 0x8, kDataSizeBytes = 4;
inline constexpr uint32_t kBlCodeSize = 0xc, kBlCodeSizeBytes = 4;
inline constexpr uint32_t kBlImemOff = 0x10, kBlImemOffBytes = 4;
inline constexpr uint32_t kBlDataOff = 0x14, kBlDataOffBytes = 4;
inline constexpr uint32_t kBlDataSize = 0x18, kBlDataSizeBytes = 4;
inline constexpr uint32_t kAppCodeOff = 0x1c, kAppCodeOffBytes = 4;
inline constexpr uint32_t kAppCodeSize = 0x20, kAppCodeSizeBytes = 4;
inline constexpr uint32_t kAppDataOff = 0x24, kAppDataOffBytes = 4;
inline constexpr uint32_t kAppDataSize = 0x28, kAppDataSizeBytes = 4;
inline constexpr uint32_t kFlags = 0x2c, kFlagsBytes = 4;
}  // namespace LsbHeaderTail

namespace LsbHeader {
inline constexpr uint32_t kSize = 124;
inline constexpr uint32_t kSignaturePrdKeys = 0x0, kSignaturePrdKeysBytes = 32;
inline constexpr uint32_t kSignatureDbgKeys = 0x20, kSignatureDbgKeysBytes = 32;
inline constexpr uint32_t kSignatureBPrdPresent = 0x40, kSignatureBPrdPresentBytes = 4;
inline constexpr uint32_t kSignatureBDbgPresent = 0x44, kSignatureBDbgPresentBytes = 4;
inline constexpr uint32_t kSignatureFalconId = 0x48, kSignatureFalconIdBytes = 4;
inline constexpr uint32_t kTailUcodeOff = 0x4c, kTailUcodeOffBytes = 4;
inline constexpr uint32_t kTailUcodeSize = 0x50, kTailUcodeSizeBytes = 4;
inline constexpr uint32_t kTailDataSize = 0x54, kTailDataSizeBytes = 4;
inline constexpr uint32_t kTailBlCodeSize = 0x58, kTailBlCodeSizeBytes = 4;
inline constexpr uint32_t kTailBlImemOff = 0x5c, kTailBlImemOffBytes = 4;
inline constexpr uint32_t kTailBlDataOff = 0x60, kTailBlDataOffBytes = 4;
inline constexpr uint32_t kTailBlDataSize = 0x64, kTailBlDataSizeBytes = 4;
inline constexpr uint32_t kTailAppCodeOff = 0x68, kTailAppCodeOffBytes = 4;
inline constexpr uint32_t kTailAppCodeSize = 0x6c, kTailAppCodeSizeBytes = 4;
inline constexpr uint32_t kTailAppDataOff = 0x70, kTailAppDataOffBytes = 4;
inline constexpr uint32_t kTailAppDataSize = 0x74, kTailAppDataSizeBytes = 4;
inline constexpr uint32_t kTailFlags = 0x78, kTailFlagsBytes = 4;
}  // namespace LsbHeader

namespace LsbHeaderV1 {
inline constexpr uint32_t kSize = 240;
inline constexpr uint32_t kSignaturePrdKeys = 0x0, kSignaturePrdKeysBytes = 32;
inline constexpr uint32_t kSignatureDbgKeys = 0x20, kSignatureDbgKeysBytes = 32;
inline constexpr uint32_t kSignatureBPrdPresent = 0x40, kSignatureBPrdPresentBytes = 4;
inline constexpr uint32_t kSignatureBDbgPresent = 0x44, kSignatureBDbgPresentBytes = 4;
inline constexpr uint32_t kSignatureFalconId = 0x48, kSignatureFalconIdBytes = 4;
inline constexpr uint32_t kSignatureSupportsVersioning = 0x4c, kSignatureSupportsVersioningBytes = 4;
inline constexpr uint32_t kSignatureVersion = 0x50, kSignatureVersionBytes = 4;
inline constexpr uint32_t kSignatureDepmapCount = 0x54, kSignatureDepmapCountBytes = 4;
inline constexpr uint32_t kSignatureDepmap = 0x58, kSignatureDepmapBytes = 88;
inline constexpr uint32_t kSignatureKdf = 0xb0, kSignatureKdfBytes = 16;
inline constexpr uint32_t kTailUcodeOff = 0xc0, kTailUcodeOffBytes = 4;
inline constexpr uint32_t kTailUcodeSize = 0xc4, kTailUcodeSizeBytes = 4;
inline constexpr uint32_t kTailDataSize = 0xc8, kTailDataSizeBytes = 4;
inline constexpr uint32_t kTailBlCodeSize = 0xcc, kTailBlCodeSizeBytes = 4;
inline constexpr uint32_t kTailBlImemOff = 0xd0, kTailBlImemOffBytes = 4;
inline constexpr uint32_t kTailBlDataOff = 0xd4, kTailBlDataOffBytes = 4;
inline constexpr uint32_t kTailBlDataSize = 0xd8, kTailBlDataSizeBytes = 4;
inline constexpr uint32_t kTailAppCodeOff = 0xdc, kTailAppCodeOffBytes = 4;
inline constexpr uint32_t kTailAppCodeSize = 0xe0, kTailAppCodeSizeBytes = 4;
inline constexpr uint32_t kTailAppDataOff = 0xe4, kTailAppDataOffBytes = 4;
inline constexpr uint32_t kTailAppDataSize = 0xe8, kTailAppDataSizeBytes = 4;
inline constexpr uint32_t kTailFlags = 0xec, kTailFlagsBytes = 4;
}  // namespace LsbHeaderV1

namespace LsbHeaderV2 {
inline constexpr uint32_t kSize = 4944;
inline constexpr uint32_t kHdrIdentifier = 0x0, kHdrIdentifierBytes = 2;
inline constexpr uint32_t kHdrVersion = 0x2, kHdrVersionBytes = 2;
inline constexpr uint32_t kHdrSize = 0x4, kHdrSizeBytes = 4;
inline constexpr uint32_t kSignatureHdrIdentifier = 0x8, kSignatureHdrIdentifierBytes = 2;
inline constexpr uint32_t kSignatureHdrVersion = 0xa, kSignatureHdrVersionBytes = 2;
inline constexpr uint32_t kSignatureHdrSize = 0xc, kSignatureHdrSizeBytes = 4;
inline constexpr uint32_t kSignatureFalconId = 0x10, kSignatureFalconIdBytes = 4;
inline constexpr uint32_t kSignaturePrdPresent = 0x14, kSignaturePrdPresentBytes = 1;
inline constexpr uint32_t kSignatureDbgPresent = 0x15, kSignatureDbgPresentBytes = 1;
inline constexpr uint32_t kSignatureReserved = 0x16, kSignatureReservedBytes = 2;
inline constexpr uint32_t kSignatureSigSize = 0x18, kSignatureSigSizeBytes = 4;
inline constexpr uint32_t kSignatureProdSig = 0x1c, kSignatureProdSigBytes = 1024;
inline constexpr uint32_t kSignatureDebugSig = 0x41c, kSignatureDebugSigBytes = 1024;
inline constexpr uint32_t kSignatureSigAlgoVer = 0x81c, kSignatureSigAlgoVerBytes = 2;
inline constexpr uint32_t kSignatureSigAlgo = 0x81e, kSignatureSigAlgoBytes = 2;
inline constexpr uint32_t kSignatureHashAlgoVer = 0x820, kSignatureHashAlgoVerBytes = 2;
inline constexpr uint32_t kSignatureHashAlgo = 0x822, kSignatureHashAlgoBytes = 2;
inline constexpr uint32_t kSignatureSigAlgoPaddingType = 0x824, kSignatureSigAlgoPaddingTypeBytes = 4;
inline constexpr uint32_t kSignatureDepmap = 0x828, kSignatureDepmapBytes = 88;
inline constexpr uint32_t kSignatureDepmapCount = 0x880, kSignatureDepmapCountBytes = 4;
inline constexpr uint32_t kSignatureSupportsVersioning = 0x884, kSignatureSupportsVersioningBytes = 1;
inline constexpr uint32_t kSignaturePad = 0x885, kSignaturePadBytes = 3;
inline constexpr uint32_t kSignatureLsUcodeVersion = 0x888, kSignatureLsUcodeVersionBytes = 4;
inline constexpr uint32_t kSignatureLsUcodeId = 0x88c, kSignatureLsUcodeIdBytes = 4;
inline constexpr uint32_t kSignatureUcodeLsEncrypted = 0x890, kSignatureUcodeLsEncryptedBytes = 4;
inline constexpr uint32_t kSignatureLsEngAlgoType = 0x894, kSignatureLsEngAlgoTypeBytes = 4;
inline constexpr uint32_t kSignatureLsEngAlgoVer = 0x898, kSignatureLsEngAlgoVerBytes = 4;
inline constexpr uint32_t kSignatureLsEncIv = 0x89c, kSignatureLsEncIvBytes = 16;
inline constexpr uint32_t kSignatureRsvd = 0x8ac, kSignatureRsvdBytes = 36;
inline constexpr uint32_t kUcodeOff = 0x8d0, kUcodeOffBytes = 4;
inline constexpr uint32_t kUcodeSize = 0x8d4, kUcodeSizeBytes = 4;
inline constexpr uint32_t kDataSize = 0x8d8, kDataSizeBytes = 4;
inline constexpr uint32_t kBlCodeSize = 0x8dc, kBlCodeSizeBytes = 4;
inline constexpr uint32_t kBlImemOff = 0x8e0, kBlImemOffBytes = 4;
inline constexpr uint32_t kBlDataOff = 0x8e4, kBlDataOffBytes = 4;
inline constexpr uint32_t kBlDataSize = 0x8e8, kBlDataSizeBytes = 4;
inline constexpr uint32_t kRsvd0 = 0x8ec, kRsvd0Bytes = 4;
inline constexpr uint32_t kAppCodeOff = 0x8f0, kAppCodeOffBytes = 4;
inline constexpr uint32_t kAppCodeSize = 0x8f4, kAppCodeSizeBytes = 4;
inline constexpr uint32_t kAppDataOff = 0x8f8, kAppDataOffBytes = 4;
inline constexpr uint32_t kAppDataSize = 0x8fc, kAppDataSizeBytes = 4;
inline constexpr uint32_t kAppImemOffset = 0x900, kAppImemOffsetBytes = 4;
inline constexpr uint32_t kAppDmemOffset = 0x904, kAppDmemOffsetBytes = 4;
inline constexpr uint32_t kFlags = 0x908, kFlagsBytes = 4;
inline constexpr uint32_t kMonitorCodeOffset = 0x90c, kMonitorCodeOffsetBytes = 4;
inline constexpr uint32_t kMonitorDataOffset = 0x910, kMonitorDataOffsetBytes = 4;
inline constexpr uint32_t kManifestOffset = 0x914, kManifestOffsetBytes = 4;
inline constexpr uint32_t kHsFmcParamsHsFmc = 0x918, kHsFmcParamsHsFmcBytes = 1;
inline constexpr uint32_t kHsFmcParamsPadding = 0x919, kHsFmcParamsPaddingBytes = 3;
inline constexpr uint32_t kHsFmcParamsPkcAlgo = 0x91c, kHsFmcParamsPkcAlgoBytes = 2;
inline constexpr uint32_t kHsFmcParamsPkcAlgoVersion = 0x91e, kHsFmcParamsPkcAlgoVersionBytes = 2;
inline constexpr uint32_t kHsFmcParamsEngidMask = 0x920, kHsFmcParamsEngidMaskBytes = 4;
inline constexpr uint32_t kHsFmcParamsUcodeId = 0x924, kHsFmcParamsUcodeIdBytes = 4;
inline constexpr uint32_t kHsFmcParamsFuseVer = 0x928, kHsFmcParamsFuseVerBytes = 4;
inline constexpr uint32_t kHsFmcParamsPkcSignature = 0x92c, kHsFmcParamsPkcSignatureBytes = 512;
inline constexpr uint32_t kHsFmcParamsPkcKey = 0xb2c, kHsFmcParamsPkcKeyBytes = 2048;
inline constexpr uint32_t kHsFmcParamsRsvd = 0x132c, kHsFmcParamsRsvdBytes = 4;
inline constexpr uint32_t kHsOvlSigBlobParamsHsOvlSigBlobPresent = 0x1330, kHsOvlSigBlobParamsHsOvlSigBlobPresentBytes = 1;
inline constexpr uint32_t kHsOvlSigBlobParamsHsOvlSigBlobOffset = 0x1334, kHsOvlSigBlobParamsHsOvlSigBlobOffsetBytes = 4;
inline constexpr uint32_t kHsOvlSigBlobParamsHsOvlSigBlobSize = 0x1338, kHsOvlSigBlobParamsHsOvlSigBlobSizeBytes = 4;
inline constexpr uint32_t kRsvd = 0x133c, kRsvdBytes = 20;
}  // namespace LsbHeaderV2

namespace FlcnAcrDesc {
inline constexpr uint32_t kSize = 608;
inline constexpr uint32_t kReservedDmem = 0x0, kReservedDmemBytes = 512;
inline constexpr uint32_t kSignatures = 0x0, kSignaturesBytes = 16;
inline constexpr uint32_t kWprRegionId = 0x200, kWprRegionIdBytes = 4;
inline constexpr uint32_t kWprOffset = 0x204, kWprOffsetBytes = 4;
inline constexpr uint32_t kMmuMemRange = 0x208, kMmuMemRangeBytes = 4;
inline constexpr uint32_t kRegionsNoRegions = 0x20c, kRegionsNoRegionsBytes = 4;
inline constexpr uint32_t kRegionsRegionPropsStartAddr = 0x210, kRegionsRegionPropsStartAddrStride = 0x18;
inline constexpr uint32_t kRegionsRegionPropsEndAddr = 0x214, kRegionsRegionPropsEndAddrStride = 0x18;
inline constexpr uint32_t kRegionsRegionPropsRegionId = 0x218, kRegionsRegionPropsRegionIdStride = 0x18;
inline constexpr uint32_t kRegionsRegionPropsReadMask = 0x21c, kRegionsRegionPropsReadMaskStride = 0x18;
inline constexpr uint32_t kRegionsRegionPropsWriteMask = 0x220, kRegionsRegionPropsWriteMaskStride = 0x18;
inline constexpr uint32_t kRegionsRegionPropsClientMask = 0x224, kRegionsRegionPropsClientMaskStride = 0x18;
inline constexpr uint32_t kUcodeBlobSize = 0x240, kUcodeBlobSizeBytes = 4;
inline constexpr uint32_t kUcodeBlobBase = 0x248, kUcodeBlobBaseBytes = 8;
inline constexpr uint32_t kVprDescVprEnabled = 0x250, kVprDescVprEnabledBytes = 4;
inline constexpr uint32_t kVprDescVprStart = 0x254, kVprDescVprStartBytes = 4;
inline constexpr uint32_t kVprDescVprEnd = 0x258, kVprDescVprEndBytes = 4;
inline constexpr uint32_t kVprDescHdcpPolicies = 0x25c, kVprDescHdcpPoliciesBytes = 4;
}  // namespace FlcnAcrDesc

namespace FlcnAcrDescV1 {
inline constexpr uint32_t kSize = 632;
inline constexpr uint32_t kReservedDmem = 0x0, kReservedDmemBytes = 512;
inline constexpr uint32_t kSignatures = 0x200, kSignaturesBytes = 16;
inline constexpr uint32_t kWprRegionId = 0x210, kWprRegionIdBytes = 4;
inline constexpr uint32_t kWprOffset = 0x214, kWprOffsetBytes = 4;
inline constexpr uint32_t kMmuMemoryRange = 0x218, kMmuMemoryRangeBytes = 4;
inline constexpr uint32_t kRegionsNoRegions = 0x21c, kRegionsNoRegionsBytes = 4;
inline constexpr uint32_t kRegionsRegionPropsStartAddr = 0x220, kRegionsRegionPropsStartAddrStride = 0x1c;
inline constexpr uint32_t kRegionsRegionPropsEndAddr = 0x224, kRegionsRegionPropsEndAddrStride = 0x1c;
inline constexpr uint32_t kRegionsRegionPropsRegionId = 0x228, kRegionsRegionPropsRegionIdStride = 0x1c;
inline constexpr uint32_t kRegionsRegionPropsReadMask = 0x22c, kRegionsRegionPropsReadMaskStride = 0x1c;
inline constexpr uint32_t kRegionsRegionPropsWriteMask = 0x230, kRegionsRegionPropsWriteMaskStride = 0x1c;
inline constexpr uint32_t kRegionsRegionPropsClientMask = 0x234, kRegionsRegionPropsClientMaskStride = 0x1c;
inline constexpr uint32_t kRegionsRegionPropsShadowMemStartAddr = 0x238, kRegionsRegionPropsShadowMemStartAddrStride = 0x1c;
inline constexpr uint32_t kUcodeBlobSize = 0x258, kUcodeBlobSizeBytes = 4;
inline constexpr uint32_t kUcodeBlobBase = 0x260, kUcodeBlobBaseBytes = 8;
inline constexpr uint32_t kVprDescVprEnabled = 0x268, kVprDescVprEnabledBytes = 4;
inline constexpr uint32_t kVprDescVprStart = 0x26c, kVprDescVprStartBytes = 4;
inline constexpr uint32_t kVprDescVprEnd = 0x270, kVprDescVprEndBytes = 4;
inline constexpr uint32_t kVprDescHdcpPolicies = 0x274, kVprDescHdcpPoliciesBytes = 4;
}  // namespace FlcnAcrDescV1

namespace LoaderConfig {
inline constexpr uint32_t kSize = 52;
inline constexpr uint32_t kDmaIdx = 0x0, kDmaIdxBytes = 4;
inline constexpr uint32_t kCodeDmaBase = 0x4, kCodeDmaBaseBytes = 4;
inline constexpr uint32_t kCodeSizeTotal = 0x8, kCodeSizeTotalBytes = 4;
inline constexpr uint32_t kCodeSizeToLoad = 0xc, kCodeSizeToLoadBytes = 4;
inline constexpr uint32_t kCodeEntryPoint = 0x10, kCodeEntryPointBytes = 4;
inline constexpr uint32_t kDataDmaBase = 0x14, kDataDmaBaseBytes = 4;
inline constexpr uint32_t kDataSize = 0x18, kDataSizeBytes = 4;
inline constexpr uint32_t kOverlayDmaBase = 0x1c, kOverlayDmaBaseBytes = 4;
inline constexpr uint32_t kArgc = 0x20, kArgcBytes = 4;
inline constexpr uint32_t kArgv = 0x24, kArgvBytes = 4;
inline constexpr uint32_t kCodeDmaBase1 = 0x28, kCodeDmaBase1Bytes = 4;
inline constexpr uint32_t kDataDmaBase1 = 0x2c, kDataDmaBase1Bytes = 4;
inline constexpr uint32_t kOverlayDmaBase1 = 0x30, kOverlayDmaBase1Bytes = 4;
}  // namespace LoaderConfig

namespace LoaderConfigV1 {
inline constexpr uint32_t kSize = 56;
inline constexpr uint32_t kReserved = 0x0, kReservedBytes = 4;
inline constexpr uint32_t kDmaIdx = 0x4, kDmaIdxBytes = 4;
inline constexpr uint32_t kCodeDmaBase = 0x8, kCodeDmaBaseBytes = 8;
inline constexpr uint32_t kCodeSizeTotal = 0x10, kCodeSizeTotalBytes = 4;
inline constexpr uint32_t kCodeSizeToLoad = 0x14, kCodeSizeToLoadBytes = 4;
inline constexpr uint32_t kCodeEntryPoint = 0x18, kCodeEntryPointBytes = 4;
inline constexpr uint32_t kDataDmaBase = 0x1c, kDataDmaBaseBytes = 8;
inline constexpr uint32_t kDataSize = 0x24, kDataSizeBytes = 4;
inline constexpr uint32_t kOverlayDmaBase = 0x28, kOverlayDmaBaseBytes = 8;
inline constexpr uint32_t kArgc = 0x30, kArgcBytes = 4;
inline constexpr uint32_t kArgv = 0x34, kArgvBytes = 4;
}  // namespace LoaderConfigV1

namespace FlcnBlDmemDesc {
inline constexpr uint32_t kSize = 76;
inline constexpr uint32_t kReserved = 0x0, kReservedBytes = 16;
inline constexpr uint32_t kSignature = 0x10, kSignatureBytes = 16;
inline constexpr uint32_t kCtxDma = 0x20, kCtxDmaBytes = 4;
inline constexpr uint32_t kCodeDmaBase = 0x24, kCodeDmaBaseBytes = 4;
inline constexpr uint32_t kNonSecCodeOff = 0x28, kNonSecCodeOffBytes = 4;
inline constexpr uint32_t kNonSecCodeSize = 0x2c, kNonSecCodeSizeBytes = 4;
inline constexpr uint32_t kSecCodeOff = 0x30, kSecCodeOffBytes = 4;
inline constexpr uint32_t kSecCodeSize = 0x34, kSecCodeSizeBytes = 4;
inline constexpr uint32_t kCodeEntryPoint = 0x38, kCodeEntryPointBytes = 4;
inline constexpr uint32_t kDataDmaBase = 0x3c, kDataDmaBaseBytes = 4;
inline constexpr uint32_t kDataSize = 0x40, kDataSizeBytes = 4;
inline constexpr uint32_t kCodeDmaBase1 = 0x44, kCodeDmaBase1Bytes = 4;
inline constexpr uint32_t kDataDmaBase1 = 0x48, kDataDmaBase1Bytes = 4;
}  // namespace FlcnBlDmemDesc

namespace FlcnBlDmemDescV1 {
inline constexpr uint32_t kSize = 76;
inline constexpr uint32_t kReserved = 0x0, kReservedBytes = 16;
inline constexpr uint32_t kSignature = 0x10, kSignatureBytes = 16;
inline constexpr uint32_t kCtxDma = 0x20, kCtxDmaBytes = 4;
inline constexpr uint32_t kCodeDmaBase = 0x24, kCodeDmaBaseBytes = 8;
inline constexpr uint32_t kNonSecCodeOff = 0x2c, kNonSecCodeOffBytes = 4;
inline constexpr uint32_t kNonSecCodeSize = 0x30, kNonSecCodeSizeBytes = 4;
inline constexpr uint32_t kSecCodeOff = 0x34, kSecCodeOffBytes = 4;
inline constexpr uint32_t kSecCodeSize = 0x38, kSecCodeSizeBytes = 4;
inline constexpr uint32_t kCodeEntryPoint = 0x3c, kCodeEntryPointBytes = 4;
inline constexpr uint32_t kDataDmaBase = 0x40, kDataDmaBaseBytes = 8;
inline constexpr uint32_t kDataSize = 0x48, kDataSizeBytes = 4;
}  // namespace FlcnBlDmemDescV1

namespace FlcnBlDmemDescV2 {
inline constexpr uint32_t kSize = 84;
inline constexpr uint32_t kReserved = 0x0, kReservedBytes = 16;
inline constexpr uint32_t kSignature = 0x10, kSignatureBytes = 16;
inline constexpr uint32_t kCtxDma = 0x20, kCtxDmaBytes = 4;
inline constexpr uint32_t kCodeDmaBase = 0x24, kCodeDmaBaseBytes = 8;
inline constexpr uint32_t kNonSecCodeOff = 0x2c, kNonSecCodeOffBytes = 4;
inline constexpr uint32_t kNonSecCodeSize = 0x30, kNonSecCodeSizeBytes = 4;
inline constexpr uint32_t kSecCodeOff = 0x34, kSecCodeOffBytes = 4;
inline constexpr uint32_t kSecCodeSize = 0x38, kSecCodeSizeBytes = 4;
inline constexpr uint32_t kCodeEntryPoint = 0x3c, kCodeEntryPointBytes = 4;
inline constexpr uint32_t kDataDmaBase = 0x40, kDataDmaBaseBytes = 8;
inline constexpr uint32_t kDataSize = 0x48, kDataSizeBytes = 4;
inline constexpr uint32_t kArgc = 0x4c, kArgcBytes = 4;
inline constexpr uint32_t kArgv = 0x50, kArgvBytes = 4;
}  // namespace FlcnBlDmemDescV2

namespace NvfwBinHdr {
inline constexpr uint32_t kSize = 24;
inline constexpr uint32_t kBinMagic = 0x0, kBinMagicBytes = 4;
inline constexpr uint32_t kBinVer = 0x4, kBinVerBytes = 4;
inline constexpr uint32_t kBinSize = 0x8, kBinSizeBytes = 4;
inline constexpr uint32_t kHeaderOffset = 0xc, kHeaderOffsetBytes = 4;
inline constexpr uint32_t kDataOffset = 0x10, kDataOffsetBytes = 4;
inline constexpr uint32_t kDataSize = 0x14, kDataSizeBytes = 4;
}  // namespace NvfwBinHdr

namespace NvfwBlDesc {
inline constexpr uint32_t kSize = 24;
inline constexpr uint32_t kStartTag = 0x0, kStartTagBytes = 4;
inline constexpr uint32_t kDmemLoadOff = 0x4, kDmemLoadOffBytes = 4;
inline constexpr uint32_t kCodeOff = 0x8, kCodeOffBytes = 4;
inline constexpr uint32_t kCodeSize = 0xc, kCodeSizeBytes = 4;
inline constexpr uint32_t kDataOff = 0x10, kDataOffBytes = 4;
inline constexpr uint32_t kDataSize = 0x14, kDataSizeBytes = 4;
}  // namespace NvfwBlDesc

namespace NvfwHsHeader {
inline constexpr uint32_t kSize = 32;
inline constexpr uint32_t kSigDbgOffset = 0x0, kSigDbgOffsetBytes = 4;
inline constexpr uint32_t kSigDbgSize = 0x4, kSigDbgSizeBytes = 4;
inline constexpr uint32_t kSigProdOffset = 0x8, kSigProdOffsetBytes = 4;
inline constexpr uint32_t kSigProdSize = 0xc, kSigProdSizeBytes = 4;
inline constexpr uint32_t kPatchLoc = 0x10, kPatchLocBytes = 4;
inline constexpr uint32_t kPatchSig = 0x14, kPatchSigBytes = 4;
inline constexpr uint32_t kHdrOffset = 0x18, kHdrOffsetBytes = 4;
inline constexpr uint32_t kHdrSize = 0x1c, kHdrSizeBytes = 4;
}  // namespace NvfwHsHeader

namespace NvfwHsHeaderV2 {
inline constexpr uint32_t kSize = 36;
inline constexpr uint32_t kSigProdOffset = 0x0, kSigProdOffsetBytes = 4;
inline constexpr uint32_t kSigProdSize = 0x4, kSigProdSizeBytes = 4;
inline constexpr uint32_t kPatchLoc = 0x8, kPatchLocBytes = 4;
inline constexpr uint32_t kPatchSig = 0xc, kPatchSigBytes = 4;
inline constexpr uint32_t kMetaDataOffset = 0x10, kMetaDataOffsetBytes = 4;
inline constexpr uint32_t kMetaDataSize = 0x14, kMetaDataSizeBytes = 4;
inline constexpr uint32_t kNumSig = 0x18, kNumSigBytes = 4;
inline constexpr uint32_t kHeaderOffset = 0x1c, kHeaderOffsetBytes = 4;
inline constexpr uint32_t kHeaderSize = 0x20, kHeaderSizeBytes = 4;
}  // namespace NvfwHsHeaderV2

namespace NvfwLsDescHead {
inline constexpr uint32_t kSize = 132;
inline constexpr uint32_t kDescriptorSize = 0x0, kDescriptorSizeBytes = 4;
inline constexpr uint32_t kImageSize = 0x4, kImageSizeBytes = 4;
inline constexpr uint32_t kToolsVersion = 0x8, kToolsVersionBytes = 4;
inline constexpr uint32_t kAppVersion = 0xc, kAppVersionBytes = 4;
inline constexpr uint32_t kDate = 0x10, kDateBytes = 64;
inline constexpr uint32_t kBootloaderStartOffset = 0x50, kBootloaderStartOffsetBytes = 4;
inline constexpr uint32_t kBootloaderSize = 0x54, kBootloaderSizeBytes = 4;
inline constexpr uint32_t kBootloaderImemOffset = 0x58, kBootloaderImemOffsetBytes = 4;
inline constexpr uint32_t kBootloaderEntryPoint = 0x5c, kBootloaderEntryPointBytes = 4;
inline constexpr uint32_t kAppStartOffset = 0x60, kAppStartOffsetBytes = 4;
inline constexpr uint32_t kAppSize = 0x64, kAppSizeBytes = 4;
inline constexpr uint32_t kAppImemOffset = 0x68, kAppImemOffsetBytes = 4;
inline constexpr uint32_t kAppImemEntry = 0x6c, kAppImemEntryBytes = 4;
inline constexpr uint32_t kAppDmemOffset = 0x70, kAppDmemOffsetBytes = 4;
inline constexpr uint32_t kAppResidentCodeOffset = 0x74, kAppResidentCodeOffsetBytes = 4;
inline constexpr uint32_t kAppResidentCodeSize = 0x78, kAppResidentCodeSizeBytes = 4;
inline constexpr uint32_t kAppResidentDataOffset = 0x7c, kAppResidentDataOffsetBytes = 4;
inline constexpr uint32_t kAppResidentDataSize = 0x80, kAppResidentDataSizeBytes = 4;
}  // namespace NvfwLsDescHead

namespace NvfwLsDesc {
inline constexpr uint32_t kSize = 652;
inline constexpr uint32_t kHeadDescriptorSize = 0x0, kHeadDescriptorSizeBytes = 4;
inline constexpr uint32_t kHeadImageSize = 0x4, kHeadImageSizeBytes = 4;
inline constexpr uint32_t kHeadToolsVersion = 0x8, kHeadToolsVersionBytes = 4;
inline constexpr uint32_t kHeadAppVersion = 0xc, kHeadAppVersionBytes = 4;
inline constexpr uint32_t kHeadDate = 0x10, kHeadDateBytes = 64;
inline constexpr uint32_t kHeadBootloaderStartOffset = 0x50, kHeadBootloaderStartOffsetBytes = 4;
inline constexpr uint32_t kHeadBootloaderSize = 0x54, kHeadBootloaderSizeBytes = 4;
inline constexpr uint32_t kHeadBootloaderImemOffset = 0x58, kHeadBootloaderImemOffsetBytes = 4;
inline constexpr uint32_t kHeadBootloaderEntryPoint = 0x5c, kHeadBootloaderEntryPointBytes = 4;
inline constexpr uint32_t kHeadAppStartOffset = 0x60, kHeadAppStartOffsetBytes = 4;
inline constexpr uint32_t kHeadAppSize = 0x64, kHeadAppSizeBytes = 4;
inline constexpr uint32_t kHeadAppImemOffset = 0x68, kHeadAppImemOffsetBytes = 4;
inline constexpr uint32_t kHeadAppImemEntry = 0x6c, kHeadAppImemEntryBytes = 4;
inline constexpr uint32_t kHeadAppDmemOffset = 0x70, kHeadAppDmemOffsetBytes = 4;
inline constexpr uint32_t kHeadAppResidentCodeOffset = 0x74, kHeadAppResidentCodeOffsetBytes = 4;
inline constexpr uint32_t kHeadAppResidentCodeSize = 0x78, kHeadAppResidentCodeSizeBytes = 4;
inline constexpr uint32_t kHeadAppResidentDataOffset = 0x7c, kHeadAppResidentDataOffsetBytes = 4;
inline constexpr uint32_t kHeadAppResidentDataSize = 0x80, kHeadAppResidentDataSizeBytes = 4;
inline constexpr uint32_t kNbOverlays = 0x84, kNbOverlaysBytes = 4;
inline constexpr uint32_t kLoadOvlStart = 0x88, kLoadOvlStartStride = 0x8;
inline constexpr uint32_t kLoadOvlSize = 0x8c, kLoadOvlSizeStride = 0x8;
inline constexpr uint32_t kCompressed = 0x288, kCompressedBytes = 4;
}  // namespace NvfwLsDesc

namespace NvfwLsDescV1 {
inline constexpr uint32_t kSize = 656;
inline constexpr uint32_t kHeadDescriptorSize = 0x0, kHeadDescriptorSizeBytes = 4;
inline constexpr uint32_t kHeadImageSize = 0x4, kHeadImageSizeBytes = 4;
inline constexpr uint32_t kHeadToolsVersion = 0x8, kHeadToolsVersionBytes = 4;
inline constexpr uint32_t kHeadAppVersion = 0xc, kHeadAppVersionBytes = 4;
inline constexpr uint32_t kHeadDate = 0x10, kHeadDateBytes = 64;
inline constexpr uint32_t kHeadBootloaderStartOffset = 0x50, kHeadBootloaderStartOffsetBytes = 4;
inline constexpr uint32_t kHeadBootloaderSize = 0x54, kHeadBootloaderSizeBytes = 4;
inline constexpr uint32_t kHeadBootloaderImemOffset = 0x58, kHeadBootloaderImemOffsetBytes = 4;
inline constexpr uint32_t kHeadBootloaderEntryPoint = 0x5c, kHeadBootloaderEntryPointBytes = 4;
inline constexpr uint32_t kHeadAppStartOffset = 0x60, kHeadAppStartOffsetBytes = 4;
inline constexpr uint32_t kHeadAppSize = 0x64, kHeadAppSizeBytes = 4;
inline constexpr uint32_t kHeadAppImemOffset = 0x68, kHeadAppImemOffsetBytes = 4;
inline constexpr uint32_t kHeadAppImemEntry = 0x6c, kHeadAppImemEntryBytes = 4;
inline constexpr uint32_t kHeadAppDmemOffset = 0x70, kHeadAppDmemOffsetBytes = 4;
inline constexpr uint32_t kHeadAppResidentCodeOffset = 0x74, kHeadAppResidentCodeOffsetBytes = 4;
inline constexpr uint32_t kHeadAppResidentCodeSize = 0x78, kHeadAppResidentCodeSizeBytes = 4;
inline constexpr uint32_t kHeadAppResidentDataOffset = 0x7c, kHeadAppResidentDataOffsetBytes = 4;
inline constexpr uint32_t kHeadAppResidentDataSize = 0x80, kHeadAppResidentDataSizeBytes = 4;
inline constexpr uint32_t kNbImemOverlays = 0x84, kNbImemOverlaysBytes = 4;
inline constexpr uint32_t kNbDmemOverlays = 0x88, kNbDmemOverlaysBytes = 4;
inline constexpr uint32_t kLoadOvlStart = 0x8c, kLoadOvlStartStride = 0x8;
inline constexpr uint32_t kLoadOvlSize = 0x90, kLoadOvlSizeStride = 0x8;
inline constexpr uint32_t kCompressed = 0x28c, kCompressedBytes = 4;
}  // namespace NvfwLsDescV1

namespace NvfwLsDescV2 {
inline constexpr uint32_t kSize = 656;
inline constexpr uint32_t kDescriptorSize = 0x0, kDescriptorSizeBytes = 4;
inline constexpr uint32_t kImageSize = 0x4, kImageSizeBytes = 4;
inline constexpr uint32_t kToolsVersion = 0x8, kToolsVersionBytes = 4;
inline constexpr uint32_t kAppVersion = 0xc, kAppVersionBytes = 4;
inline constexpr uint32_t kDate = 0x10, kDateBytes = 64;
inline constexpr uint32_t kSecureBootloader = 0x50, kSecureBootloaderBytes = 4;
inline constexpr uint32_t kBootloaderStartOffset = 0x54, kBootloaderStartOffsetBytes = 4;
inline constexpr uint32_t kBootloaderSize = 0x58, kBootloaderSizeBytes = 4;
inline constexpr uint32_t kBootloaderImemOffset = 0x5c, kBootloaderImemOffsetBytes = 4;
inline constexpr uint32_t kBootloaderEntryPoint = 0x60, kBootloaderEntryPointBytes = 4;
inline constexpr uint32_t kAppStartOffset = 0x64, kAppStartOffsetBytes = 4;
inline constexpr uint32_t kAppSize = 0x68, kAppSizeBytes = 4;
inline constexpr uint32_t kAppImemOffset = 0x6c, kAppImemOffsetBytes = 4;
inline constexpr uint32_t kAppImemEntry = 0x70, kAppImemEntryBytes = 4;
inline constexpr uint32_t kAppDmemOffset = 0x74, kAppDmemOffsetBytes = 4;
inline constexpr uint32_t kAppResidentCodeOffset = 0x78, kAppResidentCodeOffsetBytes = 4;
inline constexpr uint32_t kAppResidentCodeSize = 0x7c, kAppResidentCodeSizeBytes = 4;
inline constexpr uint32_t kAppResidentDataOffset = 0x80, kAppResidentDataOffsetBytes = 4;
inline constexpr uint32_t kAppResidentDataSize = 0x84, kAppResidentDataSizeBytes = 4;
inline constexpr uint32_t kNbImemOverlays = 0x88, kNbImemOverlaysBytes = 4;
inline constexpr uint32_t kNbDmemOverlays = 0x8c, kNbDmemOverlaysBytes = 4;
inline constexpr uint32_t kLoadOvlStart = 0x90, kLoadOvlStartStride = 0x8;
inline constexpr uint32_t kLoadOvlSize = 0x94, kLoadOvlSizeStride = 0x8;
}  // namespace NvfwLsDescV2

namespace NvfwLsHsblBinHdr {
inline constexpr uint32_t kSize = 16;
inline constexpr uint32_t kBinMagic = 0x0, kBinMagicBytes = 4;
inline constexpr uint32_t kBinVer = 0x4, kBinVerBytes = 4;
inline constexpr uint32_t kBinSize = 0x8, kBinSizeBytes = 4;
inline constexpr uint32_t kHeaderOffset = 0xc, kHeaderOffsetBytes = 4;
}  // namespace NvfwLsHsblBinHdr

namespace NvfwLsHsblHdr {
inline constexpr uint32_t kSize = 28;
inline constexpr uint32_t kSigProdOffset = 0x0, kSigProdOffsetBytes = 4;
inline constexpr uint32_t kSigProdSize = 0x4, kSigProdSizeBytes = 4;
inline constexpr uint32_t kPatchLoc = 0x8, kPatchLocBytes = 4;
inline constexpr uint32_t kPatchSig = 0xc, kPatchSigBytes = 4;
inline constexpr uint32_t kMetaDataOffset = 0x10, kMetaDataOffsetBytes = 4;
inline constexpr uint32_t kMetaDataSize = 0x14, kMetaDataSizeBytes = 4;
inline constexpr uint32_t kNumSig = 0x18, kNumSigBytes = 4;
}  // namespace NvfwLsHsblHdr

namespace NvPmuArgs {
inline constexpr uint32_t kSize = 44;
inline constexpr uint32_t kReserved = 0x0, kReservedBytes = 4;
inline constexpr uint32_t kFreqHz = 0x4, kFreqHzBytes = 4;
inline constexpr uint32_t kTraceSize = 0x8, kTraceSizeBytes = 4;
inline constexpr uint32_t kTraceDmaBase = 0xc, kTraceDmaBaseBytes = 4;
inline constexpr uint32_t kTraceDmaBase1 = 0x10, kTraceDmaBase1Bytes = 2;
inline constexpr uint32_t kTraceDmaOffset = 0x12, kTraceDmaOffsetBytes = 1;
inline constexpr uint32_t kTraceDmaIdx = 0x14, kTraceDmaIdxBytes = 4;
inline constexpr uint32_t kSecureMode = 0x18, kSecureModeBytes = 1;
inline constexpr uint32_t kRaisePrivSec = 0x19, kRaisePrivSecBytes = 1;
inline constexpr uint32_t kGc6CtxDmaBase = 0x1c, kGc6CtxDmaBaseBytes = 4;
inline constexpr uint32_t kGc6CtxDmaBase1 = 0x20, kGc6CtxDmaBase1Bytes = 2;
inline constexpr uint32_t kGc6CtxDmaOffset = 0x22, kGc6CtxDmaOffsetBytes = 1;
inline constexpr uint32_t kGc6CtxFbSize = 0x24, kGc6CtxFbSizeBytes = 2;
inline constexpr uint32_t kGc6CtxDmaIdx = 0x26, kGc6CtxDmaIdxBytes = 1;
inline constexpr uint32_t kPad = 0x28, kPadBytes = 1;
}  // namespace NvPmuArgs

namespace NvPmuInitMsg {
inline constexpr uint32_t kSize = 42;
inline constexpr uint32_t kHdrUnitId = 0x0, kHdrUnitIdBytes = 1;
inline constexpr uint32_t kHdrSize = 0x1, kHdrSizeBytes = 1;
inline constexpr uint32_t kHdrCtrlFlags = 0x2, kHdrCtrlFlagsBytes = 1;
inline constexpr uint32_t kHdrSeqId = 0x3, kHdrSeqIdBytes = 1;
inline constexpr uint32_t kMsgType = 0x4, kMsgTypeBytes = 1;
inline constexpr uint32_t kPad = 0x5, kPadBytes = 1;
inline constexpr uint32_t kOsDebugEntryPoint = 0x6, kOsDebugEntryPointBytes = 2;
inline constexpr uint32_t kQueueInfoSize = 0x8, kQueueInfoSizeStride = 0x6;
inline constexpr uint32_t kQueueInfoOffset = 0xa, kQueueInfoOffsetStride = 0x6;
inline constexpr uint32_t kQueueInfoIndex = 0xc, kQueueInfoIndexStride = 0x6;
inline constexpr uint32_t kQueueInfoPad = 0xd, kQueueInfoPadStride = 0x6;
inline constexpr uint32_t kSwManagedAreaOffset = 0x26, kSwManagedAreaOffsetBytes = 2;
inline constexpr uint32_t kSwManagedAreaSize = 0x28, kSwManagedAreaSizeBytes = 2;
}  // namespace NvPmuInitMsg

namespace NvPmuAcrInitWprRegionCmd {
inline constexpr uint32_t kSize = 16;
inline constexpr uint32_t kCmdHdrUnitId = 0x0, kCmdHdrUnitIdBytes = 1;
inline constexpr uint32_t kCmdHdrSize = 0x1, kCmdHdrSizeBytes = 1;
inline constexpr uint32_t kCmdHdrCtrlFlags = 0x2, kCmdHdrCtrlFlagsBytes = 1;
inline constexpr uint32_t kCmdHdrSeqId = 0x3, kCmdHdrSeqIdBytes = 1;
inline constexpr uint32_t kCmdCmdType = 0x4, kCmdCmdTypeBytes = 1;
inline constexpr uint32_t kRegionId = 0x8, kRegionIdBytes = 4;
inline constexpr uint32_t kWprOffset = 0xc, kWprOffsetBytes = 4;
}  // namespace NvPmuAcrInitWprRegionCmd

namespace NvPmuAcrInitWprRegionMsg {
inline constexpr uint32_t kSize = 12;
inline constexpr uint32_t kMsgHdrUnitId = 0x0, kMsgHdrUnitIdBytes = 1;
inline constexpr uint32_t kMsgHdrSize = 0x1, kMsgHdrSizeBytes = 1;
inline constexpr uint32_t kMsgHdrCtrlFlags = 0x2, kMsgHdrCtrlFlagsBytes = 1;
inline constexpr uint32_t kMsgHdrSeqId = 0x3, kMsgHdrSeqIdBytes = 1;
inline constexpr uint32_t kMsgMsgType = 0x4, kMsgMsgTypeBytes = 1;
inline constexpr uint32_t kErrorCode = 0x8, kErrorCodeBytes = 4;
}  // namespace NvPmuAcrInitWprRegionMsg

namespace NvPmuAcrBootstrapFalconCmd {
inline constexpr uint32_t kSize = 16;
inline constexpr uint32_t kCmdHdrUnitId = 0x0, kCmdHdrUnitIdBytes = 1;
inline constexpr uint32_t kCmdHdrSize = 0x1, kCmdHdrSizeBytes = 1;
inline constexpr uint32_t kCmdHdrCtrlFlags = 0x2, kCmdHdrCtrlFlagsBytes = 1;
inline constexpr uint32_t kCmdHdrSeqId = 0x3, kCmdHdrSeqIdBytes = 1;
inline constexpr uint32_t kCmdCmdType = 0x4, kCmdCmdTypeBytes = 1;
inline constexpr uint32_t kFlags = 0x8, kFlagsBytes = 4;
inline constexpr uint32_t kFalconId = 0xc, kFalconIdBytes = 4;
}  // namespace NvPmuAcrBootstrapFalconCmd

namespace NvPmuAcrBootstrapFalconMsg {
inline constexpr uint32_t kSize = 12;
inline constexpr uint32_t kMsgHdrUnitId = 0x0, kMsgHdrUnitIdBytes = 1;
inline constexpr uint32_t kMsgHdrSize = 0x1, kMsgHdrSizeBytes = 1;
inline constexpr uint32_t kMsgHdrCtrlFlags = 0x2, kMsgHdrCtrlFlagsBytes = 1;
inline constexpr uint32_t kMsgHdrSeqId = 0x3, kMsgHdrSeqIdBytes = 1;
inline constexpr uint32_t kMsgMsgType = 0x4, kMsgMsgTypeBytes = 1;
inline constexpr uint32_t kFalconId = 0x8, kFalconIdBytes = 4;
}  // namespace NvPmuAcrBootstrapFalconMsg

namespace NvPmuAcrBootstrapMultipleFalconsCmd {
inline constexpr uint32_t kSize = 28;
inline constexpr uint32_t kCmdHdrUnitId = 0x0, kCmdHdrUnitIdBytes = 1;
inline constexpr uint32_t kCmdHdrSize = 0x1, kCmdHdrSizeBytes = 1;
inline constexpr uint32_t kCmdHdrCtrlFlags = 0x2, kCmdHdrCtrlFlagsBytes = 1;
inline constexpr uint32_t kCmdHdrSeqId = 0x3, kCmdHdrSeqIdBytes = 1;
inline constexpr uint32_t kCmdCmdType = 0x4, kCmdCmdTypeBytes = 1;
inline constexpr uint32_t kFlags = 0x8, kFlagsBytes = 4;
inline constexpr uint32_t kFalconMask = 0xc, kFalconMaskBytes = 4;
inline constexpr uint32_t kUseVaMask = 0x10, kUseVaMaskBytes = 4;
inline constexpr uint32_t kWprLo = 0x14, kWprLoBytes = 4;
inline constexpr uint32_t kWprHi = 0x18, kWprHiBytes = 4;
}  // namespace NvPmuAcrBootstrapMultipleFalconsCmd

namespace NvPmuAcrBootstrapMultipleFalconsMsg {
inline constexpr uint32_t kSize = 12;
inline constexpr uint32_t kMsgHdrUnitId = 0x0, kMsgHdrUnitIdBytes = 1;
inline constexpr uint32_t kMsgHdrSize = 0x1, kMsgHdrSizeBytes = 1;
inline constexpr uint32_t kMsgHdrCtrlFlags = 0x2, kMsgHdrCtrlFlagsBytes = 1;
inline constexpr uint32_t kMsgHdrSeqId = 0x3, kMsgHdrSeqIdBytes = 1;
inline constexpr uint32_t kMsgMsgType = 0x4, kMsgMsgTypeBytes = 1;
inline constexpr uint32_t kFalconMask = 0x8, kFalconMaskBytes = 4;
}  // namespace NvPmuAcrBootstrapMultipleFalconsMsg

namespace NvSec2Args {
inline constexpr uint32_t kSize = 20;
inline constexpr uint32_t kFreqHz = 0x0, kFreqHzBytes = 4;
inline constexpr uint32_t kFalcTraceSize = 0x4, kFalcTraceSizeBytes = 4;
inline constexpr uint32_t kFalcTraceDmaBase = 0x8, kFalcTraceDmaBaseBytes = 4;
inline constexpr uint32_t kFalcTraceDmaIdx = 0xc, kFalcTraceDmaIdxBytes = 4;
inline constexpr uint32_t kSecureMode = 0x10, kSecureModeBytes = 1;
}  // namespace NvSec2Args

namespace NvSec2InitMsg {
inline constexpr uint32_t kSize = 32;
inline constexpr uint32_t kHdrUnitId = 0x0, kHdrUnitIdBytes = 1;
inline constexpr uint32_t kHdrSize = 0x1, kHdrSizeBytes = 1;
inline constexpr uint32_t kHdrCtrlFlags = 0x2, kHdrCtrlFlagsBytes = 1;
inline constexpr uint32_t kHdrSeqId = 0x3, kHdrSeqIdBytes = 1;
inline constexpr uint32_t kMsgType = 0x4, kMsgTypeBytes = 1;
inline constexpr uint32_t kNumQueues = 0x5, kNumQueuesBytes = 1;
inline constexpr uint32_t kOsDebugEntryPoint = 0x6, kOsDebugEntryPointBytes = 2;
inline constexpr uint32_t kQueueInfoOffset = 0x8, kQueueInfoOffsetStride = 0x8;
inline constexpr uint32_t kQueueInfoSize = 0xc, kQueueInfoSizeStride = 0x8;
inline constexpr uint32_t kQueueInfoIndex = 0xe, kQueueInfoIndexStride = 0x8;
inline constexpr uint32_t kQueueInfoId = 0xf, kQueueInfoIdStride = 0x8;
inline constexpr uint32_t kSwManagedAreaOffset = 0x18, kSwManagedAreaOffsetBytes = 4;
inline constexpr uint32_t kSwManagedAreaSize = 0x1c, kSwManagedAreaSizeBytes = 2;
}  // namespace NvSec2InitMsg

namespace NvSec2InitMsgV1 {
inline constexpr uint32_t kSize = 64;
inline constexpr uint32_t kHdrUnitId = 0x0, kHdrUnitIdBytes = 1;
inline constexpr uint32_t kHdrSize = 0x1, kHdrSizeBytes = 1;
inline constexpr uint32_t kHdrCtrlFlags = 0x2, kHdrCtrlFlagsBytes = 1;
inline constexpr uint32_t kHdrSeqId = 0x3, kHdrSeqIdBytes = 1;
inline constexpr uint32_t kMsgType = 0x4, kMsgTypeBytes = 1;
inline constexpr uint32_t kNumQueues = 0x5, kNumQueuesBytes = 1;
inline constexpr uint32_t kOsDebugEntryPoint = 0x6, kOsDebugEntryPointBytes = 2;
inline constexpr uint32_t kQueueInfoOffset = 0x8, kQueueInfoOffsetStride = 0x8;
inline constexpr uint32_t kQueueInfoSize = 0xc, kQueueInfoSizeStride = 0x8;
inline constexpr uint32_t kQueueInfoIndex = 0xe, kQueueInfoIndexStride = 0x8;
inline constexpr uint32_t kQueueInfoId = 0xf, kQueueInfoIdStride = 0x8;
inline constexpr uint32_t kSwManagedAreaOffset = 0x18, kSwManagedAreaOffsetBytes = 4;
inline constexpr uint32_t kSwManagedAreaSize = 0x1c, kSwManagedAreaSizeBytes = 2;
inline constexpr uint32_t kUnkn = 0x20, kUnknBytes = 32;
}  // namespace NvSec2InitMsgV1

namespace NvSec2AcrBootstrapFalconCmd {
inline constexpr uint32_t kSize = 16;
inline constexpr uint32_t kCmdHdrUnitId = 0x0, kCmdHdrUnitIdBytes = 1;
inline constexpr uint32_t kCmdHdrSize = 0x1, kCmdHdrSizeBytes = 1;
inline constexpr uint32_t kCmdHdrCtrlFlags = 0x2, kCmdHdrCtrlFlagsBytes = 1;
inline constexpr uint32_t kCmdHdrSeqId = 0x3, kCmdHdrSeqIdBytes = 1;
inline constexpr uint32_t kCmdCmdType = 0x4, kCmdCmdTypeBytes = 1;
inline constexpr uint32_t kFlags = 0x8, kFlagsBytes = 4;
inline constexpr uint32_t kFalconId = 0xc, kFalconIdBytes = 4;
}  // namespace NvSec2AcrBootstrapFalconCmd

namespace NvSec2AcrBootstrapFalconMsg {
inline constexpr uint32_t kSize = 16;
inline constexpr uint32_t kMsgHdrUnitId = 0x0, kMsgHdrUnitIdBytes = 1;
inline constexpr uint32_t kMsgHdrSize = 0x1, kMsgHdrSizeBytes = 1;
inline constexpr uint32_t kMsgHdrCtrlFlags = 0x2, kMsgHdrCtrlFlagsBytes = 1;
inline constexpr uint32_t kMsgHdrSeqId = 0x3, kMsgHdrSeqIdBytes = 1;
inline constexpr uint32_t kMsgMsgType = 0x4, kMsgMsgTypeBytes = 1;
inline constexpr uint32_t kErrorCode = 0x8, kErrorCodeBytes = 4;
inline constexpr uint32_t kFalconId = 0xc, kFalconIdBytes = 4;
}  // namespace NvSec2AcrBootstrapFalconMsg

namespace NvSec2AcrBootstrapFalconCmdV1 {
inline constexpr uint32_t kSize = 24;
inline constexpr uint32_t kCmdHdrUnitId = 0x0, kCmdHdrUnitIdBytes = 1;
inline constexpr uint32_t kCmdHdrSize = 0x1, kCmdHdrSizeBytes = 1;
inline constexpr uint32_t kCmdHdrCtrlFlags = 0x2, kCmdHdrCtrlFlagsBytes = 1;
inline constexpr uint32_t kCmdHdrSeqId = 0x3, kCmdHdrSeqIdBytes = 1;
inline constexpr uint32_t kCmdCmdType = 0x4, kCmdCmdTypeBytes = 1;
inline constexpr uint32_t kFlags = 0x8, kFlagsBytes = 4;
inline constexpr uint32_t kFalconId = 0xc, kFalconIdBytes = 4;
inline constexpr uint32_t kUnkn08 = 0x10, kUnkn08Bytes = 4;
inline constexpr uint32_t kUnkn0c = 0x14, kUnkn0cBytes = 4;
}  // namespace NvSec2AcrBootstrapFalconCmdV1

namespace NvSec2AcrBootstrapFalconMsgV1 {
inline constexpr uint32_t kSize = 20;
inline constexpr uint32_t kMsgHdrUnitId = 0x0, kMsgHdrUnitIdBytes = 1;
inline constexpr uint32_t kMsgHdrSize = 0x1, kMsgHdrSizeBytes = 1;
inline constexpr uint32_t kMsgHdrCtrlFlags = 0x2, kMsgHdrCtrlFlagsBytes = 1;
inline constexpr uint32_t kMsgHdrSeqId = 0x3, kMsgHdrSeqIdBytes = 1;
inline constexpr uint32_t kMsgMsgType = 0x4, kMsgMsgTypeBytes = 1;
inline constexpr uint32_t kErrorCode = 0x8, kErrorCodeBytes = 4;
inline constexpr uint32_t kFalconId = 0xc, kFalconIdBytes = 4;
inline constexpr uint32_t kUnkn08 = 0x10, kUnkn08Bytes = 4;
}  // namespace NvSec2AcrBootstrapFalconMsgV1

namespace NvfwHsLoadHeader {
inline constexpr uint32_t kNonSecCodeOff = 0x0, kNonSecCodeOffBytes = 4;
inline constexpr uint32_t kNonSecCodeSize = 0x4, kNonSecCodeSizeBytes = 4;
inline constexpr uint32_t kDataDmaBase = 0x8, kDataDmaBaseBytes = 4;
inline constexpr uint32_t kDataSize = 0xc, kDataSizeBytes = 4;
inline constexpr uint32_t kNumApps = 0x10, kNumAppsBytes = 4;
inline constexpr uint32_t kApps = 0x14, kAppsBytes = 4;
}  // namespace NvfwHsLoadHeader

namespace NvfwHsLoadHeaderV2 {
inline constexpr uint32_t kOsCodeOffset = 0x0, kOsCodeOffsetBytes = 4;
inline constexpr uint32_t kOsCodeSize = 0x4, kOsCodeSizeBytes = 4;
inline constexpr uint32_t kOsDataOffset = 0x8, kOsDataOffsetBytes = 4;
inline constexpr uint32_t kOsDataSize = 0xc, kOsDataSizeBytes = 4;
inline constexpr uint32_t kNumApps = 0x10, kNumAppsBytes = 4;
inline constexpr uint32_t kAppOffset = 0x14, kAppOffsetStride = 16;
inline constexpr uint32_t kAppSize = 0x18, kAppSizeStride = 16;
inline constexpr uint32_t kAppDataOffset = 0x1c, kAppDataOffsetStride = 16;
inline constexpr uint32_t kAppDataSize = 0x20, kAppDataSizeStride = 16;
}  // namespace NvfwHsLoadHeaderV2

namespace HsV2Metadata {
inline constexpr uint32_t kSize = 12;
inline constexpr uint32_t kFuseVer = 0x0, kFuseVerBytes = 4;
inline constexpr uint32_t kEngineId = 0x4, kEngineIdBytes = 4;
inline constexpr uint32_t kUcodeId = 0x8, kUcodeIdBytes = 4;
}  // namespace HsV2Metadata
}  // namespace hardware::nv_falcon::layout
