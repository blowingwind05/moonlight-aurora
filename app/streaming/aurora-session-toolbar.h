#pragma once

#include <SDL.h>
#include <QString>

#include <memory>

struct AuroraSessionPrivacy;

// Reserved alongside Session's SDL_USEREVENT codes.
enum class AuroraToolbarAction : Sint32 {
    Disconnect = 105,
    ToggleFullscreen,
    ToggleStats,
    ReleaseMouse,
    ConnectionQualityChanged,
    RouteSwitch,
    SyncFullscreenChrome,
    SwapMouseButtons,
    ReverseScrollDirection,
};

bool installAuroraSessionToolbar(SDL_Window* window, const QString& deviceName, bool connectionPoor,
                                 const std::shared_ptr<AuroraSessionPrivacy>& privacy, int videoWidth, int videoHeight,
                                 bool preserveWindowFrame = false);
// Returns the time the SDL loop may wait until the next chrome or background control tick.
int serviceAuroraQtChrome(SDL_Window* window, int idleWaitMs = 1000);
bool auroraRouteLocalSessionKey(SDL_Window* window, const SDL_KeyboardEvent& key, bool captureActive);
bool auroraPrivacyEditorOwnsInput();
bool auroraRoutePrivacyEditorMouseButton(SDL_Window* window, const SDL_MouseButtonEvent& button);
void auroraRestoreSessionVideoFocus(SDL_Window* window);
bool auroraSessionToolbarTransitioning(SDL_Window* window);
void prepareAuroraSessionToolbarForFullscreenChange(SDL_Window* window);
void finishAuroraSessionToolbarFullscreenChange(SDL_Window* window, bool accepted);
void syncAuroraSessionFullscreenChrome(SDL_Window* window);
void closeAuroraFullscreenControls(SDL_Window* window);
void clearAuroraSessionToolbar(SDL_Window* window);
void setAuroraSessionToolbarConnectionQuality(SDL_Window* window, bool poor);
void confirmAuroraSessionInputSetting(SDL_Window* window, AuroraToolbarAction action, bool enabled);
bool auroraSessionCaptureGainPending(SDL_Window* window);
void updateAuroraCompanionState(SDL_Window* window, const QByteArray& json);
void notifyAuroraPlaybackReconfigurationDenied(SDL_Window* window);

#ifdef __OBJC__
  #import <objc/objc.h>
@class NSWindow;
@class NSString;
void installAuroraConnectionToolbar(NSWindow* window, NSString* deviceName, id cancelTarget, SEL cancelAction);
void setAuroraConnectionToolbarFailed(NSWindow* window, bool failed);
#endif
