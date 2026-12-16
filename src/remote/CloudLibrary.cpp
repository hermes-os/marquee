#include "remote/CloudLibrary.hpp"

#include <QJsonDocument>
#include <QRegularExpression>
#include <QUrlQuery>

#include <algorithm>
#include <utility>

#include "remote/ApiClient.hpp"
#include "remote/RemoteServers.hpp"

namespace
{
[[nodiscard]] QString stateLabel(const remote::CloudJob &job)
{
    static const QHash<QString, QString> labels{
        {QStringLiteral("queued"), QStringLiteral("Queued")},
        {QStringLiteral("discovering"), QStringLiteral("Searching")},
        {QStringLiteral("awaiting_source_selection"), QStringLiteral("Waiting for a source")},
        {QStringLiteral("acquiring"), QStringLiteral("Downloading")},
        {QStringLiteral("downloading"), QStringLiteral("Downloading")},
        {QStringLiteral("transcoding"), QStringLiteral("Converting")},
        {QStringLiteral("organizing"), QStringLiteral("Adding to the library")},
        {QStringLiteral("importing"), QStringLiteral("Adding to the library")},
        {QStringLiteral("ingesting"), QStringLiteral("Adding to the library")},
        {QStringLiteral("complete"), QStringLiteral("In your library")},
        {QStringLiteral("completed"), QStringLiteral("In your library")},
        {QStringLiteral("done"), QStringLiteral("In your library")},
        {QStringLiteral("failed"), QStringLiteral("Failed")},
        {QStringLiteral("cancelled"), QStringLiteral("Cancelled")},
        {QStringLiteral("canceled"), QStringLiteral("Cancelled")},
        {QStringLiteral("interrupted"), QStringLiteral("Interrupted")}};
    if (const auto label = labels.constFind(job.state); label != labels.constEnd()) {
        return *label;
    }
    if (job.succeeded) {
        return QStringLiteral("In your library");
    }
    QString words = job.state;
    words.replace(QLatin1Char('_'), QLatin1Char(' '));
    if (!words.isEmpty()) {
        words[0] = words[0].toUpper();
    }
    return words;
}
}

CloudLibrary::CloudLibrary(RemoteServers *servers, QObject *parent)
    : QObject(parent), m_servers(servers)
{
    m_poll.setSingleShot(true);
    connect(&m_poll, &QTimer::timeout, this, &CloudLibrary::refreshJobs);
    m_seasonPause.setSingleShot(true);
    m_seasonPause.setInterval(600);
    connect(&m_seasonPause, &QTimer::timeout, this, &CloudLibrary::searchSeason);
    connect(m_servers, &RemoteServers::statusChanged, this, &CloudLibrary::reconsider);
    connect(m_servers, &RemoteServers::countChanged, this, &CloudLibrary::reconsider);
    reconsider();
}

bool CloudLibrary::available() const
{
    return m_available;
}

QString CloudLibrary::serverName() const
{
    return m_available ? m_servers->displayName(m_serverId) : QString();
}

QString CloudLibrary::serverId() const
{
    // The first enabled server that is connected, offers the cloud library,
    // and lets this device's token use it.
    for (const RemoteEndpoint &endpoint : m_servers->endpoints()) {
        const RemoteServers::State state = m_servers->state(endpoint.serverId);
        if (state.status == QLatin1String("online") && state.cloudLibrary && !state.restricted) {
            return endpoint.serverId;
        }
    }
    return {};
}

void CloudLibrary::reconsider()
{
    const QString chosen = m_profileRestricted ? QString() : serverId();
    const bool available = !chosen.isEmpty();
    if (available == m_available && chosen == m_serverId) {
        return;
    }
    const bool serverChanged = chosen != m_serverId;
    m_available = available;
    m_serverId = chosen;
    if (!available || serverChanged) {
        clear();
    }
    emit availableChanged();
    if (m_available) {
        refreshJobs();
    } else {
        m_poll.stop();
    }
}

