#include "server/MediaTools.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPointer>
#include <QProcess>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSet>

#ifdef Q_OS_UNIX
#include <csignal>
#include <sys/types.h>
#include <unistd.h>
#endif
#ifdef Q_OS_LINUX
#include <sys/prctl.h>
#endif

#include "server/HttpServer.hpp"
#include "server/ServerLog.hpp"

namespace server
{
namespace
{
constexpr int kProbeTimeoutMs = 20'000;
constexpr int kReadyTimeoutMs = 30'000;
constexpr int kTerminateGraceMs = 3'000;
// Encoders of either kind at once; a 2-core server has no room for more.
constexpr int kMaxEncoders = 4;
constexpr int kReadySegments = 3;

// A child process for ffmpeg or ffprobe. On Linux the kernel kills it when
// the server dies, even by SIGKILL and even while it is held stopped, so no
// encoder outlives a crashed server.
[[nodiscard]] QProcess *childProcess(QObject *parent)
{
    auto *process = new QProcess(parent);
#ifdef Q_OS_LINUX
    const pid_t server = getpid();
    process->setChildProcessModifier([server] {
        ::prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() != server) {
            _exit(1); // the server died before the line above
        }
    });
#endif
    return process;
}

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

/// One fragmented-MP4 encoder feeding one HTTP response. The response reads
/// what the encoder wrote as the socket drains; when the client stops reading
/// (a paused player) and too much is waiting, the encoder is held (SIGSTOP)
/// until the client reads again, so a pause costs neither memory nor CPU.
class EncoderStream final : public BodyStream
{
public:
    EncoderStream(MediaTools *tools, MediaTools::EncodeRequest request, QProcess *process)
        : m_tools(tools)
        , m_request(std::move(request))
        , m_process(process)
        , m_lastUsed(QDateTime::currentDateTimeUtc())
    {
        connect(process, &QProcess::readyReadStandardOutput, this, [this] {
            if (!m_held && m_process->bytesAvailable() > kHoldBytes) {
                hold(true);
            }
            emit readyRead();
        });
        connect(process, &QProcess::finished, this, [this](int exitCode, QProcess::ExitStatus status) {
            if (status == QProcess::NormalExit && exitCode == 0) {
                m_finished = true;
                emit readyRead();
                return;
            }
            qCWarning(logServer) << "stream: encoder for" << m_request.titleId << "ended with" << exitCode;
            abort();
        });
        connect(process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart) {
                abort();
            }
        });
    }

    ~EncoderStream() override { end(); }

    QByteArray read(qint64 maximum) override
    {
        if (m_process == nullptr) {
            return {};
        }
        QByteArray data = m_process->read(maximum);
        m_lastUsed = QDateTime::currentDateTimeUtc();
        if (m_held && m_process->bytesAvailable() < kResumeBytes) {
            hold(false);
        }
        return data;
    }

    [[nodiscard]] qint64 bytesReady() const override
    {
        return m_process != nullptr ? m_process->bytesAvailable() : 0;
    }

    [[nodiscard]] bool atEnd() const override { return m_finished && bytesReady() == 0; }

    /// Stops the encoder; the response ends cut short.
    void abort()
    {
        if (m_process == nullptr) {
            return;
        }
        end();
        emit failed();
    }

    [[nodiscard]] const MediaTools::EncodeRequest &request() const { return m_request; }
    [[nodiscard]] QDateTime lastUsed() const { return m_lastUsed; }
    [[nodiscard]] QProcess *process() const { return m_process; }

private:
    static constexpr qint64 kHoldBytes = 4 * 1024 * 1024;
    static constexpr qint64 kResumeBytes = 1024 * 1024;

    void hold(bool held)
    {
#ifdef Q_OS_UNIX
        if (m_process->state() == QProcess::Running) {
            ::kill(static_cast<pid_t>(m_process->processId()), held ? SIGSTOP : SIGCONT);
        }
#endif
        m_held = held;
    }

    void end()
    {
        if (m_tools) {
            m_tools->m_streams.removeOne(this);
        }
        if (QProcess *process = std::exchange(m_process, nullptr)) {
            process->disconnect(this);
            if (m_tools) {
                m_tools->retire(process);
            }
            qCInfo(logServer) << "stream: encoder for" << m_request.titleId << "ended";
        }
        m_tools = nullptr;
    }

    QPointer<MediaTools> m_tools;
    MediaTools::EncodeRequest m_request;
    QProcess *m_process;
    QDateTime m_lastUsed;
    bool m_held{false};
    bool m_finished{false};
};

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
    auto *process = childProcess(this);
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

