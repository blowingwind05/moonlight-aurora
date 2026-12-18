#pragma once

#include <QSemaphore>
#include <QWindow>

#include <Limelight.h>
#include <opus_multistream.h>
#include "settings/streamingpreferences.h"
#include "input/input.h"
#include "video/decoder.h"
#include "audio/renderers/renderer.h"
#include "video/overlaymanager.h"

#ifdef AURORA_STREAM_RUNTIME
#include <atomic>
#include <QSslCertificate>
#include "aurora-display-barrier.h"
#endif

#if defined(Q_OS_DARWIN) && defined(AURORA_STREAM_RUNTIME)
#include <memory>
struct AuroraSessionPrivacy;
#endif

class Session : public QObject
{
    Q_OBJECT

    friend class SdlInputHandler;
    friend class DeferredSessionCleanupTask;
    friend class AsyncConnectionStartThread;
    friend class ExecThread;

public:
    explicit Session(NvComputer* computer, NvApp& app, StreamingPreferences *preferences = nullptr);

    // NB: This may not get destroyed for a long time! Don't put any cleanup here.
    // Use Session::exec() or DeferredSessionCleanupTask instead.
    virtual ~Session() {};

    Q_INVOKABLE void exec(QWindow* qtWindow);

#if defined(Q_OS_DARWIN) && defined(AURORA_STREAM_RUNTIME)
    void execAurora(SDL_Window* playbackWindow);
    void cancelAuroraConnection();
#endif

    static
    void getDecoderInfo(SDL_Window* window,
                        bool& isHardwareAccelerated, bool& isFullScreenOnly,
                        bool& isHdrSupported, QSize& maxResolution);

    static Session* get()
    {
        return s_ActiveSession;
    }

    Overlay::OverlayManager& getOverlayManager()
    {
        return m_OverlayManager;
    }

    void flushWindowEvents();

#ifdef AURORA_STREAM_RUNTIME
    bool transportLost() const { return m_TransportLost.load(); }
    // These actions are scoped to the active SDL worker and its thread.
    static bool pauseAuroraDisplayInput();
    static bool prepareAuroraVideoFormat(uint32_t width, uint32_t height, uint32_t fps);
    static bool setAuroraVideoCadence(int fps);
    static bool queueAuroraDisplayBarrier(uint32_t generation, uint32_t firstFrame);
    static bool releaseAuroraDisplayInput();
    static bool auroraDisplayInputPaused();
#ifdef Q_OS_DARWIN
    bool routeSwitched() const { return m_RouteSwitched; }
#endif
#endif

signals:
#if defined(Q_OS_DARWIN) && defined(AURORA_STREAM_RUNTIME)
    void auroraVideoReady();
#endif
    void stageStarting(QString stage);

    void stageFailed(QString stage, int errorCode, QString failingPorts);

    void connectionStarted();

    void displayLaunchError(QString text);

    void displayLaunchWarning(QString text);

    void quitStarting();

    void sessionFinished(int portTestResult);

    // Emitted after sessionFinished() when the session is ready to be destroyed
    void readyForDeletion();

private:
    void execInternal();

    bool initialize();

    bool startConnectionAsync();

    bool validateLaunch(SDL_Window* testWindow);

    void emitLaunchWarning(QString text);

    bool populateDecoderProperties(SDL_Window* window);

    IAudioRenderer* createAudioRenderer(const POPUS_MULTISTREAM_CONFIGURATION opusConfig);

    bool initializeAudioRenderer();

    bool testAudio(int audioConfiguration);

    int getAudioRendererCapabilities(int audioConfiguration);

    void getWindowDimensions(int& x, int& y,
                             int& width, int& height);

    void toggleFullscreen();

    void notifyMouseEmulationMode(bool enabled);

    void updateOptimalWindowDisplayMode();

    static
    bool isHardwareDecodeAvailable(SDL_Window* window,
                                   StreamingPreferences::VideoDecoderSelection vds,
                                   int videoFormat, int width, int height, int frameRate);

    static
    bool chooseDecoder(StreamingPreferences::VideoDecoderSelection vds,
                       SDL_Window* window, int videoFormat, int width, int height,
                       int frameRate, bool enableVsync, bool enableFramePacing,
                       bool testOnly, IVideoDecoder*& chosenDecoder
#ifdef AURORA_STREAM_RUNTIME
                       , std::optional<uint32_t> auroraFirstFrame = {}, bool auroraVideoPaused = false
#endif
                       );

    static
    void clStageStarting(int stage);

