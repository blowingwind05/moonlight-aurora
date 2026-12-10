#include "aurora-cursor-shape-codec.h"

#include <QRandomGenerator>
#include <QtTest>

#include <limits>

using namespace AuroraCursor;

static const auto ShapeId = QStringLiteral("0123456789abcdef");

static QJsonObject bitmapReply(const QByteArray& rgba, int width = 2, int height = 2)
{
    // qCompress prefixes its RFC 1950 stream with a four-byte Qt size field.
    return {{QStringLiteral("seq"), 44}, {QStringLiteral("visible"), true},
            {QStringLiteral("shapeId"), ShapeId}, {QStringLiteral("width"), width},
            {QStringLiteral("height"), height}, {QStringLiteral("hotX"), 1},
            {QStringLiteral("hotY"), 0}, {QStringLiteral("dpi"), 192},
            {QStringLiteral("rgbaZlibBase64"), QString::fromLatin1(qCompress(rgba).mid(4).toBase64())}};
}

static std::optional<Update> parse(const QJsonObject& object)
{
    return parseResponse(QJsonDocument(object).toJson(QJsonDocument::Compact));
}

class AuroraCursorSyncTest : public QObject {
    Q_OBJECT

private slots:
    void unchanged()
    {
        const auto update = parseResponse(R"({"seq":42,"unchanged":true})");
        QVERIFY(update);
        QCOMPARE(update->seq, quint64(42));
        QVERIFY(update->unchanged);
    }

    void hidden()
    {
        const auto update = parseResponse(R"({"seq":43,"visible":false})");
        QVERIFY(update);
        QCOMPARE(update->seq, quint64(43));
        QVERIFY(!update->visible && !update->unchanged);
    }

    void cacheHit()
    {
        const auto update = parseResponse(R"({"seq":44,"visible":true,"shapeId":"0123456789abcdef"})");
        QVERIFY(update);
        QVERIFY(update->visible && !update->unchanged);
        QCOMPARE(update->shape.id, ShapeId);
        QVERIFY(update->shape.rgba.isEmpty());
    }

    void fullBitmap()
    {
        const auto rgba = QByteArray::fromHex("ff0000ff00ff00ff0000ffffffff0000");
        const auto update = parse(bitmapReply(rgba));
        QVERIFY(update);
        QCOMPARE(update->seq, quint64(44));
        QVERIFY(update->visible && !update->unchanged);
        QCOMPARE(update->shape.id, ShapeId);
        QCOMPARE(update->shape.size, QSize(2, 2));
        QCOMPARE(update->shape.hotspot, QPoint(1, 0));
        QCOMPARE(update->shape.dpi, 192);
        QCOMPARE(update->shape.rgba, rgba);
    }

    void maximumBitmap()
    {
        QByteArray rgba(MaxRgbaBytes, '\0');
        QRandomGenerator random(42);
        for (auto& byte : rgba) byte = static_cast<char>(random.generate() & 0xff);
        auto reply = bitmapReply(rgba, MaxShapeEdge, MaxShapeEdge);
        reply[QStringLiteral("dpi")] = 480;
        const auto update = parse(reply);
        QVERIFY(update);
        QCOMPARE(update->shape.dpi, 480);
        QCOMPARE(update->shape.rgba, rgba);
    }

    void sequencePrecision()
    {
        const auto update = parseResponse(R"({"extra":{"seq":1},"visible":false,"seq":18446744073709551615})");
        QVERIFY(update);
        QCOMPARE(update->seq, (std::numeric_limits<quint64>::max)());
        QVERIFY(!parseResponse(R"({"seq":18446744073709551616,"unchanged":true})"));
        QVERIFY(!parseResponse(R"({"seq":-1,"unchanged":true})"));
        QVERIFY(!parseResponse(R"({"seq":1.5,"unchanged":true})"));
        QVERIFY(!parseResponse(R"({"seq":"1","unchanged":true})"));
        QVERIFY(!parseResponse(R"({"seq":1,"seq":-1,"unchanged":true})"));
    }

