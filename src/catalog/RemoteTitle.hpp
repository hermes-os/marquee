#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QString>
#include <QStringList>
#include <QVector>

#include <optional>

#include "catalog/TitleMetadata.hpp"

/// One title of a media server's `/api/v1/catalog`, in the shape the catalog
/// stores it. `remote::parseCatalog` reads both dialects of the contract
/// (Marquee's own server and Tape Machine) into this, so the catalog never
/// sees JSON.
struct RemoteTitle
{
    /// The server's path-free id (`m-…`, `e-…`).
    QString remoteId;
    /// `movie` or `episode`.
    QString kind;
    QString title;
    QString sortTitle;
    int year{0};
    // Episode facts; empty or zero for a movie.
    QString showTitle;
    int showYear{0};
    int season{0};
    int episode{0};
    QString episodeTitle;
    QString episodeOverview;
    QString airDate;
    /// What the server's catalog says about the title.
    qint64 durationMs{0};
    qint64 size{0};
    QDateTime addedAt;
    QString overview;
    QStringList genres;
    QString certification;
    std::optional<double> rating;
    QString director;
    QVector<CastMember> cast;
    QString collection;
    /// 0 Kids .. 3 Adult as the server classified it; -1 when it named none.
    int maturityLevel{-1};
    bool directPlay{true};
    /// False while the server cannot read the title's file (its drive is
    /// away); the title stays in the catalog and plays again once it is back.
    bool available{true};
    bool story{false};
    bool hasPoster{false};
    bool hasFanart{false};
    bool hasThumb{false};
    /// The subtitle list when the catalog carries one inline (Tape Machine),
    /// as JSON; empty when it must be asked for (`/api/v1/subtitles/{id}`).
    QByteArray subtitlesJson;

    [[nodiscard]] bool isEpisode() const { return kind == QLatin1String("episode"); }
};

/// One answer of `/api/v1/catalog`.
struct RemoteCatalogPage
{
    QString cursor;
    /// The whole catalog the device may see: the client's copy is replaced.
    /// Otherwise `titles` changed and `removed` left since the cursor sent.
    bool full{true};
    /// False while the server cannot read its own library: its titles are
    /// then the last ones it saw, and nothing is removed on its word.
    bool libraryAvailable{true};
    QVector<RemoteTitle> titles;
    QStringList removed;
};

/// A piece of a remote title's artwork the server has and this machine has
/// not cached yet.
struct RemoteArtworkNeed
{
    QString mediaId;
    QString remoteId;
    /// `poster`, `fanart` or `thumb`.
    QString kind;
};
