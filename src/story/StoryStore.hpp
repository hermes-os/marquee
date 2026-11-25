#pragma once

#include <QJsonObject>
#include <QString>

#include <optional>

/// Where each profile's viewer stands in each branching film: one small JSON
/// file beside `profiles.json` (`stories.json`), keyed by profile and then by
/// catalog identity. Profiles live in a file and not in the catalog, so their
/// story state does too; it is written on the GUI thread, a few times per
/// viewing, and only when it changed.
class StoryStore final
{
public:
    explicit StoryStore(QString path);

    /// The bookmark saved for `mediaId` under `profileId`, if any.
    [[nodiscard]] std::optional<QJsonObject> bookmark(const QString &profileId,
                                                      const QString &mediaId);
    void save(const QString &profileId, const QString &mediaId, const QJsonObject &bookmark);
    /// Clearing a profile's watch history, or deleting the profile, forgets
    /// every story it was in.
    void removeProfile(const QString &profileId);
    /// Empty, or why the file could not be read or written.
    [[nodiscard]] QString storageError() const { return m_storageError; }

private:
    void load();
    void write();

    QString m_path;
    QJsonObject m_profiles;
    bool m_loaded{false};
    QString m_storageError;
};
