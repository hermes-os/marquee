#include "server/MediaLibrary.hpp"

#include <QCryptographicHash>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRandomGenerator>

#include <algorithm>
#include <map>

#include "profiles/ContentPolicy.hpp"
#include "story/BranchingFilm.hpp"

namespace server
{
namespace
{
[[nodiscard]] QString hashedId(const QString &prefix, const QString &key)
{
    return prefix
        + QString::fromLatin1(
              QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha256).toHex().left(16));
}

[[nodiscard]] QString maturityName(int level)
{
    switch (level) {
    case 0: return QStringLiteral("kids");
    case 1: return QStringLiteral("family");
    case 2: return QStringLiteral("teen");
    default: return QStringLiteral("adult");
    }
}

[[nodiscard]] QString iso(const QDateTime &time)
{
    return time.isValid() ? time.toUTC().toString(Qt::ISODateWithMs) : QString();
}

/// Containers a phone or tablet browser plays without help when the codecs
/// inside are the common ones. Anything else is offered through HLS.
[[nodiscard]] bool directPlayContainer(const QString &suffix)
{
    static const QSet<QString> containers{QStringLiteral("mp4"), QStringLiteral("m4v"),
                                          QStringLiteral("mov"), QStringLiteral("webm")};
    return containers.contains(suffix);
}

[[nodiscard]] QJsonArray stringArray(const QStringList &values)
{
    QJsonArray array;
    for (const QString &value : values) {
        array.append(value);
    }
    return array;
}

void insertMetadata(QJsonObject &json, const MediaItem &item)
{
    json.insert(QStringLiteral("genres"), stringArray(content_policy::displayGenresOf(item)));
    if (!item.metadata) {
        return;
    }
    const TitleMetadata &metadata = *item.metadata;
    if (!metadata.overview.isEmpty()) {
        json.insert(QStringLiteral("overview"), metadata.overview);
    }
    if (!metadata.certification.isEmpty()) {
        json.insert(QStringLiteral("certification"), metadata.certification);
    }
    if (!metadata.director.isEmpty()) {
        json.insert(QStringLiteral("director"), metadata.director);
    }
    if (metadata.voteAverage) {
        json.insert(QStringLiteral("rating"), *metadata.voteAverage);
    }
    if (!metadata.collectionName.isEmpty()) {
        json.insert(QStringLiteral("collection"), metadata.collectionName);
    }
    QJsonArray cast;
    for (const CastMember &member : metadata.cast.mid(0, 8)) {
        cast.append(QJsonObject{{QStringLiteral("name"), member.name},
                                {QStringLiteral("character"), member.character}});
    }
    if (!cast.isEmpty()) {
        json.insert(QStringLiteral("cast"), cast);
    }
}
} // namespace

MediaLibrary::MediaLibrary()
    : m_epoch(QString::number(QRandomGenerator::system()->generate(), 36))
{
}

QString MediaLibrary::identityKey(const QString &name)
{
    return story::foldTitle(name);
}

QString MediaLibrary::movieKey(const MediaItem &item)
{
    const QString relative = item.relativePath;
    const qsizetype slash = relative.lastIndexOf(QLatin1Char('/'));
    if (slash > 0) {
        const QString folder = relative.left(slash);
        return identityKey(folder.mid(folder.lastIndexOf(QLatin1Char('/')) + 1));
    }
    return identityKey(QFileInfo(relative).completeBaseName());
}

bool MediaLibrary::visible(const LibraryTitle &title, int maturity)
{
    return content_policy::allows(maturity, title.item);
}

bool MediaLibrary::showVisible(const LibraryShow &show, int maturity) const
{
    return std::any_of(show.episodeIds.cbegin(), show.episodeIds.cend(), [&](const QString &id) {
        const LibraryTitle *episode = title(id);
        return episode != nullptr && visible(*episode, maturity);
    });
}

const LibraryTitle *MediaLibrary::title(const QString &id) const
{
    const auto it = m_titleIndex.constFind(id);
    return it == m_titleIndex.cend() ? nullptr : &m_titles.at(it.value());
}

