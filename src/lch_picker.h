// SPDX-License-Identifier: 0BSD
//
// lch_picker.h — the (platform-independent) interface to the map picker.
//
// The portable core does all host enumeration and hands the picker a flat list
// of display labels; the picker only shows a multi-select dialog and reports
// which rows were ticked.  The Windows build implements it with a native Win32
// ListView (lch_picker_win32.cpp); other platforms get a stub that reports "no
// UI available" so the core can fall back to the active map.

#pragma once

#include <string>
#include <vector>

// Show a modal multi-select dialog listing `labels` (one per candidate map).
//   returns  1  -> user clicked OK; `checked` is sized to labels.size() with
//                  1 for each ticked row, 0 otherwise.
//   returns  0  -> user cancelled / closed the dialog.
//   returns -1  -> no picker UI on this platform (caller should fall back).
int lchPickMaps(const std::vector<std::string> &labels, std::vector<char> &checked);
