// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#import <AppKit/AppKit.h>
#include <SDL.h>
#include <functional>

@interface AuroraConnectWindow : NSWindowController {
@public
    std::function<void()> dismiss;
    std::function<void()> retry;
    std::function<void()> confirmQuit;
    SDL_Window* playbackWindow;
}
- (instancetype)initWithDeviceName:(NSString*)deviceName;
- (void)showTitle:(NSString*)title detail:(NSString*)detail
         progress:(BOOL)progress failure:(BOOL)failure offerQuit:(BOOL)offerQuit;
- (void)hideConnection;
- (void)showPlayback;
- (void)fitInitialVideoWidth:(int)width height:(int)height;
- (void)finish;
@end
