#include "aurora-session-toolbar-layout.h"

#include <cassert>
#include <cmath>

namespace {
    void expectNear(double actual, double expected)
    {
        assert(std::abs(actual - expected) < 1e-9);
    }

    void expectPoint(AuroraFloatingPoint actual, AuroraFloatingPoint expected)
    {
        expectNear(actual.x, expected.x);
        expectNear(actual.y, expected.y);
    }
}

int main()
{
    using Edge = AuroraFloatingEdge;
    // Nonzero origin and a Y axis that grows upward, as on Cocoa screens.
    const AuroraFloatingRect video{{-300, 100}, {868, 668}};
    const AuroraFloatingSize orb{40, 40};
    constexpr double inset = 14;
    constexpr double peek = 0.35;

    const struct {
        Edge edge;
        AuroraFloatingPoint dragged;
        AuroraFloatingPoint docked;
        AuroraFloatingPoint stowed;
        AuroraFloatingPoint panel;
        AuroraFloatingPoint resized;
        AuroraFloatingPoint resizedStowed;
    } cases[] = {
        {Edge::Left,   {-297, 564}, {-286, 564}, {-326, 564}, {-238, 404}, {-586, 664}, {-626, 664}},
        {Edge::Right,  { 525, 564}, { 514, 564}, { 554, 564}, { 226, 404}, { 614, 664}, { 654, 664}},
        {Edge::Top,    { -86, 725}, { -86, 714}, { -86, 754}, { -86, 506}, {-286, 914}, {-286, 954}},
        {Edge::Bottom, { -86, 103}, { -86, 114}, { -86,  74}, { -86, 162}, {-286, -86}, {-286, -126}},
    };

    const AuroraFloatingRect resized{{-600, -100}, {1268, 1068}};
    for (const auto& sample : cases) {
        const auto dock = snapFloatingOrb(video, sample.dragged, orb, inset);
        assert(dock.edge == sample.edge);
        expectNear(dock.ratio, 0.25);
        expectPoint(floatingOrbOrigin(video, dock, orb, inset, false, peek), sample.docked);
        expectPoint(floatingOrbOrigin(video, dock, orb, inset, true, peek), sample.stowed);
        expectPoint(floatingControlCenterOrigin(video, {sample.docked, orb}, dock, {280, 200}), sample.panel);
        const auto resizedOrigin = floatingOrbOrigin(resized, dock, orb, inset, false, peek);
        expectPoint(resizedOrigin, sample.resized);
        expectPoint(floatingOrbOrigin(resized, dock, orb, inset, true, peek), sample.resizedStowed);
        const auto resizedDock = snapFloatingOrb(resized, resizedOrigin, orb, inset);
        assert(resizedDock.edge == dock.edge);
        expectNear(resizedDock.ratio, dock.ratio);
    }

    const AuroraFloatingDock initial;
    assert(initial.edge == Edge::Right);
    expectPoint(floatingOrbOrigin(video, initial, orb, inset, false, peek), {514, 666});

    const auto nearTop = snapFloatingOrb(video, {527, 720}, orb, inset);
    assert(nearTop.edge == Edge::Right);
    expectNear(nearTop.ratio, 0);
    const auto nearRight = snapFloatingOrb(video, {520, 101}, orb, inset);
    assert(nearRight.edge == Edge::Bottom);
    expectNear(nearRight.ratio, 1);

    expectPoint(floatingControlCenterOrigin(video, {{-286, 114}, orb}, {Edge::Left, 1}, {280, 520}), {-238, 100});
    expectPoint(floatingControlCenterOrigin(video, {{514, 114}, orb}, {Edge::Right, 1}, {280, 520}), {226, 100});
    expectPoint(floatingControlCenterOrigin(video, {{514, 714}, orb}, {Edge::Top, 1}, {280, 520}), {288, 186});
    expectPoint(floatingControlCenterOrigin(video, {{514, 114}, orb}, {Edge::Bottom, 1}, {280, 520}), {288, 162});

    const AuroraFloatingRect tight{{100, 200}, {50, 40}};
    expectPoint(floatingOrbOrigin(tight, {Edge::Top, 0}, orb, inset, false, peek), {105, 200});
    expectNear(snapFloatingOrb(tight, {105, 200}, orb, inset).ratio, 0.5);
    expectPoint(floatingControlCenterOrigin(tight, {{105, 200}, orb}, {Edge::Bottom, 1}, {280, 520}), {100, 200});
}
