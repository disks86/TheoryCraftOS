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

// H5P: interactive things (presentations, quizzes, videos with questions) whose programs come in their own package. They run on H5P's core library, which is under
// the GPL 3 and not in this repository: a build has it if its files were in build/h5p-core (docs/Education.md), and can show H5P activities only then.
#pragma once
#include "Kernel/Sync.hpp"
#include "Media/Zip.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/String.hpp"

namespace education {

struct H5pFile {
  StringView path;          // "js/h5p.js"
  ConstByteView data;
};
// The core library: its scripts and style sheets in the order they are wanted, then what they use. Empty if this build has none.
[[nodiscard]] ArrayView<const H5pFile> h5p_core();
// Another one, for tests. Before anything else here is used.
void use_h5p_core(ArrayView<const H5pFile> core);
// What the build put in (H5pCoreNone.cpp, or a file made by scripts/make_h5p_core.py).
[[nodiscard]] ArrayView<const H5pFile> built_in_h5p_core();

constexpr StringView kH5pCorePath = "h5p-core/", kH5pPackagePath = "package/", kH5pReport = "h5p-report";

// The page around an activity: the core at /h5p-core/, what is in the package at /package/. False if the package is damaged, or is not one, or memory ran out.
[[nodiscard]] bool h5p_page(allocators::IAllocator& allocator, media::ZipReader& zip, StringView title, StringView language, String* page);

}  // namespace education
