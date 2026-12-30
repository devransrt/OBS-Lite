#include "platform/config_store.h"
#include "json.hpp"

#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <system_error>
#include <vector>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")

namespace obslite {

namespace {

class ComApartmentScope {
public:
    ComApartmentScope() {
        m_hr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        m_shouldUninit = (m_hr == S_OK || m_hr == S_FALSE);
    }

    ~ComApartmentScope() {
        if (m_shouldUninit) {
            ::CoUninitialize();
        }
    }

    ComApartmentScope(const ComApartmentScope&) = delete;
    ComApartmentScope& operator=(const ComApartmentScope&) = delete;

    bool IsUsable() const {
        return SUCCEEDED(m_hr) || m_hr == RPC_E_CHANGED_MODE;
    }

private:
    HRESULT m_hr = E_FAIL;
    bool m_shouldUninit = false;
};

std::wstring GetEnvVarW(const wchar_t* name) {
    if (!name) return {};
    DWORD required = ::GetEnvironmentVariableW(name, nullptr, 0);
    if (required == 0) return {};

    std::wstring buf(required, L'\0');
    DWORD written = ::GetEnvironmentVariableW(name, buf.data(), required);
    if (written == 0 || written >= required) return {};
    buf.resize(written);
    return buf;
}

std::wstring GetKnownFolderPathW(REFKNOWNFOLDERID folderId) {
    PWSTR rawPath = nullptr;
    if (SUCCEEDED(::SHGetKnownFolderPath(folderId, KF_FLAG_CREATE, nullptr, &rawPath)) && rawPath) {
        std::wstring result(rawPath);
        ::CoTaskMemFree(rawPath);
        return result;
    }
    return {};
}

template <typename T>
void ReadUIntField(const nlohmann::json& j, const char* key, T& dst, T minVal, T maxVal) {
    auto it = j.find(key);
    if (it == j.end() || !it->is_number_integer()) return;
    const int64_t val = it->get<int64_t>();
    if (val < static_cast<int64_t>(minVal)) {
        dst = minVal;
    } else if (val > static_cast<int64_t>(maxVal)) {
        dst = maxVal;
    } else {
        dst = static_cast<T>(val);
    }
}

void ReadBoolField(const nlohmann::json& j, const char* key, bool& dst) {
    auto it = j.find(key);
    if (it != j.end() && it->is_boolean()) {
        dst = it->get<bool>();
    }
}

void ReadFloatField(const nlohmann::json& j, const char* key, float& dst, float minVal, float maxVal) {
    auto it = j.find(key);
    if (it == j.end() || !it->is_number()) return;
    const float val = it->get<float>();
    dst = std::clamp(val, minVal, maxVal);
}

void ReadWideStringField(const nlohmann::json& j, const char* key, std::wstring& dst) {
    auto it = j.find(key);
    if (it != j.end() && it->is_string()) {
        dst = Utf8ToWide(it->get<std::string>());
    }
}

} // namespace

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    if (w.size() > static_cast<size_t>((std::numeric_limits<int>::max)())) {
        return {};
    }

    const int srcLen = static_cast<int>(w.size());
    const int required = ::WideCharToMultiByte(CP_UTF8, 0, w.data(), srcLen, nullptr, 0, nullptr, nullptr);
    if (required <= 0) return {};

    std::string out(static_cast<size_t>(required), '\0');
    const int written = ::WideCharToMultiByte(CP_UTF8, 0, w.data(), srcLen, out.data(), required, nullptr, nullptr);
    if (written <= 0) return {};
    return out;
}

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    if (s.size() > static_cast<size_t>((std::numeric_limits<int>::max)())) {
        return {};
    }

    const int srcLen = static_cast<int>(s.size());
    const int required = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), srcLen, nullptr, 0);
    if (required <= 0) return {};

    std::wstring out(static_cast<size_t>(required), L'\0');
    const int written = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), srcLen, out.data(), required);
    if (written <= 0) return {};
    return out;
}

