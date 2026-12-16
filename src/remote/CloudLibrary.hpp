#pragma once

#include <QHash>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QUrlQuery>
#include <QVariantList>
#include <QVector>

#include <optional>

#include "remote/MediaApi.hpp"

class RemoteServers;

/// Tape Machine's cloud library inside Marquee: search, a one-select request,
/// and the live queue of acquisition and ingest jobs. Present only while a
/// connected server reports `cloud_library: true` for this device's token and
/// the active profile is not a Kids profile; otherwise `available` is false,
/// nothing is kept and every call is refused. Everything goes through the
/// open `/api/v1/cloud/*` routes, asynchronously on the GUI thread's network
/// stack, so a slow server never holds the screen.
///
/// A show is requested a season at a time, as Tape Machine fetches it: a
/// show search lists shows; choosing one opens it at season 1 and lists
/// that season's packs (`kind=tv`), and the season steps up or down from
/// there. The server lists no seasons, so the viewer picks the number.
///
/// When a job the queue showed finishes successfully, `ingestFinished` asks
/// for that server's catalog to be synced, so the new title appears without
/// a manual refresh.
class CloudLibrary final : public QObject
{
    Q_OBJECT

    Q_PROPERTY(bool available READ available NOTIFY availableChanged)
    Q_PROPERTY(QString serverName READ serverName NOTIFY availableChanged)
    Q_PROPERTY(QString query READ query NOTIFY resultsChanged)
    /// `movie` or `show`.
    Q_PROPERTY(QString searchKind READ searchKind WRITE setSearchKind NOTIFY searchKindChanged)
    Q_PROPERTY(bool searching READ searching NOTIFY searchingChanged)
    /// `title`, `detail`, `kind`, `requestable` and `action` for each
    /// result. `action` is what Select does: `request`, `open` (a show, to
    /// its seasons), or nothing it can do: `needsYear` (a movie searched
    /// without a year) or `unavailable`.
    Q_PROPERTY(QVariantList results READ results NOTIFY resultsChanged)
    /// The show whose seasons are listed; empty while none is open.
    Q_PROPERTY(QString showTitle READ showTitle NOTIFY showChanged)
    /// The season of the open show the results are for, from 1.
    Q_PROPERTY(int season READ season NOTIFY showChanged)
    /// `id`, `title`, `state`, `stateLabel`, `progress` (0..1), `active`,
    /// `succeeded`, `message` for each job, newest first.
    Q_PROPERTY(QVariantList jobs READ jobs NOTIFY jobsChanged)
    Q_PROPERTY(QString message READ message NOTIFY messageChanged)

public:
    explicit CloudLibrary(RemoteServers *servers, QObject *parent = nullptr);

    [[nodiscard]] bool available() const;
    [[nodiscard]] QString serverName() const;
    [[nodiscard]] QString query() const { return m_query; }
    [[nodiscard]] QString searchKind() const { return m_searchKind; }
    void setSearchKind(const QString &kind);
    [[nodiscard]] bool searching() const { return m_searching; }
    [[nodiscard]] QVariantList results() const;
    [[nodiscard]] QVariantList jobs() const;
    [[nodiscard]] QString message() const { return m_message; }
    [[nodiscard]] QString showTitle() const { return m_show ? m_show->name : QString(); }
    [[nodiscard]] int season() const { return m_show ? m_season : 0; }

    /// Searches the cloud library. A trailing year (`Heat 1995`) narrows a
    /// movie search, and a movie needs one to be requested.
    Q_INVOKABLE void search(const QString &text);
    /// Requests the result at `index`, or opens it when it is a show.
    Q_INVOKABLE void request(int index);
    /// Moves the open show `delta` seasons on (or back, never below 1) and
    /// lists that season once the steps pause.
    Q_INVOKABLE void stepSeason(int delta);
    /// Closes the open show: the show search's results come back.
    Q_INVOKABLE void leaveShow();
    Q_INVOKABLE void cancel(const QString &jobId);
    Q_INVOKABLE void refreshJobs();

    /// The active profile is a Kids profile: the cloud library disappears.
    void setProfileRestricted(bool restricted);
    /// The Cloud screen is on screen: the queue is polled often.
    void setWatching(bool watching);

    /// Poll intervals and the season steps' pause, shortened by tests.
    void setIntervalsForTest(int watchingMs, int backgroundMs, int seasonPauseMs = 0);

signals:
    void availableChanged();
    void searchKindChanged();
    void searchingChanged();
    void resultsChanged();
    void jobsChanged();
    void messageChanged();
    void showChanged();
    /// A job finished and its title is in `serverId`'s library now.
    void ingestFinished(QString serverId);

private:
    void reconsider();
    /// Sends `query` to `/api/v1/cloud/search`; its results replace the list.
    void runSearch(const QUrlQuery &query, const QString &emptyMessage);
    void searchSeason();
    void closeShow();
    void schedulePoll();
    void setMessage(const QString &message);
    void applyJobs(const QVector<remote::CloudJob> &jobs);
    void clear();
    [[nodiscard]] QString serverId() const;

    RemoteServers *m_servers;
    QNetworkAccessManager m_network;
    bool m_profileRestricted{false};
    bool m_watching{false};
    bool m_available{false};
    QString m_serverId;
    QString m_query;
    QString m_searchKind{QStringLiteral("movie")};
    bool m_searching{false};
    // Counts searches, so an answer to an older one is dropped.
    quint64 m_searchSerial{0};
    QVector<remote::CloudResult> m_results;
    std::optional<remote::CloudShow> m_show;
    int m_season{1};
    // The show search's results, shown again when the show is left.
    QVector<remote::CloudResult> m_showResults;
    QTimer m_seasonPause;
    QVector<remote::CloudJob> m_jobs;
    // Jobs seen while still running, so a finish is noticed once.
    QSet<QString> m_runningJobs;
    bool m_jobsLoaded{false};
    QString m_message;
    QTimer m_poll;
    bool m_pollInFlight{false};
    int m_watchingIntervalMs{3'000};
    int m_backgroundIntervalMs{30'000};
    int m_timeoutMs{15'000};
};
