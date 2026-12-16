#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QJsonObject>
#include <QString>
#include <QUrl>
#include <QVector>

#include <optional>

#include "catalog/RemoteTitle.hpp"

/// The `/api/v1` contract (docs/MEDIA_API_V1.md) as plain functions: what a
/// media server's answers mean, and the bodies sent to it. Two servers speak
/// it, Marquee's own `marquee-server` and Tape Machine's `tape-machined`, with
/// small differences in field names; every reader here accepts both, so
/// nothing above this file knows which one answered. No function here does
/// I/O.
namespace remote
{
/// What `GET /api/v1/capabilities` says.
struct Capabilities
{
    /// `marquee-server` or `tape-machine`.
    QString kind;
    QString name;
    QString version;
    bool hls{false};
    /// The server answers `/api/v1/cloud/*`.
    bool cloudLibrary{false};
    /// The token is Kids-scoped (or otherwise restricted): the server
    /// filters the catalog and refuses the cloud routes.
    bool restricted{false};
};

[[nodiscard]] Capabilities parseCapabilities(const QJsonObject &object);

/// One title of a catalog answer; an id-less entry comes back with an empty
/// `remoteId`.
[[nodiscard]] RemoteTitle parseTitle(const QJsonObject &object);
[[nodiscard]] RemoteCatalogPage parseCatalog(const QJsonObject &object);

/// `kids`, `family`, `teen`, `adult` (or a number 0..3) to 0..3; -1 when
/// neither names a level.
[[nodiscard]] int maturityLevel(const QJsonValue &level, const QJsonValue &name);

struct Profile
{
    QString id;
    QString name;
    int maturity{3};
};

[[nodiscard]] QVector<Profile> parseProfiles(const QJsonObject &object);

/// The server profile a local profile's watch state syncs with: the one with
/// the same id (a server sharing this machine's data has the same ids), else
/// the one with the same name, ignoring case. Empty when there is none.
[[nodiscard]] QString matchProfile(const QString &localId, const QString &localName,
                                   const QVector<Profile> &serverProfiles);

/// One title's watch state as the server keeps it.
struct WatchEntry
{
    QString remoteId;
    qint64 positionMs{0};
    qint64 durationMs{0};
    bool watched{false};
    QDateTime updatedAt;
};

[[nodiscard]] QVector<WatchEntry> parseWatchState(const QJsonObject &object);
/// The body of `PUT …/watch-state`. Each entry names its title as both `id`
/// (Marquee) and `title_id` (Tape Machine).
[[nodiscard]] QJsonObject watchStateBody(const QVector<WatchEntry> &entries);

/// One sidecar subtitle of a title.
struct Subtitle
{
    /// What the file is fetched by: `/api/v1/subtitles/{id}/{key}.srt`.
    QString key;
    QString language;
    QString label;
};

/// Reads a subtitle list: the object `GET /api/v1/subtitles/{id}` answers,
/// or the array a catalog entry carries inline.
[[nodiscard]] QVector<Subtitle> parseSubtitles(const QJsonValue &value);

/// One result of a cloud search.
struct CloudResult
{
    QString title;
    /// A line for a person: year, size, source.
    QString detail;
    QString kind;
    /// What `POST /api/v1/cloud/requests` takes to grab it.
    QJsonObject request;
};

[[nodiscard]] QVector<CloudResult> parseCloudSearch(const QJsonObject &object);

/// One acquisition or ingest job.
struct CloudJob
{
    QString id;
    QString title;
    /// The server's own state word (`queued`, `acquiring`, `complete`…).
    QString state;
    /// 0..1.
    double progress{0.0};
    /// Not finished yet.
    bool active{true};
    /// Finished and its title is in the library.
    bool succeeded{false};
    QString message;
};

[[nodiscard]] CloudJob parseCloudJob(const QJsonObject &object);
[[nodiscard]] QVector<CloudJob> parseCloudJobs(const QJsonObject &object);

/// A sentence for a person from an error answer (`{"error": "code",
/// "message": …}` or `{"error": {"code", "message"}}`), falling back to the
/// status.
[[nodiscard]] QString errorMessage(const QByteArray &body, int status);
/// The error code of an error answer, empty when it has none.
[[nodiscard]] QString errorCode(const QByteArray &body);

/// The server's base address from what a person typed: `media.example.com`,
/// `http://192.0.2.10:8420/`, `https://media.example.com/api/v1`. Only http and
/// https; no user info, query or fragment. An invalid URL with `error` set
/// when the text is not an address.
[[nodiscard]] QUrl normalizeBaseUrl(const QString &text, QString *error = nullptr);

/// `base` + `/api/v1/` + `path` (which may carry a query).
[[nodiscard]] QUrl apiUrl(const QUrl &base, const QString &path);
/// A path segment, percent-encoded.
[[nodiscard]] QString segment(const QString &value);
}