void CloudLibrary::clear()
{
    ++m_searchSerial;
    m_query.clear();
    m_results.clear();
    m_showResults.clear();
    closeShow();
    m_jobs.clear();
    m_runningJobs.clear();
    m_jobsLoaded = false;
    if (m_searching) {
        m_searching = false;
        emit searchingChanged();
    }
    setMessage(QString());
    emit resultsChanged();
    emit jobsChanged();
}

void CloudLibrary::setProfileRestricted(bool restricted)
{
    if (m_profileRestricted == restricted) {
        return;
    }
    m_profileRestricted = restricted;
    reconsider();
}

void CloudLibrary::setWatching(bool watching)
{
    if (m_watching == watching) {
        return;
    }
    m_watching = watching;
    if (m_watching && m_available) {
        refreshJobs();
    } else {
        schedulePoll();
    }
}

void CloudLibrary::setIntervalsForTest(int watchingMs, int backgroundMs, int seasonPauseMs)
{
    m_watchingIntervalMs = watchingMs;
    m_backgroundIntervalMs = backgroundMs;
    m_seasonPause.setInterval(seasonPauseMs);
}

void CloudLibrary::setSearchKind(const QString &kind)
{
    const QString next = kind == QLatin1String("show") ? QStringLiteral("show")
                                                       : QStringLiteral("movie");
    if (next == m_searchKind) {
        return;
    }
    m_searchKind = next;
    // The other kind's results are not this kind's to request.
    ++m_searchSerial;
    closeShow();
    m_results.clear();
    m_showResults.clear();
    if (m_searching) {
        m_searching = false;
        emit searchingChanged();
    }
    setMessage(QString());
    emit resultsChanged();
    emit searchKindChanged();
}

QVariantList CloudLibrary::results() const
{
    QVariantList list;
    for (const remote::CloudResult &result : m_results) {
        QString action;
        if (result.show) {
            action = QStringLiteral("open");
        } else if (!result.request.isEmpty()) {
            action = QStringLiteral("request");
        } else if (!m_show && m_searchKind == QLatin1String("movie")) {
            action = QStringLiteral("needsYear");
        } else {
            action = QStringLiteral("unavailable");
        }
        list.append(QVariantMap{{QStringLiteral("title"), result.title},
                                {QStringLiteral("detail"), result.detail},
                                {QStringLiteral("kind"), result.kind},
                                {QStringLiteral("requestable"), !result.request.isEmpty()},
                                {QStringLiteral("action"), action}});
    }
    return list;
}

QVariantList CloudLibrary::jobs() const
{
    QVariantList list;
    for (const remote::CloudJob &job : m_jobs) {
        list.append(QVariantMap{{QStringLiteral("id"), job.id},
                                {QStringLiteral("title"), job.title},
                                {QStringLiteral("state"), job.state},
                                {QStringLiteral("stateLabel"), stateLabel(job)},
                                {QStringLiteral("progress"), job.progress},
                                {QStringLiteral("active"), job.active},
                                {QStringLiteral("succeeded"), job.succeeded},
                                {QStringLiteral("message"), job.message}});
    }
    return list;
}

void CloudLibrary::search(const QString &text)
{
    if (!m_available) {
        return;
    }
    QString words = text.simplified();
    if (words.isEmpty()) {
        return;
    }
    QUrlQuery query;
    static const QRegularExpression trailingYear(QStringLiteral("^(.*\\S)\\s+\\(?((?:19|20)\\d\\d)\\)?$"));
    if (const QRegularExpressionMatch match = trailingYear.match(words);
        match.hasMatch() && m_searchKind == QLatin1String("movie")) {
        words = match.captured(1);
        query.addQueryItem(QStringLiteral("year"), match.captured(2));
    }
    query.addQueryItem(QStringLiteral("q"), words);
    query.addQueryItem(QStringLiteral("kind"), m_searchKind);
    if (m_servers->config(m_serverId) == nullptr) {
        return;
    }
    m_query = text.simplified();
    closeShow();
    m_showResults.clear();
    runSearch(query, QStringLiteral("Nothing found for “%1”.").arg(m_query));
}

