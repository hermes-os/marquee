#pragma once

#include <QHash>
#include <QJsonObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

#include "catalog/MediaItem.hpp"

namespace server
{

/// A playable title as the API names it.
struct LibraryTitle
{
    /// `m-` + 16 hex for a movie, `e-` for an episode: derived from the movie
    /// folder, or from show, season and episode, never from where the root is
    /// mounted, so two servers holding the same library agree on it.
    QString id;
    MediaItem item;
    QString showId;
    int maturity{3};
    /// False while its library root is unreachable: the row is kept (with
    /// its watch state) but nothing on the server touches its files.
    bool available{true};
    bool story{false};
    /// The catalog entry. Holds no filesystem path.
    QJsonObject json;
};

struct LibraryShow
{
    QString id;
    QString title;
    /// Episode ids in season and episode order.
    QStringList episodeIds;
    QJsonObject json;
};

/// The API's view of one catalog projection: stable path-free ids, the
/// entries clients cache, the Kids filter applied per request, and the
/// revision counter behind the catalog's delta cursor.
///
/// A cursor is `<epoch>.<revision>`. Every entry carries the revision it last
/// changed at; an entry that leaves the library leaves a tombstone at the
/// revision it left. A cursor from another epoch (the server restarted) or
/// from the future is answered with the full snapshot.
class MediaLibrary final
{
public:
    MediaLibrary();

    /// Replaces the projection. `unavailableRootIds` are roots the last scan
    /// could not reach.
    void replace(const QVector<MediaItem> &items, const QStringList &unavailableRootIds);

    [[nodiscard]] const LibraryTitle *title(const QString &id) const;
    [[nodiscard]] const LibraryShow *show(const QString &id) const;
    /// The API id of a catalog media id, empty when it is not in the library.
    [[nodiscard]] QString titleIdForMedia(const QString &mediaId) const;
    [[nodiscard]] const QVector<LibraryTitle> &titles() const { return m_titles; }

    /// Whether a viewer at `maturity` (ProfileStore::Maturity) may see it.
    [[nodiscard]] static bool visible(const LibraryTitle &title, int maturity);
    [[nodiscard]] bool showVisible(const LibraryShow &show, int maturity) const;

    /// `GET /api/v1/catalog`: everything `maturity` may see, or what changed
    /// since `cursor` when it is current.
    [[nodiscard]] QJsonObject catalog(int maturity, const QString &cursor) const;
    [[nodiscard]] QString cursor() const;
    [[nodiscard]] bool hasProjection() const { return m_hasProjection; }

    /// Folds a name to its identity key: lower-case letters and digits.
    [[nodiscard]] static QString identityKey(const QString &name);
    /// The movie-folder key of a movie item: its folder under the root, or
    /// the file's name when it sits in the root itself.
    [[nodiscard]] static QString movieKey(const MediaItem &item);

private:
    void touch(const QString &id, const QByteArray &fingerprint);

    QVector<LibraryTitle> m_titles;
    QHash<QString, qsizetype> m_titleIndex;
    QVector<LibraryShow> m_shows;
    QHash<QString, qsizetype> m_showIndex;
    QHash<QString, QString> m_mediaToTitle;

    QString m_epoch;
    qint64 m_revision{0};
    QHash<QString, qint64> m_revisions;
    QHash<QString, QByteArray> m_fingerprints;
    QHash<QString, qint64> m_tombstones;
    bool m_hasProjection{false};
};

} // namespace server
