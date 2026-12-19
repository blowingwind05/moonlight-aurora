#include "aurora-session-toolbar.h"
#include "../cli/aurora-mac-window.h"
#include "aurora_preferences.h"
#include "aurora_video.h"
#include "aurora-session-toolbar-layout.h"
#include "aurora-connection-details.h"
#include "aurora-mac-session-transport.h"
#include "../qt-session/AuroraMacControlsView.h"
#include "../qt-session/AuroraMacPrivacyAppearanceView.h"
#include "../qt-session/AuroraPrivacyArtwork.h"
#include "../qt-session/AuroraMacTitleBarView.h"
#include <QFile>
#include <QJsonDocument>
#include <QCryptographicHash>
#include <QFileInfo>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <bitset>

#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>
#import <CoreFoundation/CoreFoundation.h>
#import <objc/runtime.h>
#include <SDL_syswm.h>
#include <QThreadPool>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>
#include <vector>

namespace {
    constexpr CGFloat GroupHeight = 44;
    constexpr CGFloat FullscreenRevealDepth = 16;
    constexpr CGFloat DisplayTabHeight = 37;
    constexpr CGFloat DisplayTabTopInset = 7;
    constexpr CGFloat BrandSize = 28;
    constexpr CGFloat ButtonHeight = 32;
    constexpr CGFloat FloatingButtonSize = 40;
    constexpr CGFloat FloatingButtonRadius = 13;
    constexpr CGFloat FloatingButtonInset = 14;
    constexpr CGFloat FloatingButtonPeek = 14 / FloatingButtonSize;
    constexpr CGFloat FloatingControlGap = 8;
    NSString* const ControlCenterSymbol = @"AuroraSessionControlCenter";
    NSString* const ContextItem = @"AuroraSessionContext";
    NSString* const ActionsItem = @"AuroraSessionActions";
    bool qtTitleVisible = false;
    bool qtAppearanceVisible = false;

    AuroraFloatingRect floatingRect(NSRect rect)
    {
        return {{rect.origin.x, rect.origin.y}, {rect.size.width, rect.size.height}};
    }

    bool playbackReconfigurationKey(const QByteArray& key)
    {
        return !key.contains('\0') && aurora_preference_playback(key.constData());
    }

    QByteArray playbackReconfigurationRecord(const QByteArray& key, const QByteArray& value)
    {
        if (key.contains('\0') || value.contains('\0')) return {};
        char record[AURORA_SETTING_LINE_MAX + 1];
        const auto size = aurora_reconfigure_write(record, sizeof(record), key.constData(), value.constData());
        return QByteArray(record, int(size));
    }

    // Shared by the Cocoa owner and in-flight workers. The directory survives
    // until a canceled decoder or helper has finished with its files.
    struct AppearanceEdit {
        QTemporaryDir files;
        std::atomic<bool> live{true};
    };

    bool writeAppearanceImage(const QString& path, const QByteArray& png)
    {
        QFile file(path);
        return !png.isEmpty() && file.open(QIODevice::WriteOnly | QIODevice::NewOnly) &&
               file.write(png) == png.size() && file.flush();
    }

    NSRect cocoaAnchor(NSView* view, const QRectF& rect)
    {
        const CGFloat y = view.isFlipped ? rect.y() : NSHeight(view.bounds) - rect.bottom();
        return NSMakeRect(rect.x(), y, rect.width(), rect.height());
    }
    char ControllerKey;
    bool qtControlsVisible = false;  // Accessed on the SDL/Cocoa main thread.

    void onCocoaMainThread(std::function<void()> callback)
    {
        const auto loop = CFRunLoopGetMain();
        CFRunLoopPerformBlock(loop, kCFRunLoopCommonModes, ^{ callback(); });
        CFRunLoopWakeUp(loop);
    }

    NSColor* rgb(unsigned color)
    {
        return [NSColor colorWithSRGBRed:((color >> 16) & 0xff) / 255.0
                                   green:((color >> 8) & 0xff) / 255.0
                                    blue:(color & 0xff) / 255.0 alpha:1];
    }

    constexpr CGFloat ToolbarIconSize = 16;
    constexpr CGFloat DisplayIconSize = 14;
    constexpr CGFloat CaptionGap = 5;
    constexpr CGFloat CaptionPadding = 4;

    CGFloat textWidth(NSString* text, NSFont* font)
    {
        return std::ceil([text sizeWithAttributes:@{NSFontAttributeName:font}].width) + CaptionPadding;
    }

    CGFloat captionWidth(NSTextField* caption)
    {
        return textWidth(caption.stringValue, caption.font);
    }

    BOOL isKeyboardInput(NSEvent* event)
    {
        return event && (event.type == NSEventTypeKeyDown || event.type == NSEventTypeKeyUp);
    }

    NSImage* monitorImage(CGFloat size)
    {
        auto* icon = [NSImage imageWithSize:NSMakeSize(size, size) flipped:YES drawingHandler:^BOOL(NSRect bounds) {
            const CGFloat stroke = size / 12;
            const CGFloat inset = stroke / 2;
            auto* shape = [NSBezierPath bezierPathWithRoundedRect:NSMakeRect(inset, 2 * inset,
                size - stroke, size * .68) xRadius:1.5 yRadius:1.5];
            const CGFloat x = NSMidX(bounds);
            const CGFloat y = size - inset;
            [shape moveToPoint:NSMakePoint(x, 2 * inset + size * .68)];
            [shape lineToPoint:NSMakePoint(x, y)];
            [shape moveToPoint:NSMakePoint(x - size * .2, y)];
            [shape lineToPoint:NSMakePoint(x + size * .2, y)];
            shape.lineWidth = stroke;
            shape.lineCapStyle = NSRoundLineCapStyle;
            [NSColor.blackColor setStroke];
            [shape stroke];
            return YES;
        }];
        [icon setTemplate:YES];
        return icon;
    }

    NSImage* controlCenterImage()
    {
        auto* icon = [NSImage imageWithSize:NSMakeSize(ToolbarIconSize, ToolbarIconSize) flipped:YES
            drawingHandler:^BOOL(NSRect bounds) {
            [NSGraphicsContext saveGraphicsState];
            auto* scale = [NSAffineTransform transform];
            [scale scaleBy:ToolbarIconSize / 24];
            [scale concat];
            auto* lines = [NSBezierPath bezierPath];
            [lines moveToPoint:NSMakePoint(3, 7)];
            [lines lineToPoint:NSMakePoint(5.5, 7)];
            [lines moveToPoint:NSMakePoint(10.5, 7)];
            [lines lineToPoint:NSMakePoint(21, 7)];
            [lines moveToPoint:NSMakePoint(3, 17)];
            [lines lineToPoint:NSMakePoint(13.5, 17)];
            [lines moveToPoint:NSMakePoint(18.5, 17)];
            [lines lineToPoint:NSMakePoint(21, 17)];
            [lines appendBezierPathWithOvalInRect:NSMakeRect(5.5, 4.5, 5, 5)];
            [lines appendBezierPathWithOvalInRect:NSMakeRect(13.5, 14.5, 5, 5)];
            lines.lineWidth = 1.75;
            lines.lineCapStyle = NSRoundLineCapStyle;
            [NSColor.blackColor setStroke];
            [lines stroke];
            [NSGraphicsContext restoreGraphicsState];
            return YES;
        }];
        [icon setTemplate:YES];
        return icon;
    }

    NSWindow* nativeWindow(SDL_Window* window)
    {
        SDL_SysWMinfo info = {};
        SDL_VERSION(&info.version);
        if (!window || !SDL_GetWindowWMInfo(window, &info) || info.subsystem != SDL_SYSWM_COCOA) {
            return nil;
        }
        return info.info.cocoa.window;
    }

    void sendAction(Uint32 windowId, AuroraToolbarAction action, bool enabled = false)
    {
        SDL_Event event = {};
        event.type = SDL_USEREVENT;
        event.user.timestamp = SDL_GetTicks();
        event.user.windowID = windowId;
        event.user.code = static_cast<Sint32>(action);
        event.user.data1 = reinterpret_cast<void*>(quintptr(enabled));
        if (SDL_PushEvent(&event) != 1) {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "Could not enqueue Aurora toolbar action");
        }
    }
}

static CGFloat auroraStreamTitleBarHeight(NSWindow* window)
{
    NSView* content = window.contentView;
    if (!content) return 0;
    const NSRect contentRect = [content convertRect:content.bounds toView:nil];
    return NSHeight(window.frame) - NSMaxY(contentRect);
}

static NSTitlebarAccessoryViewController* reserveAuroraStreamTitleBar(NSWindow* window, CGFloat extraHeight)
{
    if (extraHeight < 0.5) return nil;
    auto* spacer = [[[NSTitlebarAccessoryViewController alloc] init] autorelease];
    spacer.layoutAttribute = NSLayoutAttributeBottom;
    spacer.automaticallyAdjustsSize = NO;
    spacer.view = [[[NSView alloc] initWithFrame:NSMakeRect(0, 0, 1, extraHeight)] autorelease];
    [window addTitlebarAccessoryViewController:spacer];
    return spacer;
}

static void centerAuroraStreamWindowButtons(NSWindow* window, int titleBarHeight)
{
    const CGFloat centerY = NSHeight(window.frame) - titleBarHeight / 2.0;
    for (auto type : {NSWindowCloseButton, NSWindowMiniaturizeButton, NSWindowZoomButton}) {
        NSButton* button = [window standardWindowButton:type];
        if (!button.superview) continue;
        const NSRect frame = button.frame;
        const auto center = [button.superview convertPoint:NSMakePoint(0, centerY) fromView:nil];
        if (std::abs(NSMidY(frame) - center.y) > 0.25) {
            [button setFrameOrigin:NSMakePoint(NSMinX(frame), center.y - NSHeight(frame) / 2)];
        }
    }
}

@interface AuroraToolbarGroup : NSView {
    NSLayoutConstraint* _width;
}
- (void)resizeToWidth:(CGFloat)width;
@end

@implementation AuroraToolbarGroup
- (instancetype)init
{
    self = [super initWithFrame:NSMakeRect(0, 0, 120, GroupHeight)];
    if (self) {
        _width = [self.widthAnchor constraintEqualToConstant:120];
        [NSLayoutConstraint activateConstraints:@[_width, [self.heightAnchor constraintEqualToConstant:GroupHeight]]];
    }
    return self;
}

- (void)resizeToWidth:(CGFloat)width
{
    if (_width.constant != width) {
        _width.constant = width;
        [self setFrameSize:NSMakeSize(width, GroupHeight)];
        [self invalidateIntrinsicContentSize];
    }
}

- (BOOL)mouseDownCanMoveWindow { return YES; }
@end

// Put the continuous band beside the native controls. A toolbar item would
// put the entire Qt view inside AppKit's glass platter.
@interface AuroraQtTitleHost : NSView
@property(nonatomic, assign) AuroraMacTitleBarView* quick;
@property(nonatomic, assign) NSView* quickView;
@end

@implementation AuroraQtTitleHost
- (void)setFrameSize:(NSSize)size
{
    [super setFrameSize:size];
    self.quickView.frame = self.bounds;
}

- (NSView*)hitTest:(NSPoint)point
{
    NSView* hit = [super hitTest:point];
    if (!self.quick || hit != self.quickView) return hit;
    const NSPoint local = [self.quickView convertPoint:point fromView:self.superview];
    const CGFloat y = self.quickView.isFlipped ? local.y : NSHeight(self.quickView.bounds) - local.y;
    return self.quick->hasButtonAt(QPointF(local.x, y)) ? hit : self;
}

- (void)mouseDown:(NSEvent*)event
{
    if (!(self.window.styleMask & NSWindowStyleMaskFullScreen))
        [self.window performWindowDragWithEvent:event];
}
@end

@interface AuroraFocusButton : NSButton {
    BOOL _showsKeyboardFocus;
}
- (void)showKeyboardFocus:(BOOL)visible;
- (CGFloat)keyboardFocusRadius;
@end

@implementation AuroraFocusButton
- (instancetype)initWithFrame:(NSRect)frame
{
    self = [super initWithFrame:frame];
    if (self) self.focusRingType = NSFocusRingTypeNone;
    return self;
}

- (void)showKeyboardFocus:(BOOL)visible
{
    if (_showsKeyboardFocus == visible) return;
    _showsKeyboardFocus = visible;
    self.needsDisplay = YES;
}

- (BOOL)becomeFirstResponder
{
    if (![super becomeFirstResponder]) return NO;
    [self showKeyboardFocus:isKeyboardInput(NSApp.currentEvent)];
    return YES;
}

- (BOOL)resignFirstResponder
{
    if (![super resignFirstResponder]) return NO;
    [self showKeyboardFocus:NO];
    return YES;
}

- (void)mouseDown:(NSEvent*)event
{
    [self showKeyboardFocus:NO];
    [super mouseDown:event];
}

- (void)keyDown:(NSEvent*)event
{
    if (self.window.firstResponder == self) [self showKeyboardFocus:YES];
    [super keyDown:event];
}

- (CGFloat)keyboardFocusRadius { return 5; }

- (void)drawRect:(NSRect)dirtyRect
{
    [super drawRect:dirtyRect];
    if (!_showsKeyboardFocus || !self.enabled || !self.window.isKeyWindow ||
        self.window.firstResponder != self) return;
    const CGFloat radius = [self keyboardFocusRadius];
    auto* outline = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(self.bounds, 2, 2)
                                                   xRadius:radius yRadius:radius];
    outline.lineWidth = 1.5;
    [rgb(0x087cf5) setStroke];
    [outline stroke];
}
@end

@interface AuroraToolbarButton : AuroraFocusButton {
    NSImageView* _glyph;
    NSString* _label;
    NSRect _textRect;
    NSTrackingArea* _tracking;
    BOOL _hover;
    BOOL _warning;
    BOOL _menuOpen;
    BOOL _showsLabel;
}
- (instancetype)initWithLabel:(NSString*)label symbol:(NSString*)symbol
                       target:(id)target action:(SEL)action warning:(BOOL)warning;
- (void)showLabel:(BOOL)show;
- (CGFloat)preferredWidth;
- (void)markMenuOpen:(BOOL)open;
- (NSTrackingAreaOptions)trackingActivity;
- (NSColor*)buttonFillColor;
- (void)drawButtonBackground;
@end

@implementation AuroraToolbarButton
- (instancetype)initWithLabel:(NSString*)label symbol:(NSString*)symbol
                       target:(id)target action:(SEL)action warning:(BOOL)warning
{
    self = [super initWithFrame:NSMakeRect(0, 0, ButtonHeight, ButtonHeight)];
    if (self) {
        _warning = warning;
        // The inherited AppKit cell only handles activation and keyboard focus.
        // A single content group positions the icon and text without cell padding.
        self.bordered = NO;
        self.title = @"";
        self.target = target;
        self.action = action;
        self.toolTip = label;
        [self setAccessibilityLabel:label];

        _glyph = [[[NSImageView alloc] initWithFrame:NSZeroRect] autorelease];
        _glyph.imageScaling = NSImageScaleProportionallyDown;
        if ([symbol isEqualToString:ControlCenterSymbol]) {
            _glyph.image = controlCenterImage();
        } else if ([symbol isEqualToString:@"display"]) {
            _glyph.image = monitorImage(ToolbarIconSize);
        } else if (symbol.length > 0) {
            NSImage* image = [NSImage imageWithSystemSymbolName:symbol accessibilityDescription:nil];
            _glyph.image = [image imageWithSymbolConfiguration:[NSImageSymbolConfiguration
                configurationWithPointSize:15 weight:NSFontWeightRegular]];
        }
        [_glyph setAccessibilityElement:NO];
        [self addSubview:_glyph];

        _label = [label copy];
        [self setEnabled:YES];
        [self showLabel:YES];
    }
    return self;
}

- (void)setEnabled:(BOOL)enabled
{
    [super setEnabled:enabled];
    NSColor* ink = rgb(enabled ? 0x19283f : 0x9ba7b7);
    _glyph.contentTintColor = ink;
    self.needsDisplay = YES;
}

- (void)showLabel:(BOOL)show
{
    _showsLabel = show;
    self.needsLayout = YES;
    self.needsDisplay = YES;
}

- (CGFloat)glyphWidth
{
    return _glyph.image ? std::max(ToolbarIconSize, std::ceil(_glyph.image.size.width)) : 0;
}

- (NSFont*)labelFont
{
    return [NSFont systemFontOfSize:12];
}

- (CGFloat)preferredWidth
{
    const CGFloat glyph = [self glyphWidth];
    return 2 * 6 + glyph + (glyph ? CaptionGap : 0) + textWidth(_label, [self labelFont]);
}

- (void)layout
{
    [super layout];
    const CGFloat width = NSWidth(self.bounds);
    const CGFloat middle = NSMidY(self.bounds);
    auto* font = [self labelFont];
    const CGFloat height = std::ceil([_label sizeWithAttributes:@{NSFontAttributeName:font}].height) + 2;
    const CGFloat textY = std::floor(middle - height / 2);
    const CGFloat glyph = [self glyphWidth];
    const BOOL showText = _showsLabel && width >= [self preferredWidth];
    const CGFloat gap = showText && glyph > 0 ? CaptionGap : 0;
    const CGFloat label = showText ? textWidth(_label, font) : 0;
    const CGFloat left = std::floor((width - glyph - gap - label) / 2);
    _glyph.frame = NSMakeRect(left, middle - ToolbarIconSize / 2, glyph, ToolbarIconSize);
    _textRect = NSMakeRect(left + glyph + gap, textY, label, height);
}

- (NSView*)hitTest:(NSPoint)point { return [super hitTest:point] ? self : nil; }

- (NSTrackingAreaOptions)trackingActivity { return NSTrackingActiveInKeyWindow; }

- (void)updateTrackingAreas
{
    [super updateTrackingAreas];
    if (_tracking) {
        [self removeTrackingArea:_tracking];
        [_tracking release];
    }
    _tracking = [[NSTrackingArea alloc] initWithRect:NSZeroRect
        options:NSTrackingMouseEnteredAndExited | NSTrackingInVisibleRect | [self trackingActivity]
        owner:self userInfo:nil];
    [self addTrackingArea:_tracking];
}

- (void)mouseEntered:(NSEvent*)event
{
    _hover = YES;
    self.needsDisplay = YES;
}

- (void)mouseExited:(NSEvent*)event
{
    _hover = NO;
    self.needsDisplay = YES;
}

- (void)highlight:(BOOL)flag
{
    [super highlight:flag];
    self.needsDisplay = YES;
}

- (void)markMenuOpen:(BOOL)open
{
    _menuOpen = open;
    self.needsDisplay = YES;
}

- (NSColor*)buttonFillColor
{
    if (!self.enabled || !(_hover || _menuOpen || self.cell.highlighted)) return nil;
    return rgb(_warning ? 0xf6e4e7 : (_menuOpen || self.cell.highlighted) ? 0xe2e7ef : 0xe8edf4);
}

