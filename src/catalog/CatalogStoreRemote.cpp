// The media-server half of CatalogStore: a server's titles are media_items
// rows under the server's root, and remote_titles holds what only a remote
// title has (catalog migration 9).

#include "catalog/CatalogStore.hpp"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QSqlError>
#include <QSqlQuery>
#include <QVariant>

#include <algorithm>
#include <memory>
#include <stdexcept>

#include "support/Logging.hpp"

namespace
{
[[nodiscard]] QString timestamp(const QDateTime &value)
{
    return value.toUTC().toString(Qt::ISODateWithMs);
}

[[nodiscard]] QSqlQuery prepare(QSqlDatabase &database, const QString &sql)
{
    QSqlQuery query(database);
    if (!query.prepare(sql)) {
        throw std::runtime_error(QStringLiteral("Unable to prepare %1: %2")
                                     .arg(sql.simplified(), query.lastError().text())
                                     .toStdString());
    }
    return query;
}

void run(QSqlQuery &query)
{
    if (!query.exec()) {
        throw std::runtime_error(QStringLiteral("SQL failed: %1; statement: %2")
                                     .arg(query.lastError().text(),
                                          query.lastQuery().simplified())
                                     .toStdString());
    }
}

void run(QSqlDatabase &database, const QString &sql)
{
    QSqlQuery query = prepare(database, sql);
    run(query);
}

[[nodiscard]] QVariant textOrNull(const QString &value)
{
    return value.isEmpty() ? QVariant() : QVariant(value);
}

[[nodiscard]] QString castJson(const QVector<CastMember> &cast)
{
    QJsonArray array;
    for (const CastMember &member : cast) {
        array.append(QJsonObject{{QStringLiteral("name"), member.name},
                                 {QStringLiteral("character"), member.character}});
    }
    return QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact));
}

[[nodiscard]] QVector<CastMember> castFromJson(const QString &json)
{
    QVector<CastMember> cast;
    const QJsonArray array = QJsonDocument::fromJson(json.toUtf8()).array();
    for (const QJsonValue &value : array) {
        const QJsonObject member = value.toObject();
        const QString name = member.value(QLatin1String("name")).toString();
        if (!name.isEmpty()) {
            cast.push_back(CastMember{.name = name,
                                      .character = member.value(QLatin1String("character")).toString(),
                                      .profilePath = {},
                                      .personId = 0});
        }
    }
    return cast;
}

[[nodiscard]] QString genresJson(const QStringList &genres)
{
    return QString::fromUtf8(
        QJsonDocument(QJsonArray::fromStringList(genres)).toJson(QJsonDocument::Compact));
}

[[nodiscard]] QStringList genresFromJson(const QString &json)
{
    QStringList genres;
    for (const QJsonValue &value : QJsonDocument::fromJson(json.toUtf8()).array()) {
        if (const QString genre = value.toString(); !genre.isEmpty()) {
            genres.push_back(genre);
        }
    }
    return genres;
}

void rollback(QSqlDatabase &database)
{
    QSqlQuery query(database);
    if (!query.exec(QStringLiteral("ROLLBACK"))) {
        qCWarning(logCatalog) << "catalog rollback failed:" << query.lastError().text();
    }
}

/// A short hash of `token`: enough to tell one token from another without
/// keeping the token in the catalog.
[[nodiscard]] QString tokenFingerprint(const QByteArray &token)
{
    return QString::fromLatin1(
        QCryptographicHash::hash(token, QCryptographicHash::Sha256).toHex().left(16));
}

/// The hash of the token `serverId`'s state is kept for; empty when there
/// is no state yet, or only state from before the hash was kept.
[[nodiscard]] QString storedFingerprint(QSqlDatabase &database, const QString &serverId)
{
    QSqlQuery query = prepare(
        database, QStringLiteral("SELECT token_fingerprint FROM remote_sync WHERE server_id = ?"));
    query.addBindValue(serverId);
    run(query);
    return query.next() ? query.value(0).toString() : QString();
}

/// Adds `serverId`'s library root unless the catalog has it: a sync can land
/// before the refresh that registers it.
void addRemoteRoot(QSqlDatabase &database, const QString &serverId)
{
    QSqlQuery root = prepare(
        database,
        QStringLiteral("INSERT INTO library_roots (id, path, display_name, available) "
                       "VALUES (?, ?, ?, 1) ON CONFLICT(id) DO NOTHING"));
    root.addBindValue(serverId);
    root.addBindValue(remoteRootPath(serverId));
    root.addBindValue(QStringLiteral("Media server"));
    run(root);
}

