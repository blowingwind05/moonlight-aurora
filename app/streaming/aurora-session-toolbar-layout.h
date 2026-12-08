#pragma once

#include <algorithm>

struct AuroraSessionToolbarLayout {
    static constexpr int DisplayFoot = 11;

    int device;
    int status;
    int display;
    int controls;
    int disconnect;
    bool brand;

    int contextWidth() const { return device + status + display + 2 * DisplayFoot + 14; }
    int actionsWidth() const { return controls + (disconnect ? disconnect + 4 : 0) + (brand ? 36 : 0); }
};

struct AuroraSessionToolbarWidths {
    int device;
    int status;
    int display;
    int controls;
    int disconnect;
};

inline AuroraSessionToolbarLayout auroraSessionToolbarLayout(
        int width, int trafficRight, AuroraSessionToolbarWidths measured, bool brandAvailable, bool showCancel)
{
    const bool compact = width < 760;
    AuroraSessionToolbarLayout layout{
        0, width < 490 ? 25 : std::max(94, measured.status),
        compact ? 32 : std::max(152, measured.display),
        compact ? 32 : std::max(94, measured.controls),
        showCancel ? (width < 490 ? 32 : std::max(58, measured.disconnect)) : 0, brandAvailable};

    // Leave breathing room for the native traffic lights and toolbar margins.
    const int content = width - std::max(78, trafficRight) - 40;
    if (layout.brand && content - layout.contextWidth() - layout.actionsWidth() < 48) {
        layout.brand = false;
    }
    if (content - layout.contextWidth() - layout.actionsWidth() < 40) {
        layout.display = 32;
    }
    layout.device = std::max(36, std::min({measured.device, 240, content - layout.contextWidth() - layout.actionsWidth()}));
    return layout;
}

enum class AuroraFloatingEdge { Left, Right, Top, Bottom };

struct AuroraFloatingDock {
    AuroraFloatingEdge edge = AuroraFloatingEdge::Right;
    double ratio = 0.08;
};

struct AuroraFloatingPoint { double x, y; };
struct AuroraFloatingSize { double width, height; };

struct AuroraFloatingRect {
    AuroraFloatingPoint origin;
    AuroraFloatingSize size;
};

inline bool isVerticalFloatingEdge(AuroraFloatingEdge edge)
{
    return edge == AuroraFloatingEdge::Left || edge == AuroraFloatingEdge::Right;
}

// Match Cocoa screen coordinates: X grows right and Y grows up. Dock ratios
// run top to bottom on vertical edges and left to right on horizontal edges.
// The ratio spans the available travel between the two inset corner positions.
inline AuroraFloatingRect floatingOrbDockRange(AuroraFloatingRect video, AuroraFloatingSize orb, double inset)
{
    const double x = std::max(0.0, video.size.width - orb.width);
    const double y = std::max(0.0, video.size.height - orb.height);
    const double insetX = std::clamp(inset, 0.0, x / 2);
    const double insetY = std::clamp(inset, 0.0, y / 2);
    return {{video.origin.x + insetX, video.origin.y + insetY}, {x - 2 * insetX, y - 2 * insetY}};
}

inline AuroraFloatingDock snapFloatingOrb(AuroraFloatingRect video, AuroraFloatingPoint origin,
                                          AuroraFloatingSize orb, double inset)
{
    const double left = origin.x - video.origin.x;
    const double right = video.size.width - orb.width - left;
    const double bottom = origin.y - video.origin.y;
    const double top = video.size.height - orb.height - bottom;
    const double nearest = std::min({left, right, top, bottom});
    const auto edge = nearest == left ? AuroraFloatingEdge::Left :
                      nearest == right ? AuroraFloatingEdge::Right :
                      nearest == top ? AuroraFloatingEdge::Top : AuroraFloatingEdge::Bottom;
    const auto range = floatingOrbDockRange(video, orb, inset);
    const bool vertical = isVerticalFloatingEdge(edge);
    const double travel = vertical ? range.size.height : range.size.width;
    const double offset = vertical ? range.origin.y + travel - origin.y : origin.x - range.origin.x;
    return {edge, travel > 0 ? std::clamp(offset / travel, 0.0, 1.0) : 0.5};
}

inline AuroraFloatingPoint floatingOrbOrigin(AuroraFloatingRect video, AuroraFloatingDock dock,
                                             AuroraFloatingSize orb, double inset, bool stowed,
                                             double peekFraction)
{
    const auto range = floatingOrbDockRange(video, orb, inset);
    const double ratio = std::clamp(dock.ratio, 0.0, 1.0);
    const double peek = std::clamp(peekFraction, 0.0, 1.0);
    const double x = range.origin.x + ratio * range.size.width;
    const double y = range.origin.y + (1.0 - ratio) * range.size.height;
    switch (dock.edge) {
    case AuroraFloatingEdge::Left:
        return {stowed ? video.origin.x - orb.width * (1 - peek) : range.origin.x, y};
    case AuroraFloatingEdge::Right:
        return {stowed ? video.origin.x + video.size.width - orb.width * peek : range.origin.x + range.size.width, y};
    case AuroraFloatingEdge::Top:
        return {x, stowed ? video.origin.y + video.size.height - orb.height * peek : range.origin.y + range.size.height};
    case AuroraFloatingEdge::Bottom:
        return {x, stowed ? video.origin.y - orb.height * (1 - peek) : range.origin.y};
    }
    return range.origin;
}

inline AuroraFloatingPoint floatingControlCenterOrigin(AuroraFloatingRect video, AuroraFloatingRect orb,
                                                       AuroraFloatingDock dock, AuroraFloatingSize panel,
                                                       double gap = 8)
{
    AuroraFloatingPoint origin{orb.origin.x, orb.origin.y + orb.size.height - panel.height};
    switch (dock.edge) {
    case AuroraFloatingEdge::Left:
        origin.x += orb.size.width + gap;
        break;
    case AuroraFloatingEdge::Right:
        origin.x -= gap + panel.width;
        break;
    case AuroraFloatingEdge::Top:
        origin.y = orb.origin.y - gap - panel.height;
        break;
    case AuroraFloatingEdge::Bottom:
        origin.y = orb.origin.y + orb.size.height + gap;
        break;
    }
    return {std::clamp(origin.x, video.origin.x, video.origin.x + std::max(0.0, video.size.width - panel.width)),
            std::clamp(origin.y, video.origin.y, video.origin.y + std::max(0.0, video.size.height - panel.height))};
}