- (void)drawButtonBackground
{
    if (auto* color = [self buttonFillColor]) {
        [color setFill];
        [[NSBezierPath bezierPathWithRoundedRect:self.bounds xRadius:6 yRadius:6] fill];
    }
}

- (void)drawRect:(NSRect)dirtyRect
{
    [self drawButtonBackground];
    const unsigned ink = !self.enabled ? 0x9ba7b7 :
        _warning && (_hover || self.cell.highlighted) ? 0x9a3241 : 0x19283f;
    NSColor* foreground = rgb(ink);
    if (![_glyph.contentTintColor isEqual:foreground]) _glyph.contentTintColor = foreground;
    if (_showsLabel && !NSIsEmptyRect(_textRect)) {
        // Measure and draw with the same font. An NSTextField cell adds its own
        // drawing insets inside its assigned frame, which can elide even a two-character label.
        auto* paragraph = [[[NSMutableParagraphStyle alloc] init] autorelease];
        paragraph.lineBreakMode = NSLineBreakByTruncatingTail;
        [_label drawWithRect:_textRect
                     options:NSStringDrawingUsesLineFragmentOrigin | NSStringDrawingTruncatesLastVisibleLine
                  attributes:@{NSFontAttributeName:[self labelFont], NSForegroundColorAttributeName:foreground,
                               NSParagraphStyleAttributeName:paragraph}
                     context:nil];
    }
    [super drawRect:dirtyRect];
}

- (BOOL)mouseDownCanMoveWindow { return NO; }

- (void)dealloc
{
    if (_tracking) [self removeTrackingArea:_tracking];
    [_tracking release];
    [_label release];
    [super dealloc];
}
@end

@interface AuroraFloatingControlsButton : AuroraToolbarButton {
    NSPoint _pressPoint;
    NSPoint _pressOrigin;
    BOOL _pressed;
    BOOL _dragging;
}
- (BOOL)dragging;
- (BOOL)keepsOrbRevealed;
- (void)resetInteraction;
@end

@interface AuroraFloatingPanel : NSPanel
@end

@implementation AuroraFloatingPanel
- (BOOL)canBecomeKeyWindow { return YES; }
- (void)resignKeyWindow
{
    [super resignKeyWindow];
    NSView* view = self.contentView;
    if ([view isKindOfClass:AuroraFloatingControlsButton.class])
        [(AuroraFloatingControlsButton*)view showKeyboardFocus:NO];
}

- (NSRect)constrainFrameRect:(NSRect)frame toScreen:(NSScreen*)screen
{
    // Stowing deliberately puts part of the borderless panel beyond the screen edge.
    return frame;
}
@end

@interface AuroraStatusDot : NSView {
@public
    BOOL poor;
    BOOL connecting;
    BOOL failed;
}
@end

@implementation AuroraStatusDot
- (void)drawRect:(NSRect)dirtyRect
{
    if (connecting) {
        const NSRect pathBounds = NSInsetRect(self.bounds, .5, .5);
        [rgb(0xd4e0f2) setStroke];
        [[NSBezierPath bezierPathWithOvalInRect:pathBounds] stroke];
        auto* arc = [NSBezierPath bezierPath];
        [arc appendBezierPathWithArcWithCenter:NSMakePoint(NSMidX(pathBounds), NSMidY(pathBounds))
                                       radius:NSWidth(pathBounds) / 2 startAngle:35 endAngle:125];
        [rgb(0x087cf5) setStroke];
        [arc stroke];
        return;
    }
    [rgb(failed ? 0xad384e : poor ? 0xbf8219 : 0x244fc5) setFill];
    [[NSBezierPath bezierPathWithOvalInRect:self.bounds] fill];
}
- (BOOL)mouseDownCanMoveWindow { return YES; }
@end

@interface AuroraDisplayTab : NSView {
    NSImageView* _glyph;
    NSTextField* _caption;
}
- (void)showLabel:(BOOL)show;
- (CGFloat)preferredWidth;
@end

@implementation AuroraDisplayTab
- (instancetype)init
{
    self = [super initWithFrame:NSZeroRect];
    if (self) {
        _glyph = [[[NSImageView alloc] initWithFrame:NSZeroRect] autorelease];
        _glyph.imageScaling = NSImageScaleProportionallyDown;
        _glyph.image = monitorImage(DisplayIconSize);
        _glyph.contentTintColor = rgb(0x19283f);
        [_glyph setAccessibilityElement:NO];
        [self addSubview:_glyph];
        _caption = [NSTextField labelWithString:@"显示器 1"];
        _caption.font = [NSFont systemFontOfSize:12];
        _caption.textColor = rgb(0x19283f);
        [_caption setAccessibilityElement:NO];
        [self addSubview:_caption];
        [self setAccessibilityElement:YES];
        [self setAccessibilityRole:NSAccessibilityStaticTextRole];
        [self setAccessibilityLabel:@"显示器 1"];
    }
    return self;
}

- (void)showLabel:(BOOL)show
{
    _caption.hidden = !show;
    self.needsLayout = YES;
}

- (void)layout
{
    [super layout];
    const CGFloat middle = NSMidY(self.bounds);
    constexpr CGFloat foot = AuroraSessionToolbarLayout::DisplayFoot;
    const CGFloat groupWidth = _caption.hidden ? DisplayIconSize : DisplayIconSize + CaptionGap + captionWidth(_caption);
    const CGFloat left = _caption.hidden ? std::floor((NSWidth(self.bounds) - groupWidth) / 2) : foot + 11;
    _glyph.frame = NSMakeRect(left, middle - DisplayIconSize / 2, DisplayIconSize, DisplayIconSize);
    const CGFloat height = std::ceil(_caption.intrinsicContentSize.height);
    _caption.frame = NSMakeRect(left + DisplayIconSize + CaptionGap, std::floor(middle - height / 2),
                                std::max<CGFloat>(0, NSWidth(self.bounds) - foot - 11 - left - DisplayIconSize - CaptionGap),
                                height);
}

- (void)drawRect:(NSRect)dirtyRect
{
    constexpr CGFloat foot = AuroraSessionToolbarLayout::DisplayFoot;
    constexpr CGFloat topRadius = 10;
    const CGFloat width = NSWidth(self.bounds);
    const CGFloat height = NSHeight(self.bounds);
    auto* outline = [NSBezierPath bezierPath];
    [outline moveToPoint:NSMakePoint(0, 0)];
    [outline appendBezierPathWithArcWithCenter:NSMakePoint(0, foot) radius:foot
                                   startAngle:270 endAngle:360 clockwise:NO];
    [outline lineToPoint:NSMakePoint(foot, height - topRadius)];
    [outline appendBezierPathWithArcWithCenter:NSMakePoint(foot + topRadius, height - topRadius) radius:topRadius
                                   startAngle:180 endAngle:90 clockwise:YES];
    [outline lineToPoint:NSMakePoint(width - foot - topRadius, height)];
    [outline appendBezierPathWithArcWithCenter:NSMakePoint(width - foot - topRadius, height - topRadius) radius:topRadius
                                   startAngle:90 endAngle:0 clockwise:YES];
    [outline lineToPoint:NSMakePoint(width - foot, foot)];
    [outline appendBezierPathWithArcWithCenter:NSMakePoint(width, foot) radius:foot
                                   startAngle:180 endAngle:270 clockwise:NO];
    [outline closePath];
    [rgb(0xffffff) setFill];
    [outline fill];
}

- (CGFloat)preferredWidth
{
    return 2 * 11 + DisplayIconSize + CaptionGap + captionWidth(_caption);
}

- (NSView*)hitTest:(NSPoint)point { return nil; }
@end

@interface AuroraConnectionStatus : AuroraFocusButton
@end

@implementation AuroraConnectionStatus
- (NSView*)hitTest:(NSPoint)point { return [super hitTest:point] ? self : nil; }
- (BOOL)mouseDownCanMoveWindow { return NO; }
@end

@interface AuroraControlPanel : NSPanel {
    NSControl* _keyboardControl;
    BOOL _keyboardNavigation;
}
@property(nonatomic) BOOL keyboardNavigation;
@end

@implementation AuroraControlPanel
- (BOOL)canBecomeKeyWindow { return YES; }
- (BOOL)keyboardNavigation { return _keyboardNavigation; }

- (void)refreshKeyboardFocus
{
    auto* responder = self.firstResponder;
    NSControl* control = _keyboardNavigation && [responder isKindOfClass:NSControl.class] ? (NSControl*)responder : nil;
    if (control == _keyboardControl) return;
    if ([_keyboardControl isKindOfClass:AuroraFocusButton.class]) {
        [(AuroraFocusButton*)_keyboardControl showKeyboardFocus:NO];
    } else if (_keyboardControl) {
        _keyboardControl.focusRingType = NSFocusRingTypeNone;
        [_keyboardControl setKeyboardFocusRingNeedsDisplayInRect:_keyboardControl.bounds];
    }
    [_keyboardControl release];
    _keyboardControl = [control retain];
    if ([control isKindOfClass:AuroraFocusButton.class]) {
        [(AuroraFocusButton*)control showKeyboardFocus:YES];
    } else if (control) {
        control.focusRingType = NSFocusRingTypeDefault;
        [control setKeyboardFocusRingNeedsDisplayInRect:control.bounds];
    }
}

- (void)setKeyboardNavigation:(BOOL)keyboard
{
    _keyboardNavigation = keyboard;
    [self refreshKeyboardFocus];
}

- (BOOL)makeFirstResponder:(NSResponder*)responder
{
    const BOOL changed = [super makeFirstResponder:responder];
    [self refreshKeyboardFocus];
    return changed;
}

- (void)sendEvent:(NSEvent*)event
{
    switch (event.type) {
    case NSEventTypeKeyDown:
    case NSEventTypeKeyUp:
        self.keyboardNavigation = YES;
        break;
    case NSEventTypeLeftMouseDown:
    case NSEventTypeRightMouseDown:
    case NSEventTypeOtherMouseDown:
        self.keyboardNavigation = NO;
        break;
    default:
        break;
    }
    [super sendEvent:event];
}

- (void)dealloc
{
    [_keyboardControl release];
    _keyboardControl = nil;
    [super dealloc];
}
@end

@interface AuroraSessionToolbarController : NSObject <NSToolbarDelegate, NSPopoverDelegate> {
@public
    Uint32 streamWindowId;
    std::shared_ptr<AuroraSessionPrivacy> privacy;
@private
    NSWindow* _window;  // Owned by SDL. The native window retains this controller.
    AuroraFloatingPanel* _floatingPanel;
    AuroraFloatingPanel* _titlePanel;
    CFTimeInterval _topEdgeSince;
    CFTimeInterval _hideTitleAfter;
    CFTimeInterval _nextTitleCheck;
    AuroraFloatingDock _floatingDock;
    NSTimer* _floatingStowTimer;
    BOOL _floatingStowed;
    AuroraToolbarGroup* _context;
    AuroraToolbarGroup* _actions;
    NSTextField* _device;
    AuroraConnectionStatus* _status;
    NSImageView* _statusChevron;
    NSPopover* _connectionDetails;
    NSTimer* _connectionRefresh;
    AuroraStatusDot* _dot;
    NSTextField* _statusText;
    AuroraDisplayTab* _display;
    NSRect _displaySlot;
    BOOL _connectionWindow;
    AuroraToolbarButton* _controls;
    AuroraToolbarButton* _disconnect;
    NSImageView* _brand;
    AuroraControlPanel* _controlCenter;
    AuroraMacControlsView* _qtControls;
    AuroraMacPrivacyAppearanceView* _appearanceEditor;
    NSOpenPanel* _appearancePicker;
    std::shared_ptr<AppearanceEdit> _appearanceEdit;
    std::bitset<256> _appearanceMouseButtons;
    int _appearanceSaveRequest;
    std::unique_ptr<Aurora::MacSessionControlTransport> _transport;
    NSButton* _fullscreenButton;
    NSHashTable* _originalFullscreenTarget;
    SEL _originalFullscreenAction;
    NSView* _controlAnchor;
    AuroraMacTitleBarView* _qtTitle;
    AuroraQtTitleHost* _qtTitleHost;
    NSMenu* _displayMenu; // Borrowed for the duration of AppKit's popup tracking loop.
    NSTitlebarAccessoryViewController* _qtTitleSpacer;
    BOOL _adjustingQtTitleSpacer;
    int _qtTitleSpacerAttempts;
    QVariantMap _pendingPreferences; // One playback adjustment can be in flight at a time.
    BOOL _qtTitleFailed;
    BOOL _qtTitleHasFrame;
    BOOL _qtTitleOwnsKeyboard;
    std::bitset<SDL_NUM_SCANCODES> _localKeys;
    id _controlMonitor;
    bool _hasPreferences;
    QVariantMap _companionState;
    QString _reconfigurationMessage;
    QString _reconfigurationErrorKey;
    bool _disconnectRequested;
    bool _formatRecoveryRequested;
    NSInteger _controlPage;
    BOOL _showFloatingControls;
    BOOL _nativeFullscreen;
    BOOL _nativeFullscreenTransition;
    BOOL _sdlFullscreenRequest;
    NSRect _windowedFrameBeforeFullscreen;
    int _encodedWidth;
    int _encodedHeight;
}
- (instancetype)initWithWindow:(NSWindow*)window deviceName:(NSString*)name connecting:(BOOL)connecting;
- (void)setConnectionFailed:(BOOL)failed cancelTarget:(id)target cancelAction:(SEL)action;
- (void)updateConnectionResult:(BOOL)failed;
- (AuroraToolbarButton*)addButton:(NSString*)title symbol:(NSString*)symbol action:(SEL)action
                            code:(AuroraToolbarAction)code warning:(BOOL)warning;
- (void)resizeItems;
- (void)positionDisplayTab:(NSNotification*)notification;
- (void)showConnectionDetails:(NSView*)anchor;
- (void)closeConnectionDetails;
- (void)refreshConnectionDetails:(NSTimer*)timer;
- (void)showIfWindowed;
- (void)setVideoWidth:(int)width height:(int)height fullscreen:(BOOL)fullscreen;
- (void)showFullscreenControls:(BOOL)visible;
- (void)positionFullscreenControls;
- (void)dragFloatingOrbToScreenOrigin:(NSPoint)origin;
- (void)snapFloatingOrbToEdge;
- (void)revealFloatingOrbAnimated:(BOOL)animated;
- (void)armFloatingStowTimer;
- (BOOL)fullscreenTransitioning;
- (void)beginFullscreenRequest;
- (void)finishFullscreenRequest:(BOOL)accepted;
- (void)syncFullscreenChrome;
- (void)updateConnectionQuality:(BOOL)poor;
- (void)configureSessionControls;
- (void)syncControlState;
- (int)controlsWait:(int)idleWaitMs;
- (BOOL)captureGainPending;
- (BOOL)canRequestPlaybackReconfiguration;
- (BOOL)canReplacePlayback;
- (void)requestPlaybackReconfiguration:(const QString&)value forKey:(const QString&)key;
- (BOOL)tryVideoFormat:(const QString&)value forKey:(const QString&)key;
- (BOOL)requestPlaybackReconnect:(const QString&)value forKey:(const QString&)key;
- (BOOL)restoreVideoFormat;
- (void)finishVideoFormat:(BOOL)applied fallback:(BOOL)fallback message:(const QString&)message;
- (void)playbackReconfigurationDenied;
- (void)confirmInputSetting:(AuroraToolbarAction)action enabled:(BOOL)enabled;
- (void)closeControlCenter;
- (void)showControls:(AuroraToolbarButton*)sender;
- (void)positionControlCenter;
- (NSRect)controlCenterBounds;
- (void)openPrivacyAppearance:(id)sender;
- (void)endPrivacyAppearance;
- (void)pickPrivacyAppearance:(int)request;
- (void)submitPrivacyAppearance:(int)request style:(const QVariantMap&)style;
- (void)requestAppearance:(const QString&)action request:(int)request file:(const QString&)file;
- (void)updatePrivacyAppearance;
- (BOOL)routePrivacyEditorMouseButton:(const SDL_MouseButtonEvent&)button;
- (void)prepareQtTitleBar;
- (QVariantMap)displayState;
- (void)requestSessionSafety:(const QString&)option enabled:(BOOL)enabled;
- (void)requestDisplay:(const QString&)operation id:(const QString&)id;
- (void)showDisplaysFrom:(const QRectF&)rect;
- (void)updateDisplayMenu;
- (void)refreshDisplayList;
- (void)selectDisplayFromMenu:(NSMenuItem*)sender;
- (void)removeDisplayFromMenu:(NSMenuItem*)sender;
- (void)createDisplayFromMenu:(NSMenuItem*)sender;
- (void)reserveQtTitleBar;
- (void)positionQtTitleBar;
- (void)checkQtTitleBar;
- (void)hideQtTitleBar;
- (void)updateFullscreenTitleAt:(NSPoint)pointer time:(CFTimeInterval)now;
- (BOOL)revealFullscreenTitle;
- (int)serviceFullscreenTitle:(int)idleWaitMs;
- (void)destroyQtTitleBarRemovingSpacer:(BOOL)removeSpacer;
- (void)openControlsFrom:(NSView*)source keyboard:(BOOL)keyboard;
- (void)showDetailsFrom:(NSView*)source bounds:(NSRect)bounds;
- (BOOL)routeLocalKey:(const SDL_KeyboardEvent&)key captureActive:(BOOL)captureActive;
- (void)restoreVideoFocus;
- (void)activateControlPage:(NSInteger)page;
- (void)setCompanionState:(const QVariantMap&)state;
- (void)publishControlCenterState;
- (void)resizeQtControlCenter;
- (BOOL)updateQtControlCenterLimits;
- (void)closeControlsAndRestoreFocus;
- (void)requestControlSetting:(const QString&)key value:(const QString&)value;
- (void)requestControlBitrate:(int)kbps;
- (void)saveControlValue:(NSString*)value forKey:(NSString*)key;
- (BOOL)beginControlSetting:(const QString&)key value:(const QString&)value;
- (void)finishControlSetting:(const QString&)error;
- (void)cancelControlSettings;
- (void)dispatchControlAction:(AuroraToolbarAction)action;
@end

@implementation AuroraFloatingControlsButton
- (BOOL)acceptsFirstMouse:(NSEvent*)event { return YES; }
- (NSTrackingAreaOptions)trackingActivity { return NSTrackingActiveAlways; }
- (BOOL)dragging { return _dragging; }

- (BOOL)keepsOrbRevealed
{
    return _pressed || (_showsKeyboardFocus && self.window.keyWindow && self.window.firstResponder == self);
}

- (void)resetInteraction
{
    _pressed = NO;
    _dragging = NO;
    [self highlight:NO];
    [self showKeyboardFocus:NO];
    [super mouseExited:nil];
}

- (void)mouseEntered:(NSEvent*)event
{
    [super mouseEntered:event];
    [(AuroraSessionToolbarController*)self.target revealFloatingOrbAnimated:YES];
}

