#pragma once

#include <atomic>
#include <chrono>
#include <mutex>
#include <cstdio>
#ifdef AURORA_STREAM_RUNTIME
#include "aurora_adaptive.h"
#endif

struct AuroraConnectionDetails {
    int width = 0;
    int height = 0;
    int codec = 0;
    int fpsHundredths = 0;
    int videoKbps = 0;
    int lossHundredths = -1;
    int decodeMicroseconds = -1;
    int roundTripMs = 0;
    bool poor = false;
    std::chrono::steady_clock::time_point sampledAt{};
};

class AuroraConnectionMonitor {
public:
    static AuroraConnectionMonitor& instance()
    {
        static AuroraConnectionMonitor monitor;
        return monitor;
    }

    void setPoor(bool poor)
    {
        std::lock_guard<std::mutex> guard(m_Lock);
        m_Latest.poor = poor;
    }

    void publish(AuroraConnectionDetails details)
    {
        {
            std::lock_guard<std::mutex> guard(m_Lock);
            details.poor = m_Latest.poor;
            details.sampledAt = std::chrono::steady_clock::now();
            m_Latest = details;
        }
        if (m_WriteToParent.load()) {
#ifdef AURORA_STREAM_RUNTIME
            const aurora_connection_report_t report{details.width, details.height, details.codec,
                {details.fpsHundredths, details.videoKbps, details.lossHundredths,
                 details.decodeMicroseconds, details.roundTripMs, details.poor}};
            char line[AURORA_CONNECTION_REPORT_LIMIT + 1];
            if (!aurora_connection_write(line, sizeof(line), &report)) return;
            std::fprintf(stdout, "%s\n", line);
#else
            std::fprintf(stdout, "aurora-connection/1,%d,%d,%d,%d,%d,%d,%d,%d,%d\n",
                         details.width, details.height, details.codec, details.fpsHundredths,
                         details.videoKbps, details.lossHundredths, details.decodeMicroseconds,
                         details.roundTripMs, details.poor ? 1 : 0);
#endif
            std::fflush(stdout);
        }
    }

    AuroraConnectionDetails latest()
    {
        std::lock_guard<std::mutex> guard(m_Lock);
        return m_Latest;
    }

    void enableParentReporting() { m_WriteToParent.store(true); }

private:
    std::mutex m_Lock;
    AuroraConnectionDetails m_Latest;
    std::atomic_bool m_WriteToParent{false};
};
