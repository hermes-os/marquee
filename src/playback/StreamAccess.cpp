#include "playback/StreamAccess.hpp"

#include <QMutex>
#include <QMutexLocker>

namespace stream_access
{
namespace
{
struct Grant
{
    QUrl url;
    Access access;
};

QMutex gMutex;
std::optional<Grant> gGrant;
}

void grant(const QUrl &streamUrl, const Access &access)
{
    const QMutexLocker lock(&gMutex);
    gGrant = Grant{.url = streamUrl, .access = access};
}

void addSubtitles(const QUrl &streamUrl, const QVector<Subtitle> &subtitles)
{
    {
        const QMutexLocker lock(&gMutex);
        if (!gGrant || gGrant->url != streamUrl || subtitles.isEmpty()) {
            return;
        }
        gGrant->access.subtitles += subtitles;
    }
    emit notifier().subtitlesAdded(streamUrl);
}

std::optional<Access> lookup(const QUrl &streamUrl)
{
    const QMutexLocker lock(&gMutex);
    if (!gGrant || gGrant->url != streamUrl) {
        return std::nullopt;
    }
    return gGrant->access;
}

void clear()
{
    const QMutexLocker lock(&gMutex);
    gGrant.reset();
}

Notifier &notifier()
{
    static Notifier instance;
    return instance;
}
}