bool IsDirectoryWritable(const std::wstring& dirPath, uint32_t* outWin32Error) {
    if (outWin32Error) {
        *outWin32Error = 0;
    }
    if (dirPath.empty()) {
        if (outWin32Error) *outWin32Error = ERROR_INVALID_NAME;
        return false;
    }

    std::error_code ec;
    const std::filesystem::path dir(dirPath);
    std::filesystem::create_directories(dir, ec);
    if (!std::filesystem::exists(dir, ec) || !std::filesystem::is_directory(dir, ec)) {
        if (outWin32Error) {
            const DWORD lastErr = ::GetLastError();
            *outWin32Error = (lastErr != 0) ? lastErr : static_cast<uint32_t>(ec.value());
        }
        return false;
    }

    const std::filesystem::path probeFile = dir / L".obslite_write_probe.tmp";
    HANDLE h = ::CreateFileW(
        probeFile.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (outWin32Error) {
            *outWin32Error = ::GetLastError();
        }
        return false;
    }

    ::CloseHandle(h);
    return true;
}

std::wstring ResolveWritableOutputDirectory(
    const std::wstring& preferredDir,
    bool* outUsedFallback,
    uint32_t* outPreferredWin32Error) {
    if (outUsedFallback) {
        *outUsedFallback = false;
    }
    if (outPreferredWin32Error) {
        *outPreferredWin32Error = 0;
    }

    if (!preferredDir.empty() && IsDirectoryWritable(preferredDir, outPreferredWin32Error)) {
        return preferredDir;
    }

    std::vector<std::wstring> candidates;
    if (const std::wstring videosDir = GetKnownFolderPathW(FOLDERID_Videos); !videosDir.empty()) {
        candidates.push_back((std::filesystem::path(videosDir) / L"Kayitlar").wstring());
    }
    if (const std::wstring localApp = GetKnownFolderPathW(FOLDERID_LocalAppData); !localApp.empty()) {
        candidates.push_back((std::filesystem::path(localApp) / L"OBS-Lite" / L"Kayitlar").wstring());
    }
    wchar_t tempBuf[MAX_PATH]{};
    const DWORD tempLen = ::GetTempPathW(MAX_PATH, tempBuf);
    if (tempLen > 0 && tempLen < MAX_PATH) {
        candidates.push_back((std::filesystem::path(tempBuf) / L"OBS-Lite" / L"Kayitlar").wstring());
    }

    for (const auto& cand : candidates) {
        if (!preferredDir.empty() && _wcsicmp(cand.c_str(), preferredDir.c_str()) == 0) {
            continue;
        }
        if (IsDirectoryWritable(cand, nullptr)) {
            if (outUsedFallback) {
                *outUsedFallback = true;
            }
            return cand;
        }
    }

    return preferredDir;
}

std::wstring GetDefaultOutputDirectory() {
    std::filesystem::path baseDir;
    const std::wstring videosDir = GetKnownFolderPathW(FOLDERID_Videos);
    if (!videosDir.empty()) {
        baseDir = std::filesystem::path(videosDir) / L"Kayitlar";
    } else if (const std::wstring userProfile = GetEnvVarW(L"USERPROFILE"); !userProfile.empty()) {
        baseDir = std::filesystem::path(userProfile) / L"Videos" / L"Kayitlar";
    } else if (const std::wstring profileDir = GetKnownFolderPathW(FOLDERID_Profile); !profileDir.empty()) {
        baseDir = std::filesystem::path(profileDir) / L"Videos" / L"Kayitlar";
    } else {
        baseDir = std::filesystem::current_path() / L"Kayitlar";
    }

    return ResolveWritableOutputDirectory(baseDir.wstring(), nullptr, nullptr);
}

std::wstring GetConfigFilePath() {
    std::filesystem::path appDataDir;
    std::wstring appData = GetEnvVarW(L"APPDATA");
    if (!appData.empty()) {
        appDataDir = std::filesystem::path(appData);
    } else {
        std::wstring roaming = GetKnownFolderPathW(FOLDERID_RoamingAppData);
        if (!roaming.empty()) {
            appDataDir = std::filesystem::path(roaming);
        } else {
            appDataDir = std::filesystem::current_path();
        }
    }

    return (appDataDir / L"OBS-Lite" / L"config.json").wstring();
}

