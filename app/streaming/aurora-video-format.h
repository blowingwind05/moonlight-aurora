// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <Limelight.h>

namespace Aurora {

// Preparation changes dimensions and timing only. Keep the negotiated
// profile intact and reject unknown profiles, including future 4:4:4 ones.
constexpr bool canReconfigureVideo(int format, bool canConfirmPresentation)
{
    return canConfirmPresentation &&
           (format == VIDEO_FORMAT_H264 || format == VIDEO_FORMAT_H265 ||
            format == VIDEO_FORMAT_H265_MAIN10 || format == VIDEO_FORMAT_AV1_MAIN8 ||
            format == VIDEO_FORMAT_AV1_MAIN10);
}

} // namespace Aurora