void CloudLibrary::runSearch(const QUrlQuery &query, const QString &emptyMessage)
{
    const ServerConfig *server = m_servers->config(m_serverId);
    if (server == nullptr) {
        return;
    }
    m_results.clear();
    emit resultsChanged();
    if (!m_searching) {
        m_searching = true;
        emit searchingChanged();
    }
    setMessage(QString());
    const quint64 serial = ++m_searchSerial;
    QUrl url = remote::apiUrl(server->baseUrl, QStringLiteral("cloud/search"));
    url.setQuery(query);
    remote::send(m_network, this,
                 remote::Request{.verb = "GET",
                                 .url = url,
                                 .token = m_servers->token(m_serverId),
                                 .timeoutMs = m_timeoutMs * 2},
                 [this, serial, emptyMessage](const remote::Reply &reply) {
                     if (serial != m_searchSerial || !m_available) {
                         return;
                     }
                     m_searching = false;
                     emit searchingChanged();
                     if (!reply.ok()) {
                         setMessage(reply.error);
                         return;
                     }
                     m_results = remote::parseCloudSearch(reply.json());
                     const bool anyRequestable =
                         std::any_of(m_results.cbegin(), m_results.cend(),
                                     [](const remote::CloudResult &result) {
                                         return !result.request.isEmpty();
                                     });
                     if (m_results.isEmpty()) {
                         setMessage(emptyMessage);
                     } else if (m_show && !anyRequestable && m_show->year <= 0) {
                         setMessage(QStringLiteral("%1 has no year on TMDb, so the server cannot "
                                                   "request it.")
                                        .arg(m_show->name));
                     } else if (!m_show && m_searchKind == QLatin1String("movie") && !anyRequestable) {
                         setMessage(QStringLiteral("Add the year to request a movie, as in “%1 1999”.")
                                        .arg(m_query));
                     }
                     emit resultsChanged();
                 });
}

void CloudLibrary::request(int index)
{
    if (!m_available || index < 0 || index >= m_results.size()) {
        return;
    }
    const remote::CloudResult result = m_results.at(index);
    if (result.show && !m_show) {
        // Opened at its first season; the season steps from there.
        m_showResults = m_results;
        m_show = result.show;
        m_season = 1;
        emit showChanged();
        searchSeason();
        return;
    }
    if (result.request.isEmpty()) {
        setMessage(QStringLiteral("That result cannot be requested."));
        return;
    }
    const ServerConfig *server = m_servers->config(m_serverId);
    if (server == nullptr) {
        return;
    }
    setMessage(QStringLiteral("Requesting %1…").arg(result.title));
    remote::send(m_network, this,
                 remote::Request{.verb = "POST",
                                 .url = remote::apiUrl(server->baseUrl,
                                                       QStringLiteral("cloud/requests")),
                                 .token = m_servers->token(m_serverId),
                                 .body = QJsonDocument(result.request).toJson(QJsonDocument::Compact),
                                 .timeoutMs = m_timeoutMs},
                 [this, title = result.title](const remote::Reply &reply) {
                     if (!m_available) {
                         return;
                     }
                     if (!reply.ok()) {
                         setMessage(reply.error);
                         return;
                     }
                     setMessage(QStringLiteral("Requested %1. It appears in the queue below.").arg(title));
                     const remote::CloudJob job =
                         remote::parseCloudJob(reply.json().value(QLatin1String("job")).toObject());
                     if (!job.id.isEmpty()) {
                         QVector<remote::CloudJob> jobs = m_jobs;
                         jobs.erase(std::remove_if(jobs.begin(), jobs.end(),
                                                   [&job](const remote::CloudJob &known) {
                                                       return known.id == job.id;
                                                   }),
                                    jobs.end());
                         jobs.prepend(job);
                         applyJobs(jobs);
                     }
                     refreshJobs();
                 });
}

void CloudLibrary::stepSeason(int delta)
{
    if (!m_available || !m_show) {
        return;
    }
    const int next = std::clamp(m_season + delta, 1, 99);
    if (next == m_season) {
        return;
    }
    m_season = next;
    emit showChanged();
    // A run of steps lists only the season it ends on, and nothing of the
    // season left stays to be requested by mistake.
    ++m_searchSerial;
    m_results.clear();
    emit resultsChanged();
    setMessage(QString());
    if (!m_searching) {
        m_searching = true;
        emit searchingChanged();
    }
    m_seasonPause.start();
}

