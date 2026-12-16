#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QUrl>
#include <QVector>

#include <optional>

/// What the player surface needs to open a media server's stream that the
/// URL itself does not carry: the `Authorization` header and the sidecar
/// subtitles the server lists for the title.
///
/// The application controller grants access when it decides to play a remote
/// title; the surface (`MpvVideoItem`) looks the source up here when it loads
/// it. A URL nobody granted is refused, so the surface never opens an
/// arbitrary network address, and the token stays in C++: QML sees only the
/// credential-free URL, and libmpv receives the header as an option, never
/// on a command line or in a log.
namespace stream_access
{
struct Subtitle
{
    QUrl url;
    QString title;
    QString language;
};

struct Access
{
    /// The whole header value, `Bearer …`.
    QByteArray authorization;
    QVector<Subtitle> subtitles;
};

/// Lets the surface open `streamUrl` with `access`. Replaces what an earlier
/// grant held; only the most recent stream is kept.
void grant(const QUrl &streamUrl, const Access &access);
/// Adds subtitles to a granted stream, for a list that arrives after the
/// stream was granted. Announced through `notifier()`.
void addSubtitles(const QUrl &streamUrl, const QVector<Subtitle> &subtitles);
[[nodiscard]] std::optional<Access> lookup(const QUrl &streamUrl);
/// Forgets every grant.
void clear();

class Notifier final : public QObject
{
    Q_OBJECT

signals:
    void subtitlesAdded(QUrl streamUrl);
};

/// The process-wide notifier, on the GUI thread.
[[nodiscard]] Notifier &notifier();
}
