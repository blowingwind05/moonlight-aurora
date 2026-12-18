#pragma once

#include "../qt-session/AuroraDisplayControls.h"

#include <QSize>

inline QSize auroraStreamCaptureSize(const QSize& announced, bool automatic, const QSize& preset)
{
    if (!automatic && preset.isEmpty()) return {};
    const auto size = aurora_video_capture(announced.width(), announced.height(),
                                           automatic ? 0 : preset.height());
    return size.width ? QSize(size.width, size.height) : QSize();
}