QStringList MediaTools::encoderArguments(const EncodeRequest &request, bool keepTimestamps) const
{
    QStringList arguments{QStringLiteral("-nostdin"), QStringLiteral("-hide_banner"),
                          QStringLiteral("-loglevel"), QStringLiteral("error")};
    if (request.startSeconds > 0.0) {
        arguments << QStringLiteral("-ss") << QString::number(request.startSeconds, 'f', 3);
    }
    if (keepTimestamps) {
        arguments << QStringLiteral("-copyts");
    }
    arguments << QStringLiteral("-i") << QStringLiteral("file:") + request.path << QStringLiteral("-map")
              << QStringLiteral("0:v:0?") << QStringLiteral("-map")
              << QStringLiteral("0:a:%1?").arg(request.audioIndex);
    if (request.copyVideo) {
        arguments << QStringLiteral("-c:v") << QStringLiteral("copy");
    } else {
        // A keyframe every two seconds: short HLS segments and MP4
        // fragments, so the first one is ready soon.
        arguments << QStringLiteral("-c:v") << QStringLiteral("libx264") << QStringLiteral("-preset")
                  << QStringLiteral("veryfast") << QStringLiteral("-crf") << QStringLiteral("23")
                  << QStringLiteral("-pix_fmt") << QStringLiteral("yuv420p")
                  << QStringLiteral("-vf") << QStringLiteral("scale=-2:'min(1080,ih)'")
                  << QStringLiteral("-force_key_frames")
                  << QStringLiteral("expr:if(isnan(prev_forced_t),1,gte(t,prev_forced_t+2))");
    }
    arguments << QStringLiteral("-c:a") << QStringLiteral("aac") << QStringLiteral("-ac")
              << QStringLiteral("2") << QStringLiteral("-b:a") << QStringLiteral("160k")
              << QStringLiteral("-sn");
    return arguments;
}

void MediaTools::makeRoomFor(const QString &deviceId)
{
    stopDevice(deviceId);
    while (m_sessions.size() + m_streams.size() >= kMaxEncoders) {
        QString oldestSession;
        EncoderStream *oldestStream = nullptr;
        QDateTime oldest;
        for (const auto &session : std::as_const(m_sessions)) {
            if (!oldest.isValid() || session->lastAccess < oldest) {
                oldestSession = session->id;
                oldest = session->lastAccess;
            }
        }
        for (EncoderStream *stream : std::as_const(m_streams)) {
            if (!oldest.isValid() || stream->lastUsed() < oldest) {
                oldestStream = stream;
                oldestSession.clear();
                oldest = stream->lastUsed();
            }
        }
        if (oldestStream != nullptr) {
            oldestStream->abort();
        } else {
            stop(oldestSession);
        }
    }
}

std::shared_ptr<BodyStream> MediaTools::startStream(const EncodeRequest &request)
{
    makeRoomFor(request.deviceId);
    // The file's own timestamps (`-copyts`, kept as they are by the muxer),
    // so a stream that starts part-way lands at its place on the timeline.
    QStringList arguments = encoderArguments(request, true);
    arguments << QStringLiteral("-f") << QStringLiteral("mp4") << QStringLiteral("-movflags")
              << QStringLiteral("frag_keyframe+empty_moov+default_base_moof+frag_discont")
              << QStringLiteral("-avoid_negative_ts") << QStringLiteral("disabled")
              << QStringLiteral("pipe:1");
    auto *process = childProcess(this);
    process->setProgram(m_ffmpeg);
    process->setArguments(arguments);
    process->setStandardInputFile(QProcess::nullDevice());
    process->setProcessChannelMode(QProcess::ForwardedErrorChannel);
    auto *stream = new EncoderStream(this, request, process);
    m_streams.push_back(stream);
    process->start();
    qCInfo(logServer) << "stream: encoder started for" << request.titleId << "at" << request.startSeconds;
    // Deleted later: the connection may drop it from inside its own signal.
    return {stream, [](BodyStream *body) { body->deleteLater(); }};
}