void upsertTitle(QSqlDatabase &database, const QString &serverId, const RemoteTitle &title,
                 const QString &now)
{
    const QString mediaId = remoteMediaId(serverId, title.remoteId);
    const bool episode = title.isEpisode();
    QSqlQuery item = prepare(
        database,
        QStringLiteral(
            "INSERT INTO media_items (id, library_root_id, relative_path, media_kind, title, "
            "sort_title, year, file_size, modified_at, discovered_at, updated_at, show_name, "
            "season_number, episode_number, episode_title) "
            "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
            "ON CONFLICT(id) DO UPDATE SET media_kind = excluded.media_kind, "
            "title = excluded.title, sort_title = excluded.sort_title, year = excluded.year, "
            "file_size = excluded.file_size, modified_at = excluded.modified_at, "
            "updated_at = excluded.updated_at, show_name = excluded.show_name, "
            "season_number = excluded.season_number, episode_number = excluded.episode_number, "
            "episode_title = excluded.episode_title"));
    item.addBindValue(mediaId);
    item.addBindValue(serverId);
    item.addBindValue(title.remoteId);
    item.addBindValue(episode ? QStringLiteral("episode") : QStringLiteral("movie"));
    item.addBindValue(title.title);
    item.addBindValue(title.sortTitle.isEmpty() ? title.title : title.sortTitle);
    item.addBindValue(title.year);
    item.addBindValue(std::max<qint64>(0, title.size));
    item.addBindValue(timestamp(title.addedAt.isValid() ? title.addedAt
                                                        : QDateTime::fromSecsSinceEpoch(0)));
    item.addBindValue(now);
    item.addBindValue(now);
    item.addBindValue(episode ? QVariant(title.showTitle.isEmpty() ? title.title : title.showTitle)
                              : QVariant());
    item.addBindValue(episode && title.season > 0 ? QVariant(title.season) : QVariant());
    item.addBindValue(episode && title.episode > 0 ? QVariant(title.episode) : QVariant());
    item.addBindValue(episode ? textOrNull(title.episodeTitle) : QVariant());
    run(item);

    QSqlQuery remote = prepare(
        database,
        QStringLiteral(
            "INSERT INTO remote_titles (media_id, server_id, remote_id, maturity_level, "
            "duration_ms, direct_play, available, story, overview, genres, certification, "
            "rating, director, cast_json, collection, episode_overview, air_date, has_poster, "
            "has_fanart, has_thumb, subtitles) "
            "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
            "ON CONFLICT(media_id) DO UPDATE SET maturity_level = excluded.maturity_level, "
            "duration_ms = excluded.duration_ms, direct_play = excluded.direct_play, "
            "available = excluded.available, "
            "story = excluded.story, overview = excluded.overview, genres = excluded.genres, "
            "certification = excluded.certification, rating = excluded.rating, "
            "director = excluded.director, cast_json = excluded.cast_json, "
            "collection = excluded.collection, episode_overview = excluded.episode_overview, "
            "air_date = excluded.air_date, has_poster = excluded.has_poster, "
            "has_fanart = excluded.has_fanart, has_thumb = excluded.has_thumb, "
            "subtitles = excluded.subtitles, story_missed = 0"));
    remote.addBindValue(mediaId);
    remote.addBindValue(serverId);
    remote.addBindValue(title.remoteId);
    remote.addBindValue(title.maturityLevel >= 0 ? QVariant(title.maturityLevel) : QVariant());
    remote.addBindValue(std::max<qint64>(0, title.durationMs));
    remote.addBindValue(title.directPlay ? 1 : 0);
    remote.addBindValue(title.available ? 1 : 0);
    remote.addBindValue(title.story ? 1 : 0);
    remote.addBindValue(textOrNull(title.overview));
    remote.addBindValue(genresJson(title.genres));
    remote.addBindValue(textOrNull(title.certification));
    remote.addBindValue(title.rating ? QVariant(*title.rating) : QVariant());
    remote.addBindValue(textOrNull(title.director));
    remote.addBindValue(castJson(title.cast));
    remote.addBindValue(textOrNull(title.collection));
    remote.addBindValue(textOrNull(title.episodeOverview));
    remote.addBindValue(textOrNull(title.airDate));
    remote.addBindValue(title.hasPoster ? 1 : 0);
    remote.addBindValue(title.hasFanart ? 1 : 0);
    remote.addBindValue(title.hasThumb ? 1 : 0);
    // An empty QByteArray converts to a null QString, which binds as NULL.
    remote.addBindValue(title.subtitlesJson.isEmpty() ? QStringLiteral("")
                                                      : QString::fromUtf8(title.subtitlesJson));
    run(remote);
}
}

