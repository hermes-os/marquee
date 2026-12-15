#pragma once

#include <QDateTime>
#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QVector>

#include <functional>
#include <memory>

class QProcess;

namespace server
{

/// The server's helper processes: `ffprobe` to learn what a file holds and
/// `ffmpeg` to turn a file a browser cannot play into an HLS stream with AAC
/// audio. Every child belongs to one session and dies with it: when its
/// client stops asking for segments (the idle reaper), when the client says
/// it is done, when the same device starts another stream, and when the
/// server stops. Nothing is left running behind the server.
class MediaTools final : public QObject
{
    Q_OBJECT

public:
    /// `ffmpeg`/`ffprobe` are program paths, empty when absent. Session
    /// output goes under `workDirectory`, which is emptied first.
    MediaTools(QString ffmpeg, QString ffprobe, QString workDirectory, QObject *parent = nullptr);
    ~MediaTools() override;

    [[nodiscard]] bool hlsAvailable() const { return !m_ffmpeg.isEmpty(); }
    [[nodiscard]] bool probeAvailable() const { return !m_ffprobe.isEmpty(); }

    /// What `path` holds, as the `/stream/{id}/info` entry (no path in it).
    /// Cached per file size and time. Answered on the event loop, never
    /// blocking it; an answer without ffprobe holds what the name says.
    void probe(const QString &path, std::function<void(QJsonObject)> done);

    struct HlsRequest
    {
        QString titleId;
        QString deviceId;
        QString path;
        int audioIndex{0};
        double startSeconds{0.0};
        bool copyVideo{false};
    };
    /// The session serving `request`, started when no live one matches. A
    /// device streams one thing at a time, so its other sessions stop.
    QString startHls(const HlsRequest &request);
    /// Calls `done(true)` once the session's playlist names a segment, or
    /// `done(false)` when the encoder failed or took too long.
    void whenReady(const QString &sessionId, std::function<void(bool)> done);
    /// The absolute path of `fileName` in a session of `titleId`, or empty.
    /// Counts as activity for the idle reaper.
    [[nodiscard]] QString sessionFile(const QString &titleId, const QString &sessionId,
                                      const QString &fileName);
    bool stopSession(const QString &titleId, const QString &sessionId);
    void stopAll();

    void setIdleTimeoutMs(int milliseconds);
    [[nodiscard]] int sessionCount() const { return static_cast<int>(m_sessions.size()); }
    /// Process ids of the running encoders, for tests that check none is left.
    [[nodiscard]] QVector<qint64> encoderProcessIds() const;

signals:
    void sessionStopped(QString sessionId);

private:
    struct Session
    {
        QString id;
        HlsRequest request;
        QString directory;
        QProcess *process{nullptr};
        QDateTime lastAccess;
        QDateTime startedAt;
        bool failed{false};
        QVector<std::function<void(bool)>> waiters;
    };

    void reap();
    void checkReady(const QString &sessionId);
    void stop(const QString &sessionId);
    static void terminate(QProcess *process);

    QString m_ffmpeg;
    QString m_ffprobe;
    QString m_workDirectory;
    QHash<QString, std::shared_ptr<Session>> m_sessions;
    QHash<QString, QJsonObject> m_probeCache;
    QTimer m_reaper;
    QTimer m_readiness;
    int m_idleTimeoutMs{45'000};
};

/// SubRip to WebVTT: the header, `.` for `,` in cue times, no BOM, LF lines.
[[nodiscard]] QByteArray srtToWebVtt(const QByteArray &srt);

} // namespace server
