// A media server's stream and subtitles through libmpv, with the token the
// application controller grants (`stream_access`): the token reaches the
// server and no one else. A redirect in answer to either is not followed, so
// a tunnel's sign-in, a captive portal or a proxy that answers with one never
// gets the token.
//
// libmpv opens http(s) through libcurl when it is built with it, as Arch's
// mpv 0.42 is, and through FFmpeg otherwise, so which of the player's two
// redirect options this proves depends on the libmpv it runs against:
// `curl-max-redirects` on Arch, `stream-lavf-o`'s `max_redirects` on one
// without libcurl. Either alone, on the libmpv that uses the other, lets the
// redirect through and fails the redirect cases.
//
// Audio only: the offscreen platform has no render context for libmpv, so
// the video track is off and the context's arrival is delivered by hand, as
// in tst_player_tracks.

#include <clocale>
#include <QGuiApplication>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>
#include "playback/MpvVideoItem.hpp"
#include "playback/StreamAccess.hpp"
#include "MockMediaApi.hpp"

namespace
{
const QByteArray kToken = QByteArrayLiteral("mq_a_token_for_this_stream_test");
const QByteArray kAuthorization = QByteArrayLiteral("Bearer ") + kToken;

// Four seconds of a tone, laid out for streaming.
[[nodiscard]] bool writeClip(const QString &path)
{
    QProcess ffmpeg;
    ffmpeg.start(QStringLiteral("ffmpeg"),
                 {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-y"),
                  QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"),
                  QStringLiteral("sine=frequency=440:duration=4"), QStringLiteral("-c:a"),
                  QStringLiteral("aac"), QStringLiteral("-movflags"), QStringLiteral("+faststart"),
                  path});
    return ffmpeg.waitForFinished(60'000) && ffmpeg.exitStatus() == QProcess::NormalExit
        && ffmpeg.exitCode() == 0;
}

[[nodiscard]] QUrl streamUrl(const MockMediaApi &api)
{
    return QUrl(api.baseUrl() + QStringLiteral("/api/v1/stream/m-1"));
}

[[nodiscard]] QUrl subtitleUrl(const MockMediaApi &api, int index)
{
    return QUrl(api.baseUrl() + QStringLiteral("/api/v1/subtitles/m-1/%1.vtt").arg(index));
}

// Answers `path` on this server with a redirect to the same path on `to`.
[[nodiscard]] std::function<std::optional<server::HttpResponse>(const server::HttpRequest &)>
redirect(const QString &path, const MockMediaApi &to)
{
    return [path, target = to.baseUrl() + path](const server::HttpRequest &request)
               -> std::optional<server::HttpResponse> {
        if (request.path != path) {
            return std::nullopt;
        }
        server::HttpResponse response = server::HttpResponse::bytes(302, QByteArray(), "text/html");
        response.setHeader("Location", target.toUtf8());
        return response;
    };
}
} // namespace

class RemoteStreamTest final : public QObject
{
    Q_OBJECT

    QTemporaryDir m_directory;
    QString m_clip;

    // Opens `url` the way the player screen does once the scene graph has
    // handed the item a render context.
    static void open(MpvVideoItem &video, const QUrl &url)
    {
        video.playAudioOnlyForTest();
        video.setSource(url);
        QVERIFY(QMetaObject::invokeMethod(&video, "onRenderContextReady"));
    }

    [[nodiscard]] static QString languageOfOnlySubtitle(const MpvVideoItem &video)
    {
        const QVariantList tracks = video.subtitleTracks();
        return tracks.size() == 1 ? tracks.first().toMap().value(QStringLiteral("language")).toString()
                                  : QString();
    }

private slots:
    void initTestCase()
    {
        if (QStandardPaths::findExecutable(QStringLiteral("ffmpeg")).isEmpty()) {
            QSKIP("ffmpeg is not installed, so the test clip cannot be made");
        }
        QVERIFY(m_directory.isValid());
        m_clip = m_directory.filePath(QStringLiteral("clip.mp4"));
        QVERIFY2(writeClip(m_clip), "ffmpeg could not make the clip");
    }

    void cleanup()
    {
        stream_access::clear();
    }