- (void)mouseExited:(NSEvent*)event
{
    [super mouseExited:event];
    [(AuroraSessionToolbarController*)self.target armFloatingStowTimer];
}

- (void)showKeyboardFocus:(BOOL)visible
{
    if (_showsKeyboardFocus == visible) return;
    [super showKeyboardFocus:visible];
    auto* controller = (AuroraSessionToolbarController*)self.target;
    if (visible) [controller revealFloatingOrbAnimated:YES];
    else [controller armFloatingStowTimer];
}

- (void)mouseDown:(NSEvent*)event
{
    if (!self.enabled) return;
    _pressed = YES;
    _dragging = NO;
    _pressPoint = NSEvent.mouseLocation;
    auto* controller = (AuroraSessionToolbarController*)self.target;
    [controller revealFloatingOrbAnimated:NO];
    _pressOrigin = self.window.frame.origin;
    [self showKeyboardFocus:NO];
    [self highlight:YES];
}

- (void)mouseDragged:(NSEvent*)event
{
    if (!_pressed) return;
    const NSPoint mouse = NSEvent.mouseLocation;
    const CGFloat dx = mouse.x - _pressPoint.x;
    const CGFloat dy = mouse.y - _pressPoint.y;
    if (!_dragging && dx * dx + dy * dy < 25) return;
    auto* controller = (AuroraSessionToolbarController*)self.target;
    if (!_dragging) {
        _dragging = YES;
        [self highlight:NO];
        [controller closeControlCenter];
    }
    [controller dragFloatingOrbToScreenOrigin:NSMakePoint(_pressOrigin.x + dx, _pressOrigin.y + dy)];
}

- (void)mouseUp:(NSEvent*)event
{
    if (!_pressed) return;
    [self mouseDragged:event];
    const BOOL dragged = _dragging;
    _pressed = NO;
    _dragging = NO;
    [self highlight:NO];
    auto* controller = (AuroraSessionToolbarController*)self.target;
    if (dragged) {
        [controller snapFloatingOrbToEdge];
    } else {
        [controller positionFullscreenControls];
        [controller showControls:self];
    }
}

- (void)cancelOperation:(id)sender
{
    [self.window.parentWindow makeKeyWindow];
}

- (void)resetCursorRects
{
    [self addCursorRect:self.bounds cursor:NSCursor.arrowCursor];
}

- (CGFloat)keyboardFocusRadius { return FloatingButtonRadius - 2; }

- (void)drawButtonBackground
{
    auto* shape = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(self.bounds, 0.5, 0.5)
                                                 xRadius:FloatingButtonRadius yRadius:FloatingButtonRadius];
    [([self buttonFillColor] ?: rgb(0xf7f9fd)) setFill];
    [shape fill];
    [rgb(0xc6d1e0) setStroke];
    [shape stroke];
}
@end

static AuroraSessionToolbarController* auroraToolbar(NSWindow* window)
{
    return window ? objc_getAssociatedObject(window, &ControllerKey) : nil;
}

static void installSessionToolbar(NSWindow* native, AuroraSessionToolbarController* controller, bool preserveWindowFrame = false);

@implementation AuroraSessionToolbarController
- (instancetype)initWithWindow:(NSWindow*)window deviceName:(NSString*)name connecting:(BOOL)connecting
{
    self = [super init];
    if (!self) return nil;

    _window = window;
    _connectionWindow = connecting;
    _context = [[AuroraToolbarGroup alloc] init];
    _actions = [[AuroraToolbarGroup alloc] init];
    _device = [NSTextField labelWithString:name];
    _device.font = [NSFont systemFontOfSize:14 weight:NSFontWeightSemibold];
    _device.textColor = rgb(0x19283f);
    _device.lineBreakMode = NSLineBreakByTruncatingTail;
    _device.toolTip = name;
    [_context addSubview:_device];

    _status = [[[AuroraConnectionStatus alloc] initWithFrame:NSZeroRect] autorelease];
    _status.bordered = NO;
    _status.title = @"";
    _status.image = nil;
    _status.target = self;
    _status.action = @selector(showConnectionDetails:);
    _status.toolTip = @"连接详情";
    [_context addSubview:_status];
    _statusChevron = [[[NSImageView alloc] initWithFrame:NSZeroRect] autorelease];
    _statusChevron.image = [[NSImage imageWithSystemSymbolName:@"chevron.down" accessibilityDescription:nil]
        imageWithSymbolConfiguration:[NSImageSymbolConfiguration configurationWithPointSize:11 weight:NSFontWeightMedium]];
    _statusChevron.imageScaling = NSImageScaleProportionallyDown;
    _statusChevron.contentTintColor = rgb(0x526176);
    [_statusChevron setAccessibilityElement:NO];
    [_status addSubview:_statusChevron];
    _dot = [[[AuroraStatusDot alloc] initWithFrame:NSZeroRect] autorelease];
    [_status addSubview:_dot];
    _statusText = [NSTextField labelWithString:@""];
    [_statusText setAccessibilityElement:NO];
    _statusText.font = [NSFont systemFontOfSize:12];
    [_status addSubview:_statusText];

    _display = [[AuroraDisplayTab alloc] init];
    _display.hidden = YES;

    _controls = [self addButton:@"控制中心" symbol:ControlCenterSymbol action:@selector(showControls:)
                            code:AuroraToolbarAction::ReleaseMouse warning:NO];
    _disconnect = [self addButton:connecting ? @"取消" : @"断开"
                           symbol:connecting ? @"xmark" : @"rectangle.portrait.and.arrow.right"
                           action:@selector(sendButtonAction:)
                             code:AuroraToolbarAction::Disconnect warning:!connecting];

    NSString* brandPath = [NSBundle.mainBundle pathForResource:@"AuroraStreamBrand" ofType:@"png"];
    NSImage* brand = brandPath ? [[[NSImage alloc] initWithContentsOfFile:brandPath] autorelease] : nil;
    if (brand) {
        _brand = [[[NSImageView alloc] initWithFrame:NSZeroRect] autorelease];
        _brand.image = brand;
        _brand.imageScaling = NSImageScaleProportionallyUpOrDown;
        [_brand setAccessibilityElement:NO];
        [_actions addSubview:_brand];
    }

    NSNotificationCenter* notifications = NSNotificationCenter.defaultCenter;
    [notifications addObserver:self selector:@selector(dismissControlCenter:) name:NSApplicationDidResignActiveNotification object:nil];
    [notifications addObserver:self selector:@selector(dismissControlCenter:) name:NSWindowWillCloseNotification object:window];
    [notifications addObserver:self selector:@selector(dismissControlCenter:) name:NSWindowWillMoveNotification object:window];
    [notifications addObserver:self selector:@selector(windowResized:) name:NSWindowDidResizeNotification object:window];
    [notifications addObserver:self selector:@selector(windowResized:) name:NSWindowDidChangeScreenNotification object:window];
    [notifications addObserver:self selector:@selector(positionDisplayTab:) name:NSWindowDidUpdateNotification object:window];
    [notifications addObserver:self selector:@selector(windowWillEnterFullscreen:) name:NSWindowWillEnterFullScreenNotification object:window];
    [notifications addObserver:self selector:@selector(windowDidEnterFullscreen:) name:NSWindowDidEnterFullScreenNotification object:window];
    [notifications addObserver:self selector:@selector(windowWillExitFullscreen:) name:NSWindowWillExitFullScreenNotification object:window];
    [notifications addObserver:self selector:@selector(windowDidExitFullscreen:) name:NSWindowDidExitFullScreenNotification object:window];
    [self resizeItems];
    return self;
}

- (AuroraToolbarButton*)addButton:(NSString*)title symbol:(NSString*)symbol action:(SEL)action
                            code:(AuroraToolbarAction)code warning:(BOOL)warning
{
    AuroraToolbarButton* button = [[AuroraToolbarButton alloc] initWithLabel:title symbol:symbol
        target:self action:action warning:warning];
    button.tag = static_cast<NSInteger>(code);
    [_actions addSubview:button];
    [button release];
    return button;
}

- (void)prepareQtTitleBar
{
    if (_connectionWindow || _qtTitle || _qtTitleFailed || !auroraMacSessionChromeEnabled() ||
        qEnvironmentVariable("AURORA_QT_SESSION_TOOLBAR") == QStringLiteral("0")) return;

    auto title = std::make_unique<AuroraMacTitleBarView>(auroraMacSessionQml(QStringLiteral("MacConnectedTitleBar.qml")));
    if (!title->ready() || title->rootObject()->property("barHeight").toInt() != GroupHeight) {
        qWarning("Aurora could not load the Qt stream titlebar. Using the native toolbar.");
        _qtTitleFailed = YES;
        return;
    }

    auto* chrome = title->rootObject();
    chrome->setProperty("deviceName", QString::fromNSString(_device.stringValue));
    chrome->setProperty("networkPoor", _dot->poor == YES);
    chrome->setProperty("reduceMotion", NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion == YES);

    auto* view = reinterpret_cast<NSView*>(title->winId());
    if (!view) {
        _qtTitleFailed = YES;
        return;
    }

    _qtTitle = title.release();
    _qtTitleHost = [[AuroraQtTitleHost alloc] initWithFrame:NSMakeRect(0, 0, 0, GroupHeight)];
    _qtTitleHost.identifier = @"AuroraStreamTitleBand";
    _qtTitleHost.quick = _qtTitle;
    _qtTitleHost.quickView = view;
    view.frame = _qtTitleHost.bounds;
    [_qtTitleHost addSubview:view];

    _qtTitle->onControls = [self](bool keyboard) {
        _qtTitleOwnsKeyboard = YES;
        [self openControlsFrom:_qtTitleHost.quickView keyboard:keyboard];
    };
    _qtTitle->onConnection = [self](const QRectF& anchor) {
        _qtTitleOwnsKeyboard = YES;
        sendAction(streamWindowId, AuroraToolbarAction::ReleaseMouse);
        NSView* view = _qtTitleHost.quickView;
        [self showDetailsFrom:_qtTitleHost
                      bounds:[view convertRect:cocoaAnchor(view, anchor) toView:_qtTitleHost]];
    };
    _qtTitle->onDisplayAction = [self](const QString& operation, const QString& id) {
        [self requestDisplay:operation id:id];
    };
    _qtTitle->onDisplays = [self](const QRectF& rect) { [self showDisplaysFrom:rect]; };
    _qtTitle->onSessionSafety = [self](const QString& option, bool enabled) {
        [self requestSessionSafety:option enabled:enabled];
    };
    [self syncControlState];
    QObject::connect(_qtTitle, &QQuickWindow::frameSwapped, _qtTitle, [self] {
        _qtTitleHasFrame = YES;
        [self positionDisplayTab:nil];
    }, Qt::QueuedConnection);
    QObject::connect(_qtTitle, &QQuickWindow::sceneGraphError, _qtTitle, [self](QQuickWindow::SceneGraphError, const QString&) {
        _qtTitleFailed = YES;
    }, Qt::QueuedConnection);
}

- (void)removeQtTitleSpacer
{
    if (!_qtTitleSpacer) return;
    if (_window.styleMask & NSWindowStyleMaskTitled) {
        const NSUInteger index = [_window.titlebarAccessoryViewControllers indexOfObjectIdenticalTo:_qtTitleSpacer];
        if (index != NSNotFound) [_window removeTitlebarAccessoryViewControllerAtIndex:index];
    }
    [_qtTitleSpacer release];
    _qtTitleSpacer = nil;
}

- (void)reserveQtTitleBar
{
    if (!_qtTitle || _adjustingQtTitleSpacer || _nativeFullscreen ||
        (_window.styleMask & NSWindowStyleMaskFullScreen) || !_window.toolbar.visible) return;
    [_window.contentView.superview layoutSubtreeIfNeeded];
    const CGFloat actual = auroraStreamTitleBarHeight(_window);
    if (actual <= 0) return;
    const CGFloat currentSpacer = _qtTitleSpacer && !_qtTitleSpacer.hidden ? NSHeight(_qtTitleSpacer.view.frame) : 0;
    const CGFloat desiredSpacer = std::clamp(currentSpacer + (GroupHeight - actual), CGFloat(0), GroupHeight);
    if (std::abs(desiredSpacer - currentSpacer) < 0.5) return;
    _adjustingQtTitleSpacer = YES;
    _qtTitleSpacerAttempts += 1;
    [self removeQtTitleSpacer];
    if (desiredSpacer >= 0.5) {
        _qtTitleSpacer = [reserveAuroraStreamTitleBar(_window, desiredSpacer) retain];
        [_window.contentView.superview layoutSubtreeIfNeeded];
        if (auroraStreamTitleBarHeight(_window) <= actual + 0.25) [self removeQtTitleSpacer];
    }
    _adjustingQtTitleSpacer = NO;
}

- (void)hideQtTitleBar
{
    _topEdgeSince = 0;
    _hideTitleAfter = 0;
    if (!_qtTitle) return;
    qtTitleVisible = false;
    [self restoreVideoFocus];
    _qtTitle->hide();
    _qtTitleHost.hidden = YES;
    if (_titlePanel.parentWindow) {
        [_qtTitleHost removeFromSuperviewWithoutNeedingDisplay];
        [_window removeChildWindow:_titlePanel];
        [_titlePanel orderOut:nil];
    }
}

- (void)destroyQtTitleBarRemovingSpacer:(BOOL)removeSpacer
{
    if (_qtTitleSpacer) {
        if (removeSpacer) {
            [self removeQtTitleSpacer];
        } else {
            [_qtTitleSpacer release];
            _qtTitleSpacer = nil;
        }
    }
    _qtTitleSpacerAttempts = 0;
    if (!_qtTitle) return;
    qtTitleVisible = false;
    _qtTitleHost.quick = nullptr;
    [_qtTitleHost.quickView removeFromSuperview];
    _qtTitleHost.quickView = nil;
    delete _qtTitle;
    _qtTitle = nullptr;
    [_qtTitleHost removeFromSuperviewWithoutNeedingDisplay];
    [_qtTitleHost release];
    _qtTitleHost = nil;
}

- (void)checkQtTitleBar
{
    if (!_qtTitle || _nativeFullscreen || !_window.toolbar.visible || [self fullscreenTransitioning] ||
        !_window.visible || !(_window.occlusionState & NSWindowOcclusionStateVisible)) return;

    NSView* view = _qtTitleHost.quickView;
    if (!_qtTitleFailed && view) {
        // AppKit can reparent the title band or report intermediate bounds during layout.
        if (!_qtTitleHasFrame || view.window != _window || view.hiddenOrHasHiddenAncestor || NSIsEmptyRect(view.bounds)) {
            if (view.superview != _qtTitleHost) [_qtTitleHost addSubview:view];
            _qtTitleHost.hidden = NO;
            view.hidden = NO;
            [self positionQtTitleBar];
        }
        return;
    }

    _qtTitleFailed = YES;
    qWarning("Aurora's Qt stream titlebar lost its native view or scene graph. Using the native toolbar.");
    [self closeControlCenter];
    [self closeConnectionDetails];
    [self hideQtTitleBar];
    [self destroyQtTitleBarRemovingSpacer:YES];
    installSessionToolbar(_window, self);
}

- (BOOL)routeLocalKey:(const SDL_KeyboardEvent&)key captureActive:(BOOL)captureActive
{
    const auto code = static_cast<unsigned>(key.keysym.scancode);
    if (code >= SDL_NUM_SCANCODES) return NO;
    const bool stillLocal = _localKeys.test(code);
    if (key.type == SDL_KEYUP) _localKeys.reset(code);
    if (stillLocal) return YES;
    if (_appearanceEditor) {
        if (key.type == SDL_KEYDOWN) _localKeys.set(code);
        return YES;
    }
    const auto mods = key.keysym.mod;
    if (_nativeFullscreen && key.type == SDL_KEYDOWN && key.keysym.scancode == SDL_SCANCODE_Z &&
        (mods & KMOD_CTRL) && (mods & KMOD_ALT) && (mods & KMOD_SHIFT) && !(mods & KMOD_GUI) &&
        !_controlCenter.visible && [self revealFullscreenTitle]) {
        _localKeys.set(code);
        _hideTitleAfter = CACurrentMediaTime() + 3.0;
        sendAction(streamWindowId, AuroraToolbarAction::ReleaseMouse);
        return YES;
    }
    if (!_qtTitle || !_qtTitle->isVisible()) return NO;

    // F6 gives keyboard access to the titlebar from an uncaptured viewer.
    if (key.type == SDL_KEYDOWN && key.keysym.sym == SDLK_F6 &&
        !(key.keysym.mod & (KMOD_CTRL | KMOD_ALT | KMOD_SHIFT | KMOD_GUI)) &&
        !captureActive && _window.keyWindow && [_window makeFirstResponder:_qtTitleHost.quickView]) {
        sendAction(streamWindowId, AuroraToolbarAction::ReleaseMouse);
        _qtTitleOwnsKeyboard = YES;
        _qtTitle->focusControls();
    }
    if (!_qtTitleOwnsKeyboard && _window.firstResponder != _qtTitleHost.quickView) return NO;
    _qtTitleOwnsKeyboard = YES;
    if (key.type == SDL_KEYDOWN) _localKeys.set(code);
    return YES;
}

- (BOOL)routePrivacyEditorMouseButton:(const SDL_MouseButtonEvent&)button
{
    const bool local = _appearanceMouseButtons.test(button.button);
    if (button.state == SDL_RELEASED) _appearanceMouseButtons.reset(button.button);
    else if (_appearanceEditor) _appearanceMouseButtons.set(button.button);
    return local || _appearanceEditor != nullptr;
}

- (void)restoreVideoFocus
{
    if (!_qtTitle || (!_qtTitleOwnsKeyboard && _window.firstResponder != _qtTitleHost.quickView)) return;
    _qtTitleOwnsKeyboard = NO;
    _qtTitle->clearKeyboardFocus();
    if (_window.firstResponder == _qtTitleHost.quickView) [_window makeFirstResponder:_window.contentView];
}

