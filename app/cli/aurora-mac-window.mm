// SPDX-License-Identifier: GPL-3.0-only
#include "aurora-mac-window.h"
#include "../AuroraStreamWindow.h"
#include "streaming/aurora-session-toolbar.h"
#include "qt-session/AuroraConnectionView.h"
#include "qt-session/AuroraMacConnectionDrag.h"
#include "qt-session/AuroraMacControlsView.h"

#import <QuartzCore/QuartzCore.h>
#include <SDL_syswm.h>
#include <QDebug>
#include <algorithm>
#include <cmath>
#include <memory>

namespace {
constexpr CGFloat ProgressSize = 26;

NSColor* rgb(unsigned color)
{
    return [NSColor colorWithSRGBRed:((color >> 16) & 255) / 255.0
                               green:((color >> 8) & 255) / 255.0 blue:(color & 255) / 255.0 alpha:1];
}
}

@interface AuroraConnectSpinner : NSView {
    CAShapeLayer* _arc;
}
- (void)setRunning:(BOOL)running;
@end

@implementation AuroraConnectSpinner
- (instancetype)init
{
    self = [super initWithFrame:NSMakeRect(0, 0, ProgressSize, ProgressSize)];
    if (self) {
        self.wantsLayer = YES;
        auto* track = [CAShapeLayer layer];
        _arc = [CAShapeLayer layer];
        const auto circle = CGPathCreateWithEllipseInRect(CGRectInset(NSRectToCGRect(self.bounds), 1, 1), nullptr);
        for (CAShapeLayer* part in @[track, _arc]) {
            part.frame = self.bounds;
            part.fillColor = NSColor.clearColor.CGColor;
            part.lineWidth = 2;
            part.path = circle;
            [self.layer addSublayer:part];
        }
        CGPathRelease(circle);
        track.strokeColor = rgb(0xd4e0f2).CGColor;
        _arc.strokeColor = rgb(0x087cf5).CGColor;
        _arc.strokeEnd = .26;
        _arc.lineCap = kCALineCapRound;
        [self setAccessibilityElement:NO];
    }
    return self;
}

- (void)setRunning:(BOOL)running
{
    self.hidden = !running;
    if (!running || NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion) {
        [_arc removeAnimationForKey:@"rotation"];
    } else if (![_arc animationForKey:@"rotation"]) {
        auto* rotate = [CABasicAnimation animationWithKeyPath:@"transform.rotation.z"];
        rotate.toValue = @(-6.28318530718);
        rotate.duration = .85;
        rotate.repeatCount = HUGE_VALF;
        [_arc addAnimation:rotate forKey:@"rotation"];
    }
}
@end