bool CatalogStore::applyRemoteCatalog(const QString &serverId, const RemoteCatalogPage &page)
{
    if (serverId.isEmpty()) {
        throw std::runtime_error("A media server's catalog needs the server's id");
    }
    QSqlDatabase &database = m_database.connection();
    const QString now = timestamp(QDateTime::currentDateTimeUtc());
    run(database, QStringLiteral("BEGIN IMMEDIATE"));
    try {
        addRemoteRoot(database, serverId);

        QSet<QString> kept;
        for (const RemoteTitle &title : page.titles) {
            if (title.remoteId.isEmpty() || title.title.isEmpty()) {
                qCWarning(logCatalog) << "skipped a media server title without an id or a title";
                continue;
            }
            upsertTitle(database, serverId, title, now);
            kept.insert(title.remoteId);
        }

        // A server that cannot read its own library answers with the titles
        // it last saw, or none: neither is evidence that a title is gone.
        if (page.libraryAvailable) {
            QStringList gone;
            if (page.full) {
                QSqlQuery stored = prepare(
                    database,
                    QStringLiteral("SELECT remote_id FROM remote_titles WHERE server_id = ?"));
                stored.addBindValue(serverId);
                run(stored);
                while (stored.next()) {
                    const QString remoteId = stored.value(0).toString();
                    if (!kept.contains(remoteId)) {
                        gone.push_back(remoteId);
                    }
                }
            } else {
                for (const QString &remoteId : page.removed) {
                    if (!kept.contains(remoteId)) {
                        gone.push_back(remoteId);
                    }
                }
            }
            for (const QString &remoteId : std::as_const(gone)) {
                QSqlQuery remove = prepare(database,
                                           QStringLiteral("DELETE FROM media_items WHERE id = ?"));
                remove.addBindValue(remoteMediaId(serverId, remoteId));
                run(remove);
            }
        }

        // Every page says whether the library can be read, full or not, and
        // a change of it changes every title of the server.
        QSqlQuery stored = prepare(
            database,
            QStringLiteral("SELECT library_available FROM remote_sync WHERE server_id = ?"));
        stored.addBindValue(serverId);
        run(stored);
        const bool wasAvailable = !stored.next() || stored.value(0).toBool();
        QSqlQuery cursor = prepare(
            database,
            QStringLiteral("INSERT INTO remote_sync "
                           "(server_id, catalog_cursor, synced_at, library_available) "
                           "VALUES (?, ?, ?, ?) ON CONFLICT(server_id) DO UPDATE SET "
                           "catalog_cursor = excluded.catalog_cursor, "
                           "synced_at = excluded.synced_at, "
                           "library_available = excluded.library_available"));
        cursor.addBindValue(serverId);
        cursor.addBindValue(textOrNull(page.cursor));
        cursor.addBindValue(now);
        cursor.addBindValue(page.libraryAvailable ? 1 : 0);
        run(cursor);

        QSqlQuery touch = prepare(
            database,
            QStringLiteral("UPDATE library_roots SET available = 1, last_scan_at = ? "
                           "WHERE id = ?"));
        touch.addBindValue(now);
        touch.addBindValue(serverId);
        run(touch);

        run(database, QStringLiteral("COMMIT"));
        return page.full || !page.titles.isEmpty() || !page.removed.isEmpty()
            || wasAvailable != page.libraryAvailable;
    } catch (...) {
        rollback(database);
        throw;
    }
}

QString CatalogStore::remoteCursor(const QString &serverId)
{
    QSqlQuery query = prepare(
        m_database.connection(),
        QStringLiteral("SELECT catalog_cursor FROM remote_sync WHERE server_id = ?"));
    query.addBindValue(serverId);
    run(query);
    return query.next() ? query.value(0).toString() : QString();
}

