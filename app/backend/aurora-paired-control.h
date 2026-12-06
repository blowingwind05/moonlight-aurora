#pragma once

#include <QByteArray>
#include <QDeadlineTimer>
#include <QStringList>
#include <functional>

struct AuroraPairedControlResult
{
    int exitCode;
    QByteArray output;
};

// Arguments start with the operation name, followed by the existing CLI arguments.
// Call synchronously on a Qt thread with an event dispatcher in the running AuroraStream app.
// Output is the payload or an optional diagnostic, without a CLI line terminator.
// Opting in for privacy-appearance read returns the "png\n" prefix and raw bytes for a PNG.
// The deadline covers all requests. The predicate runs on the calling thread and stays true once cancelled.
AuroraPairedControlResult runAuroraPairedControl(const QStringList& arguments, bool binaryImage = false,
    QDeadlineTimer deadline = QDeadlineTimer::Forever, std::function<bool()> cancelled = {});
