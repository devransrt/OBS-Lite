#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>

#include "app/app_controller.h"
#include "audio/audio_mixer.h"
#include "capture/d3d11_context.h"
#include "capture/scene_overlay.h"
#include "encoder/mf_encoder.h"
#include "encoder/mp4_splicer.h"
#include "platform/hotkeys_tray.h"
#include "virtual/vcam_shared_mem.h"
#include "virtual/virtual_cam_sender.h"

#include <objbase.h>
#include <ole2.h>
#include <mmsystem.h>
#include <dshow.h>
#include <uuids.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <sstream>
#include <thread>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

void WriteSelfTestReport(const wchar_t* logFileName, const std::string& content) {
    if (::AttachConsole(ATTACH_PARENT_PROCESS)) {
        FILE* dummyOut = nullptr;
        ::freopen_s(&dummyOut, "CONOUT$", "w", stdout);
        ::freopen_s(&dummyOut, "CONOUT$", "w", stderr);
        std::printf("%s\n", content.c_str());
        std::fflush(stdout);
    }

    wchar_t tempDir[MAX_PATH]{};
    const DWORD len = ::GetTempPathW(MAX_PATH, tempDir);
    if (len > 0 && len < MAX_PATH) {
        const std::filesystem::path logPath = std::filesystem::path(tempDir) / logFileName;
        std::ofstream ofs(logPath, std::ios::binary | std::ios::trunc);
        if (ofs.is_open()) {
            ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
            ofs.write("\n", 1);
        }
    }
}

std::wstring GetDefaultSelfTestMp4Path() {
    wchar_t tempDir[MAX_PATH]{};
    const DWORD len = ::GetTempPathW(MAX_PATH, tempDir);
    if (len > 0 && len < MAX_PATH) {
        return (std::filesystem::path(tempDir) / L"obslite_selftest.mp4").wstring();
    }
    return L"obslite_selftest.mp4";
}

void FreeMediaTypeLocal(AM_MEDIA_TYPE* pmt) {
    if (!pmt) {
        return;
    }
    if (pmt->cbFormat != 0 && pmt->pbFormat) {
        ::CoTaskMemFree(pmt->pbFormat);
        pmt->cbFormat = 0;
        pmt->pbFormat = nullptr;
    }
    if (pmt->pUnk) {
        pmt->pUnk->Release();
        pmt->pUnk = nullptr;
    }
    ::CoTaskMemFree(pmt);
}

