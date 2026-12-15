#pragma once

#include <QDateTime>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVector>

#include <functional>
#include <memory>

class QProcess;

namespace server
{

class BodyStream;
class EncoderStream;

/// The server's helper processes: `ffprobe` to learn what a file holds and
/// `ffmpeg` to turn a file a browser cannot play into H.264 with AAC audio,
/// either as a fragmented MP4 sent while it is made or as an HLS stream.
///
/// Every encoder belongs to one client and dies with it. A fragmented MP4
/// lives as long as the HTTP response that carries it: the client hanging up
/// ends it, and a client that stops reading (a paused player) pauses it. An
/// HLS session ends when its client stops asking for it (the idle reaper),
/// when the client says it is done, when the same device starts another
/// stream, and when the server stops. Nothing is left running behind the
/// server.
class MediaTools final : public QObject
{
    Q_OBJECT

public:
    /// `ffmpeg`/`ffprobe` are program paths, empty when absent. HLS session
    /// output goes under `workDirectory`, which is emptied first.
    MediaTools(QString ffmpeg, QString ffprobe, QString workDirectory, QObject *parent = nullptr);
    ~MediaTools() override;

    [[nodiscard]] bool encoderAvailable() const { return !m_ffmpeg.isEmpty(); }
    [[nodiscard]] bool probeAvailable() const { return !m_ffprobe.isEmpty(); }

    /// What `path` holds, as the `/stream/{id}/info` entry (no path in it).
    /// Cached per file size and time. Answered on the event loop, never
    /// blocking it; an answer without ffprobe holds what the name says.
    void probe(const QString &path, std::function<void(QJsonObject)> done);

    struct EncodeRequest
    {
        QString titleId;
        QString deviceId;
        QString path;
        int audioIndex{0};
        double startSeconds{0.0};
        bool copyVideo{false};
    };

    /// A fragmented MP4 of `request`, made while it is read, for the HTTP
    /// response that sends it. Its timestamps are the file's own, so a stream
    /// started part-way sits at the right time on the player's timeline. A
    /// device plays one thing at a time, so its other encoders stop.
    [[nodiscard]] std::shared_ptr<BodyStream> startStream(const EncodeRequest &request);

    /// The HLS session serving `request`, started when no live one matches.
    /// A device plays one thing at a time, so its other encoders stop.
    QString startHls(const EncodeRequest &request);
    /// Calls `done(true)` once the session's playlist names a segment, or
    /// `done(false)` when the encoder failed or took too long.
    void whenReady(const QString &sessionId, std::function<void(bool)> done);
    /// The absolute path of `fileName` in a session of `titleId`, or empty.
    /// Counts as activity for the idle reaper.
    [[nodiscard]] QString sessionFile(const QString &titleId, const QString &sessionId,
                                      const QString &fileName);
    bool stopSession(const QString &titleId, const QString &sessionId);

    /// The devices with an encoder running.
    [[nodiscard]] QStringList activeDevices() const;
    /// Ends every encoder of `deviceId` (an unpaired device).
    void stopDevice(const QString &deviceId);
    void stopAll();

    void setIdleTimeoutMs(int milliseconds);
    [[nodiscard]] int sessionCount() const { return static_cast<int>(m_sessions.size()); }
    [[nodiscard]] int streamCount() const { return static_cast<int>(m_streams.size()); }
    /// Process ids of the running encoders, for tests that check none is left.
    [[nodiscard]] QVector<qint64> encoderProcessIds() const;

signals:
    void sessionStopped(QString sessionId);

private:
    friend class EncoderStream;

    struct Session
    {
        QString id;
        EncodeRequest request;
        QString directory;
        QProcess *process{nullptr};
        QDateTime lastAccess;
        QDateTime startedAt;
        bool failed{false};
        QVector<std::function<void(bool)>> waiters;
    };

    /// ffmpeg's arguments up to the output format: the input from
    /// `startSeconds`, H.264 video and stereo AAC from the chosen track.
    [[nodiscard]] QStringList encoderArguments(const EncodeRequest &request, bool keepTimestamps) const;
    /// Room for one more encoder: the device's others stop, and the least
    /// recently used one when the server is at its limit.
    void makeRoomFor(const QString &deviceId);
    void reap();
    void checkReady(const QString &sessionId);
    void stop(const QString &sessionId);
    /// Ends `process`: asks it to stop, kills it after a grace period, and
    /// deletes it once it is gone.
    void retire(QProcess *process);

    QString m_ffmpeg;
    QString m_ffprobe;
    QString m_workDirectory;
    QHash<QString, std::shared_ptr<Session>> m_sessions;
    /// The live fragmented-MP4 encoders; each removes itself when it ends.
    QList<EncoderStream *> m_streams;
    /// Encoders asked to stop that have not yet.
    QVector<QProcess *> m_retiring;
    QHash<QString, QJsonObject> m_probeCache;
    QTimer m_reaper;
    QTimer m_readiness;
    int m_idleTimeoutMs{45'000};
};

/// SubRip to WebVTT: the header, `.` for `,` in cue times, no BOM, LF lines.
[[nodiscard]] QByteArray srtToWebVtt(const QByteArray &srt);

} // namespace server