bool LoadConfig(AppConfig& outCfg) {
    outCfg = AppConfig{};

    const std::filesystem::path cfgPath(GetConfigFilePath());
    std::ifstream ifs(cfgPath, std::ios::binary);
    if (!ifs.is_open()) {
        outCfg.outputDirectory = GetDefaultOutputDirectory();
        return false;
    }

    std::ostringstream ss;
    ss << ifs.rdbuf();
    ifs.close();

    const std::string raw = ss.str();
    if (raw.empty()) {
        outCfg.outputDirectory = GetDefaultOutputDirectory();
        return false;
    }

    const nlohmann::json j = nlohmann::json::parse(raw, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        outCfg.outputDirectory = GetDefaultOutputDirectory();
        return false;
    }

    // Video & Capture
    uint8_t capModeVal = static_cast<uint8_t>(outCfg.captureMode);
    ReadUIntField<uint8_t>(j, "captureMode", capModeVal, 0, 1);
    outCfg.captureMode = static_cast<CaptureMode>(capModeVal);

    ReadUIntField<int>(j, "monitorIndex", outCfg.monitorIndex, 0, 32);
    ReadWideStringField(j, "targetWindowTitle", outCfg.targetWindowTitle);
    ReadUIntField<uint32_t>(j, "outputWidth", outCfg.outputWidth, 320, 7680);
    ReadUIntField<uint32_t>(j, "outputHeight", outCfg.outputHeight, 240, 4320);
    ReadUIntField<uint32_t>(j, "fps", outCfg.fps, 1, 240);
    ReadBoolField(j, "captureCursor", outCfg.captureCursor);
    ReadBoolField(j, "previewEnabled", outCfg.previewEnabled);
    ReadBoolField(j, "autoPausePreviewOnRecord", outCfg.autoPausePreviewOnRecord);
    uint8_t prevQualVal = static_cast<uint8_t>(outCfg.previewQuality);
    ReadUIntField<uint8_t>(j, "previewQuality", prevQualVal, 0, 3);
    outCfg.previewQuality = static_cast<PreviewQuality>(prevQualVal);

    // Encoder
    uint32_t schemaVer = 1;
    ReadUIntField<uint32_t>(j, "version", schemaVer, 1, 100);

    uint8_t presetVal = static_cast<uint8_t>(outCfg.activePreset);
    ReadUIntField<uint8_t>(j, "activePreset", presetVal, 0, 7);
    if (schemaVer < 4 && presetVal == 4) {
        presetVal = static_cast<uint8_t>(QualityPreset::Custom);
    }
    outCfg.activePreset = static_cast<QualityPreset>(presetVal);

    uint8_t codecVal = static_cast<uint8_t>(outCfg.codec);
    ReadUIntField<uint8_t>(j, "codec", codecVal, 0, 2);
    outCfg.codec = static_cast<VideoCodec>(codecVal);

    ReadUIntField<uint32_t>(j, "videoBitrateKbps", outCfg.videoBitrateKbps, 300, 100000);
    ReadUIntField<uint32_t>(j, "keyframeIntervalSec", outCfg.keyframeIntervalSec, 1, 10);
    ReadUIntField<uint32_t>(j, "audioBitrateKbps", outCfg.audioBitrateKbps, 64, 512);

    if (schemaVer < 2 && outCfg.activePreset == QualityPreset::MinecraftPerformance && outCfg.videoBitrateKbps == 6000) {
        outCfg.videoBitrateKbps = 8500;
    }

    // Audio
    ReadWideStringField(j, "desktopDeviceId", outCfg.desktopDeviceId);
    ReadWideStringField(j, "micDeviceId", outCfg.micDeviceId);
    ReadFloatField(j, "desktopVolume", outCfg.desktopVolume, 0.0f, 1.5f);
    ReadFloatField(j, "micVolume", outCfg.micVolume, 0.0f, 1.5f);
    ReadBoolField(j, "desktopMuted", outCfg.desktopMuted);
    ReadBoolField(j, "micMuted", outCfg.micMuted);
    ReadBoolField(j, "captureDesktopAudio", outCfg.captureDesktopAudio);
    ReadBoolField(j, "captureMicAudio", outCfg.captureMicAudio);
    ReadBoolField(j, "multiTrackAudio", outCfg.multiTrackAudio);
    ReadBoolField(j, "micNoiseGateEnabled", outCfg.micNoiseGateEnabled);
    ReadFloatField(j, "micGateOpenDb", outCfg.micGateOpenDb, -64.0f, -6.0f);
    ReadFloatField(j, "micGateCloseDb", outCfg.micGateCloseDb, -64.0f, -8.0f);
    if (outCfg.micGateCloseDb > outCfg.micGateOpenDb - 2.0f) {
        outCfg.micGateCloseDb = (std::max)(-64.0f, outCfg.micGateOpenDb - 4.0f);
    }
    ReadFloatField(j, "micGainBoostDb", outCfg.micGainBoostDb, 0.0f, 24.0f);
    if (schemaVer < 6) {
        // Migrate legacy aggressive gate thresholds so quiet speech is never cut off.
        outCfg.micNoiseGateEnabled = false;
        outCfg.micGateOpenDb = -48.0f;
        outCfg.micGateCloseDb = -54.0f;
        outCfg.micGainBoostDb = 6.0f;
    }
    ReadBoolField(j, "desktopDuckingEnabled", outCfg.desktopDuckingEnabled);
    ReadFloatField(j, "desktopDuckAmountDb", outCfg.desktopDuckAmountDb, -24.0f, -2.0f);

    // Studio Voice (Mini Broadcast DSP)
    ReadBoolField(j, "studioVoiceEnabled", outCfg.studioVoiceEnabled);
    ReadBoolField(j, "micSpectralDenoise", outCfg.micSpectralDenoise);
    ReadFloatField(j, "micDenoiseStrength", outCfg.micDenoiseStrength, 0.0f, 1.0f);
    ReadBoolField(j, "micHighPass80Hz", outCfg.micHighPass80Hz);
    ReadBoolField(j, "micStudioEq", outCfg.micStudioEq);
    ReadBoolField(j, "micCompressor", outCfg.micCompressor);

    // Output & Hotkeys
    ReadWideStringField(j, "outputDirectory", outCfg.outputDirectory);
    if (outCfg.outputDirectory.empty()) {
        outCfg.outputDirectory = GetDefaultOutputDirectory();
    }

    ReadUIntField<uint32_t>(j, "hotkeyRecordToggle", outCfg.hotkeyRecordToggle, 0u, 0x7FFFFu);
    ReadUIntField<uint32_t>(j, "hotkeyPauseToggle", outCfg.hotkeyPauseToggle, 0u, 0x7FFFFu);
    ReadUIntField<uint32_t>(j, "hotkeyMicMute", outCfg.hotkeyMicMute, 0u, 0x7FFFFu);
    ReadBoolField(j, "liveMacrosEnabled", outCfg.liveMacrosEnabled);
    ReadUIntField<uint32_t>(j, "hotkeyTrimSeconds", outCfg.hotkeyTrimSeconds, 3u, 15u);
    ReadUIntField<uint32_t>(j, "hotkeySpeed2x", outCfg.hotkeySpeed2x, 0u, 0x7FFFFu);
    ReadUIntField<uint32_t>(j, "hotkeySpeed4x", outCfg.hotkeySpeed4x, 0u, 0x7FFFFu);
    ReadUIntField<uint32_t>(j, "hotkeyTrimLast", outCfg.hotkeyTrimLast, 0u, 0x7FFFFu);
    ReadUIntField<uint32_t>(j, "hotkeyTrimLast10", outCfg.hotkeyTrimLast10, 0u, 0x7FFFFu);
    ReadUIntField<uint32_t>(j, "hotkeyScreenshot", outCfg.hotkeyScreenshot, 0u, 0x7FFFFu);
    ReadUIntField<uint32_t>(j, "hotkeyBookmark", outCfg.hotkeyBookmark, 0u, 0x7FFFFu);
    ReadUIntField<uint32_t>(j, "hotkeySplitFile", outCfg.hotkeySplitFile, 0u, 0x7FFFFu);
    ReadUIntField<uint32_t>(j, "hotkeyStudioVoice", outCfg.hotkeyStudioVoice, 0u, 0x7FFFFu);
    ReadUIntField<uint32_t>(j, "hotkeyPrivacyBlackout", outCfg.hotkeyPrivacyBlackout, 0u, 0x7FFFFu);
    if (schemaVer < 7) {
        outCfg.liveMacrosEnabled = false;
    }
    ReadBoolField(j, "minimizeToTrayOnRecord", outCfg.minimizeToTrayOnRecord);
    ReadBoolField(j, "showRecordingOverlay", outCfg.showRecordingOverlay);
    ReadUIntField<int>(j, "overlayCorner", outCfg.overlayCorner, 0, 3);
    ReadBoolField(j, "playHotkeySounds", outCfg.playHotkeySounds);

    // UI Scene & Layout Selection
    ReadUIntField<int>(j, "activeSceneIndex", outCfg.activeSceneIndex, 0, 2);
    ReadFloatField(j, "dockHeightRatio", outCfg.dockHeightRatio, 0.22f, 0.48f);

    uint8_t themeVal = static_cast<uint8_t>(outCfg.theme);
    ReadUIntField<uint8_t>(j, "theme", themeVal, 0, 1);
    outCfg.theme = static_cast<AppTheme>(themeVal);
    ReadBoolField(j, "onboardingCompleted", outCfg.onboardingCompleted);

    if (schemaVer < 8) {
        outCfg.previewQuality = PreviewQuality::High1080p;
    }

    ReadUIntField<uint32_t>(j, "nextOverlayId", outCfg.nextOverlayId, 1u, 1000000u);
    outCfg.overlays.clear();
    if (j.contains("overlays") && j["overlays"].is_array()) {
        for (const auto& item : j["overlays"]) {
            if (!item.is_object()) continue;
            SceneOverlayConfig ov;
            ReadUIntField<uint32_t>(item, "id", ov.id, 1u, 1000000u);
            uint8_t typeVal = 0;
            ReadUIntField<uint8_t>(item, "type", typeVal, 0, 1);
            ov.type = static_cast<OverlaySourceType>(typeVal);
            ReadWideStringField(item, "name", ov.name);
            ReadWideStringField(item, "pathOrSymLink", ov.pathOrSymLink);
            ReadFloatField(item, "normX", ov.normX, -0.5f, 1.5f);
            ReadFloatField(item, "normY", ov.normY, -0.5f, 1.5f);
            ReadFloatField(item, "normW", ov.normW, 0.04f, 1.5f);
            ReadFloatField(item, "normH", ov.normH, 0.04f, 1.5f);
            ReadFloatField(item, "aspect", ov.aspect, 0.1f, 10.0f);
            ReadFloatField(item, "opacity", ov.opacity, 0.05f, 1.0f);
            ReadBoolField(item, "visible", ov.visible);
            ReadBoolField(item, "locked", ov.locked);
            ReadBoolField(item, "mirrorX", ov.mirrorX);
            outCfg.overlays.push_back(std::move(ov));
            outCfg.nextOverlayId = (std::max)(outCfg.nextOverlayId, outCfg.overlays.back().id + 1u);
        }
    }

    return true;
}

