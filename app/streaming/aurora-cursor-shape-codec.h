#pragma once

#include <QByteArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPoint>
#include <QRegularExpression>
#include <QSize>
#include <QStringList>

#include <optional>
#include <zlib.h>

namespace AuroraCursor {

constexpr int MaxShapeEdge = 256;
constexpr int MaxShapeDpi = 768;
constexpr int MaxRgbaBytes = MaxShapeEdge * MaxShapeEdge * 4;
constexpr int MaxCompressedBytes = MaxRgbaBytes + 1024;
constexpr int MaxBase64Bytes = 4 * ((MaxCompressedBytes + 2) / 3);
constexpr int MaxReplyBytes = MaxBase64Bytes + 1024;

struct Shape {
    QString id;
    QSize size;
    QPoint hotspot;
    int dpi = 96;
    QByteArray rgba;
};

struct Update {
    quint64 seq = 0;
    bool unchanged = false;
    bool visible = false;
    Shape shape;
};

inline std::optional<quint64> parseSequence(const QByteArray& json)
{
    // QJsonValue can round integers above INT64_MAX. Read the original digits
    // at object depth one, after QJsonDocument has validated the JSON syntax.
    static const QRegularExpression token(QStringLiteral(
        "(\"seq\"\\s*:)\\s*(?:(0|[1-9][0-9]*)(?=\\s*[,}]))?|\"(?:[^\"\\\\]++|\\\\.)*\"|[{}\\[\\]]"));
    auto matches = token.globalMatch(QString::fromUtf8(json));
    std::optional<quint64> seq;
    int depth = 0;
    while (matches.hasNext()) {
        const auto match = matches.next();
        if (match.capturedLength() == 1) {
            const auto bracket = match.captured(0).at(0);
            depth += (bracket == '{' || bracket == '[') ? 1 : -1;
        } else if (depth == 1 && match.capturedStart(1) >= 0) {
            bool ok = false;
            const auto value = match.captured(2).toULongLong(&ok);
            if (!ok || seq) return {};
            seq = value;
        }
    }
    return seq;
}

inline std::optional<Update> parseResponse(const QByteArray& json)
{
    if (json.size() > MaxReplyBytes) return {};
    const auto object = QJsonDocument::fromJson(json).object();
    if (!object.value(QStringLiteral("seq")).isDouble()) return {};
    const auto seq = parseSequence(json);
    if (!seq) return {};

    Update update;
    update.seq = *seq;
    if (object.value(QStringLiteral("unchanged")).toBool()) {
        update.unchanged = true;
        return update;
    }

    const auto visible = object.value(QStringLiteral("visible"));
    if (!visible.isBool()) return {};
    update.visible = visible.toBool();
    if (!update.visible) return update;

    auto& shape = update.shape;
    shape.id = object.value(QStringLiteral("shapeId")).toString();
    static const QRegularExpression shapeIdPattern(QStringLiteral(R"(\A[0-9a-f]{16}\z)"));
    if (!shapeIdPattern.match(shape.id).hasMatch()) return {};

    const auto payload = object.value(QStringLiteral("rgbaZlibBase64"));
    const auto width = object.value(QStringLiteral("width"));
    const auto height = object.value(QStringLiteral("height"));
    const auto hotX = object.value(QStringLiteral("hotX"));
    const auto hotY = object.value(QStringLiteral("hotY"));
    const auto dpi = object.value(QStringLiteral("dpi"));
    if (payload.isUndefined() && width.isUndefined() && height.isUndefined() &&
        hotX.isUndefined() && hotY.isUndefined() && dpi.isUndefined()) {
        return update;
    }

    shape.size = {width.toInt(-1), height.toInt(-1)};
    shape.hotspot = {hotX.toInt(-1), hotY.toInt(-1)};
    shape.dpi = dpi.toInt(-1);
    if (shape.size.isEmpty() || shape.size.width() > MaxShapeEdge || shape.size.height() > MaxShapeEdge ||
        shape.hotspot.x() < 0 || shape.hotspot.x() >= shape.size.width() ||
        shape.hotspot.y() < 0 || shape.hotspot.y() >= shape.size.height() ||
        shape.dpi < 72 || shape.dpi > MaxShapeDpi) {
        return {};
    }

    const auto base64 = payload.toString();
    if (base64.isEmpty() || base64.size() > MaxBase64Bytes) return {};
    auto compressed = QByteArray::fromBase64Encoding(base64.toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
    if (!compressed || compressed.decoded.isEmpty() || compressed.decoded.size() > MaxCompressedBytes) return {};

    const int expectedBytes = shape.size.width() * shape.size.height() * 4;
    // Cap decompression at the validated bitmap size, including for malformed streams.
    shape.rgba.resize(expectedBytes);
    z_stream stream{};
    stream.next_in = reinterpret_cast<Bytef*>(compressed.decoded.data());
    stream.avail_in = static_cast<uInt>(compressed.decoded.size());
    stream.next_out = reinterpret_cast<Bytef*>(shape.rgba.data());
    stream.avail_out = static_cast<uInt>(expectedBytes);
    if (inflateInit(&stream) != Z_OK) return {};
    const auto result = inflate(&stream, Z_FINISH);
    inflateEnd(&stream);
    if (result != Z_STREAM_END || stream.avail_out != 0 || stream.avail_in != 0) return {};
    return update;
}

class LruOrder {
public:
    // Returns the evicted ID, if any. The caller owns the cached values.
    QString touch(const QString& id)
    {
        m_Ids.removeOne(id);
        m_Ids.prepend(id);
        return m_Ids.size() > 64 ? m_Ids.takeLast() : QString();
    }

    QString buildCachedQueryParam() const
    {
        // QUrlQuery serializes a null value as a flag without an equals sign.
        return m_Ids.isEmpty() ? QStringLiteral("") : m_Ids.mid(0, 32).join(QLatin1Char(','));
    }

private:
    QStringList m_Ids;
};

struct Metrics {
    QSize size;
    QPoint hotspot;
};

inline Metrics scaledMetrics(QSize size, QPoint hotspot, int hostDpi, int localDpi, bool logicalPoints = false)
{
    const qreal scale = (logicalPoints ? 96 : localDpi) / qreal(hostDpi);
    const auto scaledEdge = [=](int edge) {
        const int scaled = qRound(edge * scale);
        return logicalPoints ? qBound(8, scaled, 64) : qMax(1, scaled);
    };
    const QSize target(scaledEdge(size.width()), scaledEdge(size.height()));
    const auto scaledHotspot = [](int hot, int original, int scaled) {
        return qBound(0, qRound(hot * qreal(scaled) / original), scaled - 1);
    };
    return {target, {scaledHotspot(hotspot.x(), size.width(), target.width()),
                     scaledHotspot(hotspot.y(), size.height(), target.height())}};
}

} // namespace AuroraCursor
