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

// Host-side tests of the built-in applications against docs/UserInterfaceGuidelines.md: keyboard access, menus, titles, messages, unsaved changes.
// This file holds what the tests share; the tests are in tests/UiGuide/*.inc, one file per group of applications, each with one function that
// main() calls.
#include "UiGuide/Harness.hpp"

#include "UiGuide/Toolkit.inc"
#include "UiGuide/Editors.inc"
#include "UiGuide/Files.inc"
#include "UiGuide/Transfer.inc"
#include "UiGuide/Tools.inc"
#include "UiGuide/Settings.inc"
#include "UiGuide/Browser.inc"
#include "UiGuide/Shell.inc"
#include "UiGuide/Vpn.inc"
#include "UiGuide/Battery.inc"
#include "UiGuide/Assistant.inc"
#include "UiGuide/AssistantApplications.inc"
#include "UiGuide/Maps.inc"
#include "UiGuide/Bible.inc"
#include "UiGuide/Knowledge.inc"
#include "UiGuide/Education.inc"
#include "UiGuide/Pdf.inc"

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);  // a crash must not lose the report of the checks that failed before it
  ui_guide_toolkit();
  ui_guide_editors();
  ui_guide_files();
  ui_guide_transfer();
  ui_guide_tools();
  ui_guide_settings();
  ui_guide_browser();
  ui_guide_shell();
  ui_guide_vpn();
  ui_guide_battery();
  ui_guide_assistant();
  ui_guide_assistant_applications();
  ui_guide_maps();
  ui_guide_bible();
  ui_guide_knowledge();
  ui_guide_education();
  ui_guide_pdf();
  if (g_failed) {
    printf("UiGuideTest: %d checks FAILED\n", g_failed);
    return 1;
  }
  printf("UiGuideTest: all passed\n");
  return 0;
}