- (void)resizeItems
{
    if (_qtTitle) {
        [self positionQtTitleBar];
        return;
    }
    NSButton* zoom = [_window standardWindowButton:NSWindowZoomButton];
    const auto trafficEdge = zoom ? NSMaxX([zoom convertRect:zoom.bounds toView:nil]) : 0;
    const auto layout = auroraSessionToolbarLayout(
        static_cast<int>(NSWidth(_window.frame)), static_cast<int>(std::ceil(trafficEdge)),
        {static_cast<int>(captionWidth(_device)),
         static_cast<int>(captionWidth(_statusText)) + 32,
         static_cast<int>(std::ceil([_display preferredWidth])),
         static_cast<int>(std::ceil([_controls preferredWidth])),
         static_cast<int>(std::ceil([_disconnect preferredWidth]))}, _brand != nil,
        _connectionWindow && !_disconnect.hidden);
    [_context resizeToWidth:layout.contextWidth()];
    [_actions resizeToWidth:layout.actionsWidth()];

    const CGFloat middle = GroupHeight / 2;
    const CGFloat deviceHeight = std::ceil(_device.intrinsicContentSize.height);
    _device.frame = NSMakeRect(0, std::floor(middle - deviceHeight / 2), layout.device, deviceHeight);
    _status.frame = NSMakeRect(layout.device + 8, middle - 14, layout.status, 28);
    const BOOL compactStatus = layout.status == 25;
    const BOOL arrow = !_connectionWindow && !compactStatus;
    _statusText.hidden = compactStatus;
    _statusChevron.hidden = !arrow;
    const CGFloat dot = _dot->connecting ? 9 : 6;
    const CGFloat leading = compactStatus && !arrow ? (layout.status - dot) / 2 : 4;
    _dot.frame = NSMakeRect(leading, 14 - dot / 2, dot, dot);
    const CGFloat textX = NSMaxX(_dot.frame) + 6;
    const CGFloat textHeight = std::ceil(_statusText.intrinsicContentSize.height);
    const CGFloat textWidth = std::min(captionWidth(_statusText),
        std::max<CGFloat>(0, layout.status - textX - (arrow ? 19 : 0)));
    _statusText.frame = NSMakeRect(textX, std::floor(14 - textHeight / 2), textWidth, textHeight);
    _statusChevron.frame = NSMakeRect(NSMaxX(_statusText.frame) + 5, 7, 14, 14);

    [_display showLabel:layout.display > 32];
    _displaySlot = NSMakeRect(NSMaxX(_status.frame) + 6, 0,
                              layout.display + 2 * AuroraSessionToolbarLayout::DisplayFoot, DisplayTabHeight);
    [self positionDisplayTab:nil];

    [_controls showLabel:layout.controls > 32];
    [_disconnect showLabel:layout.disconnect > 32];
    _disconnect.hidden = layout.disconnect == 0;
    _disconnect.frame = NSMakeRect(0, middle - ButtonHeight / 2, layout.disconnect, ButtonHeight);
    const CGFloat controlsX = layout.disconnect ? layout.disconnect + 4 : 0;
    _controls.frame = NSMakeRect(controlsX, middle - ButtonHeight / 2, layout.controls, ButtonHeight);
    _brand.hidden = !layout.brand;
    _brand.frame = NSMakeRect(NSMaxX(_controls.frame) + 8, middle - BrandSize / 2,
                              BrandSize, BrandSize);
}

- (void)positionQtTitleBar
{
    if (!_window.toolbar.visible || [self fullscreenTransitioning] || _nativeFullscreen ||
        (_window.styleMask & NSWindowStyleMaskFullScreen)) return;
    const CGFloat currentHeight = auroraStreamTitleBarHeight(_window);
    if (currentHeight > 0 && std::abs(currentHeight - GroupHeight) >= 0.5 &&
        !_adjustingQtTitleSpacer && _qtTitleSpacerAttempts < 2) {
        [self reserveQtTitleBar];
    }
    NSView* video = _window.contentView;
    NSButton* close = [_window standardWindowButton:NSWindowCloseButton];
    NSButton* zoom = [_window standardWindowButton:NSWindowZoomButton];
    if (!video || !close.superview || !zoom) return;
    const NSRect videoRect = [video convertRect:video.bounds toView:nil];
    NSView* controls = close;
    NSView* container = close.superview;
    while (container.superview && NSWidth(container.bounds) < NSWidth(videoRect) - 1) {
        controls = container;
        container = container.superview;
    }
    // Keep the native buttons above the rendered band and the video exactly below it.
    if (_qtTitleHost.superview != container) {
        [_qtTitleHost removeFromSuperviewWithoutNeedingDisplay];
        [container addSubview:_qtTitleHost positioned:NSWindowBelow relativeTo:controls];
    }
    const int height = qRound(NSHeight(_window.frame) - NSMaxY(videoRect));
    if (height <= 0) return;
    centerAuroraStreamWindowButtons(_window, height);
    const NSRect band = NSMakeRect(NSMinX(videoRect), NSMaxY(videoRect), NSWidth(videoRect), height);
    const auto position = [container convertRect:band fromView:nil];
    if (!NSEqualRects(_qtTitleHost.frame, position)) _qtTitleHost.frame = position;
    const int inset = std::max(78, static_cast<int>(std::ceil(NSMaxX([zoom convertRect:zoom.bounds toView:nil]) - NSMinX(band))) + 10);
    _qtTitle->rootObject()->setProperty("leadingWindowInset", inset);
    _qtTitle->rootObject()->setProperty("layoutWidth", qRound(NSWidth(band)));
    const QSize size(qRound(NSWidth(band)), height);
    if (_qtTitle->size() != size) _qtTitle->resize(size);
}

- (void)positionDisplayTab:(NSNotification*)notification
{
    if (_qtTitle) {
        _display.hidden = YES;
        [self positionQtTitleBar];
        return;
    }
    if ([self fullscreenTransitioning] || _nativeFullscreen ||
        (_window.styleMask & NSWindowStyleMaskFullScreen) || !_window.toolbar.visible ||
        _context.window != _window || _context.hiddenOrHasHiddenAncestor ||
        !NSContainsRect(_context.visibleRect, _displaySlot)) {
        if (!_display.hidden) _display.hidden = YES;
        return;
    }

    // NSToolbar vertically centers item views. Anchor the painted tab to the video boundary
    // in window coordinates so the native toolbar's padding cannot leave a seam under its feet.
    NSView* frameView = _window.contentView;
    if (!frameView) return;
    while (frameView.superview) frameView = frameView.superview;
    NSRect tab = [_context convertRect:_displaySlot toView:nil];
    tab.origin.y = NSMaxY(_window.contentLayoutRect);
    const NSRect frame = [frameView convertRect:frameView.bounds toView:nil];
    tab.size.height = std::min(DisplayTabHeight, NSMaxY(frame) - tab.origin.y - DisplayTabTopInset);
    if (NSHeight(tab) < 22) {
        _display.hidden = YES;
        return;
    }
    tab = [frameView convertRect:tab fromView:nil];
    if (_display.superview != frameView) {
        [_display removeFromSuperviewWithoutNeedingDisplay];
        [frameView addSubview:_display positioned:NSWindowAbove relativeTo:nil];
    }
    if (!NSEqualRects(_display.frame, tab)) _display.frame = tab;
    if (_display.hidden) _display.hidden = NO;
}

- (void)updateConnectionResult:(BOOL)failed
{
    [self setConnectionFailed:failed cancelTarget:_disconnect.target cancelAction:_disconnect.action];
}

- (void)setConnectionFailed:(BOOL)failed cancelTarget:(id)target cancelAction:(SEL)action
{
    _controls.enabled = NO;
    _status.enabled = NO;
    _status.toolTip = nil;
    _dot->connecting = !failed;
    _dot->failed = failed;
    _dot.needsDisplay = YES;
    NSString* text = failed ? @"连接失败" : @"连接中";
    _statusText.stringValue = text;
    _statusText.textColor = rgb(failed ? 0xad384e : 0x52647b);
    [_status setAccessibilityLabel:text];
    [_status setAccessibilityRole:NSAccessibilityStaticTextRole];
    _disconnect.target = target;
    _disconnect.action = action;
    _disconnect.keyEquivalent = failed ? @"" : @"\033";
    _disconnect.hidden = failed;
    [self resizeItems];
}

- (void)restoreFullscreenButton
{
    if (_fullscreenButton.target == self && _fullscreenButton.action == @selector(toggleStreamFullscreen:)) {
        _fullscreenButton.target = _originalFullscreenTarget.anyObject;
        _fullscreenButton.action = _originalFullscreenAction;
    }
    [_fullscreenButton release];
    _fullscreenButton = nil;
    [_originalFullscreenTarget release];
    _originalFullscreenTarget = nil;
}

- (void)bindFullscreenButton
{
    if (_connectionWindow) return;
    auto* button = [_window standardWindowButton:NSWindowZoomButton];
    if (button == _fullscreenButton && button.target == self && button.action == @selector(toggleStreamFullscreen:))
        return;
    [self restoreFullscreenButton];
    if (!button) return;
    _fullscreenButton = [button retain];
    _originalFullscreenTarget = [[NSHashTable weakObjectsHashTable] retain];
    if (button.target) [_originalFullscreenTarget addObject:button.target];
    _originalFullscreenAction = button.action;
    button.target = self;
    button.action = @selector(toggleStreamFullscreen:);
}

- (void)toggleStreamFullscreen:(id)sender
{
    // Route the green button through SDL so playback prepares for the transition.
    [self dispatchControlAction:AuroraToolbarAction::ToggleFullscreen];
}

- (void)showIfWindowed
{
    if (![self fullscreenTransitioning] && !_nativeFullscreen && !(_window.styleMask & NSWindowStyleMaskFullScreen)) {
        if (!_window.toolbar.visible) _window.toolbar.visible = YES;
        [self bindFullscreenButton];
        [self resizeItems];
        _qtTitleHost.hidden = NO;
        if (_qtTitle && !_qtTitle->isVisible()) {
            _qtTitleHasFrame = NO;
            _qtTitle->show();
            qtTitleVisible = true;
        }
    }
}

- (NSRect)fullscreenVideoBounds
{
    NSView* content = _window.contentView;
    const NSRect video = [_window convertRectToScreen:[content convertRect:content.bounds toView:nil]];
    NSScreen* screen = _window.screen ?: NSScreen.mainScreen;
    return screen ? NSIntersectionRect(video, screen.frame) : video;
}

// Reuse the windowed Qt band in a child panel. Changing the window's native
// toolbar here would resize SDL's Metal surface during fullscreen playback.
- (NSRect)fullscreenTitleFrame
{
    const NSRect video = [self fullscreenVideoBounds];
    NSScreen* screen = _window.screen ?: NSScreen.mainScreen;
    CGFloat top = NSMaxY(video);
    if (@available(macOS 12.0, *)) {
        top = std::min(top, NSMaxY(screen.frame) - screen.safeAreaInsets.top);
    }
    if ([NSMenu menuBarVisible])
        top = std::min(top, NSMaxY(screen.frame) - NSStatusBar.systemStatusBar.thickness);
    return NSMakeRect(NSMinX(video), top - GroupHeight, NSWidth(video), GroupHeight);
}

- (BOOL)revealFullscreenTitle
{
    if (!_nativeFullscreen || [self fullscreenTransitioning] || _disconnectRequested ||
        !_window.visible || !_qtTitle || _qtTitleFailed) return NO;
    const auto frame = [self fullscreenTitleFrame];
    if (NSIsEmptyRect(frame)) return NO;
    if (!_titlePanel) {
        _titlePanel = [[AuroraFloatingPanel alloc] initWithContentRect:frame
            styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel
            backing:NSBackingStoreBuffered defer:NO];
        _titlePanel.collectionBehavior = NSWindowCollectionBehaviorFullScreenAuxiliary |
                                          NSWindowCollectionBehaviorIgnoresCycle;
        _titlePanel.hidesOnDeactivate = YES;
        _titlePanel.becomesKeyOnlyIfNeeded = YES;
        _titlePanel.releasedWhenClosed = NO;
        _titlePanel.hasShadow = NO;
        _titlePanel.backgroundColor = rgb(0xedf1f8);
    }
    if (!NSEqualRects(_titlePanel.frame, frame)) [_titlePanel setFrame:frame display:YES];
    if (_qtTitleHost.superview != _titlePanel.contentView)
        [_titlePanel.contentView addSubview:_qtTitleHost];
    _qtTitleHost.frame = _titlePanel.contentView.bounds;
    const int width = qRound(NSWidth(frame));
    _qtTitle->rootObject()->setProperty("leadingWindowInset", 12);
    _qtTitle->rootObject()->setProperty("layoutWidth", width);
    _qtTitle->resize(width, qRound(GroupHeight));
    _qtTitleHost.hidden = NO;
    if (_titlePanel.parentWindow != _window) [_window addChildWindow:_titlePanel ordered:NSWindowAbove];
    _qtTitle->show();
    qtTitleVisible = true;
    return YES;
}

- (void)updateFullscreenTitleAt:(NSPoint)pointer time:(CFTimeInterval)now
{
    if (!_nativeFullscreen || [self fullscreenTransitioning] || !_qtTitle) return;
    if (!NSApp.active || !_window.visible || !_window.onActiveSpace || _disconnectRequested) {
        if (_titlePanel.parentWindow || _topEdgeSince) [self hideQtTitleBar];
        return;
    }
    if (_controlCenter.visible || _connectionDetails.shown || _displayMenu || _appearanceEditor) {
        _topEdgeSince = 0;
        _hideTitleAfter = 0;
        return;
    }
    const NSRect video = [self fullscreenVideoBounds];
    // On notched Macs the screen extends above the fullscreen content. Keep
    // the path from the physical edge to the title panel inside this screen.
    NSScreen* screen = _window.screen ?: NSScreen.mainScreen;
    const CGFloat screenTop = screen ? NSMaxY(screen.frame) : NSMaxY(video);
    // Use the same aspect fit as playback, including any letterbox above the image.
    const auto viewport = aurora_viewport_compute(NSWidth(video), NSHeight(video),
                                                   _encodedWidth, _encodedHeight, 1, 0, 0);
    const CGFloat revealBottom = NSMaxY(video) - viewport.y - FullscreenRevealDepth;
    const bool inside = pointer.x >= NSMinX(video) && pointer.x < NSMaxX(video) &&
                        pointer.y <= screenTop && pointer.y >= NSMinY(video);
    if (_titlePanel.parentWindow) {
        if (!NSEqualRects(_titlePanel.frame, [self fullscreenTitleFrame])) [self revealFullscreenTitle];
        if (inside && pointer.y >= std::min(revealBottom, NSMinY(_titlePanel.frame) - 3)) {
            _hideTitleAfter = 0;
        } else if (!_hideTitleAfter) {
            _hideTitleAfter = now + 0.4;
        } else if (now >= _hideTitleAfter) {
            [self hideQtTitleBar];
        }
        return;
    }
    const bool enabled = _companionState.value(QStringLiteral("fullScreenTopBarReveal"), true).toBool();
    if (!enabled || !inside || pointer.y < revealBottom || NSEvent.pressedMouseButtons) {
        _topEdgeSince = 0;
    } else if (!_topEdgeSince) {
        _topEdgeSince = now;
    } else if (now - _topEdgeSince >= 0.18) {
        [self revealFullscreenTitle];
        _topEdgeSince = 0;
    }
}

- (int)serviceFullscreenTitle:(int)idleWaitMs
{
    if (!_nativeFullscreen || !_qtTitle || [self fullscreenTransitioning]) return idleWaitMs;
    const auto now = CACurrentMediaTime();
    if (now >= _nextTitleCheck) {
        _nextTitleCheck = now + 0.05;
        [self updateFullscreenTitleAt:NSEvent.mouseLocation time:now];
    }
    return std::min(50, idleWaitMs);
}

- (AuroraFloatingControlsButton*)floatingButton
{
    return (AuroraFloatingControlsButton*)_floatingPanel.contentView;
}

- (NSRect)floatingOrbFrameInVideo:(NSRect)video stowed:(BOOL)stowed
{
    NSRect frame = _floatingPanel.frame;
    const auto origin = floatingOrbOrigin(floatingRect(video), _floatingDock, {frame.size.width, frame.size.height},
                                         FloatingButtonInset, stowed, FloatingButtonPeek);
    frame.origin = NSMakePoint(origin.x, origin.y);
    return frame;
}

- (void)moveFloatingOrbToFrame:(NSRect)frame alpha:(CGFloat)alpha animated:(BOOL)animated
{
    [NSAnimationContext runAnimationGroup:^(NSAnimationContext* context) {
        context.duration = animated && !NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion ? 0.16 : 0;
        context.timingFunction = [CAMediaTimingFunction functionWithName:kCAMediaTimingFunctionEaseOut];
        [[_floatingPanel animator] setFrame:frame display:YES];
        [[_floatingPanel animator] setAlphaValue:alpha];
    } completionHandler:nil];
}

- (void)positionFloatingOrbAnimated:(BOOL)animated
{
    const NSRect video = [self fullscreenVideoBounds];
    if (NSIsEmptyRect(video)) return;
    const NSRect frame = [self floatingOrbFrameInVideo:video stowed:_floatingStowed];
    [self moveFloatingOrbToFrame:frame alpha:_floatingStowed ? 0.68 : 1.0 animated:animated];
}

- (void)positionFullscreenControls
{
    if (![[self floatingButton] dragging]) [self positionFloatingOrbAnimated:NO];
}

- (void)cancelFloatingStowTimer
{
    [_floatingStowTimer invalidate];
    [_floatingStowTimer release];
    _floatingStowTimer = nil;
}

- (BOOL)canStowFloatingOrb
{
    return _showFloatingControls && !_floatingStowed && !_controlAnchor && !_controlCenter.visible &&
           ![[self floatingButton] keepsOrbRevealed];
}

- (BOOL)pointerOverFloatingOrb
{
    return [NSApp isActive] && _floatingPanel.visible && NSPointInRect(NSEvent.mouseLocation,
        NSIntersectionRect(_floatingPanel.frame, [self fullscreenVideoBounds]));
}

- (void)floatingStowTimerFired:(NSTimer*)timer
{
    if (timer != _floatingStowTimer) return;
    [self cancelFloatingStowTimer];
    if (![self canStowFloatingOrb] || [self pointerOverFloatingOrb]) return;
    const NSRect video = [self fullscreenVideoBounds];
    const NSRect tab = NSIntersectionRect(video, [self floatingOrbFrameInVideo:video stowed:YES]);
    if ([NSApp isActive] && _floatingPanel.visible && NSPointInRect(NSEvent.mouseLocation, tab)) {
        // The revealed orb moves away from the tab. Keep it revealed until the pointer leaves the edge.
        [self armFloatingStowTimer];
        return;
    }
    _floatingStowed = YES;
    [self positionFloatingOrbAnimated:YES];
}

- (void)armFloatingStowTimer
{
    [self cancelFloatingStowTimer];
    if (![self canStowFloatingOrb]) return;
    // A copied block does not retain a __block object under manual reference counting.
    __block AuroraSessionToolbarController* controller = self;
    _floatingStowTimer = [[NSTimer timerWithTimeInterval:2.2 repeats:NO block:^(NSTimer* timer) {
        [controller floatingStowTimerFired:timer];
    }] retain];
    [NSRunLoop.mainRunLoop addTimer:_floatingStowTimer forMode:NSRunLoopCommonModes];
}

- (void)revealFloatingOrbAnimated:(BOOL)animated
{
    [self cancelFloatingStowTimer];
    if (!_showFloatingControls) return;
    if (_floatingStowed) {
        _floatingStowed = NO;
        [self positionFloatingOrbAnimated:animated];
    } else if (!animated) {
        // A press during a snap or peek takes over at the panel's current position.
        [self moveFloatingOrbToFrame:_floatingPanel.frame alpha:1.0 animated:NO];
    }
}

