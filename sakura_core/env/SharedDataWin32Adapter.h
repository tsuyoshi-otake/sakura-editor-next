/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include <cstdint>
#include "cxx/WindowMessage.hpp"
#include "io/CFile.h"

class CEol;
class CFuncLookup;
class CNativeW;
struct EditInfo;

namespace legacy::shareddata::win32 {

//! Reset the import/export history to the active INI directory including its trailing separator.
void ResetImportDirectory();

//! Function names follow live macro and menu edits. The mapping must outlive the lookup.
void BindDocumentFunctions(CFuncLookup& lookup);

//! Copy the synchronous reply before another request can reuse the shared work area.
[[nodiscard]] EditInfo ReadWindowEditInfo(cxx::WindowMessage::Handle target);

//! Assemble the requested logical line, including its EOL, across work-buffer boundaries.
//! EOF or a failed request leaves no partial line in output.
[[nodiscard]] bool ReadWindowLine(cxx::WindowMessage::Handle target, int line, CNativeW& output, CEol& eol);

//! Local file locking policy. Remote documents never acquire a Windows file lock.
[[nodiscard]] EShareMode RequiredFileShareMode();

//! Pack the two terminated strings and notify the tray only if both fit.
void OpenTrayHtmlHelp(std::uintptr_t owner, const wchar_t* path, const wchar_t* keyword);

//! Brings the required tray endpoint to the foreground without exposing its native handle.
void ActivateRequiredTrayWindow();

//! Sends the full settings-change notification to the required tray endpoint.
void NotifyRequiredTraySettingsChanged();

//! Tests macro ownership through the shared-data adapter. An unavailable required mapping is an explicit failure.
[[nodiscard]] bool IsMacroRecordingOwnedBy(std::uintptr_t window);

} // namespace legacy::shareddata::win32
