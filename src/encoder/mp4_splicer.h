#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace obslite {

/// Half-open timeline interval `[start100ns, end100ns)` removed losslessly on finalize.
struct CutInterval100ns {
    int64_t start100ns = 0;
    int64_t end100ns = 0;
};

/// Losslessly copies compressed H.264/HEVC + AAC samples from `inputMp4Path` to `outputMp4Path`
/// while removing all intervals in `rawCuts`, snapping resume edges forward to IDR keyframes
/// (`MFSampleExtension_CleanPoint`) so video and audio stay strictly synchronized with zero decode errors.
bool SpliceTrimmedMp4(
    const std::wstring& inputMp4Path,
    const std::wstring& outputMp4Path,
    const std::vector<CutInterval100ns>& rawCuts,
    std::string& outError);

/// Records a 7-second synthetic 720p30 stream exercising 2x timelapse + forced keyframe + 2s cut splice,
/// writing diagnostic details to `outLog` and returning true if the spliced MP4 validates cleanly.
bool RunMacroTrimAndSpeedSelfTest(const std::wstring& outMp4Path, std::string& outLog);

} // namespace obslite