const LibraryShow *MediaLibrary::show(const QString &id) const
{
    const auto it = m_showIndex.constFind(id);
    return it == m_showIndex.cend() ? nullptr : &m_shows.at(it.value());
}

QString MediaLibrary::titleIdForMedia(const QString &mediaId) const
{
    return m_mediaToTitle.value(mediaId);
}

QString MediaLibrary::cursor() const
{
    return QStringLiteral("%1.%2").arg(m_epoch).arg(m_revision);
}

void MediaLibrary::touch(const QString &id, const QByteArray &fingerprint)
{
    m_tombstones.remove(id);
    if (m_fingerprints.value(id) != fingerprint) {
        m_fingerprints.insert(id, fingerprint);
        m_revisions.insert(id, ++m_revision);
    }
}

void MediaLibrary::replace(const QVector<MediaItem> &items, const QStringList &unavailableRootIds)
{
    const QSet<QString> unavailable(unavailableRootIds.cbegin(), unavailableRootIds.cend());
    const auto bandersnatch = story::BranchingFilm::bandersnatch();

    // Identity keys first, in a fixed order, so two files claiming one key
    // are numbered the same way on every projection.
    struct Keyed
    {
        QString key;
        const MediaItem *item;
    };
    QVector<Keyed> keyed;
    keyed.reserve(items.size());
    for (const MediaItem &item : items) {
        const QString key = item.isEpisode()
            ? QStringLiteral("episode|%1|%2|%3")
                  .arg(identityKey(item.showName))
                  .arg(item.seasonNumber)
                  .arg(item.episodeNumber)
            : QStringLiteral("movie|%1").arg(movieKey(item));
        keyed.push_back({key, &item});
    }
    std::sort(keyed.begin(), keyed.end(), [](const Keyed &left, const Keyed &right) {
        if (left.key != right.key) {
            return left.key < right.key;
        }
        if (left.item->relativePath != right.item->relativePath) {
            return left.item->relativePath < right.item->relativePath;
        }
        return left.item->libraryRootId < right.item->libraryRootId;
    });

    QVector<LibraryTitle> titles;
    titles.reserve(keyed.size());
    QHash<QString, int> seen;
    for (const Keyed &entry : std::as_const(keyed)) {
        const MediaItem &item = *entry.item;
        const int duplicate = seen[entry.key]++;
        const QString key = duplicate == 0 ? entry.key
                                           : QStringLiteral("%1|%2").arg(entry.key).arg(duplicate);
        LibraryTitle title;
        title.id = hashedId(item.isEpisode() ? QStringLiteral("e-") : QStringLiteral("m-"), key);
        title.item = item;
        title.available = !unavailable.contains(item.libraryRootId);
        title.maturity = content_policy::maturityOf(item);
        title.story = item.isMovie() && bandersnatch && bandersnatch->matchesTitle(item.title, item.year);
        if (item.isEpisode()) {
            title.showId = hashedId(QStringLiteral("s-"),
                                    QStringLiteral("show|%1").arg(identityKey(item.showName)));
        }

        const QString suffix = QFileInfo(item.relativePath).suffix().toLower();
        qint64 durationMs = item.durationSeconds * 1000;
        if (durationMs <= 0 && item.isMovie() && item.metadata && item.metadata->runtimeMinutes > 0) {
            durationMs = qint64{item.metadata->runtimeMinutes} * 60'000;
        }
        QJsonObject json{
            {QStringLiteral("id"), title.id},
            {QStringLiteral("kind"), item.isEpisode() ? QStringLiteral("episode") : QStringLiteral("movie")},
            {QStringLiteral("title"), item.title},
            {QStringLiteral("sort_title"), item.sortTitle},
            {QStringLiteral("year"), item.year},
            {QStringLiteral("duration_ms"), durationMs},
            {QStringLiteral("added_at"), iso(item.modifiedAt)},
            {QStringLiteral("size"), item.fileSize},
            {QStringLiteral("container"), suffix},
            {QStringLiteral("direct_play"), directPlayContainer(suffix)},
            {QStringLiteral("maturity"), maturityName(title.maturity)},
            {QStringLiteral("maturity_level"), title.maturity},
            {QStringLiteral("story"), title.story},
            {QStringLiteral("available"), title.available},
            {QStringLiteral("artwork"),
             QJsonObject{{QStringLiteral("poster"), !item.displayPosterPath().isEmpty()},
                         {QStringLiteral("fanart"), !item.displayBackdropPath().isEmpty()},
                         {QStringLiteral("thumb"), !item.episodeStillAbsolutePath.isEmpty()
                                                       || !item.tmdbEpisodeStillAbsolutePath.isEmpty()
                                                       || (item.isMovie()
                                                           && !item.displayPosterPath().isEmpty())}}},
        };
        insertMetadata(json, item);
        if (item.isEpisode()) {
            json.insert(QStringLiteral("show_id"), title.showId);
            json.insert(QStringLiteral("show_title"), item.showName);
            json.insert(QStringLiteral("season"), item.seasonNumber);
            json.insert(QStringLiteral("episode"), item.episodeNumber);
            json.insert(QStringLiteral("episode_title"),
                        item.episodeTitle.isEmpty() && !item.tmdbEpisodeTitle.isEmpty()
                            ? item.tmdbEpisodeTitle
                            : item.displayEpisodeTitle());
            if (!item.episodeOverview.isEmpty()) {
                json.insert(QStringLiteral("episode_overview"), item.episodeOverview);
            }
            if (!item.episodeAirDate.isEmpty()) {
                json.insert(QStringLiteral("air_date"), item.episodeAirDate);
            }
        }
        title.json = json;
        titles.push_back(std::move(title));
    }
    std::sort(titles.begin(), titles.end(), [](const LibraryTitle &left, const LibraryTitle &right) {
        if (left.item.sortTitle != right.item.sortTitle) {
            return left.item.sortTitle < right.item.sortTitle;
        }
        return left.id < right.id;
    });

    // Shows, from their episodes.
    std::map<QString, QVector<const LibraryTitle *>> episodesByShow;
    for (const LibraryTitle &title : std::as_const(titles)) {
        if (!title.showId.isEmpty()) {
            episodesByShow[title.showId].push_back(&title);
        }
    }
    QVector<LibraryShow> shows;
    for (auto &[showId, episodes] : episodesByShow) {
        std::sort(episodes.begin(), episodes.end(), [](const LibraryTitle *left, const LibraryTitle *right) {
            if (left->item.seasonNumber != right->item.seasonNumber) {
                return left->item.seasonNumber < right->item.seasonNumber;
            }
            if (left->item.episodeNumber != right->item.episodeNumber) {
                return left->item.episodeNumber < right->item.episodeNumber;
            }
            return left->id < right->id;
        });
        const MediaItem &first = episodes.front()->item;
        LibraryShow show;
        show.id = showId;
        show.title = first.showName;
        QJsonArray seasons;
        int lastSeason = -1;
        int year = 0;
        QDateTime newest;
        bool poster = false;
        bool fanart = false;
        bool available = false;
        for (const LibraryTitle *episode : episodes) {
            show.episodeIds.push_back(episode->id);
            if (episode->item.seasonNumber != lastSeason) {
                lastSeason = episode->item.seasonNumber;
                seasons.append(lastSeason);
            }
            if (episode->item.year > 0 && (year == 0 || episode->item.year < year)) {
                year = episode->item.year;
            }
            if (!newest.isValid() || episode->item.modifiedAt > newest) {
                newest = episode->item.modifiedAt;
            }
            poster = poster || !episode->item.gridShowPosterPath().isEmpty();
            fanart = fanart || !episode->item.showBackdropAbsolutePath.isEmpty()
                || !episode->item.tmdbBackdropAbsolutePath.isEmpty();
            available = available || episode->available;
        }
        QJsonObject json{
            {QStringLiteral("id"), show.id},
            {QStringLiteral("kind"), QStringLiteral("show")},
            {QStringLiteral("title"), first.showName},
            {QStringLiteral("sort_title"), first.showName.toLower()},
            {QStringLiteral("year"), year},
            {QStringLiteral("added_at"), iso(newest)},
            {QStringLiteral("seasons"), seasons},
            {QStringLiteral("episode_count"), static_cast<int>(episodes.size())},
            {QStringLiteral("maturity"), maturityName(episodes.front()->maturity)},
            {QStringLiteral("maturity_level"), episodes.front()->maturity},
            {QStringLiteral("available"), available},
            {QStringLiteral("artwork"), QJsonObject{{QStringLiteral("poster"), poster},
                                                    {QStringLiteral("fanart"), fanart}}},
        };
        insertMetadata(json, first);
        show.json = json;
        shows.push_back(std::move(show));
    }

    // Revisions: what changed, what is new, what left.
    QSet<QString> present;
    for (const LibraryTitle &title : std::as_const(titles)) {
        present.insert(title.id);
        touch(title.id, QJsonDocument(title.json).toJson(QJsonDocument::Compact));
    }
    for (const LibraryShow &show : std::as_const(shows)) {
        present.insert(show.id);
        // A show's entry depends on which of its episodes a viewer may see,
        // so its revision follows its episodes' too.
        QByteArray fingerprint = QJsonDocument(show.json).toJson(QJsonDocument::Compact);
        for (const QString &episodeId : show.episodeIds) {
            fingerprint += episodeId.toLatin1();
        }
        touch(show.id, fingerprint);
    }
    const QStringList known = m_fingerprints.keys();
    for (const QString &id : known) {
        if (!present.contains(id)) {
            m_fingerprints.remove(id);
            m_revisions.remove(id);
            m_tombstones.insert(id, ++m_revision);
        }
    }

    m_titles = std::move(titles);
    m_shows = std::move(shows);
    m_titleIndex.clear();
    m_showIndex.clear();
    m_mediaToTitle.clear();
    for (qsizetype index = 0; index < m_titles.size(); ++index) {
        m_titleIndex.insert(m_titles.at(index).id, index);
        m_mediaToTitle.insert(m_titles.at(index).item.id, m_titles.at(index).id);
    }
    for (qsizetype index = 0; index < m_shows.size(); ++index) {
        m_showIndex.insert(m_shows.at(index).id, index);
    }
    m_hasProjection = true;
}