@implementation AuroraConnectWindow {
    AuroraConnectionView* _qtView;
    id _qtDragMonitor;
    NSView* _nativeStage;
    BOOL _stageAttached;
    NSSize _initialFrameSize;
    id _closeTarget;
    SEL _closeAction;
    NSTextField* _title;
    NSTextView* _detail;
    NSScrollView* _detailScroll;
    AuroraConnectSpinner* _spinner;
    NSButton* _retryButton;
    NSButton* _quitButton;
}
- (instancetype)initWithDeviceName:(NSString*)deviceName
{
    const auto usable = NSScreen.mainScreen.visibleFrame;
    const CGFloat width = std::max<CGFloat>(400, std::min<CGFloat>(1000, NSWidth(usable) - 36));
    const CGFloat height = std::max<CGFloat>(236, std::min<CGFloat>(576, NSHeight(usable) - 72));
    if (SDL_InitSubSystem(SDL_INIT_VIDEO) != 0) {
        qWarning("Aurora could not start SDL video: %s", SDL_GetError());
        [self release];
        return nil;
    }
    auto* sdl = SDL_CreateWindow(deviceName.UTF8String, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        qRound(width), qRound(height), SDL_WINDOW_HIDDEN | SDL_WINDOW_ALLOW_HIGHDPI |
        SDL_WINDOW_RESIZABLE | SDL_WINDOW_METAL);
    SDL_SysWMinfo info {};
    SDL_VERSION(&info.version);
    if (!sdl || !SDL_GetWindowWMInfo(sdl, &info) || info.subsystem != SDL_SYSWM_COCOA) {
        qWarning("Aurora could not open the stream window: %s", SDL_GetError());
        if (sdl) SDL_DestroyWindow(sdl);
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        [self release];
        return nil;
    }

    self = [super initWithWindow:info.info.cocoa.window];
    if (!self) {
        SDL_DestroyWindow(sdl);
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        return nil;
    }
    playbackWindow = sdl;
    self.window.contentMinSize = NSMakeSize(400, 236);
    // Keep the green fullscreen control available on the resizable window.
    self.window.collectionBehavior = (self.window.collectionBehavior & ~NSWindowCollectionBehaviorFullScreenAuxiliary)
        | NSWindowCollectionBehaviorFullScreenPrimary;
    [self.window standardWindowButton:NSWindowZoomButton].enabled = YES;

    if (auroraMacSessionChromeEnabled()) {
        auto qt = std::make_unique<AuroraConnectionView>(auroraMacSessionQml(QStringLiteral("MacConnectionStage.qml")));
        if (qt->status() == QQuickView::Ready) {
            qt->setFlags(Qt::SubWindow);
            qt->rootObject()->setProperty("deviceName", QString::fromNSString(deviceName));
            qt->onDismiss = [self]() { [self dismissWindow:nil]; };
            qt->onRetry = [self]() { [self retryConnection:nil]; };
            qt->onQuitPrevious = [self]() { [self quitPreviousApp:nil]; };
            _qtView = qt.release();
            return self;
        }
        qWarning("Aurora Qt connection view could not be initialized. Using the native connection view.");
    }

    _nativeStage = [[NSView alloc] initWithFrame:NSZeroRect];
    _nativeStage.wantsLayer = YES;
    _nativeStage.layer.backgroundColor = NSColor.whiteColor.CGColor;
    NSView* content = _nativeStage;
    _title = [NSTextField labelWithString:@""];
    _title.font = [NSFont systemFontOfSize:18 weight:NSFontWeightSemibold];
    _title.textColor = rgb(0x19283f);
    _title.alignment = NSTextAlignmentCenter;
    _title.lineBreakMode = NSLineBreakByTruncatingTail;
    [content addSubview:_title];

    _spinner = [[[AuroraConnectSpinner alloc] init] autorelease];
    [content addSubview:_spinner];

    _detailScroll = [[[NSScrollView alloc] initWithFrame:NSZeroRect] autorelease];
    _detailScroll.drawsBackground = NO;
    _detailScroll.hasVerticalScroller = YES;
    _detailScroll.autohidesScrollers = YES;
    _detail = [[[NSTextView alloc] initWithFrame:NSMakeRect(0, 0, 380, 72)] autorelease];
    _detail.drawsBackground = NO;
    _detail.editable = NO;
    _detail.selectable = YES;
    _detail.verticallyResizable = YES;
    _detail.autoresizingMask = NSViewWidthSizable;
    _detail.textContainer.widthTracksTextView = YES;
    _detail.textContainer.lineFragmentPadding = 0;
    _detailScroll.documentView = _detail;
    [content addSubview:_detailScroll];

    _retryButton = [NSButton buttonWithTitle:@"重试" target:self action:@selector(retryConnection:)];
    _retryButton.bezelStyle = NSBezelStyleRounded;
    _retryButton.bezelColor = rgb(0x087cf5);
    [content addSubview:_retryButton];
    _quitButton = [NSButton buttonWithTitle:@"退出应用" target:self action:@selector(quitPreviousApp:)];
    _quitButton.bezelStyle = NSBezelStyleRounded;
    [content addSubview:_quitButton];
    return self;
}