    static
    void clStageFailed(int stage, int errorCode);

    static
    void clConnectionTerminated(int errorCode);

    static
    void clLogMessage(const char* format, ...);

    static
    void clRumble(unsigned short controllerNumber, unsigned short lowFreqMotor, unsigned short highFreqMotor);

    static
    void clConnectionStatusUpdate(int connectionStatus);

    static
    void clSetHdrMode(bool enabled);

    static
    void clRumbleTriggers(uint16_t controllerNumber, uint16_t leftTrigger, uint16_t rightTrigger);

    static
    void clSetMotionEventState(uint16_t controllerNumber, uint8_t motionType, uint16_t reportRateHz);

    static
    void clSetControllerLED(uint16_t controllerNumber, uint8_t r, uint8_t g, uint8_t b);

    static
    int arInit(int audioConfiguration,
               const POPUS_MULTISTREAM_CONFIGURATION opusConfig,
               void* arContext, int arFlags);

    static
    void arCleanup();

    static
    void arDecodeAndPlaySample(char* sampleData, int sampleLength);

    static
    int drSetup(int videoFormat, int width, int height, int frameRate, void*, int);

    static
    void drCleanup();

    static
    int drSubmitDecodeUnit(PDECODE_UNIT du);

    StreamingPreferences* m_Preferences;
    bool m_IsFullScreen;
    STREAM_CONFIGURATION m_StreamConfig;
    bool m_ClientCursorConfirmed = false;
#ifdef AURORA_STREAM_RUNTIME
    QString m_ClientCursorAddress;
    quint16 m_ClientCursorHttpsPort = 0;
    QSslCertificate m_ClientCursorServerCert;
#endif
    DECODER_RENDERER_CALLBACKS m_VideoCallbacks;
    AUDIO_RENDERER_CALLBACKS m_AudioCallbacks;
    NvComputer* m_Computer;
#if defined(Q_OS_DARWIN) && defined(AURORA_STREAM_RUNTIME)
    void updateAuroraDisplayCallbacks();
    std::shared_ptr<AuroraSessionPrivacy> m_AuroraPrivacy;
    SDL_atomic_t m_AuroraConnectionPoor{};
    bool m_AuroraNativeLaunch = false;
    bool m_AuroraConnectionCancelled = false;
#endif
    NvApp m_App;
    SDL_Window* m_Window;
    IVideoDecoder* m_VideoDecoder;
    SDL_SpinLock m_DecoderLock;
    bool m_AudioDisabled;
    bool m_AudioMuted;
    Uint32 m_FullScreenFlag;
#if defined(Q_OS_DARWIN) && defined(AURORA_STREAM_RUNTIME)
    bool m_WaitingForMacFullscreenDecoder = false;
#endif
    QWindow* m_QtWindow;
    bool m_ThreadedExec;
    bool m_UnexpectedTermination;
#ifdef AURORA_STREAM_RUNTIME
    std::atomic_bool m_TransportLost{false};
    bool m_AuroraPresentationCapable = false;
    bool m_AuroraDisplayOffered = false;
    SDL_threadID m_AuroraDisplayThread = 0;
    Aurora::DisplayBarrier m_AuroraDisplayBarrier;
    std::optional<Aurora::VideoFormat> m_AuroraPreparedVideoFormat;
    std::optional<uint32_t> m_AuroraVideoFirstFrame;
    bool m_AuroraVideoDecoderReady = false;
#ifdef Q_OS_DARWIN
    bool m_RouteSwitched = false;
#endif
#endif
    SdlInputHandler* m_InputHandler;
    int m_MouseEmulationRefCount;
    int m_FlushingWindowEventsRef;

    bool m_AsyncConnectionSuccess;
    int m_PortTestResults;

    int m_ActiveVideoFormat;
    int m_ActiveVideoWidth;
    int m_ActiveVideoHeight;
    int m_ActiveVideoFrameRate;

    OpusMSDecoder* m_OpusDecoder;
    IAudioRenderer* m_AudioRenderer;
    OPUS_MULTISTREAM_CONFIGURATION m_ActiveAudioConfig;
    OPUS_MULTISTREAM_CONFIGURATION m_OriginalAudioConfig;
    int m_AudioSampleCount;
    Uint32 m_DropAudioEndTime;

    Overlay::OverlayManager m_OverlayManager;

    static CONNECTION_LISTENER_CALLBACKS k_ConnCallbacks;
    static Session* s_ActiveSession;
    static QSemaphore s_ActiveSessionSemaphore;
};
