#pragma once

#include <cstdint>
#include <string>

namespace obslite {

/// Tracks current process CPU usage (%) and physical Working Set RAM usage (MB),
/// rate-limited to ~500 ms intervals to keep telemetry overhead negligible.
class ProcessTelemetry {
public:
    ProcessTelemetry() = default;

    /// Samples process CPU % (0..100 across total logical processors) and Working Set RAM (MB).
    void Sample(float& outCpuPercent, float& outRamMB);

    /// Returns free disk space (GB) for the volume containing dirPath (cached ~2 seconds).
    double QueryDiskFreeGB(const std::wstring& dirPath);

    /// Queries current file size in bytes (returns 0 if unavailable).
    static uint64_t QueryFileSizeBytes(const std::wstring& filePath);

private:
    bool m_initialized = false;
    uint64_t m_lastSampleTickMs = 0;
    uint64_t m_prevSysKernel = 0;
    uint64_t m_prevSysUser = 0;
    uint64_t m_prevProcKernel = 0;
    uint64_t m_prevProcUser = 0;
    float m_cachedCpuPercent = 0.0f;
    float m_cachedRamMB = 0.0f;

    uint64_t m_lastDiskTickMs = 0;
    std::wstring m_lastDiskDir;
    double m_cachedDiskFreeGB = 0.0;
};

} // namespace obslite