void CatalogStore::adoptRemoteToken(const QString &serverId, const QByteArray &token)
{
    if (serverId.isEmpty() || token.isEmpty()) {
        throw std::runtime_error("A media server's token needs the server's id and the token");
    }
    // Each sync asks; only a change takes the write lock.
    QSqlDatabase &database = m_database.connection();
    if (storedFingerprint(database, serverId) == tokenFingerprint(token)) {
        return;
    }
    run(database, QStringLiteral("BEGIN IMMEDIATE"));
    try {
        recordRemoteToken(serverId, token);
        run(database, QStringLiteral("COMMIT"));
    } catch (...) {
        rollback(database);
        throw;
    }
}

void CatalogStore::recordRemoteToken(const QString &serverId, const QByteArray &token)
{
    if (serverId.isEmpty() || token.isEmpty()) {
        throw std::runtime_error("A media server's token needs the server's id and the token");
    }
    QSqlDatabase &database = m_database.connection();
    const QString fingerprint = tokenFingerprint(token);
    if (storedFingerprint(database, serverId) == fingerprint) {
        return;
    }
    addRemoteRoot(database, serverId);
    QSqlQuery forget = prepare(
        database, QStringLiteral("DELETE FROM watch_history_cleared WHERE library_root_id = ?"));
    forget.addBindValue(serverId);
    run(forget);
    QSqlQuery adopt = prepare(
        database,
        QStringLiteral("INSERT INTO remote_sync (server_id, catalog_cursor, token_fingerprint) "
                       "VALUES (?, NULL, ?) ON CONFLICT(server_id) DO UPDATE SET "
                       "catalog_cursor = NULL, token_fingerprint = excluded.token_fingerprint"));
    adopt.addBindValue(serverId);
    adopt.addBindValue(fingerprint);
    run(adopt);
}

void CatalogStore::setRemoteReachable(const QString &serverId, bool reachable)
{
    QSqlQuery query = prepare(
        m_database.connection(),
        QStringLiteral("UPDATE library_roots SET available = ? WHERE id = ?"));
    query.addBindValue(reachable ? 1 : 0);
    query.addBindValue(serverId);
    run(query);
}

QVector<RemoteArtworkNeed> CatalogStore::remoteArtworkNeeds(const QString &serverId, int limit)
{
    QSqlQuery query = prepare(
        m_database.connection(),
        QStringLiteral("SELECT media_id, remote_id, "
                       "has_poster AND poster_cache IS NULL, "
                       "has_fanart AND fanart_cache IS NULL, "
                       "has_thumb AND thumb_cache IS NULL "
                       "FROM remote_titles WHERE server_id = ? AND ("
                       "(has_poster AND poster_cache IS NULL) OR "
                       "(has_fanart AND fanart_cache IS NULL) OR "
                       "(has_thumb AND thumb_cache IS NULL)) "
                       "ORDER BY available DESC, media_id"));
    query.addBindValue(serverId);
    run(query);
    QVector<RemoteArtworkNeed> needs;
    while (query.next() && needs.size() < limit) {
        const QString mediaId = query.value(0).toString();
        const QString remoteId = query.value(1).toString();
        const char *kinds[] = {"poster", "fanart", "thumb"};
        for (int index = 0; index < 3; ++index) {
            if (query.value(2 + index).toBool() && needs.size() < limit) {
                needs.push_back(RemoteArtworkNeed{.mediaId = mediaId,
                                                  .remoteId = remoteId,
                                                  .kind = QString::fromLatin1(kinds[index])});
            }
        }
    }
    return needs;
}

QStringList CatalogStore::remoteStoryTitles(const QString &serverId)
{
    QSqlQuery query = prepare(
        m_database.connection(),
        QStringLiteral("SELECT remote_id FROM remote_titles "
                       "WHERE server_id = ? AND story AND NOT story_missed "
                       "ORDER BY available DESC, remote_id"));
    query.addBindValue(serverId);
    run(query);
    QStringList remoteIds;
    while (query.next()) {
        remoteIds.push_back(query.value(0).toString());
    }
    return remoteIds;
}

void CatalogStore::setRemoteStoryMissed(const QString &serverId, const QString &remoteId)
{
    QSqlQuery query = prepare(m_database.connection(),
                              QStringLiteral("UPDATE remote_titles SET story_missed = 1 "
                                             "WHERE server_id = ? AND remote_id = ?"));
    query.addBindValue(serverId);
    query.addBindValue(remoteId);
    run(query);
}