QString MediaTools::startHls(const EncodeRequest &request)
{
    // The same request again (a player re-reading the master playlist) joins
    // the live session.
    for (const auto &session : std::as_const(m_sessions)) {
        const EncodeRequest &live = session->request;
        if (!session->failed && live.titleId == request.titleId && live.deviceId == request.deviceId
            && live.audioIndex == request.audioIndex
            && qAbs(live.startSeconds - request.startSeconds) < 0.5) {
            session->lastAccess = QDateTime::currentDateTimeUtc();
            return session->id;
        }
    }
    makeRoomFor(request.deviceId);

    auto session = std::make_shared<Session>();
    session->id = randomHex(12);
    session->request = request;
    session->directory = QDir(m_workDirectory).filePath(session->id);
    session->lastAccess = QDateTime::currentDateTimeUtc();
    session->startedAt = session->lastAccess;
    QDir().mkpath(session->directory);

    QStringList arguments = encoderArguments(request, false);
    arguments << QStringLiteral("-f") << QStringLiteral("hls")
              << QStringLiteral("-hls_time") << QStringLiteral("2")
              << QStringLiteral("-hls_list_size") << QStringLiteral("0")
              << QStringLiteral("-hls_playlist_type") << QStringLiteral("event")
              << QStringLiteral("-hls_flags") << QStringLiteral("independent_segments+temp_file")
              << QStringLiteral("-hls_segment_filename")
              << QDir(session->directory).filePath(QStringLiteral("seg%05d.ts"))
              << QDir(session->directory).filePath(QStringLiteral("index.m3u8"));

    auto *process = childProcess(this);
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

QStringList MediaTools::activeDevices() const
{
    QStringList devices;
    for (const auto &session : m_sessions) {
        devices.push_back(session->request.deviceId);
    }
    for (const EncoderStream *stream : m_streams) {
        devices.push_back(stream->request().deviceId);
    }
    devices.removeDuplicates();
    return devices;
}

void MediaTools::stopDevice(const QString &deviceId)
{
    const QStringList ids = m_sessions.keys();
    for (const QString &id : ids) {
        if (m_sessions.value(id)->request.deviceId == deviceId) {
            stop(id);
        }
    }
    const QList<EncoderStream *> streams = m_streams;
    for (EncoderStream *stream : streams) {
        if (stream->request().deviceId == deviceId) {
            stream->abort();
        }
    }
}

void MediaTools::retire(QProcess *process)
{
    if (process == nullptr) {
        return;
    }
    if (process->state() == QProcess::NotRunning) {
        process->deleteLater();
        return;
    }
    m_retiring.push_back(process);
    connect(process, &QProcess::finished, this, [this, process] {
        m_retiring.removeOne(process);
        process->deleteLater();
    });
    // ffmpeg finishes the segment it is writing on SIGTERM; one that does not
    // stop in time is killed. A held encoder is let go so it sees the request.
    process->terminate();
#ifdef Q_OS_UNIX
    ::kill(static_cast<pid_t>(process->processId()), SIGCONT);
#endif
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
    const QString directory = session->directory;
    if (QProcess *process = std::exchange(session->process, nullptr);
        process != nullptr && process->state() != QProcess::NotRunning) {
        process->disconnect(this);
        connect(process, &QProcess::finished, process, [directory] { QDir(directory).removeRecursively(); });
        retire(process);
    } else {
        if (process != nullptr) {
            process->disconnect(this);
            retire(process);
        }
        QDir(directory).removeRecursively();
    }
    qCInfo(logServer) << "hls: session" << sessionId << "stopped";
    emit sessionStopped(sessionId);
}

void MediaTools::stopAll()
{
    const QStringList ids = m_sessions.keys();
    for (const QString &id : ids) {
        stop(id);
    }
    const QList<EncoderStream *> streams = m_streams;
    for (EncoderStream *stream : streams) {
        stream->abort();
    }
    // Shutdown waits for every encoder, those asked to stop earlier too, so
    // none outlives the server.
    const QVector<QProcess *> running = m_retiring;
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
    for (const EncoderStream *stream : m_streams) {
        if (stream->process() != nullptr && stream->process()->state() != QProcess::NotRunning) {
            ids.push_back(stream->process()->processId());
        }
    }
    return ids;
}

} // namespace server