- (void)attachStage
{
    if (_stageAttached) return;
    _stageAttached = YES;
    auto* window = self.window;
    const auto frame = window.frame;
    auto* close = [window standardWindowButton:NSWindowCloseButton];
    _closeTarget = close.target;
    _closeAction = close.action;
    close.target = self;
    close.action = @selector(dismissWindow:);

    if (_qtView) {
        window.styleMask |= NSWindowStyleMaskFullSizeContentView;
        window.titleVisibility = NSWindowTitleHidden;
        window.titlebarAppearsTransparent = YES;
        window.titlebarSeparatorStyle = NSTitlebarSeparatorStyleNone;
        window.appearance = [NSAppearance appearanceNamed:NSAppearanceNameAqua];
        window.toolbarStyle = NSWindowToolbarStyleUnifiedCompact;
        window.toolbar = [[[NSToolbar alloc] initWithIdentifier:@"AuroraQtConnectionToolbar"] autorelease];
    } else {
        installAuroraConnectionToolbar(window, window.title, self, @selector(dismissWindow:));
        [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(windowDidResize:)
            name:NSWindowDidResizeNotification object:window];
    }
    [window setFrame:frame display:NO];

    auto* content = window.contentView;
    auto* parent = content.superview;
    auto* stage = _qtView ? reinterpret_cast<NSView*>(_qtView->winId()) : _nativeStage;
    stage.frame = [content convertRect:content.bounds toView:parent];
    stage.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    // Keep the connection view above the renderer views created inside SDL's content view.
    [parent addSubview:stage positioned:NSWindowAbove relativeTo:content];
    if (_qtView) {
        int inset = 80;
        for (const auto type : {NSWindowCloseButton, NSWindowMiniaturizeButton, NSWindowZoomButton}) {
            if (auto* button = [window standardWindowButton:type]) {
                const auto bounds = [button convertRect:button.bounds toView:stage];
                inset = std::max(inset, static_cast<int>(std::ceil(NSMaxX(bounds))) + 12);
            }
        }
        _qtView->rootObject()->setProperty("trafficLightsInset", inset);
        _qtDragMonitor = installAuroraMacConnectionDrag(stage, _qtView->rootObject());
    }
}

- (void)layoutBody
{
    const NSRect area = _nativeStage.bounds;
    const CGFloat width = std::min<CGFloat>(420, NSWidth(area) - 40);
    const CGFloat left = NSMidX(area) - width / 2;
    const CGFloat middle = NSMidY(area);
    if (!_spinner.hidden) {
        // The ring and heading share the video's visual center.
        _spinner.frame = NSMakeRect(NSMidX(area) - ProgressSize / 2, middle + 5, ProgressSize, ProgressSize);
        _title.frame = NSMakeRect(left, middle - 31, width, 24);
        return;
    }

    _title.frame = NSMakeRect(left, middle + 57, width, 24);
    _detailScroll.frame = NSMakeRect(left, middle - 34, width, 72);
    const auto buttonFrame = NSMakeRect(NSMidX(area) - 48, middle - 75, 96, 32);
    _retryButton.frame = buttonFrame;
    _quitButton.frame = buttonFrame;
}

- (void)showTitle:(NSString*)title detail:(NSString*)detail
         progress:(BOOL)progress failure:(BOOL)failure offerQuit:(BOOL)offerQuit
{
    [self attachStage];
    if (_initialFrameSize.width == 0) _initialFrameSize = self.window.frame.size;
    if (_qtView) {
        using Stage = AuroraConnectionView::Stage;
        const auto state = progress ? Stage::Connecting : failure ? Stage::Failed : Stage::ConfirmQuit;
        _qtView->showStage(state, QString::fromNSString(title), QString::fromNSString(detail ?: @""),
                           NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion);
        if (!_qtView->isVisible()) _qtView->show();
        if (!self.window.visible) {
            SDL_ShowWindow(playbackWindow);
            [self.window makeKeyAndOrderFront:nil];
            [self.window makeFirstResponder:reinterpret_cast<NSView*>(_qtView->winId())];
        }
        return;
    }
    setAuroraConnectionToolbarFailed(self.window, failure);
    _title.stringValue = title;
    _title.toolTip = progress ? detail : title;
    if (progress && detail.length) {
        [_title setAccessibilityHelp:detail];
    } else {
        [_title setAccessibilityHelp:nil];
    }
    _detailScroll.hidden = progress || !detail.length;
    _detail.string = progress ? @"" : detail;
    _detail.font = [NSFont systemFontOfSize:13];
    _detail.textColor = rgb(0x526176);
    _detail.alignment = NSTextAlignmentCenter;
    [_detail scrollRangeToVisible:NSMakeRange(0, 0)];
    _retryButton.hidden = !failure;
    _retryButton.keyEquivalent = failure ? @"\r" : @"";
    _quitButton.hidden = !offerQuit;
    [_spinner setRunning:progress];
    [self layoutBody];
    if (!self.window.visible) {
        SDL_ShowWindow(playbackWindow);
        [self.window makeKeyAndOrderFront:nil];
    }
}