void CatalogStore::setRemoteArtwork(const QString &mediaId, const QString &kind,
                                    const QString &fileName)
{
    QString column;
    if (kind == QLatin1String("poster")) {
        column = QStringLiteral("poster_cache");
    } else if (kind == QLatin1String("fanart")) {
        column = QStringLiteral("fanart_cache");
    } else if (kind == QLatin1String("thumb")) {
        column = QStringLiteral("thumb_cache");
    } else {
        throw std::runtime_error("Unknown artwork kind");
    }
    // The column comes from the three names above, never from the caller.
    QSqlQuery query = prepare(
        m_database.connection(),
        QStringLiteral("UPDATE remote_titles SET %1 = ? WHERE media_id = ?").arg(column));
    query.addBindValue(textOrNull(fileName));
    query.addBindValue(mediaId);
    run(query);
}

QHash<QString, QString> CatalogStore::remoteMediaIds(const QString &serverId)
{
    QSqlQuery query = prepare(
        m_database.connection(),
        QStringLiteral("SELECT remote_id, media_id FROM remote_titles WHERE server_id = ?"));
    query.addBindValue(serverId);
    run(query);
    QHash<QString, QString> ids;
    while (query.next()) {
        ids.insert(query.value(0).toString(), query.value(1).toString());
    }
    return ids;
}

QByteArray CatalogStore::remoteSubtitles(const QString &mediaId)
{
    QSqlQuery query = prepare(
        m_database.connection(),
        QStringLiteral("SELECT subtitles FROM remote_titles WHERE media_id = ?"));
    query.addBindValue(mediaId);
    run(query);
    return query.next() ? query.value(0).toString().toUtf8() : QByteArray();
}

void CatalogStore::removeRemoteServer(const QString &serverId)
{
    QSqlDatabase &database = m_database.connection();
    run(database, QStringLiteral("BEGIN IMMEDIATE"));
    try {
        // media_items cascades to watch_progress, remote_titles and episode
        // metadata; library_roots cascades to media_items and remote_sync.
        QSqlQuery remove = prepare(database,
                                   QStringLiteral("DELETE FROM library_roots WHERE id = ? "
                                                  "AND path = ?"));
        remove.addBindValue(serverId);
        remove.addBindValue(remoteRootPath(serverId));
        run(remove);
        run(database, QStringLiteral("COMMIT"));
    } catch (...) {
        rollback(database);
        throw;
    }
    m_knownRoots.erase(std::remove_if(m_knownRoots.begin(), m_knownRoots.end(),
                                      [&serverId](const LibraryRoot &root) {
                                          return root.role == LibraryRoot::Role::Remote
                                              && root.id == serverId;
                                      }),
                       m_knownRoots.end());
}

void CatalogStore::setRemoteArtworkDirectory(const QString &directory)
{
    m_remoteArtworkDirectory = directory;
}

