#pragma once

#include <QHash>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QVariantList>
#include <QVector>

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
    /// `title`, `detail`, `kind`, `requestable` for each result.
    Q_PROPERTY(QVariantList results READ results NOTIFY resultsChanged)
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

    /// Searches the cloud library. A trailing year (`Heat 1995`) narrows a
    /// movie search, and a movie needs one to be requested.
    Q_INVOKABLE void search(const QString &text);
    /// Requests the result at `index`.
    Q_INVOKABLE void request(int index);
    Q_INVOKABLE void cancel(const QString &jobId);
    Q_INVOKABLE void refreshJobs();

    /// The active profile is a Kids profile: the cloud library disappears.
    void setProfileRestricted(bool restricted);
    /// The Cloud screen is on screen: the queue is polled often.
    void setWatching(bool watching);

    /// Poll intervals, shortened by tests.
    void setIntervalsForTest(int watchingMs, int backgroundMs);

signals:
    void availableChanged();
    void searchKindChanged();
    void searchingChanged();
    void resultsChanged();
    void jobsChanged();
    void messageChanged();
    /// A job finished and its title is in `serverId`'s library now.
    void ingestFinished(QString serverId);

private:
    void reconsider();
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
