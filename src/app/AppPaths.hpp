#pragma once

#include <QString>

class AppPaths final
{
public:
    [[nodiscard]] static QString configDirectory();
    [[nodiscard]] static QString dataDirectory();
    [[nodiscard]] static QString cacheDirectory();

    [[nodiscard]] static QString settingsFile();
    /// The one-line TMDB v3 key file beside `marquee.ini`.
    [[nodiscard]] static QString tmdbKeyFile();
    [[nodiscard]] static QString catalogFile();
    [[nodiscard]] static QString profilesFile();
    /// Where each profile's place in each branching film is kept.
    [[nodiscard]] static QString storiesFile();
    [[nodiscard]] static QString artworkCacheDirectory();
    [[nodiscard]] static QString thumbnailCacheDirectory();
    /// The media servers the viewer added (address, name, on or off), beside
    /// `marquee.ini`. No token is in it.
    [[nodiscard]] static QString serversFile();
    /// The bearer tokens of paired media servers, readable by the owner only.
    /// Kept apart from settings, the catalog and every log.
    [[nodiscard]] static QString serverTokensFile();
    /// Artwork and story maps copied from media servers, so a server that is
    /// offline still shows its titles.
    [[nodiscard]] static QString remoteArtworkDirectory();

    static void setRuntimeRoot(const QString &path);
    static void clearRuntimeRoot();
    /// Whether a test runtime root replaces the user's directories.
    [[nodiscard]] static bool hasRuntimeRoot();

    static void ensureDirectories();
};