void CatalogStore::attachRemote(QVector<MediaItem> &items)
{
    QStringList serverIds;
    for (const LibraryRoot &root : std::as_const(m_knownRoots)) {
        if (root.role == LibraryRoot::Role::Remote) {
            serverIds.push_back(root.id);
        }
    }
    // A projection of roots this store did not register may still hold a
    // server's rows: look the servers up from the rows themselves.
    QSet<QString> rootsInItems;
    for (const MediaItem &item : std::as_const(items)) {
        if (item.absolutePath.startsWith(QLatin1String("marquee-remote:"))) {
            rootsInItems.insert(item.libraryRootId);
        }
    }
    for (const QString &rootId : std::as_const(rootsInItems)) {
        if (!serverIds.contains(rootId)) {
            serverIds.push_back(rootId);
        }
    }
    if (serverIds.isEmpty()) {
        return;
    }

    struct Remote
    {
        QString serverId;
        QString remoteId;
        int maturity{-1};
        qint64 durationMs{0};
        bool story{false};
        QString overview;
        QStringList genres;
        QString certification;
        std::optional<double> rating;
        QString director;
        QVector<CastMember> cast;
        QString collection;
        QString episodeOverview;
        QString airDate;
        QString poster;
        QString fanart;
        QString thumb;
        bool available{true};
    };
    QStringList placeholders;
    for (qsizetype index = 0; index < serverIds.size(); ++index) {
        placeholders.push_back(QStringLiteral("?"));
    }
    // A title plays only while the server can read both its file and its
    // library.
    QSqlQuery query = prepare(
        m_database.connection(),
        QStringLiteral("SELECT title.media_id, title.server_id, title.remote_id, "
                       "title.maturity_level, title.duration_ms, title.story, title.overview, "
                       "title.genres, title.certification, title.rating, title.director, "
                       "title.cast_json, title.collection, title.episode_overview, "
                       "title.air_date, title.poster_cache, title.fanart_cache, "
                       "title.thumb_cache, "
                       "title.available AND coalesce(sync.library_available, 1) "
                       "FROM remote_titles AS title "
                       "LEFT JOIN remote_sync AS sync ON sync.server_id = title.server_id "
                       "WHERE title.server_id IN (%1)")
            .arg(placeholders.join(QStringLiteral(", "))));
    for (const QString &serverId : std::as_const(serverIds)) {
        query.addBindValue(serverId);
    }
    run(query);
    QHash<QString, Remote> remotes;
    while (query.next()) {
        remotes.insert(query.value(0).toString(),
                       Remote{.serverId = query.value(1).toString(),
                              .remoteId = query.value(2).toString(),
                              .maturity = query.value(3).isNull() ? -1 : query.value(3).toInt(),
                              .durationMs = query.value(4).toLongLong(),
                              .story = query.value(5).toBool(),
                              .overview = query.value(6).toString(),
                              .genres = genresFromJson(query.value(7).toString()),
                              .certification = query.value(8).toString(),
                              .rating = query.value(9).isNull()
                                  ? std::nullopt
                                  : std::optional<double>(query.value(9).toDouble()),
                              .director = query.value(10).toString(),
                              .cast = castFromJson(query.value(11).toString()),
                              .collection = query.value(12).toString(),
                              .episodeOverview = query.value(13).toString(),
                              .airDate = query.value(14).toString(),
                              .poster = query.value(15).toString(),
                              .fanart = query.value(16).toString(),
                              .thumb = query.value(17).toString(),
                              .available = query.value(18).toBool()});
    }

    const QDir artwork(m_remoteArtworkDirectory);
    const auto cached = [&artwork, this](const QString &name) {
        return name.isEmpty() || m_remoteArtworkDirectory.isEmpty() ? QString()
                                                                    : artwork.filePath(name);
    };
    for (MediaItem &item : items) {
        const auto match = remotes.constFind(item.id);
        if (match == remotes.constEnd()) {
            continue;
        }
        const Remote &remote = *match;
        item.remoteServerId = remote.serverId;
        item.remoteId = remote.remoteId;
        item.remoteMaturity = remote.maturity;
        item.remoteStory = remote.story;
        item.remoteAvailable = remote.available;
        // A remote title is no file on this machine.
        item.absolutePath.clear();
        if (item.durationSeconds <= 0 && remote.durationMs > 0) {
            item.durationSeconds = remote.durationMs / 1000;
        }
        const bool hasMetadata = !remote.overview.isEmpty() || !remote.genres.isEmpty()
            || !remote.certification.isEmpty() || remote.rating || !remote.director.isEmpty()
            || !remote.cast.isEmpty() || !remote.collection.isEmpty();
        if (!item.metadata && hasMetadata) {
            auto metadata = std::make_shared<TitleMetadata>();
            metadata->overview = remote.overview;
            metadata->genres = remote.genres;
            metadata->certification = remote.certification;
            metadata->voteAverage = remote.rating;
            metadata->director = remote.director;
            metadata->cast = remote.cast;
            metadata->collectionName = remote.collection;
            item.metadata = std::move(metadata);
        }
        if (item.isEpisode()) {
            item.episodeOverview = remote.episodeOverview;
            item.episodeAirDate = remote.airDate;
            item.showPosterRelativePath = remote.poster;
            item.showPosterAbsolutePath = cached(remote.poster);
            item.showBackdropRelativePath = remote.fanart;
            item.showBackdropAbsolutePath = cached(remote.fanart);
            item.episodeStillRelativePath = remote.thumb;
            item.episodeStillAbsolutePath = cached(remote.thumb);
        } else {
            item.posterRelativePath = remote.poster;
            item.posterAbsolutePath = cached(remote.poster);
            item.backdropRelativePath = remote.fanart;
            item.backdropAbsolutePath = cached(remote.fanart);
        }
    }
}