    // The stream and its subtitles open with the granted token, which is
    // what makes the redirect cases below mean something: followed, their
    // second server would play the same clip.
    void aGrantedStreamOpensWithItsTokenAndSubtitles()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        api.token = kToken;
        api.streamFile = m_clip;
        stream_access::grant(streamUrl(api),
                             stream_access::Access{.authorization = kAuthorization,
                                                   .subtitles = {{.url = subtitleUrl(api, 0),
                                                                  .title = QStringLiteral("EN"),
                                                                  .language = QStringLiteral("en")}}});
        MpvVideoItem video;
        open(video, streamUrl(api));
        QTRY_VERIFY_WITH_TIMEOUT(video.duration() > 3.0, 10'000);
        QTRY_COMPARE_WITH_TIMEOUT(languageOfOnlySubtitle(video), QStringLiteral("en"), 10'000);
        QVERIFY(!video.failed());

        const QList<MockMediaApi::Logged> streams = api.requests(QStringLiteral("/api/v1/stream/m-1"));
        QVERIFY(!streams.isEmpty());
        QCOMPARE(streams.first().authorization, kAuthorization);
        const QList<MockMediaApi::Logged> subtitles =
            api.requests(QStringLiteral("/api/v1/subtitles/m-1/0.vtt"));
        QCOMPARE(subtitles.size(), 1);
        QCOMPARE(subtitles.first().authorization, kAuthorization);
    }

    // A stream answered with a redirect does not open, and the redirect's
    // host is asked nothing.
    void aRedirectedStreamIsNotFollowed()
    {
        MockMediaApi elsewhere;
        QVERIFY(elsewhere.start());
        elsewhere.token = kToken;
        elsewhere.streamFile = m_clip;
        MockMediaApi api;
        QVERIFY(api.start());
        api.token = kToken;
        api.intercept = redirect(QStringLiteral("/api/v1/stream/m-1"), elsewhere);
        stream_access::grant(streamUrl(api),
                             stream_access::Access{.authorization = kAuthorization, .subtitles = {}});

        MpvVideoItem video;
        open(video, streamUrl(api));
        QTRY_VERIFY_WITH_TIMEOUT(video.failed(), 10'000);
        QVERIFY(!api.requests(QStringLiteral("/api/v1/stream/m-1")).isEmpty());
        QVERIFY(elsewhere.log.isEmpty());
    }

    // A subtitle answered with a redirect is left out, and the redirect's
    // host is asked nothing; the stream and the other subtitle play.
    void aRedirectedSubtitleIsNotFollowed()
    {
        MockMediaApi elsewhere;
        QVERIFY(elsewhere.start());
        elsewhere.token = kToken;
        MockMediaApi api;
        QVERIFY(api.start());
        api.token = kToken;
        api.streamFile = m_clip;
        api.subtitleTracks = {{QStringLiteral("en"), QStringLiteral("srt")},
                              {QStringLiteral("fr"), QStringLiteral("srt")}};
        elsewhere.subtitleTracks = api.subtitleTracks;
        api.intercept = redirect(QStringLiteral("/api/v1/subtitles/m-1/0.vtt"), elsewhere);
        stream_access::grant(
            streamUrl(api),
            stream_access::Access{.authorization = kAuthorization,
                                  .subtitles = {{.url = subtitleUrl(api, 0),
                                                 .title = QStringLiteral("EN"),
                                                 .language = QStringLiteral("en")},
                                                {.url = subtitleUrl(api, 1),
                                                 .title = QStringLiteral("FR"),
                                                 .language = QStringLiteral("fr")}}});

        MpvVideoItem video;
        open(video, streamUrl(api));
        QTRY_VERIFY_WITH_TIMEOUT(video.duration() > 3.0, 10'000);
        QTRY_COMPARE_WITH_TIMEOUT(languageOfOnlySubtitle(video), QStringLiteral("fr"), 10'000);
        QTRY_VERIFY(!api.requests(QStringLiteral("/api/v1/subtitles/m-1/0.vtt")).isEmpty());
        // The redirected subtitle's add ends with no request of its own, so
        // a moment is all there is to wait for one that should not come.
        QTest::qWait(500);
        QCOMPARE(languageOfOnlySubtitle(video), QStringLiteral("fr"));
        QVERIFY(elsewhere.log.isEmpty());
        QVERIFY(!video.failed());
    }
};

int main(int argc, char *argv[])
{
    QGuiApplication app(argc, argv);
    // libmpv refuses to start under a locale whose decimal separator is not a
    // dot.
    std::setlocale(LC_NUMERIC, "C");
    RemoteStreamTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_remote_stream.moc"