- (void)windowDidResize:(NSNotification*)notification { [self layoutBody]; }
- (void)hideConnection
{
    SDL_HideWindow(playbackWindow);
}

- (void)fitInitialVideoWidth:(int)width height:(int)height
{
    NSWindow* window = self.window;
    const NSRect frame = window.frame;
    const NSSize initial = _initialFrameSize;
    _initialFrameSize = NSZeroSize;
    if (width <= 0 || height <= 0 || !NSEqualSizes(initial, frame.size) || !window.screen || window.inLiveResize ||
        window.miniaturized || window.zoomed || (window.styleMask & NSWindowStyleMaskFullScreen)) return;

    // Measure the actual SDL content after AppKit has installed the playback toolbar.
    const auto rect = [](NSRect r) {
        return QRect(qRound(r.origin.x), qRound(r.origin.y), qRound(r.size.width), qRound(r.size.height));
    };
    const QSize viewport = rect(window.contentView.bounds).size();
    const NSSize minimum = window.contentMinSize;
    const QSize minFrame = QSize(qRound(minimum.width), qRound(minimum.height)) + rect(frame).size() - viewport;
    const QRect target = Aurora::Stream::initialVideoFrame(rect(frame), viewport, QSize(width, height),
                                                           rect(window.screen.visibleFrame), minFrame);
    if (target != rect(frame))
        [window setFrame:NSMakeRect(target.x(), target.y(), target.width(), target.height()) display:YES];

    // The shared geometry calculation uses points. Correct the remaining
    // sub-point rounding on Retina displays after the actual view is laid out.
    NSView* video = window.contentView;
    [video.superview layoutSubtreeIfNeeded];
    const NSSize pixels = [video convertRectToBacking:video.bounds].size;
    const CGFloat delta = std::round(pixels.width * height / width) - pixels.height;
    const CGFloat scale = window.backingScaleFactor;
    if (pixels.height > 0 && scale > 0 && std::abs(delta) > scale / 2 &&
        std::abs(delta) <= pixels.height * 0.01) {
        auto adjusted = window.frame;
        const CGFloat points = std::round(delta / scale);
        adjusted.size.height += points;
        adjusted.origin.y -= points;
        if (NSContainsRect(window.screen.visibleFrame, adjusted) &&
            adjusted.size.height >= window.minSize.height && adjusted.size.height <= window.maxSize.height)
            [window setFrame:adjusted display:NO];
    }
}

- (void)showPlayback
{
    if (!_stageAttached) return;
    _stageAttached = NO;
    const auto frame = self.window.frame;
    if (_qtDragMonitor) {
        [NSEvent removeMonitor:_qtDragMonitor];
        _qtDragMonitor = nil;
    }
    if (_qtView) {
        _qtView->hide();
        [reinterpret_cast<NSView*>(_qtView->winId()) removeFromSuperview];
        self.window.styleMask &= ~NSWindowStyleMaskFullSizeContentView;
    } else {
        [_spinner setRunning:NO];
        [_nativeStage removeFromSuperview];
        [NSNotificationCenter.defaultCenter removeObserver:self name:NSWindowDidResizeNotification object:self.window];
    }
    clearAuroraSessionToolbar(playbackWindow);
    [self.window setFrame:frame display:NO];
    auto* close = [self.window standardWindowButton:NSWindowCloseButton];
    close.target = _closeTarget;
    close.action = _closeAction;
    [self.window makeFirstResponder:self.window.contentView];
}

- (void)finish
{
    [self hideConnection];
    [self showPlayback];
    clearAuroraSessionToolbar(playbackWindow);
    delete _qtView;
    _qtView = nullptr;
    [_nativeStage release];
    _nativeStage = nil;
    self.window = nil;
    SDL_DestroyWindow(playbackWindow);
    playbackWindow = nullptr;
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
}
- (void)dismissWindow:(id)sender { if (dismiss) dismiss(); }
- (void)retryConnection:(id)sender { if (retry) retry(); }
- (void)quitPreviousApp:(id)sender { if (confirmQuit) confirmQuit(); }

@end