- (void)dragFloatingOrbToScreenOrigin:(NSPoint)origin
{
    if (!_showFloatingControls) return;
    const NSRect video = [self fullscreenVideoBounds];
    if (NSIsEmptyRect(video)) return;
    const NSSize size = _floatingPanel.frame.size;
    origin.x = std::clamp(origin.x, NSMinX(video), std::max(NSMinX(video), NSMaxX(video) - size.width));
    origin.y = std::clamp(origin.y, NSMinY(video), std::max(NSMinY(video), NSMaxY(video) - size.height));
    [_floatingPanel setFrameOrigin:origin];
}

- (void)snapFloatingOrbToEdge
{
    if (!_showFloatingControls) return;
    const NSRect video = [self fullscreenVideoBounds];
    if (NSIsEmptyRect(video)) return;
    const NSRect orb = _floatingPanel.frame;
    _floatingDock = snapFloatingOrb(floatingRect(video), {orb.origin.x, orb.origin.y},
                                   {orb.size.width, orb.size.height}, FloatingButtonInset);
    [self positionFloatingOrbAnimated:YES];
    [self armFloatingStowTimer];
}

- (void)showFullscreenControls:(BOOL)visible
{
    const BOOL changed = _showFloatingControls != visible;
    _showFloatingControls = visible;
    if (changed) [self closeControlCenter];
    if (!visible) {
        [self cancelFloatingStowTimer];
        _floatingStowed = NO;
        [[self floatingButton] resetInteraction];
        if (_floatingPanel.parentWindow == _window) [_window removeChildWindow:_floatingPanel];
        [_floatingPanel orderOut:nil];
        return;
    }
    if (!_floatingPanel) {
        _floatingPanel = [[AuroraFloatingPanel alloc] initWithContentRect:NSMakeRect(0, 0, FloatingButtonSize, FloatingButtonSize)
            styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel
              backing:NSBackingStoreBuffered defer:NO];
        _floatingPanel.opaque = NO;
        _floatingPanel.backgroundColor = NSColor.clearColor;
        _floatingPanel.collectionBehavior = NSWindowCollectionBehaviorFullScreenAuxiliary |
                                              NSWindowCollectionBehaviorIgnoresCycle;
        _floatingPanel.hasShadow = YES;
        _floatingPanel.hidesOnDeactivate = YES;
        _floatingPanel.becomesKeyOnlyIfNeeded = YES;
        _floatingPanel.releasedWhenClosed = NO;
        auto* button = [[AuroraFloatingControlsButton alloc] initWithLabel:@"控制中心"
            symbol:ControlCenterSymbol target:self action:@selector(showControls:) warning:NO];
        [button showLabel:NO];
        button.frame = NSMakeRect(0, 0, FloatingButtonSize, FloatingButtonSize);
        _floatingPanel.contentView = button;
        [button release];
    }
    [self positionFullscreenControls];
    if (_floatingPanel.parentWindow != _window) [_window addChildWindow:_floatingPanel ordered:NSWindowAbove];
    if (changed) [self armFloatingStowTimer];
}

- (void)windowResized:(NSNotification*)notification
{
    if ([self fullscreenTransitioning]) return;
    if (_floatingPanel.parentWindow == _window) [self positionFullscreenControls];
    if (_appearanceEditor) [self positionControlCenter];
    else if (_controlCenter.visible && _nativeFullscreen && [self updateQtControlCenterLimits])
        [self positionControlCenter];
    else if (_controlCenter.visible) [self closeControlCenter];
    if (!_nativeFullscreen && !(_window.styleMask & NSWindowStyleMaskFullScreen))
        [self resizeItems];
}

- (void)clearVideoAspectConstraint
{
    if (!NSEqualSizes(_window.contentAspectRatio, NSZeroSize)) {
        // Assigning a zero aspect ratio after a real ratio can produce a NaN
        // window height when AppKit restores the frame on fullscreen exit.
        _window.contentResizeIncrements = NSMakeSize(1, 1);
    }
}

- (void)setVideoWidth:(int)width height:(int)height fullscreen:(BOOL)fullscreen
{
    _encodedWidth = width;
    _encodedHeight = height;
    Q_UNUSED(fullscreen);
    if (![self fullscreenTransitioning]) [self clearVideoAspectConstraint];
}

- (BOOL)fullscreenTransitioning
{
    return _nativeFullscreenTransition || _sdlFullscreenRequest;
}

- (void)detachFullscreenChrome
{
    [self closeControlCenter];
    [self closeConnectionDetails];
    [self showFullscreenControls:NO];
    [self hideQtTitleBar];
    [_qtTitleHost removeFromSuperviewWithoutNeedingDisplay];
    _display.hidden = YES;
}

- (void)beginFullscreenRequest
{
    if (!_nativeFullscreen && !(_window.styleMask & NSWindowStyleMaskFullScreen) &&
        NSIsEmptyRect(_windowedFrameBeforeFullscreen))
        _windowedFrameBeforeFullscreen = _window.frame;
    _sdlFullscreenRequest = YES;
    [self detachFullscreenChrome];
    [self clearVideoAspectConstraint];
}

- (void)finishFullscreenRequest:(BOOL)accepted
{
    _sdlFullscreenRequest = NO;
    if (!accepted)
        _nativeFullscreenTransition = NO;
    sendAction(streamWindowId, AuroraToolbarAction::SyncFullscreenChrome);
}

- (void)windowWillEnterFullscreen:(NSNotification*)notification
{
    if (NSIsEmptyRect(_windowedFrameBeforeFullscreen))
        _windowedFrameBeforeFullscreen = _window.frame;
    _nativeFullscreenTransition = YES;
    [self detachFullscreenChrome];
    [self clearVideoAspectConstraint];
}

- (void)windowDidEnterFullscreen:(NSNotification*)notification
{
    _nativeFullscreenTransition = NO;
    sendAction(streamWindowId, AuroraToolbarAction::SyncFullscreenChrome);
}

- (void)windowWillExitFullscreen:(NSNotification*)notification
{
    _nativeFullscreenTransition = YES;
    [self detachFullscreenChrome];
}

- (void)windowDidExitFullscreen:(NSNotification*)notification
{
    _nativeFullscreenTransition = NO;
    sendAction(streamWindowId, AuroraToolbarAction::SyncFullscreenChrome);
}

- (BOOL)floatingBallEnabled
{
    const auto setting = _companionState.value(QStringLiteral("fullScreenFloatingBall"));
    return !setting.isValid() || setting.toBool();
}

- (void)syncFullscreenChrome
{
    // SDL may dispatch Cocoa notifications inside its fullscreen call.
    // Apply layout on the session loop once both transitions have returned.
    if ([self fullscreenTransitioning]) return;
    auto* sdl = SDL_GetWindowFromID(streamWindowId);
    if (!sdl) return;
    _nativeFullscreen = (_window.styleMask & NSWindowStyleMaskFullScreen) ||
                        (SDL_GetWindowFlags(sdl) & SDL_WINDOW_FULLSCREEN);
    [self clearVideoAspectConstraint];
    if (_nativeFullscreen) {
        [self prepareQtTitleBar];
        _qtTitleSpacer.hidden = YES;
        if (_window.toolbar.visible) _window.toolbar.visible = NO;
        if (!_titlePanel.parentWindow) [self hideQtTitleBar];
        [self showFullscreenControls:[self floatingBallEnabled]];
    } else {
        if (_titlePanel.parentWindow) [self hideQtTitleBar];
        _qtTitleSpacer.hidden = NO;
        [self showFullscreenControls:NO];
        [self showIfWindowed];
        if (!NSIsEmptyRect(_windowedFrameBeforeFullscreen)) {
            // AppKit can restore the fullscreen content size before the
            // native toolbar is shown, adding its height to the old frame.
            // Restore the frame only after windowed chrome has been laid out.
            const auto frame = _windowedFrameBeforeFullscreen;
            _windowedFrameBeforeFullscreen = NSZeroRect;
            for (NSScreen* screen in NSScreen.screens) {
                if (NSIntersectsRect(screen.visibleFrame, frame)) {
                    if (!NSEqualRects(_window.frame, frame))
                        [_window setFrame:frame display:NO];
                    [self showIfWindowed];
                    break;
                }
            }
        }
    }
}

- (NSArray<NSToolbarItemIdentifier>*)toolbarAllowedItemIdentifiers:(NSToolbar*)toolbar
{
    return _qtTitle ? @[] : @[ContextItem, NSToolbarFlexibleSpaceItemIdentifier, ActionsItem];
}

- (NSArray<NSToolbarItemIdentifier>*)toolbarDefaultItemIdentifiers:(NSToolbar*)toolbar
{
    return [self toolbarAllowedItemIdentifiers:toolbar];
}

- (NSToolbarItem*)toolbar:(NSToolbar*)toolbar itemForItemIdentifier:(NSToolbarItemIdentifier)identifier
          willBeInsertedIntoToolbar:(BOOL)willInsert
{
    const BOOL isContext = [identifier isEqualToString:ContextItem];
    if (!isContext && ![identifier isEqualToString:ActionsItem]) return nil;
    NSToolbarItem* item = [[[NSToolbarItem alloc] initWithItemIdentifier:identifier] autorelease];
    item.label = isContext ? @"连接" : @"会话操作";
    item.view = isContext ? _context : _actions;
    item.autovalidates = NO;
    item.visibilityPriority = NSToolbarItemVisibilityPriorityHigh;
    return item;
}

- (void)updateConnectionQuality:(BOOL)poor
{
    if (_qtTitle) _qtTitle->rootObject()->setProperty("networkPoor", poor == YES);
    _dot->poor = poor;
    _dot.needsDisplay = YES;
    NSString* text = poor ? @"网络较差" : @"已连接";
    _statusText.stringValue = text;
    _statusText.textColor = rgb(poor ? 0x946317 : 0x52647b);
    [_status setAccessibilityLabel:[text stringByAppendingString:@"，查看连接详情"]];
    [self resizeItems];
}

- (void)sendButtonAction:(NSButton*)sender
{
    const auto action = static_cast<AuroraToolbarAction>(sender.tag);
    if (_connectionWindow) sendAction(streamWindowId, action);
    else [self dispatchControlAction:action];
}

- (void)setCompanionState:(const QVariantMap&)state
{
    _companionState = state;
    if (_nativeFullscreen && ![self fullscreenTransitioning])
        [self showFullscreenControls:[self floatingBallEnabled]];
    [self publishControlCenterState];
}

- (void)publishControlCenterState
{
    if (!_transport || !_qtControls || !_qtControls->rootObject()) return;
    const auto& core = _transport->core;
    const auto& bitrate = core.bitrate();
    QVariantMap bitrateSettings;
    bitrate.addSettings(bitrateSettings);
    const int liveLimit = bitrateSettings.value(QStringLiteral("liveBitrateMaximum")).toInt();
    const bool canReconfigure = [self canRequestPlaybackReconfiguration];
    const bool active = !_disconnectRequested && _transport->context().activePlayback;
    const bool settingsPending = active && (!_pendingPreferences.isEmpty() || _transport->context().videoSettingsPending);
    const QVariantMap state{
        {QStringLiteral("companion"), _companionState},
        {QStringLiteral("adaptiveKbps"), bitrate.temporaryRate() ? bitrateSettings.value("effectiveBitrateKbps").toInt() : 0},
        {QStringLiteral("preferences"), _transport->preferences().toVariantMap()},
        {QStringLiteral("pendingPreferences"), active ? _pendingPreferences : QVariantMap{}},
        {QStringLiteral("videoSettingsPending"), settingsPending},
        {QStringLiteral("bitratePending"), active && _pendingPreferences.contains(QStringLiteral("bitrate"))},
        {QStringLiteral("settingsWritable"), active && _hasPreferences && !settingsPending},
        {QStringLiteral("inputWritable"), active && _hasPreferences},
        {QStringLiteral("canReleaseMouse"), active},
        {QStringLiteral("bitrateWritable"), active && !bitrate.busy() && !settingsPending &&
            (liveLimit > 0 || (canReconfigure && _hasPreferences && bitrate.statusChecked()))},
        {QStringLiteral("bitrateMaximum"), AuroraBitrate::MaxKbps},
        {QStringLiteral("canReconfigure"), canReconfigure},
        {QStringLiteral("liveVideoBitrateLimit"), liveLimit},
        {QStringLiteral("videoSettingsMessage"), _reconfigurationMessage},
        {QStringLiteral("videoSettingsErrorKey"), _reconfigurationErrorKey},
        {QStringLiteral("bitrateError"), _reconfigurationErrorKey == QLatin1String("bitrate") ? _reconfigurationMessage : QString()},
        {QStringLiteral("sessionSafety"), core.safety().state()},
        {QStringLiteral("audioGain"), core.safety().audioGain()},
        {QStringLiteral("privacyScreen"), core.privacy().state()},
        {QStringLiteral("privacyScreenMessage"), core.privacy().message()},
        {QStringLiteral("privacyAppearanceAvailable"), core.privacy().canEditAppearance()},
    };
    _qtControls->rootObject()->setProperty("controlState", state);
}

- (void)resizeQtControlCenter
{
    if (!_qtControls || !_qtControls->rootObject() || !_controlCenter || _appearanceEditor) return;
    auto* menu = _qtControls->rootObject();
    const NSSize size = NSMakeSize(menu->width(), menu->height());
    if (size.width <= 0 || size.height <= 0) return;
    auto* view = reinterpret_cast<NSView*>(_qtControls->winId());
    if (!view || view.superview != _controlCenter.contentView) return;
    const QSize viewSize(qRound(size.width), qRound(size.height));
    if (_qtControls->size() != viewSize) _qtControls->resize(viewSize);
    if (!NSEqualSizes(_controlCenter.contentView.bounds.size, size))
        [_controlCenter setContentSize:size];
    view.frame = _controlCenter.contentView.bounds;
    if (_controlCenter.visible) [self positionControlCenter];
}

- (BOOL)updateQtControlCenterLimits
{
    const NSRect bounds = [self controlCenterBounds];
    const CGFloat widthLimit = std::min(CGFloat(344), std::max(CGFloat(220), NSWidth(_window.contentView.bounds) - 16));
    const CGFloat available = NSHeight(bounds) - 8;
    if (NSWidth(bounds) <= 16 || available <= 0) return NO;
    auto* menu = _qtControls->rootObject();
    menu->setProperty("widthLimit", qRound(std::min(widthLimit, NSWidth(bounds) - 16)));
    menu->setProperty("heightLimit", qRound(std::min(CGFloat(520), available)));
    return YES;
}

- (BOOL)renderQtControlCenter
{
    if ([self fullscreenTransitioning] || QGuiApplication::platformName() != QStringLiteral("cocoa")) return NO;
    if (!_qtControls) {
        _qtControls = new AuroraMacControlsView(auroraMacSessionQml(QStringLiteral("MacStreamControls.qml")));
        if (_qtControls->status() != QQuickView::Ready || !_qtControls->rootObject()) {
            delete _qtControls;
            _qtControls = nullptr;
            qWarning("Aurora Qt control center could not be loaded.");
            return NO;
        }
        _qtControls->onOpenPage = [self](int page) { [self activateControlPage:page]; };
        _qtControls->onClose = [self] { [self closeControlsAndRestoreFocus]; };
        _qtControls->onResize = [self] { [self resizeQtControlCenter]; };
        _qtControls->onToggleFullscreen = [self] { [self dispatchControlAction:AuroraToolbarAction::ToggleFullscreen]; };
        _qtControls->onDisconnect = [self] { [self dispatchControlAction:AuroraToolbarAction::Disconnect]; };
        _qtControls->onShowConnectionDetails = [self] { [self showConnectionDetails:_controlAnchor]; };
        _qtControls->onSetting = [self](const QString& key, const QString& value) { [self requestControlSetting:key value:value]; };
        _qtControls->onBitrate = [self](int value) { [self requestControlBitrate:value]; };
        _qtControls->onAudioGain = [self](int value) { _transport->core.safety().requestAudioGain(value); };
        _qtControls->onSafety = [self](const QString& key, bool enabled) { [self requestSessionSafety:key enabled:enabled]; };
        _qtControls->onPrivacy = [self](const QString& mode) { _transport->core.privacy().setMode(mode); };
        _qtControls->onManageUnlockPassword = [self] {
            [self closeControlsAndRestoreFocus];
            std::puts(Aurora::StreamSession::ManageUnlockPassword);
            std::fflush(stdout);
        };
        _qtControls->onPrivacyAppearance = [self] { [self openPrivacyAppearance:nil]; };
        _qtControls->onReleaseMouse = [self] { [self dispatchControlAction:AuroraToolbarAction::ReleaseMouse]; };
    }

    auto* root = _controlCenter.contentView;
    if (![self updateQtControlCenterLimits]) return NO;
    auto* menu = _qtControls->rootObject();
    menu->setProperty("fullScreen", _nativeFullscreen == YES);
    [self publishControlCenterState];
    _qtControls->showPage(_controlPage);
    QMetaObject::invokeMethod(menu, "layoutNativeHome");
    const NSSize size = NSMakeSize(menu->width(), menu->height());
    if (size.width <= 0 || size.height <= 0) return NO;

    auto* view = reinterpret_cast<NSView*>(_qtControls->winId());
    if (!view) return NO;
    [root addSubview:view];
    [self resizeQtControlCenter];
    _qtControls->show();
    _controlCenter.initialFirstResponder = view;
    qtControlsVisible = true;
    if (_controlCenter.visible) {
        [self positionControlCenter];
        [_controlCenter makeFirstResponder:view];
    }
    _qtControls->focusInitial(_controlCenter.keyboardNavigation);
    return YES;
}

- (BOOL)renderControlCenter
{
    if (!_controlCenter || _appearanceEditor) return NO;
    NSView* root = _controlCenter.contentView;
    [_controlCenter makeFirstResponder:nil];
    _controlCenter.initialFirstResponder = nil;
    if (_qtControls && _qtControls->isVisible()) {
        qtControlsVisible = false;
        _qtControls->hide();
    }
    root.subviews = @[];
    return [self renderQtControlCenter];
}

- (void)activateControlPage:(NSInteger)page
{
    _controlPage = page;
    [self publishControlCenterState];
}

- (void)dispatchControlAction:(AuroraToolbarAction)action
{
    [self closeControlCenter];
    if (action == AuroraToolbarAction::Disconnect && _transport) {
        [self cancelControlSettings];
        _transport->finishSession();
    } else {
        sendAction(streamWindowId, action);
    }
}

- (NSRect)controlAnchorBounds
{
    if (_qtTitle && _controlAnchor == _qtTitleHost.quickView)
        return cocoaAnchor(_controlAnchor, _qtTitle->controlsRect());
    return _controlAnchor.bounds;
}