void CloudLibrary::searchSeason()
{
    m_seasonPause.stop();
    if (!m_available || !m_show) {
        return;
    }
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("q"), m_show->name);
    query.addQueryItem(QStringLiteral("kind"), QStringLiteral("tv"));
    query.addQueryItem(QStringLiteral("season"), QString::number(m_season));
    query.addQueryItem(QStringLiteral("tmdb_id"), QString::number(m_show->tmdbId));
    if (m_show->year > 0) {
        query.addQueryItem(QStringLiteral("year"), QString::number(m_show->year));
    }
    runSearch(query, QStringLiteral("Nothing found for season %1 of %2.")
                         .arg(m_season)
                         .arg(m_show->name));
}

void CloudLibrary::leaveShow()
{
    if (!m_show) {
        return;
    }
    ++m_searchSerial;
    closeShow();
    m_results = std::exchange(m_showResults, {});
    if (m_searching) {
        m_searching = false;
        emit searchingChanged();
    }
    setMessage(QString());
    emit resultsChanged();
}

void CloudLibrary::closeShow()
{
    m_seasonPause.stop();
    if (m_show) {
        m_show.reset();
        m_season = 1;
        emit showChanged();
    }
}

void CloudLibrary::cancel(const QString &jobId)
{
    const ServerConfig *server = m_servers->config(m_serverId);
    if (!m_available || server == nullptr || jobId.isEmpty()) {
        return;
    }
    remote::send(m_network, this,
                 remote::Request{.verb = "DELETE",
                                 .url = remote::apiUrl(server->baseUrl,
                                                       QStringLiteral("cloud/jobs/")
                                                           + remote::segment(jobId)),
                                 .token = m_servers->token(m_serverId),
                                 .timeoutMs = m_timeoutMs},
                 [this](const remote::Reply &reply) {
                     if (!m_available) {
                         return;
                     }
                     if (!reply.ok()) {
                         setMessage(reply.error);
                     }
                     refreshJobs();
                 });
}

void CloudLibrary::refreshJobs()
{
    const ServerConfig *server = m_servers->config(m_serverId);
    if (!m_available || server == nullptr || m_pollInFlight) {
        return;
    }
    m_poll.stop();
    m_pollInFlight = true;
    const QString askedOf = m_serverId;
    remote::send(m_network, this,
                 remote::Request{.verb = "GET",
                                 .url = remote::apiUrl(server->baseUrl, QStringLiteral("cloud/jobs")),
                                 .token = m_servers->token(m_serverId),
                                 .timeoutMs = m_timeoutMs},
                 [this, askedOf](const remote::Reply &reply) {
                     m_pollInFlight = false;
                     if (!m_available || askedOf != m_serverId) {
                         return;
                     }
                     if (reply.ok()) {
                         applyJobs(remote::parseCloudJobs(reply.json()));
                     }
                     schedulePoll();
                 });
}

void CloudLibrary::applyJobs(const QVector<remote::CloudJob> &jobs)
{
    bool finished = false;
    QSet<QString> running;
    for (const remote::CloudJob &job : jobs) {
        if (job.active) {
            running.insert(job.id);
        } else if (job.succeeded && m_runningJobs.contains(job.id)) {
            // Seen running and now in the library: once per job.
            finished = true;
        }
    }
    m_runningJobs = running;
    m_jobs = jobs;
    m_jobsLoaded = true;
    emit jobsChanged();
    if (finished) {
        emit ingestFinished(m_serverId);
    }
}

void CloudLibrary::schedulePoll()
{
    if (!m_available) {
        m_poll.stop();
        return;
    }
    if (m_watching) {
        m_poll.start(m_watchingIntervalMs);
    } else if (!m_runningJobs.isEmpty()) {
        // Off screen, a running job is still watched, more slowly, so the
        // library refreshes when it lands.
        m_poll.start(m_backgroundIntervalMs);
    } else {
        m_poll.stop();
    }
}

void CloudLibrary::setMessage(const QString &message)
{
    if (m_message == message) {
        return;
    }
    m_message = message;
    emit messageChanged();
}