QJsonObject MediaLibrary::catalog(int maturity, const QString &cursor) const
{
    qint64 since = -1;
    const QStringList parts = cursor.split(QLatin1Char('.'));
    if (parts.size() == 2 && parts.at(0) == m_epoch) {
        bool ok = false;
        const qint64 revision = parts.at(1).toLongLong(&ok);
        if (ok && revision >= 0 && revision <= m_revision) {
            since = revision;
        }
    }
    const bool full = since < 0;

    QJsonArray titles;
    QJsonArray shows;
    QJsonArray removed;
    for (const LibraryTitle &title : m_titles) {
        if (!full && m_revisions.value(title.id) <= since) {
            continue;
        }
        if (visible(title, maturity)) {
            titles.append(title.json);
        } else if (!full) {
            // Changed into something this viewer may not see: drop it.
            removed.append(title.id);
        }
    }
    for (const LibraryShow &show : m_shows) {
        if (!full && m_revisions.value(show.id) <= since) {
            continue;
        }
        if (showVisible(show, maturity)) {
            shows.append(show.json);
        } else if (!full) {
            removed.append(show.id);
        }
    }
    if (!full) {
        for (auto it = m_tombstones.cbegin(); it != m_tombstones.cend(); ++it) {
            if (it.value() > since) {
                removed.append(it.key());
            }
        }
    }
    return QJsonObject{{QStringLiteral("cursor"), this->cursor()},
                       {QStringLiteral("full"), full},
                       {QStringLiteral("titles"), titles},
                       {QStringLiteral("shows"), shows},
                       {QStringLiteral("removed"), removed}};
}

} // namespace server
