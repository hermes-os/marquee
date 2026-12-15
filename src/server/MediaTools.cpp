#include "server/MediaTools.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSet>

#include "server/ServerLog.hpp"

namespace server
{
namespace
{
constexpr int kProbeTimeoutMs = 20'000;
constexpr int kReadyTimeoutMs = 30'000;
constexpr int kTerminateGraceMs = 3'000;
constexpr int kMaxSessions = 4;
constexpr int kReadySegments = 3;

[[nodiscard]] QString randomHex(int bytes)
{
    QByteArray raw(bytes, Qt::Uninitialized);
    for (int index = 0; index < bytes; ++index) {
        raw[index] = static_cast<char>(QRandomGenerator::system()->bounded(256));
    }
    return QString::fromLatin1(raw.toHex());
}

[[nodiscard]] QJsonObject nameOnlyInfo(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    static const QSet<QString> direct{QStringLiteral("mp4"), QStringLiteral("m4v"),
                                      QStringLiteral("mov"), QStringLiteral("webm")};
    return QJsonObject{{QStringLiteral("container"), suffix},
                       {QStringLiteral("direct_play"), direct.contains(suffix)},
                       {QStringLiteral("audio"), QJsonArray{}},
                       {QStringLiteral("subtitles"), QJsonArray{}},
                       {QStringLiteral("probed"), false}};
}

[[nodiscard]] QJsonObject parseProbe(const QByteArray &output, const QString &path)
{
    const QJsonObject root = QJsonDocument::fromJson(output).object();
    if (root.isEmpty()) {
        return nameOnlyInfo(path);
    }
    QJsonObject info;
    const QJsonObject format = root.value(QLatin1String("format")).toObject();
    const double duration = format.value(QLatin1String("duration")).toString().toDouble();
    info.insert(QStringLiteral("duration_ms"), static_cast<qint64>(duration * 1000.0));
    const QString container = QFileInfo(path).suffix().toLower();
    info.insert(QStringLiteral("container"), container);

    QJsonObject video;
    QJsonArray audio;
    QJsonArray subtitles;
    for (const QJsonValue &value : root.value(QLatin1String("streams")).toArray()) {
        const QJsonObject stream = value.toObject();
        const QString type = stream.value(QLatin1String("codec_type")).toString();
        const QJsonObject tags = stream.value(QLatin1String("tags")).toObject();
        const QJsonObject disposition = stream.value(QLatin1String("disposition")).toObject();
        if (type == QLatin1String("video") && video.isEmpty()
            && disposition.value(QLatin1String("attached_pic")).toInt() == 0) {
            video = QJsonObject{
                {QStringLiteral("codec"), stream.value(QLatin1String("codec_name")).toString()},
                {QStringLiteral("width"), stream.value(QLatin1String("width")).toInt()},
                {QStringLiteral("height"), stream.value(QLatin1String("height")).toInt()}};
        } else if (type == QLatin1String("audio")) {
            audio.append(QJsonObject{
                {QStringLiteral("index"), static_cast<int>(audio.size())},
                {QStringLiteral("codec"), stream.value(QLatin1String("codec_name")).toString()},
                {QStringLiteral("channels"), stream.value(QLatin1String("channels")).toInt()},
                {QStringLiteral("language"), tags.value(QLatin1String("language")).toString()},
                {QStringLiteral("title"), tags.value(QLatin1String("title")).toString()},
                {QStringLiteral("default"), disposition.value(QLatin1String("default")).toInt() != 0}});
        } else if (type == QLatin1String("subtitle")) {
            subtitles.append(QJsonObject{
                {QStringLiteral("index"), static_cast<int>(subtitles.size())},
                {QStringLiteral("codec"), stream.value(QLatin1String("codec_name")).toString()},
                {QStringLiteral("language"), tags.value(QLatin1String("language")).toString()},
                {QStringLiteral("title"), tags.value(QLatin1String("title")).toString()}});
        }
    }
    info.insert(QStringLiteral("video"), video);
    info.insert(QStringLiteral("audio"), audio);
    info.insert(QStringLiteral("subtitles"), subtitles);
    info.insert(QStringLiteral("probed"), true);

    // What a phone browser plays as it is: an MP4, MOV or WebM with H.264,
    // VP9 or AV1 video and AAC, MP3, Opus or Vorbis audio. HEVC is left to
    // HLS because only some phones decode it.
    static const QSet<QString> containers{QStringLiteral("mp4"), QStringLiteral("m4v"),
                                          QStringLiteral("mov"), QStringLiteral("webm")};
    static const QSet<QString> videoCodecs{QStringLiteral("h264"), QStringLiteral("vp9"),
                                           QStringLiteral("av1")};
    static const QSet<QString> audioCodecs{QStringLiteral("aac"), QStringLiteral("mp3"),
                                           QStringLiteral("opus"), QStringLiteral("vorbis")};
    bool direct = containers.contains(container)
        && (video.isEmpty() || videoCodecs.contains(video.value(QLatin1String("codec")).toString()));
    if (!audio.isEmpty()) {
        direct = direct
            && audioCodecs.contains(audio.at(0).toObject().value(QLatin1String("codec")).toString());
    }
    info.insert(QStringLiteral("direct_play"), direct);
    return info;
}
} // namespace

QByteArray srtToWebVtt(const QByteArray &srt)
{
    QByteArray text = srt;
    if (text.startsWith("\xEF\xBB\xBF")) {
        text.remove(0, 3);
    }
    text.replace("\r\n", "\n");
    text.replace('\r', '\n');
    if (text.startsWith("WEBVTT")) {
        return text;
    }
    static const QRegularExpression cueTime(
        QStringLiteral("(\\d{1,2}:\\d{2}:\\d{2}),(\\d{3})"));
    QString converted = QString::fromUtf8(text);
    converted.replace(cueTime, QStringLiteral("\\1.\\2"));
    return "WEBVTT\n\n" + converted.toUtf8();
}

MediaTools::MediaTools(QString ffmpeg, QString ffprobe, QString workDirectory, QObject *parent)
    : QObject(parent)
    , m_ffmpeg(std::move(ffmpeg))
    , m_ffprobe(std::move(ffprobe))
    , m_workDirectory(std::move(workDirectory))
{
    // Segments of a previous run are worthless and possibly large.
    QDir(m_workDirectory).removeRecursively();
    QDir().mkpath(m_workDirectory);
    m_reaper.setInterval(5'000);
    connect(&m_reaper, &QTimer::timeout, this, &MediaTools::reap);
    m_reaper.start();
    m_readiness.setInterval(250);
    connect(&m_readiness, &QTimer::timeout, this, [this] {
        const QStringList ids = m_sessions.keys();
        for (const QString &id : ids) {
            checkReady(id);
        }
    });
}

MediaTools::~MediaTools()
{
    stopAll();
}

void MediaTools::setIdleTimeoutMs(int milliseconds)
{
    m_idleTimeoutMs = milliseconds;
    m_reaper.setInterval(std::clamp(milliseconds / 3, 100, 5'000));
}

void MediaTools::probe(const QString &path, std::function<void(QJsonObject)> done)
{
    const QFileInfo file(path);
    const QString key = QStringLiteral("%1|%2|%3")
                            .arg(path)
                            .arg(file.size())
                            .arg(file.lastModified().toMSecsSinceEpoch());
    if (const auto it = m_probeCache.constFind(key); it != m_probeCache.cend()) {
        done(it.value());
        return;
    }
    if (m_ffprobe.isEmpty()) {
        done(nameOnlyInfo(path));
        return;
    }
    auto *process = new QProcess(this);
    process->setProgram(m_ffprobe);
    process->setArguments({QStringLiteral("-v"), QStringLiteral("error"),
                           QStringLiteral("-print_format"), QStringLiteral("json"),
                           QStringLiteral("-show_format"), QStringLiteral("-show_streams"),
                           QStringLiteral("file:") + path});
    process->setStandardInputFile(QProcess::nullDevice());
    auto *timeout = new QTimer(process);
    timeout->setSingleShot(true);
    connect(timeout, &QTimer::timeout, process, [process] { process->kill(); });
    connect(process, &QProcess::finished, this,
            [this, process, key, path, done = std::move(done)](int exitCode, QProcess::ExitStatus status) {
                QJsonObject info = status == QProcess::NormalExit && exitCode == 0
                    ? parseProbe(process->readAllStandardOutput(), path)
                    : nameOnlyInfo(path);
                if (info.value(QLatin1String("probed")).toBool()) {
                    m_probeCache.insert(key, info);
                }
                process->deleteLater();
                done(info);
            });
    connect(process, &QProcess::errorOccurred, this, [process](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            emit process->finished(-1, QProcess::CrashExit);
        }
    });
    process->start();
    timeout->start(kProbeTimeoutMs);
}

QString MediaTools::startHls(const HlsRequest &request)
{
    // The same request again (a player re-reading the master playlist) joins
    // the live session.
    for (const auto &session : std::as_const(m_sessions)) {
        const HlsRequest &live = session->request;
        if (!session->failed && live.titleId == request.titleId && live.deviceId == request.deviceId
            && live.audioIndex == request.audioIndex
            && qAbs(live.startSeconds - request.startSeconds) < 0.5) {
            session->lastAccess = QDateTime::currentDateTimeUtc();
            return session->id;
        }
    }
    // One stream per device: what it played before is over.
    const QStringList ids = m_sessions.keys();
    for (const QString &id : ids) {
        if (m_sessions.value(id)->request.deviceId == request.deviceId) {
            stop(id);
        }
    }
    while (m_sessions.size() >= kMaxSessions) {
        QString oldest;
        QDateTime oldestAccess;
        for (const auto &session : std::as_const(m_sessions)) {
            if (oldest.isEmpty() || session->lastAccess < oldestAccess) {
                oldest = session->id;
                oldestAccess = session->lastAccess;
            }
        }
        stop(oldest);
    }

    auto session = std::make_shared<Session>();
    session->id = randomHex(12);
    session->request = request;
    session->directory = QDir(m_workDirectory).filePath(session->id);
    session->lastAccess = QDateTime::currentDateTimeUtc();
    session->startedAt = session->lastAccess;
    QDir().mkpath(session->directory);

    QStringList arguments{QStringLiteral("-nostdin"), QStringLiteral("-hide_banner"),
                          QStringLiteral("-loglevel"), QStringLiteral("error")};
    if (request.startSeconds > 0.0) {
        arguments << QStringLiteral("-ss") << QString::number(request.startSeconds, 'f', 3);
    }
    arguments << QStringLiteral("-i") << QStringLiteral("file:") + request.path << QStringLiteral("-map")
              << QStringLiteral("0:v:0?") << QStringLiteral("-map")
              << QStringLiteral("0:a:%1?").arg(request.audioIndex);
    if (request.copyVideo) {
        arguments << QStringLiteral("-c:v") << QStringLiteral("copy");
    } else {
        arguments << QStringLiteral("-c:v") << QStringLiteral("libx264") << QStringLiteral("-preset")
                  << QStringLiteral("veryfast") << QStringLiteral("-crf") << QStringLiteral("23")
                  << QStringLiteral("-pix_fmt") << QStringLiteral("yuv420p")
                  << QStringLiteral("-vf") << QStringLiteral("scale=-2:'min(1080,ih)'");
    }
    arguments << QStringLiteral("-c:a") << QStringLiteral("aac") << QStringLiteral("-ac")
              << QStringLiteral("2") << QStringLiteral("-b:a") << QStringLiteral("160k")
              << QStringLiteral("-sn") << QStringLiteral("-f") << QStringLiteral("hls")
              << QStringLiteral("-hls_time") << QStringLiteral("2")
              << QStringLiteral("-hls_list_size") << QStringLiteral("0")
              << QStringLiteral("-hls_playlist_type") << QStringLiteral("event")
              << QStringLiteral("-hls_flags") << QStringLiteral("independent_segments+temp_file")
              << QStringLiteral("-hls_segment_filename")
              << QDir(session->directory).filePath(QStringLiteral("seg%05d.ts"))
              << QDir(session->directory).filePath(QStringLiteral("index.m3u8"));

    auto *process = new QProcess(this);
    process->setProgram(m_ffmpeg);
    process->setArguments(arguments);
    process->setStandardInputFile(QProcess::nullDevice());
    process->setProcessChannelMode(QProcess::ForwardedErrorChannel);
    process->setStandardOutputFile(QProcess::nullDevice());
    session->process = process;
    const QString id = session->id;
    connect(process, &QProcess::finished, this, [this, id](int exitCode, QProcess::ExitStatus status) {
        const auto live = m_sessions.value(id);
        if (!live) {
            return;
        }
        live->process->deleteLater();
        live->process = nullptr;
        if (status != QProcess::NormalExit || exitCode != 0) {
            qCWarning(logServer) << "hls: encoder for session" << id << "ended with" << exitCode;
            live->failed = true;
        }
        checkReady(id);
    });
    connect(process, &QProcess::errorOccurred, this, [this, id](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart) {
            return;
        }
        if (const auto live = m_sessions.value(id)) {
            live->failed = true;
            checkReady(id);
        }
    });
    m_sessions.insert(id, session);
    process->start();
    qCInfo(logServer) << "hls: session" << id << "started for" << request.titleId;
    return id;
}

void MediaTools::whenReady(const QString &sessionId, std::function<void(bool)> done)
{
    const auto session = m_sessions.value(sessionId);
    if (!session) {
        done(false);
        return;
    }
    session->waiters.push_back(std::move(done));
    checkReady(sessionId);
    if (m_sessions.contains(sessionId) && !session->waiters.isEmpty()) {
        m_readiness.start();
    }
}

void MediaTools::checkReady(const QString &sessionId)
{
    const auto session = m_sessions.value(sessionId);
    if (!session || session->waiters.isEmpty()) {
        return;
    }
    // A growing (EVENT) playlist is a live one to a player, and a live
    // playlist starts three segments back from its end: Chromium's native
    // HLS refuses one that is shorter. The stream is ready at three
    // segments, or at whatever the encoder wrote once it is done.
    QFile playlist(QDir(session->directory).filePath(QStringLiteral("index.m3u8")));
    const QByteArray text = playlist.open(QIODevice::ReadOnly) ? playlist.readAll() : QByteArray();
    const bool done = session->process == nullptr && !session->failed;
    const bool ready = text.count("#EXTINF") >= kReadySegments || (done && text.contains(".ts"));
    const bool timedOut = session->startedAt.msecsTo(QDateTime::currentDateTimeUtc()) > kReadyTimeoutMs;
    if (!ready && !session->failed && !timedOut) {
        return;
    }
    const auto waiters = std::exchange(session->waiters, {});
    for (const auto &waiter : waiters) {
        waiter(ready);
    }
    bool anyWaiting = false;
    for (const auto &other : std::as_const(m_sessions)) {
        anyWaiting = anyWaiting || !other->waiters.isEmpty();
    }
    if (!anyWaiting) {
        m_readiness.stop();
    }
}

QString MediaTools::sessionFile(const QString &titleId, const QString &sessionId,
                                const QString &fileName)
{
    const auto session = m_sessions.value(sessionId);
    if (!session || session->request.titleId != titleId) {
        return {};
    }
    // Only the playlist and the encoder's own segment names; nothing that
    // could leave the session's directory.
    static const QRegularExpression allowed(QStringLiteral("^(index\\.m3u8|seg\\d{5}\\.ts)$"));
    if (!allowed.match(fileName).hasMatch()) {
        return {};
    }
    session->lastAccess = QDateTime::currentDateTimeUtc();
    return QDir(session->directory).filePath(fileName);
}

bool MediaTools::stopSession(const QString &titleId, const QString &sessionId)
{
    const auto session = m_sessions.value(sessionId);
    if (!session || session->request.titleId != titleId) {
        return false;
    }
    stop(sessionId);
    return true;
}

void MediaTools::terminate(QProcess *process)
{
    if (process == nullptr || process->state() == QProcess::NotRunning) {
        return;
    }
    process->terminate();
    // ffmpeg finishes the segment it is writing on SIGTERM; one that does not
    // stop in time is killed.
    QTimer::singleShot(kTerminateGraceMs, process, [process] {
        if (process->state() != QProcess::NotRunning) {
            process->kill();
        }
    });
}

void MediaTools::stop(const QString &sessionId)
{
    const auto session = m_sessions.take(sessionId);
    if (!session) {
        return;
    }
    for (const auto &waiter : std::exchange(session->waiters, {})) {
        waiter(false);
    }
    if (QProcess *process = session->process) {
        session->process = nullptr;
        process->disconnect(this);
        const QString directory = session->directory;
        connect(process, &QProcess::finished, process, [process, directory] {
            QDir(directory).removeRecursively();
            process->deleteLater();
        });
        terminate(process);
        if (process->state() == QProcess::NotRunning) {
            QDir(directory).removeRecursively();
            process->deleteLater();
        }
    } else {
        QDir(session->directory).removeRecursively();
    }
    qCInfo(logServer) << "hls: session" << sessionId << "stopped";
    emit sessionStopped(sessionId);
}

void MediaTools::stopAll()
{
    const QStringList ids = m_sessions.keys();
    QVector<QProcess *> running;
    for (const QString &id : ids) {
        if (QProcess *process = m_sessions.value(id)->process) {
            running.push_back(process);
        }
        stop(id);
    }
    // Shutdown waits for every encoder, so none outlives the server.
    for (QProcess *process : running) {
        if (!process->waitForFinished(kTerminateGraceMs)) {
            process->kill();
            process->waitForFinished(1'000);
        }
    }
    QDir(m_workDirectory).removeRecursively();
}

void MediaTools::reap()
{
    const QDateTime now = QDateTime::currentDateTimeUtc();
    const QStringList ids = m_sessions.keys();
    for (const QString &id : ids) {
        const auto session = m_sessions.value(id);
        if (session->waiters.isEmpty() && session->lastAccess.msecsTo(now) > m_idleTimeoutMs) {
            qCInfo(logServer) << "hls: session" << id << "idle, stopping";
            stop(id);
        }
    }
}

QVector<qint64> MediaTools::encoderProcessIds() const
{
    QVector<qint64> ids;
    for (const auto &session : m_sessions) {
        if (session->process != nullptr && session->process->state() != QProcess::NotRunning) {
            ids.push_back(session->process->processId());
        }
    }
    return ids;
}

} // namespace server
