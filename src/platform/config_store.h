#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "core/types.h"
#include <cstdint>
#include <string>

namespace obslite {

/// Converts a UTF-16 wide string to UTF-8.
std::string WideToUtf8(const std::wstring& w);

/// Converts a UTF-8 string to UTF-16 wide string.
std::wstring Utf8ToWide(const std::string& s);

/// Probes whether a directory can be created and written to (detects Defender Controlled Folder Access / ACL blocks).
bool IsDirectoryWritable(const std::wstring& dirPath, uint32_t* outWin32Error = nullptr);

/// Returns preferredDir if writable, otherwise falls back to a guaranteed writable directory
/// (FOLDERID_Videos\Kayitlar -> %LOCALAPPDATA%\OBS-Lite\Kayitlar -> %TEMP%\OBS-Lite\Kayitlar).
std::wstring ResolveWritableOutputDirectory(
    const std::wstring& preferredDir,
    bool* outUsedFallback = nullptr,
    uint32_t* outPreferredWin32Error = nullptr);

/// Returns a writable Videos\Kayitlar path (preferring FOLDERID_Videos) and creates the directory if missing.
std::wstring GetDefaultOutputDirectory();

/// Returns %APPDATA%\OBS-Lite\config.json.
std::wstring GetConfigFilePath();

/// Loads AppConfig from config.json.
/// Always initializes outCfg with defaults and ensures outputDirectory is populated,
/// returning true if an existing valid JSON file was parsed, false otherwise.
bool LoadConfig(AppConfig& outCfg);

/// Saves AppConfig to %APPDATA%\OBS-Lite\config.json safely.
bool SaveConfig(const AppConfig& cfg);

/// Opens the modern Windows folder picker dialog (IFileOpenDialog + FOS_PICKFOLDERS).
bool BrowseForFolder(HWND owner, std::wstring& inOutPath, const wchar_t* title = L"Kayıt Klasörü Seç");

/// Opens a Windows file dialog filtered for PNG/JPG/BMP/GIF/WebP images.
bool BrowseForImageFile(HWND owner, std::wstring& outPath);

} // namespace obslite
