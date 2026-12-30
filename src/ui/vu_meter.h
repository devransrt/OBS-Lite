#pragma once

#include "core/types.h"
#include "ui/obs_theme.h"

namespace obslite {

struct MixerChannelActions {
    bool volumeChanged = false;
    bool muteToggled = false;
    bool openSettings = false;
};

/// Draws an OBS Studio Yami horizontal stereo VU meter channel with fader, mute, and settings buttons.
MixerChannelActions DrawObsMixerChannel(
    const char* id,
    const char* label,
    bool isMic,
    float& volume,
    bool& muted,
    const MeterSnapshot& meter,
    const ObsTheme::Fonts& fonts);

} // namespace obslite