bool RunVcamSelfTest(std::string& outReport) {
    std::ostringstream oss;
    const HRESULT hrCom = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool didComInit = (hrCom == S_OK || hrCom == S_FALSE);

    std::string regErr;
    const bool regOk = obslite::VirtualCamSender::RegisterVirtualCamera(false, regErr);
    const std::wstring dllPath = obslite::VirtualCamSender::GetDllInstallPath();
    std::error_code ec;
    const bool dllExists = std::filesystem::exists(dllPath, ec);
    const auto regStatus = obslite::VirtualCamSender::QueryRegistrationStatus();

    oss << "regOk=" << (regOk ? 1 : 0)
        << " dllExists=" << (dllExists ? 1 : 0)
        << " regStatus=" << static_cast<int>(regStatus);
    if (!regErr.empty()) {
        oss << " regErr=\"" << regErr << "\"";
    }
    oss << "\n";

    bool coCreateOk = false;
    bool pinOk = false;
    bool foundInEnum = false;
    int capCount = 0;
    uint32_t pinW = 0;
    uint32_t pinH = 0;

    {
        Microsoft::WRL::ComPtr<IBaseFilter> filter;
        const HRESULT hrCreate = ::CoCreateInstance(
            obslite::CLSID_ObsLiteVirtualCam,
            nullptr,
            CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&filter));
        coCreateOk = SUCCEEDED(hrCreate) && filter != nullptr;
        oss << "CoCreateInstance=0x" << std::hex << static_cast<unsigned long>(hrCreate) << std::dec << "\n";

        if (coCreateOk) {
            Microsoft::WRL::ComPtr<IEnumPins> enumPins;
            if (SUCCEEDED(filter->EnumPins(&enumPins)) && enumPins) {
                Microsoft::WRL::ComPtr<IPin> pin;
                while (enumPins->Next(1, &pin, nullptr) == S_OK && pin) {
                    PIN_DIRECTION dir = PINDIR_INPUT;
                    if (SUCCEEDED(pin->QueryDirection(&dir)) && dir == PINDIR_OUTPUT) {
                        Microsoft::WRL::ComPtr<IAMStreamConfig> streamCfg;
                        if (SUCCEEDED(pin.As(&streamCfg)) && streamCfg) {
                            int sz = 0;
                            streamCfg->GetNumberOfCapabilities(&capCount, &sz);
                            AM_MEDIA_TYPE* pmt = nullptr;
                            if (SUCCEEDED(streamCfg->GetFormat(&pmt)) && pmt) {
                                if (pmt->formattype == FORMAT_VideoInfo &&
                                    pmt->cbFormat >= sizeof(VIDEOINFOHEADER) &&
                                    pmt->pbFormat) {
                                    const auto* vih = reinterpret_cast<const VIDEOINFOHEADER*>(pmt->pbFormat);
                                    pinW = static_cast<uint32_t>(vih->bmiHeader.biWidth);
                                    pinH = static_cast<uint32_t>(std::abs(vih->bmiHeader.biHeight));
                                    pinOk = (capCount >= 1 && pinW == obslite::kVCamWidth && pinH == obslite::kVCamHeight);
                                }
                                FreeMediaTypeLocal(pmt);
                            }
                        }
                    }
                    pin.Reset();
                }
            }
        }

        Microsoft::WRL::ComPtr<ICreateDevEnum> devEnum;
        if (SUCCEEDED(::CoCreateInstance(CLSID_SystemDeviceEnum, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&devEnum))) &&
            devEnum) {
            Microsoft::WRL::ComPtr<IEnumMoniker> enumMon;
            if (devEnum->CreateClassEnumerator(CLSID_VideoInputDeviceCategory, &enumMon, 0) == S_OK && enumMon) {
                Microsoft::WRL::ComPtr<IMoniker> mon;
                ULONG fetched = 0;
                while (enumMon->Next(1, &mon, &fetched) == S_OK && mon) {
                    Microsoft::WRL::ComPtr<IPropertyBag> bag;
                    if (SUCCEEDED(mon->BindToStorage(nullptr, nullptr, IID_PPV_ARGS(&bag))) && bag) {
                        VARIANT var{};
                        ::VariantInit(&var);
                        if (SUCCEEDED(bag->Read(L"FriendlyName", &var, nullptr)) && var.vt == VT_BSTR && var.bstrVal) {
                            if (std::wstring(var.bstrVal) == obslite::kVCamFriendlyName) {
                                foundInEnum = true;
                            }
                        }
                        ::VariantClear(&var);
                    }
                    mon.Reset();
                }
            }
        }
    }

    oss << "foundInDirectShowEnum=" << (foundInEnum ? 1 : 0)
        << " pinOk=" << (pinOk ? 1 : 0)
        << " caps=" << capCount
        << " pinRes=" << pinW << "x" << pinH << "\n";

    bool d3dOk = false;
    bool senderStartOk = false;
    bool shmOk = false;
    uint64_t framesSent = 0;
    LONG64 shmSeq = 0;
    uint32_t shmW = 0;
    uint32_t shmH = 0;
    LONG shmActive = 0;

    {
        obslite::D3D11Context d3d;
        std::string d3dErr;
        d3dOk = d3d.Initialize(d3dErr);
        oss << "d3dInit=" << (d3dOk ? 1 : 0);
        if (!d3dErr.empty()) {
            oss << " (" << d3dErr << ")";
        }
        oss << "\n";

        if (d3dOk) {
            obslite::VirtualCamSender sender;
            std::string startErr;
            senderStartOk = sender.Start(&d3d, startErr);
            oss << "senderStart=" << (senderStartOk ? 1 : 0);
            if (!startErr.empty()) {
                oss << " (" << startErr << ")";
            }
            oss << "\n";

            if (senderStartOk) {
                constexpr uint32_t kW = obslite::kVCamWidth;
                constexpr uint32_t kH = obslite::kVCamHeight;
                std::vector<uint32_t> pixels(static_cast<size_t>(kW) * kH);
                for (uint32_t y = 0; y < kH; ++y) {
                    for (uint32_t x = 0; x < kW; ++x) {
                        const uint8_t b = static_cast<uint8_t>((x * 255u) / kW);
                        const uint8_t g = static_cast<uint8_t>((y * 255u) / kH);
                        const uint8_t r = static_cast<uint8_t>(((x + y) * 127u) / (kW + kH));
                        pixels[static_cast<size_t>(y) * kW + x] =
                            (0xFFu << 24) | (static_cast<uint32_t>(r) << 16) |
                            (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(b);
                    }
                }

                D3D11_TEXTURE2D_DESC td{};
                td.Width = kW;
                td.Height = kH;
                td.MipLevels = 1;
                td.ArraySize = 1;
                td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                td.SampleDesc = {1, 0};
                td.Usage = D3D11_USAGE_DEFAULT;
                td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

                D3D11_SUBRESOURCE_DATA srd{};
                srd.pSysMem = pixels.data();
                srd.SysMemPitch = kW * 4u;

                Microsoft::WRL::ComPtr<ID3D11Texture2D> testTex;
                if (SUCCEEDED(d3d.GetDevice()->CreateTexture2D(&td, &srd, &testTex)) && testTex) {
                    for (int f = 0; f < 4; ++f) {
                        sender.SubmitFrame(testTex.Get());
                        std::this_thread::sleep_for(std::chrono::milliseconds(40));
                    }
                }
                framesSent = sender.GetFramesSent();

                HANDLE hMap = ::OpenFileMappingW(FILE_MAP_READ, FALSE, obslite::kVCamSharedMemName);
                if (hMap) {
                    const auto* shm = static_cast<const obslite::VCamSharedBuffer*>(
                        ::MapViewOfFile(hMap, FILE_MAP_READ, 0, 0, sizeof(obslite::VCamSharedBuffer)));
                    if (shm) {
                        shmW = shm->width;
                        shmH = shm->height;
                        shmActive = shm->active;
                        shmSeq = shm->frameSeq;
                        const LONG slot = shm->writeSlot;
                        bool nonZeroYuy2 = false;
                        if (slot >= 0 && slot < static_cast<LONG>(obslite::kVCamSlots)) {
                            for (size_t k = 0; k < 256 && k < obslite::kVCamYuy2Bytes; ++k) {
                                if (shm->slots[slot][k] != 0) {
                                    nonZeroYuy2 = true;
                                    break;
                                }
                            }
                        }
                        shmOk = (shm->magic == obslite::kVCamMagic &&
                                 shm->version == obslite::kVCamVersion &&
                                 shmW == obslite::kVCamWidth &&
                                 shmH == obslite::kVCamHeight &&
                                 shmActive == 1 &&
                                 shmSeq >= 2 &&
                                 nonZeroYuy2);
                        ::UnmapViewOfFile(shm);
                    }
                    ::CloseHandle(hMap);
                }

                sender.Stop();
            }
        }
        d3d.Shutdown();
    }

    if (didComInit) {
        ::CoUninitialize();
    }

    oss << "framesSent=" << framesSent
        << " shmOk=" << (shmOk ? 1 : 0)
        << " shmActive=" << shmActive
        << " shmRes=" << shmW << "x" << shmH
        << " shmSeq=" << shmSeq << "\n";

    const bool passed =
        regOk &&
        dllExists &&
        (regStatus != obslite::VCamRegStatus::NotInstalled) &&
        coCreateOk &&
        foundInEnum &&
        pinOk &&
        d3dOk &&
        senderStartOk &&
        shmOk &&
        framesSent >= 2;

    oss << (passed ? "PASS" : "FAIL") << "\n";
    outReport = oss.str();
    return passed;
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int) {
    int argc = 0;
    LPWSTR* argv = ::CommandLineToArgvW(::GetCommandLineW(), &argc);
    std::vector<std::wstring> args;
    if (argv) {
        for (int i = 0; i < argc; ++i) {
            args.emplace_back(argv[i]);
        }
        ::LocalFree(argv);
    }

    float dpiScale = 1.0f;
    for (size_t i = 1; i + 1 < args.size(); ++i) {
        if (args[i] == L"--dpi") {
            const float parsed = static_cast<float>(::_wtof(args[i + 1].c_str()));
            if (parsed >= 0.75f && parsed <= 2.5f) {
                dpiScale = parsed;
            }
        }
    }

    for (size_t i = 1; i < args.size(); ++i) {
        if (args[i] == L"--dpi") {
            if (i + 1 < args.size()) {
                ++i;
            }
            continue;
        }
        if (args[i] == L"--self-test-encoder") {
            const std::wstring mp4Path = (i + 1 < args.size() && args[i + 1].rfind(L"--", 0) != 0)
                ? args[i + 1]
                : GetDefaultSelfTestMp4Path();
            std::string log;
            const bool ok = obslite::MFEncoder::RunEncoderSelfTest(mp4Path, log);
            WriteSelfTestReport(L"obslite_selftest_encoder.log", log);
            return ok ? 0 : 1;
        }
        if (args[i] == L"--self-test-encoder-4k") {
            const std::wstring mp4Path = (i + 1 < args.size() && args[i + 1].rfind(L"--", 0) != 0)
                ? args[i + 1]
                : GetDefaultSelfTestMp4Path();
            std::string log;
            const bool ok = obslite::MFEncoder::RunEncoder4kSelfTest(mp4Path, log);
            WriteSelfTestReport(L"obslite_selftest_encoder_4k.log", log);
            return ok ? 0 : 1;
        }
        if (args[i] == L"--self-test-audio") {
            std::string report;
            const bool ok = obslite::AudioEngine::RunAudioSelfTest(report);
            WriteSelfTestReport(L"obslite_selftest_audio.log", report);
            return ok ? 0 : 1;
        }
        if (args[i] == L"--self-test-vcam") {
            std::string report;
            const bool ok = RunVcamSelfTest(report);
            WriteSelfTestReport(L"obslite_selftest_vcam.log", report);
            return ok ? 0 : 1;
        }
        if (args[i] == L"--self-test-macros") {
            const std::wstring mp4Path = (i + 1 < args.size() && args[i + 1].rfind(L"--", 0) != 0)
                ? args[i + 1]
                : GetDefaultSelfTestMp4Path();
            std::string log;
            const bool ok = obslite::RunMacroTrimAndSpeedSelfTest(mp4Path, log);
            WriteSelfTestReport(L"obslite_selftest_macros.log", log);
            return ok ? 0 : 1;
        }
        if (args[i] == L"--self-test-hotkeys") {
            std::string report;
            const bool ok = obslite::HotkeysAndTray::RunHotkeysSelfTest(report);
            WriteSelfTestReport(L"obslite_selftest_hotkeys.log", report);
            return ok ? 0 : 1;
        }
        if (args[i] == L"--self-test-overlays") {
            std::string report;
            const bool ok = obslite::SceneOverlayManager::RunOverlaySelfTest(report);
            WriteSelfTestReport(L"obslite_selftest_overlays.log", report);
            return ok ? 0 : 1;
        }
        if (args[i] == L"--screenshot" ||
            args[i] == L"--screenshot-light" ||
            args[i] == L"--screenshot-welcome" ||
            args[i] == L"--screenshot-settings" ||
            args[i] == L"--screenshot-video" ||
            args[i] == L"--screenshot-stats" ||
            args[i] == L"--screenshot-virtual" ||
            args[i] == L"--screenshot-hotkeys") {
            obslite::ScreenshotPreset preset = obslite::ScreenshotPreset::Main;
            if (args[i] == L"--screenshot-light") {
                preset = obslite::ScreenshotPreset::MainLight;
            } else if (args[i] == L"--screenshot-welcome") {
                preset = obslite::ScreenshotPreset::WelcomeModal;
            } else if (args[i] == L"--screenshot-settings") {
                preset = obslite::ScreenshotPreset::SettingsStudioAudio;
            } else if (args[i] == L"--screenshot-video") {
                preset = obslite::ScreenshotPreset::SettingsVideo4k;
            } else if (args[i] == L"--screenshot-stats") {
                preset = obslite::ScreenshotPreset::StatsWindow;
            } else if (args[i] == L"--screenshot-virtual") {
                preset = obslite::ScreenshotPreset::SettingsVirtualDevices;
            } else if (args[i] == L"--screenshot-hotkeys") {
                preset = obslite::ScreenshotPreset::SettingsHotkeys;
            }
            std::wstring pngPath;
            if (i + 1 < args.size() && args[i + 1].rfind(L"--", 0) != 0) {
                pngPath = args[i + 1];
            } else {
                wchar_t tempDir[MAX_PATH]{};
                ::GetTempPathW(MAX_PATH, tempDir);
                pngPath = (std::filesystem::path(tempDir) / L"obslite_screenshot.png").wstring();
            }
            obslite::AppController app;
            return app.RunScreenshotMode(hInstance, pngPath, preset, dpiScale);
        }
    }

    obslite::AppController app;
    return app.RunGui(hInstance);
}
