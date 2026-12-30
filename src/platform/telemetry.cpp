#include "platform/telemetry.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>

#include <algorithm>

#pragma comment(lib, "psapi.lib")

namespace obslite {

namespace {

constexpr uint64_t kSampleIntervalMs = 500;

uint64_t FileTimeToUInt64(const FILETIME& ft) {
    ULARGE_INTEGER uli{};
    uli.LowPart = ft.dwLowDateTime;
    uli.HighPart = ft.dwHighDateTime;
    return uli.QuadPart;
}

float QueryWorkingSetMB() {
    PROCESS_MEMORY_COUNTERS pmc{};
    pmc.cb = sizeof(pmc);
    if (::GetProcessMemoryInfo(::GetCurrentProcess(), &pmc, sizeof(pmc))) {
        return static_cast<float>(static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0));
    }
    return 0.0f;
}

} // namespace

void ProcessTelemetry::Sample(float& outCpuPercent, float& outRamMB) {
    const uint64_t nowMs = ::GetTickCount64();

    if (m_initialized && (nowMs - m_lastSampleTickMs) < kSampleIntervalMs) {
        outCpuPercent = m_cachedCpuPercent;
        outRamMB = m_cachedRamMB;
        return;
    }

    FILETIME ftIdle{}, ftSysKernel{}, ftSysUser{};
    FILETIME ftCreate{}, ftExit{}, ftProcKernel{}, ftProcUser{};

    const bool gotSys = ::GetSystemTimes(&ftIdle, &ftSysKernel, &ftSysUser) != FALSE;
    const bool gotProc = ::GetProcessTimes(::GetCurrentProcess(), &ftCreate, &ftExit, &ftProcKernel, &ftProcUser) != FALSE;

    if (gotSys && gotProc) {
        const uint64_t sysKernel = FileTimeToUInt64(ftSysKernel);
        const uint64_t sysUser = FileTimeToUInt64(ftSysUser);
        const uint64_t procKernel = FileTimeToUInt64(ftProcKernel);
        const uint64_t procUser = FileTimeToUInt64(ftProcUser);

        if (!m_initialized) {
            m_cachedCpuPercent = 0.0f;
            m_initialized = true;
        } else {
            const uint64_t sysDelta = (sysKernel - m_prevSysKernel) + (sysUser - m_prevSysUser);
            const uint64_t procDelta = (procKernel - m_prevProcKernel) + (procUser - m_prevProcUser);
            if (sysDelta > 0) {
                const double pct = 100.0 * static_cast<double>(procDelta) / static_cast<double>(sysDelta);
                m_cachedCpuPercent = std::clamp(static_cast<float>(pct), 0.0f, 100.0f);
            }
        }

        m_prevSysKernel = sysKernel;
        m_prevSysUser = sysUser;
        m_prevProcKernel = procKernel;
        m_prevProcUser = procUser;
    } else if (!m_initialized) {
        m_initialized = true;
    }

    m_cachedRamMB = QueryWorkingSetMB();
    m_lastSampleTickMs = nowMs;

    outCpuPercent = m_cachedCpuPercent;
    outRamMB = m_cachedRamMB;
}

double ProcessTelemetry::QueryDiskFreeGB(const std::wstring& dirPath) {
    const uint64_t nowMs = ::GetTickCount64();
    if (m_lastDiskTickMs != 0 && (nowMs - m_lastDiskTickMs) < 2000 && dirPath == m_lastDiskDir) {
        return m_cachedDiskFreeGB;
    }

    ULARGE_INTEGER freeBytes{};
    const wchar_t* queryPath = dirPath.empty() ? L"C:\\" : dirPath.c_str();
    if (::GetDiskFreeSpaceExW(queryPath, &freeBytes, nullptr, nullptr)) {
        m_cachedDiskFreeGB = static_cast<double>(freeBytes.QuadPart) / (1024.0 * 1024.0 * 1024.0);
    }
    m_lastDiskDir = dirPath;
    m_lastDiskTickMs = nowMs;
    return m_cachedDiskFreeGB;
}

uint64_t ProcessTelemetry::QueryFileSizeBytes(const std::wstring& filePath) {
    if (filePath.empty()) {
        return 0;
    }
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!::GetFileAttributesExW(filePath.c_str(), GetFileExInfoStandard, &fad)) {
        return 0;
    }
    ULARGE_INTEGER uli{};
    uli.LowPart = fad.nFileSizeLow;
    uli.HighPart = fad.nFileSizeHigh;
    return uli.QuadPart;
}

} // namespace obslite
