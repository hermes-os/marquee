#include "remote/MediaApi.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QLocale>
#include <QRegularExpression>
#include <QUrlQuery>

#include <algorithm>
#include <cmath>

namespace remote
{
namespace
{
[[nodiscard]] QString text(const QJsonObject &object, const char *key)
{
    return object.value(QLatin1String(key)).toString().trimmed();
}

[[nodiscard]] qint64 number(const QJsonObject &object, const char *key)
{
    const QJsonValue value = object.value(QLatin1String(key));
    if (value.isDouble()) {
        return static_cast<qint64>(value.toDouble());
    }
    if (value.isString()) {
        return value.toString().toLongLong();
    }
    return 0;
}

[[nodiscard]] QString firstText(const QJsonObject &object, std::initializer_list<const char *> keys)
{
    for (const char *key : keys) {
        if (const QString value = text(object, key); !value.isEmpty()) {
            return value;
        }
    }
    return {};
}

[[nodiscard]] QDateTime timeOf(const QString &value)
{
    if (value.isEmpty()) {
        return {};
    }
    QDateTime parsed = QDateTime::fromString(value, Qt::ISODateWithMs);
    if (!parsed.isValid()) {
        parsed = QDateTime::fromString(value, Qt::ISODate);
    }
    return parsed.isValid() ? parsed.toUTC() : QDateTime();
}

[[nodiscard]] QString humanSize(qint64 bytes)
{
    if (bytes <= 0) {
        return {};
    }
    return QLocale::c().formattedDataSize(bytes, 1, QLocale::DataSizeTraditionalFormat);
}
}

std::optional<Capabilities> parseCapabilities(const QJsonObject &object)
{
    Capabilities capabilities;
    capabilities.kind = firstText(object, {"kind", "server"});
    if (capabilities.kind.isEmpty()) {
        return std::nullopt;
    }
    capabilities.name = text(object, "name");
    capabilities.version = text(object, "version");
    capabilities.hls = object.value(QLatin1String("hls")).toBool();
    capabilities.cloudLibrary = object.value(QLatin1String("cloud_library")).toBool();
    // Marquee names the scope (`full`, `kids`); Tape Machine describes it.
    const QJsonValue scope = object.value(QLatin1String("scope"));
    if (scope.isString()) {
        capabilities.restricted = scope.toString() != QLatin1String("full");
    } else if (scope.isObject()) {
        const QJsonObject described = scope.toObject();
        capabilities.restricted = described.value(QLatin1String("restricted")).toBool()
            || !described.value(QLatin1String("cloud")).toBool(true);
    }
    return capabilities;
}

int maturityLevel(const QJsonValue &level, const QJsonValue &name)
{
    if (level.isDouble()) {
        const int value = level.toInt(-1);
        return value >= 0 && value <= 3 ? value : -1;
    }
    const QString word = name.toString().trimmed().toLower();
    if (word == QLatin1String("kids")) {
        return 0;
    }
    if (word == QLatin1String("family")) {
        return 1;
    }
    if (word == QLatin1String("teen")) {
        return 2;
    }
    if (word == QLatin1String("adult")) {
        return 3;
    }
    return -1;
}

RemoteTitle parseTitle(const QJsonObject &object)
{
    RemoteTitle title;
    title.remoteId = text(object, "id");
    const QString kind = text(object, "kind").toLower();
    title.kind = kind == QLatin1String("episode") ? QStringLiteral("episode") : QStringLiteral("movie");
    title.title = text(object, "title");
    title.sortTitle = text(object, "sort_title");
    title.year = static_cast<int>(number(object, "year"));

    if (title.isEpisode()) {
        // Marquee: `show_title`; Tape Machine: `show: {id, name, year}`.
        const QJsonObject show = object.value(QLatin1String("show")).toObject();
        title.showTitle = firstText(object, {"show_title"});
        if (title.showTitle.isEmpty()) {
            title.showTitle = text(show, "name");
        }
        title.showYear = static_cast<int>(number(show, "year"));
        if (title.showTitle.isEmpty()) {
            title.showTitle = title.title;
        }
        title.season = static_cast<int>(number(object, "season"));
        title.episode = static_cast<int>(number(object, "episode"));
        title.episodeTitle = text(object, "episode_title");
        title.episodeOverview = text(object, "episode_overview");
        title.airDate = text(object, "air_date");
        // An episode is listed under its show's name.
        title.title = title.showTitle;
    }

    title.durationMs = number(object, "duration_ms");
    title.size = object.contains(QLatin1String("size")) ? number(object, "size")
                                                         : number(object, "size_bytes");
    title.addedAt = timeOf(firstText(object, {"added_at", "modified_at"}));
    title.overview = text(object, "overview");
    for (const QJsonValue &genre : object.value(QLatin1String("genres")).toArray()) {
        if (const QString name = genre.toString().trimmed(); !name.isEmpty()) {
            title.genres.push_back(name);
        }
    }
    title.certification = text(object, "certification");
    if (const QJsonValue rating = object.value(QLatin1String("rating")); rating.isDouble()) {
        title.rating = rating.toDouble();
    }
    title.director = text(object, "director");
    for (const QJsonValue &value : object.value(QLatin1String("cast")).toArray()) {
        const QJsonObject member = value.toObject();
        const QString name = text(member, "name");
        if (!name.isEmpty()) {
            title.cast.push_back(CastMember{.name = name,
                                            .character = text(member, "character"),
                                            .profilePath = {},
                                            .personId = 0});
        }
    }
    title.collection = text(object, "collection");
    title.maturityLevel = maturityLevel(object.value(QLatin1String("maturity_level")),
                                        object.value(QLatin1String("maturity")));
    title.directPlay = object.value(QLatin1String("direct_play")).toBool(true);
    title.available = object.value(QLatin1String("available")).toBool(true);
    title.story = object.value(QLatin1String("story")).toBool();
    const QJsonObject artwork = object.value(QLatin1String("artwork")).toObject();
    title.hasPoster = artwork.value(QLatin1String("poster")).toBool();
    title.hasFanart = artwork.value(QLatin1String("fanart")).toBool();
    title.hasThumb = artwork.value(QLatin1String("thumb")).toBool();
    if (const QJsonValue subtitles = object.value(QLatin1String("subtitles")); subtitles.isArray()) {
        title.subtitlesJson = QJsonDocument(subtitles.toArray()).toJson(QJsonDocument::Compact);
    }
    return title;
}

std::optional<RemoteCatalogPage> parseCatalog(const QJsonObject &object)
{
    if (!object.value(QLatin1String("titles")).isArray()) {
        return std::nullopt;
    }
    RemoteCatalogPage page;
    page.cursor = object.value(QLatin1String("cursor")).isString()
        ? object.value(QLatin1String("cursor")).toString()
        : (object.value(QLatin1String("cursor")).isDouble()
               ? QString::number(object.value(QLatin1String("cursor")).toInteger())
               : QString());
    page.full = object.value(QLatin1String("full")).toBool(true);
    page.libraryAvailable = object.value(QLatin1String("library_available")).toBool(true);
    for (const QJsonValue &value : object.value(QLatin1String("titles")).toArray()) {
        page.titles.push_back(parseTitle(value.toObject()));
    }
    for (const QJsonValue &value : object.value(QLatin1String("removed")).toArray()) {
        if (const QString id = value.toString(); !id.isEmpty()) {
            page.removed.push_back(id);
        }
    }
    return page;
}

QVector<Profile> parseProfiles(const QJsonObject &object)
{
    QVector<Profile> profiles;
    for (const QJsonValue &value : object.value(QLatin1String("profiles")).toArray()) {
        const QJsonObject profile = value.toObject();
        const QString id = text(profile, "id");
        if (id.isEmpty()) {
            continue;
        }
        const int level = maturityLevel(profile.value(QLatin1String("maturity_level")),
                                        profile.value(QLatin1String("maturity")));
        profiles.push_back(Profile{.id = id, .name = text(profile, "name"),
                                   .maturity = level < 0 ? 3 : level});
    }
    return profiles;
}

QString matchProfile(const QString &localId, const QString &localName,
                     const QVector<Profile> &serverProfiles)
{
    for (const Profile &profile : serverProfiles) {
        if (profile.id == localId) {
            return profile.id;
        }
    }
    const QString name = localName.trimmed();
    if (name.isEmpty()) {
        return {};
    }
    for (const Profile &profile : serverProfiles) {
        if (profile.name.trimmed().compare(name, Qt::CaseInsensitive) == 0) {
            return profile.id;
        }
    }
    return {};
}

QVector<WatchEntry> parseWatchState(const QJsonObject &object)
{
    QVector<WatchEntry> entries;
    for (const QJsonValue &value : object.value(QLatin1String("entries")).toArray()) {
        const QJsonObject entry = value.toObject();
        WatchEntry parsed{.remoteId = firstText(entry, {"id", "title_id"}),
                          .positionMs = std::max<qint64>(0, number(entry, "position_ms")),
                          .durationMs = std::max<qint64>(0, number(entry, "duration_ms")),
                          .watched = entry.value(QLatin1String("watched")).toBool(),
                          .updatedAt = timeOf(text(entry, "updated_at"))};
        if (!parsed.remoteId.isEmpty() && parsed.updatedAt.isValid()) {
            entries.push_back(parsed);
        }
    }
    return entries;
}

QJsonObject watchStateBody(const QVector<WatchEntry> &entries)
{
    QJsonArray array;
    for (const WatchEntry &entry : entries) {
        QJsonObject object{{QStringLiteral("id"), entry.remoteId},
                           {QStringLiteral("title_id"), entry.remoteId},
                           {QStringLiteral("position_ms"), entry.positionMs},
                           {QStringLiteral("watched"), entry.watched},
                           {QStringLiteral("updated_at"),
                            entry.updatedAt.toUTC().toString(Qt::ISODateWithMs)}};
        if (entry.durationMs > 0) {
            object.insert(QStringLiteral("duration_ms"), entry.durationMs);
        }
        array.append(object);
    }
    return QJsonObject{{QStringLiteral("entries"), array}};
}

QVector<Subtitle> parseSubtitles(const QJsonValue &value)
{
    const QJsonArray list = value.isArray()
        ? value.toArray()
        : value.toObject().value(QLatin1String("subtitles")).toArray();
    QVector<Subtitle> subtitles;
    for (const QJsonValue &item : list) {
        const QJsonObject entry = item.toObject();
        // Tape Machine fetches a track by its `id`, Marquee by its `index`.
        QString key = text(entry, "id");
        if (key.isEmpty() && entry.value(QLatin1String("index")).isDouble()) {
            key = QString::number(entry.value(QLatin1String("index")).toInt());
        }
        static const QRegularExpression safe(QStringLiteral("^[A-Za-z0-9_.-]{1,64}$"));
        if (!safe.match(key).hasMatch()) {
            continue;
        }
        const QString format = text(entry, "format").toLower();
        QString file;
        if (format == QLatin1String("srt") || format == QLatin1String("vtt")) {
            file = key + QLatin1Char('.') + format;
        } else if (const QString vtt = text(entry, "vtt"); safe.match(vtt).hasMatch()) {
            file = vtt;
        } else {
            file = key + QStringLiteral(".vtt");
        }
        subtitles.push_back(Subtitle{.key = key,
                                     .language = text(entry, "language"),
                                     .label = firstText(entry, {"label", "language"}),
                                     .file = file});
    }
    return subtitles;
}

QVector<CloudResult> parseCloudSearch(const QJsonObject &object)
{
    QVector<CloudResult> results;
    const QString listKind = text(object, "kind");
    for (const QJsonValue &value : object.value(QLatin1String("results")).toArray()) {
        const QJsonObject entry = value.toObject();
        CloudResult result;
        result.title = firstText(entry, {"title", "name"});
        if (result.title.isEmpty()) {
            continue;
        }
        result.kind = firstText(entry, {"kind"});
        if (result.kind.isEmpty()) {
            result.kind = listKind;
        }
        QStringList detail;
        if (const qint64 year = number(entry, "year"); year > 0) {
            detail.push_back(QString::number(year));
        }
        if (const QString line = text(entry, "detail"); !line.isEmpty()) {
            detail.push_back(line);
        }
        if (const QString size = humanSize(number(entry, "size_bytes")); !size.isEmpty()) {
            detail.push_back(size);
        }
        if (const QString overview = text(entry, "overview"); !overview.isEmpty()) {
            detail.push_back(overview);
        }
        result.detail = detail.join(QStringLiteral(" · "));
        if (const QJsonObject show = entry.value(QLatin1String("show")).toObject();
            number(show, "tmdb_id") > 0) {
            result.kind = QStringLiteral("show");
            result.show = CloudShow{.tmdbId = number(show, "tmdb_id"),
                                    .name = firstText(show, {"name"}),
                                    .year = static_cast<int>(number(show, "year"))};
            if (result.show->name.isEmpty()) {
                result.show->name = result.title;
            }
        }
        // Tape Machine hands back the exact request to send; Marquee's
        // contract names the title by id.
        if (result.show) {
            // A show is opened, never requested whole.
        } else if (const QJsonValue request = entry.value(QLatin1String("request")); request.isObject()) {
            result.request = request.toObject();
        } else if (const QString id = text(entry, "id"); !id.isEmpty()) {
            result.request = QJsonObject{{QStringLiteral("id"), id},
                                         {QStringLiteral("title"), result.title},
                                         {QStringLiteral("kind"), result.kind}};
        }
        results.push_back(result);
    }
    return results;
}

CloudJob parseCloudJob(const QJsonObject &object)
{
    CloudJob job;
    job.id = text(object, "id");
    job.title = text(object, "title");
    job.state = firstText(object, {"state", "status"}).toLower();
    double progress = object.value(QLatin1String("progress")).toDouble();
    if (!std::isfinite(progress) || progress < 0.0) {
        progress = 0.0;
    }
    // Some servers count in percent.
    job.progress = std::min(progress > 1.0 ? progress / 100.0 : progress, 1.0);
    static const QStringList finished{QStringLiteral("complete"),  QStringLiteral("completed"),
                                      QStringLiteral("done"),      QStringLiteral("finished"),
                                      QStringLiteral("imported"),  QStringLiteral("ingested"),
                                      QStringLiteral("succeeded"), QStringLiteral("available")};
    static const QStringList ended{QStringLiteral("failed"), QStringLiteral("cancelled"),
                                   QStringLiteral("canceled"), QStringLiteral("interrupted"),
                                   QStringLiteral("error")};
    job.succeeded = finished.contains(job.state);
    if (const QJsonValue active = object.value(QLatin1String("active")); active.isBool()) {
        job.active = active.toBool();
    } else {
        job.active = !job.succeeded && !ended.contains(job.state);
    }
    if (job.succeeded) {
        job.progress = 1.0;
    }
    job.message = firstText(object, {"error", "status_text", "message"});
    if (job.message.isEmpty() && object.value(QLatin1String("status")).isString()
        && object.contains(QLatin1String("state"))) {
        job.message = text(object, "status");
    }
    return job;
}

QVector<CloudJob> parseCloudJobs(const QJsonObject &object)
{
    QVector<CloudJob> jobs;
    for (const QJsonValue &value : object.value(QLatin1String("jobs")).toArray()) {
        CloudJob job = parseCloudJob(value.toObject());
        if (!job.id.isEmpty()) {
            jobs.push_back(job);
        }
    }
    return jobs;
}

QString errorCode(const QByteArray &body)
{
    const QJsonObject object = QJsonDocument::fromJson(body).object();
    const QJsonValue error = object.value(QLatin1String("error"));
    if (error.isString()) {
        return error.toString();
    }
    return error.toObject().value(QLatin1String("code")).toString();
}

QString errorMessage(const QByteArray &body, int status)
{
    const QJsonObject object = QJsonDocument::fromJson(body).object();
    const QJsonValue error = object.value(QLatin1String("error"));
    QString message = object.value(QLatin1String("message")).toString();
    if (message.isEmpty() && error.isObject()) {
        message = error.toObject().value(QLatin1String("message")).toString();
    }
    if (!message.isEmpty()) {
        return message;
    }
    if (status >= 300 && status < 400) {
        return QStringLiteral("The address redirects elsewhere (%1), and Marquee does not follow it. "
                              "Check the server's address, and any sign-in in front of it.")
            .arg(status);
    }
    switch (status) {
    case 401:
        return QStringLiteral("The server did not accept this device's token. Pair again.");
    case 403:
        return QStringLiteral("The server does not allow this device to do that.");
    case 404:
        return QStringLiteral("The server does not offer that.");
    case 429:
        return QStringLiteral("Too many attempts. Wait a minute and try again.");
    case 503:
        return QStringLiteral("The server is still loading its library.");
    default:
        return QStringLiteral("The server answered with an error (%1).").arg(status);
    }
}

QUrl normalizeBaseUrl(const QString &text, QString *error)
{
    const auto fail = [error](const QString &message) {
        if (error != nullptr) {
            *error = message;
        }
        return QUrl();
    };
    QString input = text.trimmed();
    if (input.isEmpty()) {
        return fail(QStringLiteral("Enter the server's address."));
    }
    if (!input.contains(QLatin1String("://"))) {
        input.prepend(QLatin1String("http://"));
    }
    QUrl url(input, QUrl::StrictMode);
    const QString scheme = url.scheme().toLower();
    if (!url.isValid() || url.host().isEmpty()) {
        return fail(QStringLiteral("That is not a server address."));
    }
    if (scheme != QLatin1String("http") && scheme != QLatin1String("https")) {
        return fail(QStringLiteral("Use an http:// or https:// address."));
    }
    if (!url.userInfo().isEmpty()) {
        return fail(QStringLiteral("Leave the name and password out of the address; pair instead."));
    }
    url.setScheme(scheme);
    url.setQuery(QString());
    url.setFragment(QString());
    QString path = url.path();
    while (path.endsWith(QLatin1Char('/'))) {
        path.chop(1);
    }
    if (path.endsWith(QLatin1String("/api/v1"))) {
        path.chop(7);
    }
    url.setPath(path);
    if (error != nullptr) {
        error->clear();
    }
    return url;
}

QUrl apiUrl(const QUrl &base, const QString &path)
{
    QUrl url(base);
    QString relative = path;
    QString query;
    if (const qsizetype mark = relative.indexOf(QLatin1Char('?')); mark >= 0) {
        query = relative.mid(mark + 1);
        relative.truncate(mark);
    }
    QString basePath = url.path(QUrl::FullyEncoded);
    while (basePath.endsWith(QLatin1Char('/'))) {
        basePath.chop(1);
    }
    url.setPath(basePath + QStringLiteral("/api/v1/") + relative, QUrl::TolerantMode);
    if (!query.isEmpty()) {
        url.setQuery(query, QUrl::TolerantMode);
    }
    return url;
}

QString segment(const QString &value)
{
    return QString::fromLatin1(QUrl::toPercentEncoding(value));
}
}