- (NSRect)controlCenterBounds
{
    if (_titlePanel.parentWindow && _controlAnchor == _qtTitleHost.quickView) {
        NSRect bounds = [self fullscreenVideoBounds];
        bounds.size.height = std::max(CGFloat(0), NSMinY(_titlePanel.frame) - NSMinY(bounds));
        return bounds;
    }
    if (_showFloatingControls && _controlAnchor && _controlAnchor == _floatingPanel.contentView) {
        const NSRect video = [self fullscreenVideoBounds];
        const NSRect orb = [self floatingOrbFrameInVideo:video stowed:NO];
        NSRect bounds = video;
        switch (_floatingDock.edge) {
        case AuroraFloatingEdge::Left:
            bounds.origin.x = NSMaxX(orb) + FloatingControlGap;
            bounds.size.width = std::max(CGFloat(0), NSMaxX(video) - NSMinX(bounds));
            break;
        case AuroraFloatingEdge::Right:
            bounds.size.width = std::max(CGFloat(0), NSMinX(orb) - FloatingControlGap - NSMinX(bounds));
            break;
        case AuroraFloatingEdge::Top:
            bounds.size.height = std::max(CGFloat(0), NSMinY(orb) - FloatingControlGap - NSMinY(bounds));
            break;
        case AuroraFloatingEdge::Bottom:
            bounds.origin.y = NSMaxY(orb) + FloatingControlGap;
            bounds.size.height = std::max(CGFloat(0), NSMaxY(video) - NSMinY(bounds));
            break;
        }
        return bounds;
    }
    const NSRect content = [_window convertRectToScreen:_window.contentLayoutRect];
    NSScreen* screen = _window.screen ?: NSScreen.mainScreen;
    return NSIntersectionRect(content, _nativeFullscreen ? screen.frame : screen.visibleFrame);
}

- (void)positionControlCenter
{
    if (_appearanceEditor) {
        NSView* content = _window.contentView;
        const NSRect playback = [_window convertRectToScreen:[content convertRect:content.bounds toView:nil]];
        NSScreen* screen = _window.screen ?: NSScreen.mainScreen;
        const NSRect usable = NSIntersectionRect(playback, _nativeFullscreen ? screen.frame : screen.visibleFrame);
        const CGFloat width = std::clamp(NSWidth(usable) - 24, CGFloat(1), CGFloat(686));
        const CGFloat height = std::clamp(NSHeight(usable) - 24, CGFloat(1), CGFloat(520));
        [_controlCenter setContentSize:NSMakeSize(width, height)];
        [_controlCenter setFrameOrigin:NSMakePoint(NSMidX(usable) - width / 2, NSMidY(usable) - height / 2)];
        _appearanceEditor->resize(qRound(width), qRound(height));
        return;
    }
    if (!_controlAnchor.window) return;
    const NSSize size = _controlCenter.frame.size;
    if (_controlAnchor == _floatingPanel.contentView) {
        const NSRect video = [self fullscreenVideoBounds];
        const NSRect orb = [self floatingOrbFrameInVideo:video stowed:NO];
        const auto origin = floatingControlCenterOrigin(floatingRect(video), floatingRect(orb), _floatingDock,
                                                        {size.width, size.height}, FloatingControlGap);
        [_controlCenter setFrameOrigin:NSMakePoint(origin.x, origin.y)];
        return;
    }
    const NSRect bounds = [self controlCenterBounds];
    const CGFloat x = NSMaxX(bounds) - size.width - 8;
    const CGFloat y = NSMaxY(bounds) - size.height;
    [_controlCenter setFrameOrigin:NSMakePoint(x, y)];
}

- (void)closeControlCenter
{
    [self endPrivacyAppearance];
    if (_controlMonitor) [NSEvent removeMonitor:_controlMonitor];
    _controlMonitor = nil;
    if (_controlCenter.parentWindow == _window) [_window removeChildWindow:_controlCenter];
    _controlCenter.keyboardNavigation = NO;
    [_controlCenter makeFirstResponder:nil];
    if (_qtControls && _qtControls->isVisible()) {
        qtControlsVisible = false;
        _qtControls->hide();
    }
    [_controlCenter orderOut:nil];
    if (_qtTitle && _controlAnchor == _qtTitleHost.quickView) {
        _qtTitle->setSelectedPanel({});
    } else {
        [(AuroraToolbarButton*)_controlAnchor markMenuOpen:NO];
    }
    _controlAnchor = nil;
    if (_showFloatingControls && ![self pointerOverFloatingOrb]) [self armFloatingStowTimer];
}

- (void)dismissControlCenter:(NSNotification*)notification
{
    if ([notification.name isEqualToString:NSWindowWillCloseNotification]) {
        [self cancelControlSettings];
        [self showFullscreenControls:NO];
    }
    if ([notification.name isEqualToString:NSApplicationDidResignActiveNotification] && _showFloatingControls) {
        auto* button = [self floatingButton];
        const BOOL wasDragging = [button dragging];
        [button resetInteraction];
        if (wasDragging) [self snapFloatingOrbToEdge];
    }
    [self closeControlCenter];
}

- (void)closeControlsAndRestoreFocus
{
    auto* anchor = _controlAnchor;
    [self closeControlCenter];
    [_window makeKeyWindow];
    if ([anchor.window makeFirstResponder:anchor]) {
        if (anchor.window == _floatingPanel) [_floatingPanel makeKeyWindow];
        if (_qtTitle && anchor == _qtTitleHost.quickView)
            _qtTitle->focusControls();
        else
            [(AuroraToolbarButton*)anchor showKeyboardFocus:YES];
    }
}

- (void)showControls:(AuroraToolbarButton*)sender
{
    [self openControlsFrom:sender keyboard:isKeyboardInput(NSApp.currentEvent)];
}

- (void)openControlsFrom:(NSView*)source keyboard:(BOOL)keyboard
{
    if (!source.window || [self fullscreenTransitioning]) return;
    if (_controlCenter.visible) {
        [self closeControlCenter];
        return;
    }
    [self closeConnectionDetails];
    _controlAnchor = source;
    if (source == _floatingPanel.contentView) [self revealFloatingOrbAnimated:YES];
    [self refreshDisplayList];
    _controlPage = 0;
    if (!_controlCenter) {
        _controlCenter = [[AuroraControlPanel alloc] initWithContentRect:NSMakeRect(0, 0, 344, 193)
            styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:NO];
        _controlCenter.opaque = NO;
        _controlCenter.backgroundColor = NSColor.clearColor;
        _controlCenter.hasShadow = YES;
        _controlCenter.hidesOnDeactivate = YES;
        _controlCenter.releasedWhenClosed = NO;
        _controlCenter.collectionBehavior = NSWindowCollectionBehaviorFullScreenAuxiliary |
                                             NSWindowCollectionBehaviorIgnoresCycle;
        _controlCenter.appearance = [NSAppearance appearanceNamed:NSAppearanceNameAqua];
        NSView* frame = _controlCenter.contentView;
        frame.wantsLayer = YES;
        frame.layer.backgroundColor = NSColor.whiteColor.CGColor;
        frame.layer.borderColor = rgb(0xd7dfec).CGColor;
        frame.layer.borderWidth = 1;
        frame.layer.cornerRadius = 9;
        frame.layer.masksToBounds = YES;
    }
    _controlCenter.keyboardNavigation = keyboard;
    if (![self renderControlCenter]) {
        [self closeControlCenter];
        return;
    }
    sendAction(streamWindowId, AuroraToolbarAction::ReleaseMouse);
    [self positionControlCenter];
    if (_qtTitle && source == _qtTitleHost.quickView) {
        _qtTitle->setSelectedPanel(QStringLiteral("controls"));
    } else {
        [(AuroraToolbarButton*)source markMenuOpen:YES];
    }
    [_window addChildWindow:_controlCenter ordered:NSWindowAbove];
    [_controlCenter makeKeyAndOrderFront:nil];
    [_controlCenter makeFirstResponder:_controlCenter.initialFirstResponder];

    __block AuroraSessionToolbarController* controller = self;
    _controlMonitor = [NSEvent addLocalMonitorForEventsMatchingMask:
        NSEventMaskKeyDown | NSEventMaskLeftMouseDown | NSEventMaskRightMouseDown handler:^NSEvent*(NSEvent* event) {
        if (controller->_appearanceEditor) {
            if (event.window == controller->_window || event.window == controller->_floatingPanel) return nil;
            return event;
        }
        if (event.type != NSEventTypeKeyDown) {
            if (event.window == controller->_controlCenter) return event;
            NSView* trigger = controller->_controlAnchor;
            if (event.window == trigger.window &&
                NSPointInRect([trigger convertPoint:event.locationInWindow fromView:nil],
                              [controller controlAnchorBounds])) return event;
            [controller closeControlCenter];
            return event;
        }
        if (event.keyCode != 53 || event.window != controller->_controlCenter) return event;
        if (qtControlsVisible && controller->_qtControls) {
            controller->_controlCenter.keyboardNavigation = YES;
            if (!controller->_qtControls->goBack()) [controller closeControlsAndRestoreFocus];
            return nil;
        }
        if (controller->_controlPage == 0) {
            [controller closeControlsAndRestoreFocus];
        } else {
            controller->_controlCenter.keyboardNavigation = YES;
            controller->_controlPage = 0;
            [controller renderControlCenter];
        }
        return nil;
    }];
}

- (void)openPrivacyAppearance:(id)sender
{
    if (_appearanceEditor || !_controlCenter.visible || [self fullscreenTransitioning] ||
        !_transport || !_transport->core.privacy().canEditAppearance()) return;

    auto editor = std::make_unique<AuroraMacPrivacyAppearanceView>(
        auroraMacSessionQml(QStringLiteral("MacPrivacyScreensaverEditor.qml")));
    if (editor->status() != QQuickView::Ready || !editor->rootObject()) {
        qWarning("Aurora could not load the privacy screensaver editor.");
        return;
    }
    NSView* view = reinterpret_cast<NSView*>(editor->winId());
    if (!view) return;

    _appearanceEdit = std::make_shared<AppearanceEdit>();
    _appearanceEditor = editor.release();
    _appearanceEditor->onClose = [self] {
        [self endPrivacyAppearance];
        if (![self renderControlCenter]) [self closeControlsAndRestoreFocus];
    };
    _appearanceEditor->onImport = [self](int request) { [self pickPrivacyAppearance:request]; };
    _appearanceEditor->onSave = [self](int request, const QVariantMap& style) {
        [self submitPrivacyAppearance:request style:style];
    };

    sendAction(streamWindowId, AuroraToolbarAction::ReleaseMouse);
    NSView* root = _controlCenter.contentView;
    [_controlCenter makeFirstResponder:nil];
    _controlCenter.initialFirstResponder = nil;
    if (_qtControls) _qtControls->hide();
    qtControlsVisible = false;
    root.subviews = @[];
    root.layer.cornerRadius = 13;
    view.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [root addSubview:view];
    [self positionControlCenter];
    view.frame = root.bounds;
    _appearanceEditor->show();
    qtAppearanceVisible = true;
    [_controlCenter makeFirstResponder:view];

    const bool storage = _appearanceEdit->files.isValid();
    _appearanceEditor->capability(false, storage ? QStringLiteral("读取被控设备的已保存样式…")
                                                : QStringLiteral("无法创建本地屏保预览。"));
    _appearanceEditor->begin(QString::fromNSString(_device.stringValue), AuroraMacPrivacyAppearanceView::defaultStyle());
    _appearanceEditor->rootObject()->setProperty("screensaverActive", privacy->state == AuroraPrivacyState::On);
    if (storage) {
        _transport->appearanceStorage = _appearanceEdit;
        [self requestAppearance:QStringLiteral("read") request:0 file:QString()];
    }
}

- (void)endPrivacyAppearance
{
    if (!_appearanceEditor) return;
    const auto edit = std::move(_appearanceEdit);
    edit->live = false;
    qtAppearanceVisible = false;
    if (_appearancePicker) {
        NSOpenPanel* picker = _appearancePicker;
        _appearancePicker = nil;
        [picker cancel:nil];
        [picker orderOut:nil];
        [picker release];
    }
    auto* editor = _appearanceEditor;
    _appearanceEditor = nullptr;
    _appearanceSaveRequest = 0;
    _transport->core.privacy().cancelAppearance();
    _transport->appearanceStorage.reset();
    [_controlCenter makeFirstResponder:nil];
    QObject::disconnect(editor->rootObject(), nullptr, editor, nullptr);
    editor->end();
    editor->hide();
    auto* view = reinterpret_cast<NSView*>(editor->winId());
    [view removeFromSuperview];
    editor->deleteLater();
    _controlCenter.contentView.layer.cornerRadius = 9;
}

- (void)pickPrivacyAppearance:(int)request
{
    if (!_appearanceEditor || _appearancePicker) return;
    _appearancePicker = [[NSOpenPanel openPanel] retain];
    _appearancePicker.canChooseDirectories = NO;
    _appearancePicker.canChooseFiles = YES;
    _appearancePicker.allowsMultipleSelection = NO;
    _appearancePicker.allowedFileTypes = @[@"jpg", @"jpeg", @"png", @"webp"];

    const auto edit = _appearanceEdit;
    const std::weak_ptr<AuroraSessionPrivacy> identity(privacy);
    const auto windowId = streamWindowId;
    [_appearancePicker beginSheetModalForWindow:_controlCenter completionHandler:^(NSModalResponse response) {
        if (!edit->live) return;
        const auto session = identity.lock();
        auto* toolbar = auroraToolbar(nativeWindow(SDL_GetWindowFromID(windowId)));
        if (!session || !session->live || !toolbar || toolbar->privacy != session ||
            toolbar->_appearanceEdit != edit) return;

        auto* picker = toolbar->_appearancePicker;
        toolbar->_appearancePicker = nil;
        NSURL* selected = response == NSModalResponseOK ? picker.URL : nil;
        const bool local = selected.isFileURL;
        const auto input = local ? QString::fromNSString(selected.path) : QString();
        const auto name = local ? QString::fromNSString(selected.lastPathComponent) : QString();
        [picker release];
        if (input.isEmpty()) {
            toolbar->_appearanceEditor->finishImport(request, response == NSModalResponseOK
                ? QStringLiteral("无法读取所选图片，请重新选择。") : QString());
            return;
        }

        const auto id = QStringLiteral("mac-import-%1").arg(request);
        const auto file = edit->files.filePath(id + QStringLiteral(".png"));
        QThreadPool::globalInstance()->start([edit, identity, windowId, request, input, name, id, file] {
            const auto session = identity.lock();
            if (!session || !session->live || !edit->live) return;
            const QFileInfo source(input);
            const auto png = source.isFile() ? AuroraPrivacyArtwork::prepare(input) : QByteArray();
            const bool prepared = edit->live && writeAppearanceImage(file, png);
            onCocoaMainThread([edit, identity, windowId, request, name, id, file, prepared] {
                const auto current = identity.lock();
                if (!current || !current->live || !edit->live) return;
                auto* owner = auroraToolbar(nativeWindow(SDL_GetWindowFromID(windowId)));
                if (!owner || owner->privacy != current || owner->_appearanceEdit != edit) return;
                if (prepared) {
                    owner->_appearanceEditor->imported(request, AuroraMacPrivacyAppearanceView::customStyle(id, name, file));
                } else {
                    owner->_appearanceEditor->finishImport(request, QStringLiteral("无法预览这张图片，请重新选择。"));
                }
            });
        });
    }];
}

- (void)submitPrivacyAppearance:(int)request style:(const QVariantMap&)style
{
    if (!_appearanceEditor || !privacy || !privacy->live) return;
    const auto kind = style.value(QStringLiteral("kind")).toString();
    const auto id = style.value(QStringLiteral("id")).toString();
    if (kind == QStringLiteral("default") && id == QStringLiteral("default")) {
        [self requestAppearance:QStringLiteral("reset") request:request file:QString()];
        return;
    }
    QString file;
    if (kind == QStringLiteral("preset")) {
        file = _appearanceEditor->presetFile(id);
    } else if (kind == QStringLiteral("custom")) {
        static const QRegularExpression imported(QStringLiteral(R"(\Amac-import-[1-9][0-9]{0,9}\z)"));
        if (imported.match(id).hasMatch()) {
            const auto candidate = _appearanceEdit->files.filePath(id + QStringLiteral(".png"));
            if (style.value(QStringLiteral("previewUrl")).toUrl() == QUrl::fromLocalFile(candidate))
                file = candidate;
        }
    }
    if (file.isEmpty() || !QFileInfo(file).isFile()) {
        _appearanceEditor->finishSave(request, QStringLiteral("failed"), QStringLiteral("找不到所选图片，请重新选择。"));
        return;
    }
    [self requestAppearance:QStringLiteral("save") request:request file:file];
}

- (void)requestAppearance:(const QString&)action request:(int)request file:(const QString&)file
{
    _appearanceSaveRequest = request;
    const auto image = file.isEmpty() ? QUrl() : QUrl::fromLocalFile(file);
    if (_transport->core.privacy().requestAppearance(action, image)) return;
    _appearanceSaveRequest = 0;
    const auto message = QStringLiteral("当前无法读取或保存屏保样式，请重试。");
    if (request)
        _appearanceEditor->finishSave(request, QStringLiteral("failed"), message);
    else
        _appearanceEditor->capability(false, message);
}

- (void)updatePrivacyAppearance
{
    if (!_appearanceEditor) return;
    const auto appearance = _transport->core.privacy().appearance();
    const auto state = appearance.value(QStringLiteral("state")).toString();
    if (state.isEmpty() || state == QLatin1String("loading") || state == QLatin1String("saving")) return;
    const auto message = appearance.value(QStringLiteral("message")).toString();
    if (const int request = std::exchange(_appearanceSaveRequest, 0)) {
        _appearanceEditor->finishSave(request, state == QLatin1String("unsupported") ? QStringLiteral("failed") : state, message);
        if (state == QLatin1String("unsupported")) _appearanceEditor->capability(false, message);
    } else if (state == QLatin1String("ready")) {
        auto style = AuroraMacPrivacyAppearanceView::defaultStyle();
        const auto image = appearance.value(QStringLiteral("image")).toString();
        if (!image.isEmpty()) {
            const auto digest = QCryptographicHash::hash(image.toLatin1(), QCryptographicHash::Sha256).toHex();
            style = {{QStringLiteral("id"), QStringLiteral("remote-") + QString::fromLatin1(digest)},
                     {QStringLiteral("name"), QStringLiteral("已保存样式")},
                     {QStringLiteral("kind"), QStringLiteral("custom")},
                     {QStringLiteral("previewUrl"), image}};
        }
        _appearanceEditor->begin(QString::fromNSString(_device.stringValue), style);
        _appearanceEditor->capability(true, {});
    } else {
        _appearanceEditor->capability(false, message);
    }
}

- (void)saveControlValue:(NSString*)value forKey:(NSString*)key
{
    if (!key || !value || !_transport || _disconnectRequested || !_transport->context().activePlayback) return;
    const auto name = QString::fromNSString(key);
    const auto setting = QString::fromNSString(value);
    if (_transport->preferences().value(name).toString() != setting) {
        _transport->savePreference(name, setting);
        if (_hasPreferences) {
            std::fprintf(stdout, "aurora-stream-setting/1\t%s\t%s\n", key.UTF8String, value.UTF8String);
            std::fflush(stdout);
        }
    }
    [self publishControlCenterState];
}