bool SaveConfig(const AppConfig& cfg) {
    const std::filesystem::path cfgPath(GetConfigFilePath());
    std::error_code ec;
    std::filesystem::create_directories(cfgPath.parent_path(), ec);
    if (ec) {
        return false;
    }

    nlohmann::json j = nlohmann::json::object();
    j["version"] = 8;

    // Video & Capture
    j["captureMode"] = static_cast<uint8_t>(cfg.captureMode);
    j["monitorIndex"] = cfg.monitorIndex;
    j["targetWindowTitle"] = WideToUtf8(cfg.targetWindowTitle);
    j["outputWidth"] = cfg.outputWidth;
    j["outputHeight"] = cfg.outputHeight;
    j["fps"] = cfg.fps;
    j["captureCursor"] = cfg.captureCursor;
    j["previewEnabled"] = cfg.previewEnabled;
    j["autoPausePreviewOnRecord"] = cfg.autoPausePreviewOnRecord;
    j["previewQuality"] = static_cast<uint8_t>(cfg.previewQuality);

    // Encoder
    j["activePreset"] = static_cast<uint8_t>(cfg.activePreset);
    j["codec"] = static_cast<uint8_t>(cfg.codec);
    j["videoBitrateKbps"] = cfg.videoBitrateKbps;
    j["keyframeIntervalSec"] = cfg.keyframeIntervalSec;
    j["audioBitrateKbps"] = cfg.audioBitrateKbps;

    // Audio
    j["desktopDeviceId"] = WideToUtf8(cfg.desktopDeviceId);
    j["micDeviceId"] = WideToUtf8(cfg.micDeviceId);
    j["desktopVolume"] = cfg.desktopVolume;
    j["micVolume"] = cfg.micVolume;
    j["desktopMuted"] = cfg.desktopMuted;
    j["micMuted"] = cfg.micMuted;
    j["captureDesktopAudio"] = cfg.captureDesktopAudio;
    j["captureMicAudio"] = cfg.captureMicAudio;
    j["multiTrackAudio"] = cfg.multiTrackAudio;
    j["micNoiseGateEnabled"] = cfg.micNoiseGateEnabled;
    j["micGateOpenDb"] = cfg.micGateOpenDb;
    j["micGateCloseDb"] = cfg.micGateCloseDb;
    j["micGainBoostDb"] = cfg.micGainBoostDb;
    j["desktopDuckingEnabled"] = cfg.desktopDuckingEnabled;
    j["desktopDuckAmountDb"] = cfg.desktopDuckAmountDb;

    // Studio Voice (Mini Broadcast DSP)
    j["studioVoiceEnabled"] = cfg.studioVoiceEnabled;
    j["micSpectralDenoise"] = cfg.micSpectralDenoise;
    j["micDenoiseStrength"] = cfg.micDenoiseStrength;
    j["micHighPass80Hz"] = cfg.micHighPass80Hz;
    j["micStudioEq"] = cfg.micStudioEq;
    j["micCompressor"] = cfg.micCompressor;

    // Output & Hotkeys
    j["outputDirectory"] = WideToUtf8(cfg.outputDirectory.empty() ? GetDefaultOutputDirectory() : cfg.outputDirectory);
    j["hotkeyRecordToggle"] = cfg.hotkeyRecordToggle;
    j["hotkeyPauseToggle"] = cfg.hotkeyPauseToggle;
    j["hotkeyMicMute"] = cfg.hotkeyMicMute;
    j["liveMacrosEnabled"] = cfg.liveMacrosEnabled;
    j["hotkeyTrimSeconds"] = cfg.hotkeyTrimSeconds;
    j["hotkeySpeed2x"] = cfg.hotkeySpeed2x;
    j["hotkeySpeed4x"] = cfg.hotkeySpeed4x;
    j["hotkeyTrimLast"] = cfg.hotkeyTrimLast;
    j["hotkeyTrimLast10"] = cfg.hotkeyTrimLast10;
    j["hotkeyScreenshot"] = cfg.hotkeyScreenshot;
    j["hotkeyBookmark"] = cfg.hotkeyBookmark;
    j["hotkeySplitFile"] = cfg.hotkeySplitFile;
    j["hotkeyStudioVoice"] = cfg.hotkeyStudioVoice;
    j["hotkeyPrivacyBlackout"] = cfg.hotkeyPrivacyBlackout;
    j["minimizeToTrayOnRecord"] = cfg.minimizeToTrayOnRecord;
    j["showRecordingOverlay"] = cfg.showRecordingOverlay;
    j["overlayCorner"] = cfg.overlayCorner;
    j["playHotkeySounds"] = cfg.playHotkeySounds;

    // UI Scene & Layout Selection
    j["activeSceneIndex"] = cfg.activeSceneIndex;
    j["dockHeightRatio"] = cfg.dockHeightRatio;
    j["theme"] = static_cast<uint8_t>(cfg.theme);
    j["onboardingCompleted"] = cfg.onboardingCompleted;

    j["nextOverlayId"] = cfg.nextOverlayId;
    nlohmann::json ovArr = nlohmann::json::array();
    for (const auto& ov : cfg.overlays) {
        nlohmann::json o = nlohmann::json::object();
        o["id"] = ov.id;
        o["type"] = static_cast<uint8_t>(ov.type);
        o["name"] = WideToUtf8(ov.name);
        o["pathOrSymLink"] = WideToUtf8(ov.pathOrSymLink);
        o["normX"] = ov.normX;
        o["normY"] = ov.normY;
        o["normW"] = ov.normW;
        o["normH"] = ov.normH;
        o["aspect"] = ov.aspect;
        o["opacity"] = ov.opacity;
        o["visible"] = ov.visible;
        o["locked"] = ov.locked;
        o["mirrorX"] = ov.mirrorX;
        ovArr.push_back(std::move(o));
    }
    j["overlays"] = std::move(ovArr);

    const std::string serialized = j.dump(2);
    std::filesystem::path tmpPath = cfgPath;
    tmpPath += L".tmp";

    {
        std::ofstream ofs(tmpPath, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            return false;
        }
        ofs.write(serialized.data(), static_cast<std::streamsize>(serialized.size()));
        ofs.flush();
        if (!ofs.good()) {
            return false;
        }
    }

    if (::MoveFileExW(tmpPath.c_str(), cfgPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        return true;
    }

    // Fallback direct write if atomic replace failed
    std::filesystem::remove(tmpPath, ec);
    std::ofstream ofs(cfgPath, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
        return false;
    }
    ofs.write(serialized.data(), static_cast<std::streamsize>(serialized.size()));
    ofs.flush();
    return ofs.good();
}

bool BrowseForFolder(HWND owner, std::wstring& inOutPath, const wchar_t* title) {
    ComApartmentScope com;
    if (!com.IsUsable()) {
        return false;
    }

    Microsoft::WRL::ComPtr<IFileOpenDialog> dialog;
    HRESULT hr = ::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
    if (FAILED(hr) || !dialog) {
        return false;
    }

    DWORD options = 0;
    if (SUCCEEDED(dialog->GetOptions(&options))) {
        dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    }

    if (title && title[0] != L'\0') {
        dialog->SetTitle(title);
    }

    if (!inOutPath.empty()) {
        Microsoft::WRL::ComPtr<IShellItem> startFolder;
        if (SUCCEEDED(::SHCreateItemFromParsingName(inOutPath.c_str(), nullptr, IID_PPV_ARGS(&startFolder))) && startFolder) {
            dialog->SetFolder(startFolder.Get());
        }
    }

    hr = dialog->Show(owner);
    if (FAILED(hr)) {
        return false;
    }

    Microsoft::WRL::ComPtr<IShellItem> result;
    hr = dialog->GetResult(&result);
    if (FAILED(hr) || !result) {
        return false;
    }

    PWSTR chosenPath = nullptr;
    hr = result->GetDisplayName(SIGDN_FILESYSPATH, &chosenPath);
    if (FAILED(hr) || !chosenPath) {
        return false;
    }

    inOutPath.assign(chosenPath);
    ::CoTaskMemFree(chosenPath);
    return true;
}

bool BrowseForImageFile(HWND owner, std::wstring& outPath) {
    ComApartmentScope com;
    if (!com.IsUsable()) {
        return false;
    }

    Microsoft::WRL::ComPtr<IFileOpenDialog> dialog;
    HRESULT hr = ::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
    if (FAILED(hr) || !dialog) {
        return false;
    }

    DWORD options = 0;
    if (SUCCEEDED(dialog->GetOptions(&options))) {
        dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST);
    }

    const COMDLG_FILTERSPEC filters[] = {
        { L"Görüntü Dosyaları (*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.ico;*.webp)", L"*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.ico;*.webp" },
        { L"Tüm Dosyalar (*.*)", L"*.*" }
    };
    (void)dialog->SetFileTypes(2, filters);
    (void)dialog->SetFileTypeIndex(1);
    (void)dialog->SetTitle(L"Sahneye Görüntü / Fotoğraf Ekle");

    if (FAILED(dialog->Show(owner))) {
        return false;
    }

    Microsoft::WRL::ComPtr<IShellItem> result;
    if (FAILED(dialog->GetResult(&result)) || !result) {
        return false;
    }

    PWSTR chosenPath = nullptr;
    if (FAILED(result->GetDisplayName(SIGDN_FILESYSPATH, &chosenPath)) || !chosenPath) {
        return false;
    }

    outPath.assign(chosenPath);
    ::CoTaskMemFree(chosenPath);
    return true;
}

} // namespace obslite
