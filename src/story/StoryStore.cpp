#include "story/StoryStore.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QSaveFile>

#include "support/Logging.hpp"

StoryStore::StoryStore(QString path)
    : m_path(std::move(path))
{
}

void StoryStore::load()
{
    if (m_loaded) {
        return;
    }
    m_loaded = true;
    QFile file(m_path);
    if (!file.exists()) {
        return;
    }
    if (!file.open(QIODevice::ReadOnly)) {
        m_storageError = QStringLiteral("Unable to read story progress: %1").arg(file.errorString());
        qCWarning(logApp) << m_storageError;
        return;
    }
    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &error);
    if (!document.isObject()) {
        // A broken file costs the stories their place, never the library:
        // the next save writes a fresh one.
        m_storageError = QStringLiteral("Story progress is unreadable: %1").arg(error.errorString());
        qCWarning(logApp) << m_storageError;
        return;
    }
    m_profiles = document.object().value(QLatin1String("profiles")).toObject();
}

std::optional<QJsonObject> StoryStore::bookmark(const QString &profileId, const QString &mediaId)
{
    load();
    const QJsonValue value =
        m_profiles.value(profileId).toObject().value(mediaId);
    if (!value.isObject()) {
        return std::nullopt;
    }
    return value.toObject();
}

void StoryStore::save(const QString &profileId, const QString &mediaId, const QJsonObject &bookmark)
{
    load();
    QJsonObject films = m_profiles.value(profileId).toObject();
    if (films.value(mediaId).toObject() == bookmark) {
        return;
    }
    films.insert(mediaId, bookmark);
    m_profiles.insert(profileId, films);
    write();
}

void StoryStore::removeProfile(const QString &profileId)
{
    load();
    if (!m_profiles.contains(profileId)) {
        return;
    }
    m_profiles.remove(profileId);
    write();
}

void StoryStore::write()
{
    QFileInfo(m_path).dir().mkpath(QStringLiteral("."));
    QSaveFile file(m_path);
    if (!file.open(QIODevice::WriteOnly)) {
        m_storageError = QStringLiteral("Unable to write story progress: %1").arg(file.errorString());
        qCWarning(logApp) << m_storageError;
        return;
    }
    file.write(QJsonDocument(QJsonObject{{QStringLiteral("profiles"), m_profiles}})
                   .toJson(QJsonDocument::Compact));
    if (!file.commit()) {
        m_storageError = QStringLiteral("Unable to write story progress: %1").arg(file.errorString());
        qCWarning(logApp) << m_storageError;
        return;
    }
    m_storageError.clear();
}