- (void)requestControlSetting:(const QString&)key value:(const QString&)value
{
    if (!_hasPreferences || !_transport || _disconnectRequested || !_transport->context().activePlayback) return;
    if (key == QLatin1String("auto-unlock") || key == QLatin1String("clipboard-sync") ||
        key == QLatin1String("fullscreen-floating-ball") || key == QLatin1String("fullscreen-top-bar-reveal") ||
        key == QLatin1String("adaptive-bitrate")) {
        if (value == QLatin1String("on") || value == QLatin1String("off")) {
            std::fprintf(stdout, "aurora-stream-setting/1\t%s\t%s\n", qPrintable(key), qPrintable(value));
            std::fflush(stdout);
        }
    } else if (key == QLatin1String("mouse-buttons-swap") || key == QLatin1String("reverse-scroll-direction")) {
        if (value == QLatin1String("on") || value == QLatin1String("off")) {
            sendAction(streamWindowId, key == QLatin1String("mouse-buttons-swap") ? AuroraToolbarAction::SwapMouseButtons :
                       AuroraToolbarAction::ReverseScrollDirection, value == QLatin1String("on"));
        }
    } else if (playbackReconfigurationKey(key.toUtf8()) && _transport->preferences().value(key).toString() != value) {
        [self requestPlaybackReconfiguration:value forKey:key];
    }
}

- (BOOL)canRequestPlaybackReconfiguration
{
    return !_disconnectRequested && privacy && privacy->live && privacy->target.isValid() && !privacy->safetyEnding &&
           qEnvironmentVariableIntValue(Aurora::StreamSession::SwitchChannel) == 1;
}

- (BOOL)beginControlSetting:(const QString&)key value:(const QString&)value
{
    if (!_transport || _disconnectRequested || !_transport->context().activePlayback ||
        !_pendingPreferences.isEmpty() || _transport->context().videoSettingsPending) return NO;
    _reconfigurationMessage.clear();
    _reconfigurationErrorKey.clear();
    _pendingPreferences.insert(key, value);
    [self publishControlCenterState];
    return YES;
}

- (void)finishControlSetting:(const QString&)error
{
    if (_pendingPreferences.isEmpty() || _disconnectRequested || !_transport->context().activePlayback) return;
    const auto key = _pendingPreferences.firstKey();
    const auto value = _pendingPreferences.take(key).toString();
    _reconfigurationMessage = error;
    if (error.isEmpty()) {
        [self saveControlValue:value.toNSString() forKey:key.toNSString()];
    } else {
        _reconfigurationErrorKey = key;
        [self publishControlCenterState];
    }
}

- (void)cancelControlSettings
{
    if (_disconnectRequested) return;
    _disconnectRequested = true;
    _pendingPreferences.clear();
    _reconfigurationMessage.clear();
    _reconfigurationErrorKey.clear();
    _formatRecoveryRequested = false;
    if (_transport) {
        _transport->core.bitrate().reset();
        _transport->videoFormatPending = false;
        _transport->reconnecting = false;
    }
    [self publishControlCenterState];
}

- (void)requestPlaybackReconfiguration:(const QString&)value forKey:(const QString&)key
{
    if (![self beginControlSetting:key value:value]) return;
    if (key == QLatin1String("resolution") || key == QLatin1String("fps")) {
        if (![self tryVideoFormat:value forKey:key])
            [self finishControlSetting:QStringLiteral("当前会话无法调整画面，已保留原设置。")];
        return;
    }
    [self requestPlaybackReconnect:value forKey:key];
}

- (BOOL)tryVideoFormat:(const QString&)value forKey:(const QString&)key
{
    if (key != QLatin1String("resolution") && key != QLatin1String("fps"))
        return NO;
    auto& display = _transport->core.display();
    const auto current = _transport->preferences().toVariantMap();
    auto requested = current;
    requested.insert(key, value);
    const auto plan = display.planVideoFormat(current, requested, QSize(_encodedWidth, _encodedHeight));
    if (!plan) return NO;
    if (!_transport->core.privacy().allowsDisplayChanges() || _transport->core.bitrate().changing()) {
        [self finishControlSetting:QStringLiteral("请等待当前会话操作完成")];
        return YES;
    }
    const auto state = display.state();
    if (state.value(QStringLiteral("busy")).toBool()) {
        [self finishControlSetting:QStringLiteral("请等待当前会话操作完成")];
        return YES;
    }
    if (plan->alreadyCurrent) {
        [self finishControlSetting:QString()];
        return YES;
    }
    // Same-size cadence changes need no decoder or pointer callbacks. The
    // transport still validates Pause if a refreshed inventory requires it.
    const auto active = AuroraDisplayControls::videoFormat(state);
    const bool cadence = state.value(QStringLiteral("canSetFps")).toBool() && active.valid() &&
        active.width == plan->format.width && active.height == plan->format.height;
    if (!cadence && (!_transport->canSwitchDisplays() || !privacy->prepareVideoFormat))
        return NO;
    if (!display.beginDisplaySwitch(plan->displayId, plan->format)) return NO;
    _transport->videoFormatPending = true;
    [self syncControlState];
    return YES;
}

- (BOOL)canReplacePlayback
{
    const auto& core = _transport->core;
    if (!core.allowsPlaybackReplacement() || core.bitrate().busy() || [self captureGainPending]) {
        [self finishControlSetting:QStringLiteral("请等待当前会话操作完成")];
        return NO;
    }
    return YES;
}

- (BOOL)requestPlaybackReconnect:(const QString&)value forKey:(const QString&)key
{
    if (value.isEmpty() || ![self canRequestPlaybackReconfiguration]) {
        [self finishControlSetting:QStringLiteral("当前无法安全重连，设置未更改")];
        return NO;
    }
    if (![self canReplacePlayback]) return NO;
    const auto line = playbackReconfigurationRecord(key.toUtf8(), value.toUtf8());
    if (!line.isEmpty()) {
        const auto size = static_cast<size_t>(line.size());
        _transport->reconnecting = std::fwrite(line.constData(), 1, size, stdout) == size && std::fflush(stdout) == 0;
    }
    // The replacement worker receives the requested preferences when playback is relaunched.
    // Until then only a denial resolves the request in this worker.
    if (_transport->reconnecting) [self publishControlCenterState];
    else [self finishControlSetting:QStringLiteral("请求发送失败，设置未更改")];
    return _transport->reconnecting;
}

- (BOOL)restoreVideoFormat
{
    if (!_transport->videoFormatPending || _pendingPreferences.isEmpty() ||
        _disconnectRequested || !_transport->context().activePlayback) return NO;
    const auto key = _pendingPreferences.firstKey();
    _transport->videoFormatPending = false;
    _formatRecoveryRequested = [self requestPlaybackReconnect:_transport->preferences().value(key).toString() forKey:key];
    if (_formatRecoveryRequested)
        [self finishControlSetting:QStringLiteral("未能确认新画面。")];
    return _formatRecoveryRequested;
}

- (void)finishVideoFormat:(BOOL)applied fallback:(BOOL)fallback message:(const QString&)message
{
    if (!_transport->videoFormatPending || _pendingPreferences.isEmpty() ||
        _disconnectRequested || !_transport->context().activePlayback) return;
    _transport->videoFormatPending = false;
    Q_UNUSED(fallback);
    [self finishControlSetting:applied ? QString() :
        (message.isEmpty() ? QStringLiteral("被控端未确认画面设置。") : message)];
}

- (void)playbackReconfigurationDenied
{
    if (!_transport || _disconnectRequested || !_transport->context().activePlayback ||
        !std::exchange(_transport->reconnecting, false)) return;
    if (std::exchange(_formatRecoveryRequested, false)) {
        [self cancelControlSettings];
        sendAction(streamWindowId, AuroraToolbarAction::Disconnect);
        return;
    }
    using PrivacyState = Aurora::Stream::Control::PrivacyState;
    const auto mode = _transport->core.privacy().reportedState();
    if (mode == PrivacyState::On || mode == PrivacyState::DisplayOff)
        [self finishControlSetting:QStringLiteral("请关闭隐私保护后重试。")];
    else
        [self finishControlSetting:[self captureGainPending]
            ? QStringLiteral("请等待当前会话操作完成") : QStringLiteral("当前无法安全重连，设置未更改")];
}

- (void)confirmInputSetting:(AuroraToolbarAction)action enabled:(BOOL)enabled
{
    auto* key = action == AuroraToolbarAction::SwapMouseButtons ? @"mouse-buttons-swap" : @"reverse-scroll-direction";
    [self saveControlValue:enabled ? @"on" : @"off" forKey:key];
}

- (BOOL)captureGainPending
{
    return _transport && _transport->core.safety().hasPendingAudioGainWrite();
}

- (void)requestControlBitrate:(int)kbps
{
    if (!_transport || !_transport->context().controlsAvailable ||
        kbps < AuroraBitrate::MinRequestedKbps || kbps > AuroraBitrate::MaxKbps) return;
    auto& bitrate = _transport->core.bitrate();
    if (bitrate.busy()) return;
    const auto& live = bitrate.liveBitrate();
    const auto key = QStringLiteral("bitrate");
    const auto value = QString::number(kbps);
    const int saved = _transport->preferences().value(key).toString().toInt();
    if ((kbps == (live ? live->requestedKbps : saved) && !bitrate.temporaryRate()) ||
        ![self beginControlSetting:key value:value]) return;
    if (bitrate.statusChecked() && (!live || kbps > live->maxRequestedKbps)) {
        [self finishControlSetting:QStringLiteral("当前会话不支持此码率。")];
        return;
    }
    using Change = Aurora::SessionControl::BitrateSessionController::Change;
    if (bitrate.requestChange(kbps, saved) != Change::Started)
        [self finishControlSetting:QStringLiteral("暂时无法调整实时码率。")];
}

- (void)showConnectionDetails:(NSView*)anchor
{
    [self showDetailsFrom:anchor bounds:anchor.bounds];
}

- (void)showDetailsFrom:(NSView*)anchor bounds:(NSRect)bounds
{
    [self closeControlCenter];
    if (_connectionDetails.shown) {
        [self closeConnectionDetails];
        return;
    }

    if (!anchor.window || NSIsEmptyRect(bounds)) return;
    if (!_connectionDetails) {
        _connectionDetails = [[NSPopover alloc] init];
        _connectionDetails.delegate = self;
        _connectionDetails.behavior = NSPopoverBehaviorTransient;
        _connectionDetails.animates = NO;
        _connectionDetails.appearance = [NSAppearance appearanceNamed:NSAppearanceNameAqua];
        auto* content = [[[NSViewController alloc] init] autorelease];
        content.view = [[[NSView alloc] initWithFrame:NSMakeRect(0, 0, 292, 80)] autorelease];
        content.view.wantsLayer = YES;
        content.view.layer.backgroundColor = NSColor.whiteColor.CGColor;
        [content.view setAccessibilityLabel:@"连接详情"];
        _connectionDetails.contentViewController = content;
    }

    [self refreshConnectionDetails:nil];
    [_connectionDetails showRelativeToRect:bounds ofView:anchor
                              preferredEdge:NSRectEdgeMinY];
    if (_connectionDetails.shown) {
        if (_qtTitle && anchor == _qtTitleHost)
            _qtTitle->setSelectedPanel(QStringLiteral("connection"));
        _connectionRefresh = [[NSTimer timerWithTimeInterval:1 target:self
            selector:@selector(refreshConnectionDetails:) userInfo:nil repeats:YES] retain];
        [NSRunLoop.mainRunLoop addTimer:_connectionRefresh forMode:NSRunLoopCommonModes];
    }
}

- (void)refreshConnectionDetails:(NSTimer*)timer
{
    const auto details = AuroraConnectionMonitor::instance().latest();
    std::vector<std::pair<NSString*, NSString*>> rows;
    const auto path = _companionState.value(QStringLiteral("networkPath")).toString();
    if (!path.isEmpty()) rows.emplace_back(@"连接路径", path.toNSString());
    if (details.width > 0 && details.height > 0) {
        rows.emplace_back(@"画面分辨率", [NSString stringWithFormat:@"%d × %d", details.width, details.height]);
    }
    if (details.fpsHundredths > 0) rows.emplace_back(@"接收帧率", [NSString stringWithFormat:@"%.1f fps", details.fpsHundredths / 100.0]);
    if (details.videoKbps > 0) rows.emplace_back(@"接收码率", [NSString stringWithFormat:@"%.1f Mbps", details.videoKbps / 1000.0]);
    if (_transport) {
        const auto& budget = _transport->core.bitrate();
        if (budget.temporaryRate() && budget.liveBitrate())
            rows.emplace_back(@"自适应目标", [NSString stringWithFormat:@"%.1f Mbps", budget.liveBitrate()->requestedKbps / 1000.0]);
    }
    if (details.lossHundredths >= 0) rows.emplace_back(@"网络丢帧", [NSString stringWithFormat:@"%.1f%%", details.lossHundredths / 100.0]);
    if (details.codec >= 1 && details.codec <= 3) {
        NSArray<NSString*>* codecs = @[@"H.264", @"HEVC (H.265)", @"AV1"];
        rows.emplace_back(@"视频编码", codecs[details.codec - 1]);
    }
    if (details.decodeMicroseconds >= 0) rows.emplace_back(@"平均解码耗时", [NSString stringWithFormat:@"%.1f ms", details.decodeMicroseconds / 1000.0]);

    constexpr CGFloat width = 292;
    constexpr CGFloat inset = 12;
    constexpr CGFloat cardWidth = width - 2 * inset;
    constexpr CGFloat cardHeight = 68;
    constexpr CGFloat rowHeight = 24;
    constexpr CGFloat columnInset = 11;
    constexpr CGFloat rowInset = inset + columnInset;
    NSView* view = _connectionDetails.contentViewController.view;
    view.subviews = @[];
    NSFont* font = [NSFont systemFontOfSize:12];
    NSFont* numberFont = [NSFont monospacedDigitSystemFontOfSize:12 weight:NSFontWeightRegular];
    NSColor* muted = rgb(0x526176);
    NSColor* ink = rgb(0x19283f);
    auto addLabel = [](NSView* parent, NSString* text, NSRect frame, NSFont* font,
                       NSColor* color, NSTextAlignment alignment = NSTextAlignmentLeft) {
        auto* label = [NSTextField labelWithString:text];
        label.font = font;
        label.textColor = color;
        label.alignment = alignment;
        label.frame = frame;
        [parent addSubview:label];
    };
    if (details.roundTripMs <= 0 && rows.empty()) {
        _connectionDetails.contentSize = NSMakeSize(width, 2 * inset + rowHeight);
        addLabel(view, @"暂无连接参数", NSMakeRect(inset, inset + 3, cardWidth, 18), font, muted, NSTextAlignmentCenter);
        return;
    }

    const CGFloat rowsHeight = rowHeight * rows.size();
    const CGFloat cardY = inset + rowsHeight + (rows.empty() ? 0 : 8);
    _connectionDetails.contentSize = NSMakeSize(width, cardY + cardHeight + inset);
    auto* card = [[[NSView alloc] initWithFrame:NSMakeRect(inset, cardY, cardWidth, cardHeight)] autorelease];
    card.wantsLayer = YES;
    card.layer.backgroundColor = rgb(0xf3f6fb).CGColor;
    card.layer.cornerRadius = 7;
    [view addSubview:card];

    NSString* latency = details.roundTripMs > 0 ? [NSString stringWithFormat:@"%d ms", details.roundTripMs] : @"--";
    addLabel(card, @"网络延迟", NSMakeRect(columnInset, cardHeight - 10 - 18, 160, 18), font, muted);
    addLabel(card, latency, NSMakeRect(columnInset, 10, 160, 30),
             [NSFont monospacedDigitSystemFontOfSize:25 weight:NSFontWeightSemibold], ink);

    NSString* quality = details.poor ? @"网络较差" : @"良好";
    NSColor* qualityColor = rgb(details.poor ? 0xa56814 : 0x244fc5);
    const CGFloat qualityWidth = textWidth(quality, font);
    const CGFloat qualityX = cardWidth - columnInset - qualityWidth;
    addLabel(card, quality, NSMakeRect(qualityX, (cardHeight - 18) / 2, qualityWidth, 18),
             font, qualityColor, NSTextAlignmentRight);
    auto* signal = [[[NSImageView alloc] initWithFrame:NSMakeRect(qualityX - 16, (cardHeight - 12) / 2, 12, 12)] autorelease];
    signal.image = [NSImage imageWithSystemSymbolName:@"cellularbars" accessibilityDescription:nil];
    signal.contentTintColor = qualityColor;
    [signal setAccessibilityElement:NO];
    [card addSubview:signal];

    CGFloat y = inset + rowsHeight;
    for (const auto& row : rows) {
        y -= rowHeight;
        addLabel(view, row.first, NSMakeRect(rowInset, y + 3, width / 2 - rowInset, 18), font, muted);
        addLabel(view, row.second, NSMakeRect(width / 2, y + 3, width / 2 - rowInset, 18),
                 numberFont, ink, NSTextAlignmentRight);
    }
}

- (void)closeConnectionDetails
{
    [_connectionRefresh invalidate];
    [_connectionRefresh release];
    _connectionRefresh = nil;
    [_connectionDetails close];
}

- (void)popoverDidClose:(NSNotification*)notification
{
    if (_qtTitle && _qtTitle->rootObject()->property("panelKind").toString() == QStringLiteral("connection"))
        _qtTitle->setSelectedPanel({});
    [_connectionRefresh invalidate];
    [_connectionRefresh release];
    _connectionRefresh = nil;
}

- (void)showDisplaysFrom:(const QRectF&)rect
{
    if (!_transport || !_qtTitle || !_qtTitleHost.quickView || _displayMenu) return;
    [self closeControlCenter];
    [self closeConnectionDetails];
    sendAction(streamWindowId, AuroraToolbarAction::ReleaseMouse);
    [self refreshDisplayList];

    NSMenu* menu = [[[NSMenu alloc] initWithTitle:@"显示器"] autorelease];
    menu.autoenablesItems = NO;
    _displayMenu = menu;
    [self updateDisplayMenu];
    NSView* view = _qtTitleHost.quickView;
    const auto anchor = cocoaAnchor(view, rect);
    const auto edge = view.isFlipped ? NSMaxY(anchor) : NSMinY(anchor);
    [menu popUpMenuPositioningItem:nil atLocation:NSMakePoint(NSMinX(anchor), edge) inView:view];
    _displayMenu = nil;
}