    void invalidMetadata()
    {
        const auto valid = bitmapReply(QByteArray(16, '\xff'));
        const QJsonObject invalidValues{{QStringLiteral("width"), MaxShapeEdge + 1}, {QStringLiteral("height"), 0},
            {QStringLiteral("hotX"), 2}, {QStringLiteral("hotY"), -1}, {QStringLiteral("dpi"), MaxShapeDpi + 1},
            {QStringLiteral("shapeId"), QStringLiteral("0123456789ABCDEF")}};
        for (auto invalid = invalidValues.constBegin(); invalid != invalidValues.constEnd(); ++invalid) {
            auto reply = valid;
            reply[invalid.key()] = invalid.value();
            QVERIFY(!parse(reply));
        }
        auto incomplete = valid;
        incomplete.remove(QStringLiteral("rgbaZlibBase64"));
        QVERIFY(!parse(incomplete));
    }

    void oversizedPayload()
    {
        QVERIFY(!parseResponse(QByteArray(MaxReplyBytes + 1, ' ')));
        auto reply = bitmapReply(QByteArray(16, '\xff'));
        reply[QStringLiteral("rgbaZlibBase64")] = QString(MaxBase64Bytes + 4, QLatin1Char('A'));
        QVERIFY(!parse(reply));
        // The compressed stream fits the wire limit but expands beyond the declared bitmap.
        QVERIFY(!parse(bitmapReply(QByteArray(MaxRgbaBytes, '\xff'))));
        QVERIFY(!parse(bitmapReply(QByteArray(12, '\xff'))));
    }

    void corruptPayload()
    {
        const auto rgba = QByteArray(16, '\xff');
        auto reply = bitmapReply(rgba);
        const auto payload = QStringLiteral("rgbaZlibBase64");
        reply[payload] = QStringLiteral("!");
        QVERIFY(!parse(reply));
        const auto compressed = qCompress(rgba).mid(4);
        auto corrupt = compressed;
        corrupt[corrupt.size() - 1] = char(corrupt.back() ^ 0xff);
        reply[payload] = QString::fromLatin1(corrupt.toBase64());
        QVERIFY(!parse(reply));
        reply[payload] = QString::fromLatin1((compressed + '!').toBase64());
        QVERIFY(!parse(reply));
    }

    void lru()
    {
        LruOrder order;
        const auto id = [](int i) { return QStringLiteral("%1").arg(i, 16, 16, QLatin1Char('0')); };
        QVERIFY(order.buildCachedQueryParam().isEmpty());
        QVERIFY(!order.buildCachedQueryParam().isNull());
        for (int i = 0; i < 64; ++i) QVERIFY(order.touch(id(i)).isEmpty());
        QVERIFY(order.touch(id(0)).isEmpty());
        QCOMPARE(order.touch(id(64)), id(1));
        QStringList expected{id(64), id(0)};
        for (int i = 63; i >= 34; --i) expected.append(id(i));
        QCOMPARE(order.buildCachedQueryParam(), expected.join(','));
        QCOMPARE(order.touch(id(65)), id(2));
    }

    void scaling()
    {
        auto metrics = scaledMetrics({64, 64}, {63, 25}, 192, 96);
        QCOMPARE(metrics.size, QSize(32, 32));
        QCOMPARE(metrics.hotspot, QPoint(31, 13));
        metrics = scaledMetrics({48, 48}, {21, 9}, 144, 96);
        QCOMPARE(metrics.size, QSize(32, 32));
        QCOMPARE(metrics.hotspot, QPoint(14, 6));
        metrics = scaledMetrics({32, 32}, {8, 31}, 96, 96);
        QCOMPARE(metrics.size, QSize(32, 32));
        QCOMPARE(metrics.hotspot, QPoint(8, 31));
        metrics = scaledMetrics({64, 64}, {62, 63}, 192, 192, true);
        QCOMPARE(metrics.size, QSize(32, 32));
        QCOMPARE(metrics.hotspot, QPoint(31, 31));
        metrics = scaledMetrics({1, 128}, {0, 127}, 96, 192, true);
        QCOMPARE(metrics.size, QSize(8, 64));
        QCOMPARE(metrics.hotspot, QPoint(0, 63));
    }
};

QTEST_APPLESS_MAIN(AuroraCursorSyncTest)
#include "aurora-cursor-sync-test.moc"