- (void)updateDisplayMenu
{
    NSMenu* menu = _displayMenu;
    if (!menu) return;
    const auto displayState = [self displayState];
    const auto displays = displayState.value(QStringLiteral("displays")).toList();
    const bool busy = displayState.value(QStringLiteral("busy")).toBool();
    const bool canSelect = displayState.value(QStringLiteral("canSelect")).toBool();
    [menu removeAllItems];
    if (displays.isEmpty()) {
        NSString* status = busy ? @"正在刷新显示器列表…" : @"暂无可用显示器";
        NSMenuItem* note = [menu addItemWithTitle:status action:nullptr keyEquivalent:@""];
        note.enabled = NO;
        if (!displayState.value(QStringLiteral("canCreate")).toBool()) return;
    }
    for (const auto& value : displays) {
        const auto item = value.toMap();
        const auto id = item.value(QStringLiteral("id")).toString();
        NSMenuItem* entry = [menu addItemWithTitle:item.value(QStringLiteral("name")).toString().toNSString()
            action:@selector(selectDisplayFromMenu:) keyEquivalent:@""];
        entry.target = self;
        entry.representedObject = id.toNSString();
        const bool selected = displayState.value(QStringLiteral("activeDisplayId")).toString() == id;
        entry.state = selected ? NSControlStateValueOn : NSControlStateValueOff;
        entry.enabled = !selected && !busy && canSelect && item.value(QStringLiteral("selectable")).toBool();
        if (item.value(QStringLiteral("aspectBlocked")).toBool())
            entry.toolTip = @"显示器比例和当前串流不一致";
        if (item.value(QStringLiteral("removable")).toBool()) {
            NSMenuItem* remove = [menu addItemWithTitle:[NSString stringWithFormat:@"关闭 %@", entry.title]
                action:@selector(removeDisplayFromMenu:) keyEquivalent:@""];
            remove.target = self;
            remove.representedObject = id.toNSString();
            remove.enabled = !busy;
            remove.indentationLevel = 1;
        }
    }
    if (!displays.isEmpty() && !busy && !canSelect) {
        NSMenuItem* note = [menu addItemWithTitle:@"当前会话暂不支持切换显示器" action:nullptr keyEquivalent:@""];
        note.enabled = NO;
    }
    [menu addItem:NSMenuItem.separatorItem];
    NSMenuItem* create = [menu addItemWithTitle:@"新增虚拟显示器" action:@selector(createDisplayFromMenu:) keyEquivalent:@""];
    create.target = self;
    create.enabled = !busy && displayState.value(QStringLiteral("canCreate")).toBool();
}

- (void)selectDisplayFromMenu:(NSMenuItem*)sender
{
    [self requestDisplay:QStringLiteral("select") id:QString::fromNSString(sender.representedObject)];
}

- (void)removeDisplayFromMenu:(NSMenuItem*)sender
{
    [self requestDisplay:QStringLiteral("remove") id:QString::fromNSString(sender.representedObject)];
}

- (void)createDisplayFromMenu:(NSMenuItem*)sender
{
    (void)sender;
    [self requestDisplay:QStringLiteral("create") id:QString()];
}

- (void)configureSessionControls
{
    const auto settings = QJsonDocument::fromJson(qgetenv("AURORA_STREAM_PREFERENCES"));
    _hasPreferences = settings.isObject();
    _transport = std::make_unique<Aurora::MacSessionControlTransport>(privacy, settings.object(), onCocoaMainThread,
        [self] { return [self restoreVideoFormat] == YES; },
        [windowId = streamWindowId] { sendAction(windowId, AuroraToolbarAction::Disconnect); });
    auto& core = _transport->core;
    using namespace Aurora::SessionControl;
    const auto sync = [self] { [self syncControlState]; };
    const auto save = [self](const QString& key, const QString& value) {
        [self saveControlValue:value.toNSString() forKey:key.toNSString()];
    };
    QObject::connect(&core.privacy(), &PrivacySessionController::changed, &core, sync);
    QObject::connect(&core.privacy(), &PrivacySessionController::appearanceChanged, &core, [self] {
        [self updatePrivacyAppearance];
    });
    QObject::connect(&core.privacy(), &PrivacySessionController::preferenceChangeRequested, &core, save);
    QObject::connect(&core.display(), &DisplaySessionController::changed, &core, [self] {
        [self syncControlState];
        [self updateDisplayMenu];
    });
    QObject::connect(&core.display(), &DisplaySessionController::stopRequested, &core, [self, windowId = streamWindowId] {
        if (_disconnectRequested || !_transport->context().activePlayback) return;
        [self cancelControlSettings];
        sendAction(windowId, AuroraToolbarAction::Disconnect);
    });
    QObject::connect(&core.display(), &DisplaySessionController::formatChangeFinished, &core,
        [self](bool applied, bool fallback, const QString& message) {
            [self finishVideoFormat:applied fallback:fallback message:message];
        });
    QObject::connect(&core.safety(), &SafetySessionController::changed, &core, sync);
    QObject::connect(&core.safety(), &SafetySessionController::audioGainChanged, &core, sync);
    QObject::connect(&core.safety(), &SafetySessionController::preferenceChangeRequested, &core, save);
    QObject::connect(&core.bitrate(), &BitrateSessionController::changed, &core, [self] {
        if (_disconnectRequested || !_transport->context().activePlayback) return;
        const auto& live = _transport->core.bitrate().liveBitrate();
        // Retain the last confirmed selection even if a later status read loses live support.
        if (live && !_transport->core.bitrate().temporaryRate())
            _transport->savePreference(QStringLiteral("bitrate"), QString::number(live->requestedKbps));
        [self publishControlCenterState];
    });
    QObject::connect(&core.bitrate(), &BitrateSessionController::changeFinished, &core,
        [self](bool applied, const QString& message) {
            if (!_transport->reconnecting && _pendingPreferences.contains(QStringLiteral("bitrate")))
                [self finishControlSetting:applied ? QString() : message];
            else if (!_disconnectRequested)
                [self publishControlCenterState]; // The unsupported write may have started a status read.
        });
    QObject::connect(&core.bitrate(), &BitrateSessionController::liveChangeUnsupported, &core, [self](int) {
        if (!_disconnectRequested && _transport->context().activePlayback &&
            _pendingPreferences.contains(QStringLiteral("bitrate")))
            [self finishControlSetting:QStringLiteral("当前会话不支持调整码率。")];
    });

    // Keep the controller on the same event loop as manual requests. The
    // decoder only publishes a timestamped sample; the menu need not be open.
    auto* sampling = new QTimer(&core);
    QObject::connect(sampling, &QTimer::timeout, &core,
        [self, last = std::chrono::steady_clock::now()]() mutable {
            const auto sample = AuroraConnectionMonitor::instance().latest();
            if (sample.sampledAt <= last) return;
            last = sample.sampledAt;
            if (_disconnectRequested || !_transport || !_pendingPreferences.isEmpty() ||
                _transport->core.display().switchActive() || [self captureGainPending] ||
                std::chrono::steady_clock::now() - last > std::chrono::seconds(2)) return;
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(last.time_since_epoch()).count();
            _transport->core.bitrate().setAdaptiveEnabled(_companionState.value(QStringLiteral("adaptiveBitrateEnabled"), true).toBool());
            _transport->core.bitrate().observeNetwork(ms, {sample.fpsHundredths, sample.videoKbps,
                sample.lossHundredths, sample.decodeMicroseconds, sample.roundTripMs, sample.poor});
        });
    sampling->start(500);

    // Start the reads before the first menu opens, including in immersive fullscreen.
    core.display().discover();
    core.privacy().refresh();
    core.safety().refresh();
    core.bitrate().refresh();
    [self syncControlState];
}

- (QVariantMap)displayState
{
    if (!_transport) return {};
    auto state = _transport->core.display().state();
    if (!_transport->canSwitchDisplays()) state.insert(QStringLiteral("canSelect"), false);
    return state;
}

- (void)refreshDisplayList
{
    if (!_transport) return;
    auto& display = _transport->core.display();
    if (!display.state().value(QStringLiteral("busy")).toBool())
        display.requestDisplay(QStringLiteral("list"));
}

- (void)syncControlState
{
    if (!_transport) return;
    const auto& core = _transport->core;
    if (privacy) {
        using PrivacyState = Aurora::Stream::Control::PrivacyState;
        const auto mode = core.privacy().reportedState();
        privacy->state = mode == PrivacyState::Off ? AuroraPrivacyState::Off :
            mode == PrivacyState::On ? AuroraPrivacyState::On :
            mode == PrivacyState::DisplayOff ? AuroraPrivacyState::DisplayOff :
            mode == PrivacyState::Unsupported ? AuroraPrivacyState::Unsupported :
            mode == PrivacyState::Unavailable ? AuroraPrivacyState::Unavailable : AuroraPrivacyState::Unknown;
        privacy->displayBusy = core.display().blocksPlaybackReplacement();
    }
    if (_qtTitle) {
        const auto state = [self displayState];
        auto* chrome = _qtTitle->rootObject();
        chrome->setProperty("displaySnapshot", state);
        chrome->setProperty("displayRequestBusy", state.value(QStringLiteral("busy")));
        chrome->setProperty("switchingDisplayId", state.value(QStringLiteral("switchTarget")));
        chrome->setProperty("creatingDisplay", state.value(QStringLiteral("creating")));
        chrome->setProperty("displayActionError", state.value(QStringLiteral("message")));
        _qtTitle->setSessionSafety(core.safety().state());
    }
    [self publishControlCenterState];
}

- (int)controlsWait:(int)idleWaitMs
{
    if (!_transport || !_transport->context().streaming) return idleWaitMs;
    return _transport->core.serviceWaitMs(_transport->core.bitrate().liveLimitKbps() > 0 ?
        qMin(idleWaitMs, 500) : idleWaitMs);
}

- (void)requestDisplay:(const QString&)operation id:(const QString&)id
{
    if (!_transport || _transport->context().videoSettingsPending) return;
    _transport->core.display().requestDisplay(operation, id);
    [self syncControlState];
}

- (void)requestSessionSafety:(const QString&)option enabled:(BOOL)enabled
{
    if (_transport) _transport->core.safety().requestSafety(option, enabled);
}
- (void)dealloc
{
    [NSNotificationCenter.defaultCenter removeObserver:self];
    _showFloatingControls = NO;
    [self cancelFloatingStowTimer];
    [self restoreFullscreenButton];
    [self closeControlCenter];
    _transport.reset();
    [self hideQtTitleBar];
    [_titlePanel release];
    _titlePanel = nil;
    [self destroyQtTitleBarRemovingSpacer:NO];
    if (_qtControls) {
        auto* view = reinterpret_cast<NSView*>(_qtControls->winId());
        [view removeFromSuperview];
        delete _qtControls;
    }
    [_controlCenter release];
    _connectionDetails.delegate = nil;
    [self closeConnectionDetails];
    [_connectionDetails release];
    [self floatingButton].target = nil;
    [_floatingPanel release];
    [_display removeFromSuperviewWithoutNeedingDisplay];
    [_display release];
    [_context release];
    [_actions release];
    [super dealloc];
}
@end

static void installSessionToolbar(NSWindow* native, AuroraSessionToolbarController* controller, bool preserveWindowFrame)
{
    // AppKit owns the traffic lights and titlebar.
    const NSRect frame = native.frame;
    const NSSize contentSize = native.contentView.bounds.size;
    native.titleVisibility = NSWindowTitleHidden;
    native.titlebarSeparatorStyle = NSTitlebarSeparatorStyleNone;
    native.appearance = [NSAppearance appearanceNamed:NSAppearanceNameAqua];
    native.backgroundColor = rgb(0xedf1f8);
    native.titlebarAppearsTransparent = YES;

    [controller prepareQtTitleBar];
    native.toolbarStyle = NSWindowToolbarStyleUnifiedCompact;
    [controller resizeItems];
    auto* toolbar = [[NSToolbar alloc] initWithIdentifier:@"AuroraStreamUnifiedToolbar"];
    toolbar.displayMode = NSToolbarDisplayModeIconOnly;
    toolbar.allowsUserCustomization = NO;
    toolbar.autosavesConfiguration = NO;
    toolbar.delegate = controller;
    native.toolbar = toolbar;
    [toolbar release];
    [controller reserveQtTitleBar];

    if (preserveWindowFrame) {
        [native setFrame:frame display:NO];
    } else if (!NSEqualSizes(native.contentView.bounds.size, contentSize)) {
        [native setContentSize:contentSize];
    }
    NSSize minimum = native.contentMinSize;
    if (minimum.width < 400) {
        minimum.width = 400;
        native.contentMinSize = minimum;
    }
    [controller showIfWindowed];
}

void installAuroraConnectionToolbar(NSWindow* window, NSString* deviceName, id cancelTarget, SEL cancelAction)
{
    auto* controller = [[AuroraSessionToolbarController alloc] initWithWindow:window
        deviceName:deviceName connecting:YES];
    objc_setAssociatedObject(window, &ControllerKey, controller, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    [controller setConnectionFailed:NO cancelTarget:cancelTarget cancelAction:cancelAction];
    installSessionToolbar(window, controller);
    [controller release];
}

void setAuroraConnectionToolbarFailed(NSWindow* window, bool failed)
{
    auto* controller = auroraToolbar(window);
    if (controller) [controller updateConnectionResult:failed];
}

void clearAuroraSessionToolbar(SDL_Window* window)
{
    NSWindow* native = nativeWindow(window);
    if (!native) return;
    auto* controller = auroraToolbar(native);
    [controller showFullscreenControls:NO];
    [controller cancelControlSettings];
    [controller closeConnectionDetails];
    [controller hideQtTitleBar];
    [controller destroyQtTitleBarRemovingSpacer:YES];
    native.toolbar.delegate = nil;
    native.toolbar = nil;
    objc_setAssociatedObject(native, &ControllerKey, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
}

bool installAuroraSessionToolbar(SDL_Window* window, const QString& deviceName, bool connectionPoor,
                                 const std::shared_ptr<AuroraSessionPrivacy>& privacy, int videoWidth, int videoHeight,
                                 bool preserveWindowFrame)
{
    if (![NSThread isMainThread] || !window) return false;
    NSWindow* native = nativeWindow(window);
    if (!native) return false;

    const BOOL fullscreen = (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) ||
                            (native.styleMask & NSWindowStyleMaskFullScreen);
    if (!fullscreen && (!(native.styleMask & NSWindowStyleMaskTitled) ||
                        (native.styleMask & NSWindowStyleMaskFullSizeContentView))) return false;

    auto* controller = auroraToolbar(native);
    if (!controller) {
        const auto preferred = qEnvironmentVariable("AURORA_STREAM_DEVICE_NAME").simplified();
        const auto utf8 = (preferred.isEmpty() ? deviceName : preferred).toUtf8();
        NSString* name = [NSString stringWithUTF8String:utf8.constData()];
        controller = [[AuroraSessionToolbarController alloc] initWithWindow:native
            deviceName:name.length ? name : @"远程设备" connecting:NO];
        controller->streamWindowId = SDL_GetWindowID(window);
        controller->privacy = privacy;
        objc_setAssociatedObject(native, &ControllerKey, controller, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
        [controller release];
        [controller updateConnectionQuality:connectionPoor];

        [controller configureSessionControls];
    }

    if (qEnvironmentVariableIntValue(Aurora::StreamSession::SwitchChannel) == 1) {
        std::puts(Aurora::StreamSession::CompanionUiReady);
        std::fflush(stdout);
    }
    [controller setVideoWidth:videoWidth height:videoHeight fullscreen:fullscreen];
    if ([controller fullscreenTransitioning]) return false;
    if (fullscreen) {
        [controller syncFullscreenChrome];
        return false;
    }
    if (native.toolbar.delegate == controller) {
        [controller showIfWindowed];
        return true;
    }

    installSessionToolbar(native, controller, preserveWindowFrame);
    if (preserveWindowFrame && [native.windowController isKindOfClass:[AuroraConnectWindow class]]) {
        auto* stage = (AuroraConnectWindow*)native.windowController;
        [stage fitInitialVideoWidth:videoWidth height:videoHeight];
    }
    return true;
}

int serviceAuroraQtChrome(SDL_Window* window, int idleWaitMs)
{
    @autoreleasepool {
        // A timer may be due even when all Qt views are closed.
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0, true);
        auto* toolbar = auroraToolbar(nativeWindow(window));
        if (toolbar) idleWaitMs = [toolbar serviceFullscreenTitle:idleWaitMs];
        if (qtTitleVisible) [toolbar checkQtTitleBar];
        if (qtTitleVisible || qtControlsVisible || qtAppearanceVisible) return std::min(idleWaitMs, 16);
        return toolbar ? [toolbar controlsWait:idleWaitMs] : idleWaitMs;
    }
}

bool auroraRouteLocalSessionKey(SDL_Window* window, const SDL_KeyboardEvent& key, bool captureActive)
{
    return [auroraToolbar(nativeWindow(window)) routeLocalKey:key captureActive:captureActive];
}

bool auroraPrivacyEditorOwnsInput()
{
    return qtAppearanceVisible;
}

bool auroraRoutePrivacyEditorMouseButton(SDL_Window* window, const SDL_MouseButtonEvent& button)
{
    return [auroraToolbar(nativeWindow(window)) routePrivacyEditorMouseButton:button];
}

void auroraRestoreSessionVideoFocus(SDL_Window* window)
{
    [auroraToolbar(nativeWindow(window)) restoreVideoFocus];
}

bool auroraSessionToolbarTransitioning(SDL_Window* window)
{
    return [auroraToolbar(nativeWindow(window)) fullscreenTransitioning];
}

void prepareAuroraSessionToolbarForFullscreenChange(SDL_Window* window)
{
    [auroraToolbar(nativeWindow(window)) beginFullscreenRequest];
}

void finishAuroraSessionToolbarFullscreenChange(SDL_Window* window, bool accepted)
{
    [auroraToolbar(nativeWindow(window)) finishFullscreenRequest:accepted];
}

void syncAuroraSessionFullscreenChrome(SDL_Window* window)
{
    [auroraToolbar(nativeWindow(window)) syncFullscreenChrome];
}

void closeAuroraFullscreenControls(SDL_Window* window)
{
    auto* controller = auroraToolbar(nativeWindow(window));
    [controller closeConnectionDetails];
    [controller closeControlCenter];
    [controller hideQtTitleBar];
    [controller showFullscreenControls:NO];
}

void setAuroraSessionToolbarConnectionQuality(SDL_Window* window, bool poor)
{
    [auroraToolbar(nativeWindow(window)) updateConnectionQuality:poor];
}

void confirmAuroraSessionInputSetting(SDL_Window* window, AuroraToolbarAction action, bool enabled)
{
    [auroraToolbar(nativeWindow(window)) confirmInputSetting:action enabled:enabled];
}

bool auroraSessionCaptureGainPending(SDL_Window* window)
{
    return [auroraToolbar(nativeWindow(window)) captureGainPending];
}

void notifyAuroraPlaybackReconfigurationDenied(SDL_Window* window)
{
    [auroraToolbar(nativeWindow(window)) playbackReconfigurationDenied];
}

void updateAuroraCompanionState(SDL_Window* window, const QByteArray& json)
{
    const auto state = QJsonDocument::fromJson(json);
    if (state.isObject()) [auroraToolbar(nativeWindow(window)) setCompanionState:state.object().toVariantMap()];
}
