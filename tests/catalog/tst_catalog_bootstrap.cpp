#include <QDir>
#include <QFile>
#include <QFileDevice>
#include <QFileInfo>
#include <QHash>
#include <QScopeGuard>
#include <QSemaphore>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QtTest>
#include <QVariantList>

#include <cstddef>
#include <stdexcept>
#include <thread>
#include <vector>

#include "app/AppPaths.hpp"
#include "app/ApplicationController.hpp"
#include "catalog/CatalogDatabase.hpp"
#include "catalog/CatalogStore.hpp"
#include "catalog/LibraryScanner.hpp"
#include "profiles/ProfileStore.hpp"
#include "support/FileSystemFeatures.hpp"

namespace
{
// Migration 11 (when a profile last cleared its watch history) is the latest.
constexpr int kCurrentSchemaVersion = 11;

constexpr auto insertMoviesRoot =
    "INSERT INTO library_roots (id, path, display_name) "
    "VALUES ('root-1', '/fixtures/movies', 'Movies')";

[[nodiscard]] QString insertMediaItem(const QString &id, const QString &rootId)
{
    return QStringLiteral(
               "INSERT INTO media_items (id, library_root_id, relative_path, "
               "media_kind, title, sort_title, file_size, modified_at, "
               "discovered_at, updated_at) "
               "VALUES (%1, %2, 'Arrival (2016)/Arrival.mkv', 'movie', "
               "'Arrival', 'arrival', 1024, '2016-01-01T00:00:00Z', "
               "'2016-01-01T00:00:00Z', '2016-01-01T00:00:00Z')")
        .arg(id, rootId);
}

bool execute(CatalogDatabase &catalog, const QString &sql)
{
    QSqlQuery query(catalog.connection());
    return query.exec(sql);
}

[[nodiscard]] int schemaVersionOf(CatalogDatabase &catalog)
{
    QSqlQuery query(catalog.connection());
    if (!query.exec(QStringLiteral("PRAGMA user_version")) || !query.next()) {
        return -1;
    }
    return query.value(0).toInt();
}

/// What migrations 9 to 11 added, dropped, so a migrated catalog stands for a
/// version 8 one again (migration 10's columns go with migration 9's tables).
[[nodiscard]] bool dropMigrationsAfterEight(CatalogDatabase &catalog)
{
    return execute(catalog, QStringLiteral("DROP TABLE watch_history_cleared"))
        && execute(catalog, QStringLiteral("DROP TABLE remote_sync"))
        && execute(catalog, QStringLiteral("DROP TABLE remote_titles"));
}

[[nodiscard]] QStringList tableNames(CatalogDatabase &catalog)
{
    QSqlQuery query(catalog.connection());
    if (!query.exec(QStringLiteral("SELECT name FROM sqlite_master "
                                   "WHERE type = 'table' ORDER BY name"))) {
        return {};
    }

    QStringList names;
    while (query.next()) {
        names.push_back(query.value(0).toString());
    }
    return names;
}

// SQLite names the implicit index behind a UNIQUE constraint itself, so only
// the explicitly created ones answer whether a migration recreated them.
[[nodiscard]] QStringList indexNames(CatalogDatabase &catalog)
{
    QSqlQuery query(catalog.connection());
    if (!query.exec(QStringLiteral("SELECT name FROM sqlite_master "
                                   "WHERE type = 'index' "
                                   "AND name NOT LIKE 'sqlite_%' ORDER BY name"))) {
        return {};
    }

    QStringList names;
    while (query.next()) {
        names.push_back(query.value(0).toString());
    }
    return names;
}

[[nodiscard]] QString journalModeOf(CatalogDatabase &catalog)
{
    QSqlQuery query(catalog.connection());
    if (!query.exec(QStringLiteral("PRAGMA journal_mode")) || !query.next()) {
        return {};
    }
    return query.value(0).toString();
}

[[nodiscard]] int rowCount(CatalogDatabase &catalog, const QString &table)
{
    QSqlQuery query(catalog.connection());
    if (!query.exec(QStringLiteral("SELECT count(*) FROM %1").arg(table))
        || !query.next()) {
        return -1;
    }
    return query.value(0).toInt();
}

// Version 1 declared both identity columns without NOT NULL, which SQLite
// accepts on a TEXT primary key, so upgrade cases start from that exact file.
[[nodiscard]] bool seedVersionOneCatalog(const QString &path)
{
    CatalogDatabase catalog(path);
    return execute(catalog, R"SQL(
               CREATE TABLE library_roots (
                   id TEXT PRIMARY KEY,
                   path TEXT NOT NULL UNIQUE,
                   display_name TEXT NOT NULL,
                   available INTEGER NOT NULL DEFAULT 1,
                   last_scan_at TEXT
               )
           )SQL")
        && execute(catalog, R"SQL(
               CREATE TABLE media_items (
                   id TEXT PRIMARY KEY,
                   library_root_id TEXT NOT NULL,
                   relative_path TEXT NOT NULL,
                   media_kind TEXT NOT NULL,
                   title TEXT NOT NULL,
                   sort_title TEXT NOT NULL,
                   year INTEGER,
                   poster_path TEXT,
                   backdrop_path TEXT,
                   file_size INTEGER NOT NULL,
                   modified_at TEXT NOT NULL,
                   discovered_at TEXT NOT NULL,
                   updated_at TEXT NOT NULL,
                   FOREIGN KEY (library_root_id)
                       REFERENCES library_roots(id)
                       ON DELETE CASCADE,
                   UNIQUE (library_root_id, relative_path)
               )
           )SQL")
        && execute(
               catalog,
               "CREATE INDEX media_items_sort_title_idx ON media_items(sort_title)")
        && execute(
               catalog,
               "CREATE INDEX media_items_root_idx ON media_items(library_root_id)")
        && execute(catalog, "PRAGMA user_version = 1");
}

// The schema the previous build shipped (migrations 1-4), written out so the
// upgrade starts from the exact file a user would have, with two titles and
// one progress row each.
[[nodiscard]] bool seedVersionFourCatalog(const QString &path)
{
    CatalogDatabase catalog(path);
    return execute(catalog, R"SQL(
               CREATE TABLE library_roots (
                   id TEXT PRIMARY KEY NOT NULL,
                   path TEXT NOT NULL UNIQUE,
                   display_name TEXT NOT NULL,
                   available INTEGER NOT NULL DEFAULT 1,
                   last_scan_at TEXT
               )
           )SQL")
        && execute(catalog, R"SQL(
               CREATE TABLE media_items (
                   id TEXT PRIMARY KEY NOT NULL,
                   library_root_id TEXT NOT NULL,
                   relative_path TEXT NOT NULL,
                   media_kind TEXT NOT NULL,
                   title TEXT NOT NULL,
                   sort_title TEXT NOT NULL,
                   year INTEGER,
                   poster_path TEXT,
                   backdrop_path TEXT,
                   file_size INTEGER NOT NULL,
                   modified_at TEXT NOT NULL,
                   discovered_at TEXT NOT NULL,
                   updated_at TEXT NOT NULL,
                   show_name TEXT,
                   season_number INTEGER,
                   episode_number INTEGER,
                   episode_title TEXT,
                   show_poster_path TEXT,
                   show_backdrop_path TEXT,
                   season_poster_path TEXT,
                   episode_still_path TEXT,
                   FOREIGN KEY (library_root_id)
                       REFERENCES library_roots(id)
                       ON DELETE CASCADE,
                   UNIQUE (library_root_id, relative_path)
               )
           )SQL")
        && execute(catalog, R"SQL(
               CREATE TABLE watch_progress (
                   media_id TEXT PRIMARY KEY NOT NULL,
                   position_ms INTEGER NOT NULL DEFAULT 0,
                   duration_ms INTEGER NOT NULL DEFAULT 0,
                   completed INTEGER NOT NULL DEFAULT 0,
                   updated_at TEXT NOT NULL,
                   FOREIGN KEY (media_id)
                       REFERENCES media_items(id)
                       ON DELETE CASCADE
               )
           )SQL")
        && execute(catalog,
                   "CREATE INDEX media_items_sort_title_idx ON media_items(sort_title)")
        && execute(catalog,
                   "CREATE INDEX media_items_root_idx ON media_items(library_root_id)")
        && execute(catalog, "CREATE INDEX media_items_show_idx ON media_items(show_name)")
        && execute(catalog, insertMoviesRoot)
        && execute(catalog, QStringLiteral(
               "INSERT INTO media_items (id, library_root_id, relative_path, "
               "media_kind, title, sort_title, file_size, modified_at, "
               "discovered_at, updated_at) VALUES "
               "('item-1', 'root-1', 'One.mkv', 'movie', 'One', 'one', 1, "
               "'2016-01-01T00:00:00Z', '2016-01-01T00:00:00Z', '2016-01-01T00:00:00Z'), "
               "('item-2', 'root-1', 'Two.mkv', 'movie', 'Two', 'two', 1, "
               "'2016-01-01T00:00:00Z', '2016-01-01T00:00:00Z', '2016-01-01T00:00:00Z')"))
        && execute(catalog,
                   "INSERT INTO watch_progress (media_id, position_ms, duration_ms, "
                   "completed, updated_at) VALUES "
                   "('item-1', 600000, 7200000, 0, '2026-01-01T00:00:00Z'), "
                   "('item-2', 0, 5400000, 1, '2026-01-02T00:00:00Z')")
        && execute(catalog, "PRAGMA user_version = 4");
}

/// position_ms, duration_ms, completed of one profile's row, or an empty list.
[[nodiscard]] QVariantList progressOf(CatalogDatabase &catalog,
                                      const QString &profileId,
                                      const QString &mediaId)
{
    QSqlQuery query(catalog.connection());
    if (!query.prepare("SELECT position_ms, duration_ms, completed FROM watch_progress "
                       "WHERE profile_id = ? AND media_id = ?")) {
        return {};
    }
    query.addBindValue(profileId);
    query.addBindValue(mediaId);
    if (!query.exec() || !query.next()) {
        return {};
    }
    return {query.value(0), query.value(1), query.value(2)};
}

/// Writes `tests/catalog/fixtures/catalog-v9.sql`, a schema 9 catalog that
/// main's own code made and filled, to `path`.
[[nodiscard]] bool seedVersionNineCatalog(const QString &path)
{
    QFile fixture(QStringLiteral(MARQUEE_CATALOG_FIXTURES "/catalog-v9.sql"));
    if (!fixture.open(QIODevice::ReadOnly)) {
        return false;
    }
    CatalogDatabase catalog(path);
    for (const QString &statement :
         QString::fromUtf8(fixture.readAll()).split(QStringLiteral("\n\n"))) {
        const QString sql = statement.trimmed();
        if (sql.isEmpty() || sql.startsWith(QLatin1String("--"))) {
            continue;
        }
        if (!execute(catalog, sql)) {
            qWarning() << "fixture statement failed:" << sql;
            return false;
        }
    }
    return schemaVersionOf(catalog) == 9;
}

/// Every row of `table`, in a fixed order, as text: `columns` only, so a
/// table that later gained columns still compares with its old rows.
[[nodiscard]] QStringList rowsOf(CatalogDatabase &catalog, const QString &table,
                                 const QStringList &columns)
{
    QSqlQuery query(catalog.connection());
    const QString list = columns.join(QStringLiteral(", "));
    if (!query.exec(QStringLiteral("SELECT %1 FROM %2 ORDER BY %1").arg(list, table))) {
        return {QStringLiteral("query failed: ") + table};
    }
    QStringList rows;
    while (query.next()) {
        QStringList values;
        for (int column = 0; column < columns.size(); ++column) {
            const QVariant value = query.value(column);
            values.push_back(value.isNull() ? QStringLiteral("NULL") : value.toString());
        }
        rows.push_back(values.join(QLatin1Char('|')));
    }
    return rows;
}

[[nodiscard]] QStringList columnsOf(CatalogDatabase &catalog, const QString &table)
{
    QSqlQuery query(catalog.connection());
    if (!query.exec(QStringLiteral("SELECT name FROM pragma_table_info('%1') ORDER BY cid")
                        .arg(table))) {
        return {};
    }
    QStringList columns;
    while (query.next()) {
        columns.push_back(query.value(0).toString());
    }
    return columns;
}

/// Every row of every table of a schema 9 catalog, by table, in schema 9's
/// columns.
[[nodiscard]] QHash<QString, QStringList> versionNineRows(
    CatalogDatabase &catalog, const QHash<QString, QStringList> &columns)
{
    QHash<QString, QStringList> rows;
    for (auto table = columns.constBegin(); table != columns.constEnd(); ++table) {
        rows.insert(table.key(), rowsOf(catalog, table.key(), table.value()));
    }
    return rows;
}
}

class CatalogBootstrapTest final : public QObject
{
    Q_OBJECT

private slots:
    void migratesFreshCatalogToTheCurrentSchemaVersion()
    {
        QTemporaryDir dataDirectory;
        const QString path = QDir(dataDirectory.path()).filePath("catalog.sqlite");

        CatalogDatabase catalog(path);
        catalog.migrate();

        QVERIFY(QFileInfo::exists(path));
        QCOMPARE(schemaVersionOf(catalog), kCurrentSchemaVersion);
        QCOMPARE(tableNames(catalog),
                 QStringList({"episode_metadata", "library_roots", "media_items",
                                      "remote_sync", "remote_titles",
                                      "title_cast", "title_keyword", "title_metadata",
                                      "watch_history_cleared", "watch_progress"}));
    }

    void reopeningMigratedCatalogKeepsSchemaVersionAndRows()
    {
        QTemporaryDir dataDirectory;
        const QString path = QDir(dataDirectory.path()).filePath("catalog.sqlite");

        {
            CatalogDatabase catalog(path);
            catalog.migrate();
            QVERIFY(execute(catalog, insertMoviesRoot));
        }

        CatalogDatabase reopened(path);
        reopened.migrate();

        QCOMPARE(schemaVersionOf(reopened), kCurrentSchemaVersion);
        QCOMPARE(rowCount(reopened, "library_roots"), 1);
    }

    void rejectsMediaItemsWithoutTheirLibraryRoot()
    {
        QTemporaryDir dataDirectory;
        CatalogDatabase catalog(
            QDir(dataDirectory.path()).filePath("catalog.sqlite"));
        catalog.migrate();

        QVERIFY(execute(catalog, insertMoviesRoot));
        QVERIFY(!execute(catalog, insertMediaItem("'item-1'", "'missing-root'")));
        QVERIFY(execute(catalog, insertMediaItem("'item-2'", "'root-1'")));

        QVERIFY(execute(catalog, "DELETE FROM library_roots WHERE id = 'root-1'"));
        QCOMPARE(rowCount(catalog, "media_items"), 0);
    }

    void failedMigrationRollsBackAndKeepsExistingRows()
    {
        QTemporaryDir dataDirectory;
        const QString path = QDir(dataDirectory.path()).filePath("catalog.sqlite");

        QString seededJournalMode;
        {
            CatalogDatabase conflicting(path);
            QVERIFY(execute(conflicting, "CREATE TABLE media_items (id TEXT PRIMARY KEY)"));
            QVERIFY(execute(conflicting, "INSERT INTO media_items (id) VALUES ('keep-me')"));
            seededJournalMode = journalModeOf(conflicting);
        }

        CatalogDatabase catalog(path);
        QVERIFY_EXCEPTION_THROWN(catalog.migrate(), std::runtime_error);

        QCOMPARE(schemaVersionOf(catalog), 0);
        QCOMPARE(tableNames(catalog), QStringList({"media_items"}));
        QCOMPARE(rowCount(catalog, "media_items"), 1);
        QCOMPARE(journalModeOf(catalog), seededJournalMode);
        QVERIFY(!QFileInfo::exists(path + "-wal"));
    }

    void refusesCatalogWrittenByANewerSchema()
    {
        QTemporaryDir dataDirectory;
        const QString path = QDir(dataDirectory.path()).filePath("catalog.sqlite");

        QString seededJournalMode;
        {
            CatalogDatabase future(path);
            QVERIFY(execute(future, "PRAGMA user_version = 99"));
            seededJournalMode = journalModeOf(future);
        }

        CatalogDatabase catalog(path);
        QVERIFY_EXCEPTION_THROWN(catalog.migrate(), std::runtime_error);

        QCOMPARE(schemaVersionOf(catalog), 99);
        QVERIFY(tableNames(catalog).isEmpty());
        QCOMPARE(journalModeOf(catalog), seededJournalMode);
        QVERIFY(!QFileInfo::exists(path + "-wal"));
    }

    void migrationSwitchesTheCatalogToWriteAheadLogging()
    {
        QTemporaryDir dataDirectory;
        CatalogDatabase catalog(
            QDir(dataDirectory.path()).filePath("catalog.sqlite"));

        QVERIFY(journalModeOf(catalog).compare(QStringLiteral("wal"),
                                               Qt::CaseInsensitive)
                != 0);

        catalog.migrate();

        QCOMPARE(journalModeOf(catalog).toLower(), QStringLiteral("wal"));
    }

    void migrationKeepsThePreviousJournalModeWhenWriteAheadLoggingIsBlocked()
    {
        QTemporaryDir dataDirectory;
        const QString path = QDir(dataDirectory.path()).filePath("catalog.sqlite");

        {
            CatalogDatabase migrated(path);
            migrated.migrate();
        }
        {
            CatalogDatabase rolledBack(path);
            QVERIFY(execute(rolledBack, "PRAGMA journal_mode = DELETE"));
        }

        CatalogDatabase reader(path);
        QVERIFY(execute(reader, "BEGIN"));
        QVERIFY(execute(reader, "SELECT count(*) FROM library_roots"));

        CatalogDatabase catalog(path);
        // The reader's shared lock blocks the journal-mode change alone, and
        // without this the blocked attempt would sit out the busy timeout.
        QVERIFY(execute(catalog, "PRAGMA busy_timeout = 0"));
        catalog.migrate();

        QCOMPARE(journalModeOf(catalog).toLower(), QStringLiteral("delete"));
    }

    void concurrentBootstrapsMigrateTheCatalogOnce()
    {
        QTemporaryDir dataDirectory;
        const QString path = QDir(dataDirectory.path()).filePath("catalog.sqlite");

        constexpr int bootstraps = 4;
        QSemaphore start;
        std::vector<QString> failures(static_cast<std::size_t>(bootstraps));
        std::vector<std::thread> workers;

        for (int index = 0; index < bootstraps; ++index) {
            workers.emplace_back([&path, &start, &failures, index] {
                start.acquire();
                try {
                    CatalogDatabase catalog(path);
                    catalog.migrate();
                } catch (const std::exception &error) {
                    failures[static_cast<std::size_t>(index)] =
                        QString::fromStdString(error.what());
                }
            });
        }

        start.release(bootstraps);
        for (std::thread &worker : workers) {
            worker.join();
        }

        for (const QString &failure : failures) {
            QVERIFY2(failure.isEmpty(), qPrintable(failure));
        }

        CatalogDatabase catalog(path);
        QCOMPARE(schemaVersionOf(catalog), kCurrentSchemaVersion);
        QCOMPARE(tableNames(catalog),
                 QStringList({"episode_metadata", "library_roots", "media_items",
                                      "remote_sync", "remote_titles",
                                      "title_cast", "title_keyword", "title_metadata",
                                      "watch_history_cleared", "watch_progress"}));
    }

    void rejectsRowsWithoutAnIdentity()
    {
        QTemporaryDir dataDirectory;
        CatalogDatabase catalog(
            QDir(dataDirectory.path()).filePath("catalog.sqlite"));
        catalog.migrate();

        QVERIFY(!execute(catalog,
                         "INSERT INTO library_roots (id, path, display_name) "
                         "VALUES (NULL, '/fixtures/movies', 'Movies')"));
        QVERIFY(execute(catalog, insertMoviesRoot));
        QVERIFY(!execute(catalog, insertMediaItem("NULL", "'root-1'")));

        QCOMPARE(rowCount(catalog, "library_roots"), 1);
        QCOMPARE(rowCount(catalog, "media_items"), 0);
    }

    void upgradesAVersionOneCatalogWithoutLosingRows()
    {
        QTemporaryDir dataDirectory;
        const QString path = QDir(dataDirectory.path()).filePath("catalog.sqlite");
        QVERIFY(seedVersionOneCatalog(path));

        {
            CatalogDatabase seeded(path);
            QVERIFY(execute(seeded, insertMoviesRoot));
            QVERIFY(execute(seeded, insertMediaItem("'item-1'", "'root-1'")));
        }

        CatalogDatabase catalog(path);
        catalog.migrate();

        QCOMPARE(schemaVersionOf(catalog), kCurrentSchemaVersion);
        QCOMPARE(tableNames(catalog),
                 QStringList({"episode_metadata", "library_roots", "media_items",
                                      "remote_sync", "remote_titles",
                                      "title_cast", "title_keyword", "title_metadata",
                                      "watch_history_cleared", "watch_progress"}));
        QCOMPARE(
            indexNames(catalog),
            QStringList({"media_items_root_idx", "media_items_show_idx",
                         "media_items_sort_title_idx", "remote_titles_server_idx",
                         "watch_progress_media_idx"}));
        QCOMPARE(rowCount(catalog, "library_roots"), 1);
        QCOMPARE(rowCount(catalog, "media_items"), 1);

        // Dropping media_items took its UNIQUE constraint with it, so the
        // rebuilt table has to reject a second row on the seeded path.
        QVERIFY(!execute(catalog, insertMediaItem("'item-2'", "'root-1'")));
        QCOMPARE(rowCount(catalog, "media_items"), 1);

        // The rebuilt child has to reference the rebuilt parent, not the
        // scratch table it was created against.
        QVERIFY(execute(catalog, "DELETE FROM library_roots WHERE id = 'root-1'"));
        QCOMPARE(rowCount(catalog, "media_items"), 0);
    }

    void migrationSevenMarksEveryStoredMatchWithMatcherVersionZero()
    {
        QTemporaryDir dataDirectory;
        const QString path = QDir(dataDirectory.path()).filePath("catalog.sqlite");
        {
            // A schema 6 catalog: the current tables without the column that
            // migration 7 adds, holding matched and unmatched titles.
            CatalogDatabase seeded(path);
            seeded.migrate();
            QVERIFY(dropMigrationsAfterEight(seeded));
            QVERIFY(execute(seeded, "ALTER TABLE title_metadata DROP COLUMN matcher_version"));
            QVERIFY(execute(seeded, "ALTER TABLE title_metadata DROP COLUMN rematch_attempted_at"));
            QVERIFY(execute(seeded, "PRAGMA user_version = 6"));
            QVERIFY(execute(seeded,
                            "INSERT INTO title_metadata (owner_key, kind, fetch_state, fetched_at, tmdb_id) "
                            "VALUES ('movie-a', 'movie', 'matched', '2026-01-01T00:00:00.000Z', 11), "
                            "('movie-b', 'movie', 'unmatched', '2026-01-01T00:00:00.000Z', NULL), "
                            "('show:Fixture Show|2015', 'show', 'matched', '2026-01-01T00:00:00.000Z', 22)"));
        }

        CatalogDatabase catalog(path);
        catalog.migrate();

        QCOMPARE(schemaVersionOf(catalog), kCurrentSchemaVersion);
        QCOMPARE(rowCount(catalog, "title_metadata"), 3);
        QSqlQuery query(catalog.connection());
        QVERIFY(query.exec("SELECT COUNT(*) FROM title_metadata WHERE matcher_version = 0"));
        QVERIFY(query.next());
        QCOMPARE(query.value(0).toInt(), 3);
        QVERIFY(query.exec("SELECT tmdb_id FROM title_metadata WHERE owner_key = 'movie-a'"));
        QVERIFY(query.next());
        QCOMPARE(query.value(0).toInt(), 11);
    }

    void migrationEightAddsAnEmptyRematchAttemptTimeAndKeepsTheRows()
    {
        QTemporaryDir dataDirectory;
        const QString path = QDir(dataDirectory.path()).filePath("catalog.sqlite");
        {
            // A schema 7 catalog: the current tables without the column that
            // migration 8 adds.
            CatalogDatabase seeded(path);
            seeded.migrate();
            QVERIFY(dropMigrationsAfterEight(seeded));
            QVERIFY(execute(seeded, "ALTER TABLE title_metadata DROP COLUMN rematch_attempted_at"));
            QVERIFY(execute(seeded, "PRAGMA user_version = 7"));
            QVERIFY(execute(seeded,
                            "INSERT INTO title_metadata (owner_key, kind, fetch_state, fetched_at, tmdb_id, "
                            "matcher_version) VALUES "
                            "('movie-a', 'movie', 'matched', '2026-01-01T00:00:00.000Z', 11, 2)"));
        }

        CatalogDatabase catalog(path);
        catalog.migrate();

        QCOMPARE(schemaVersionOf(catalog), kCurrentSchemaVersion);
        QSqlQuery query(catalog.connection());
        QVERIFY(query.exec("SELECT tmdb_id, matcher_version, rematch_attempted_at "
                           "FROM title_metadata WHERE owner_key = 'movie-a'"));
        QVERIFY(query.next());
        QCOMPARE(query.value(0).toInt(), 11);
        QCOMPARE(query.value(1).toInt(), 2);
        QVERIFY(query.value(2).isNull());
    }

    // A title that went away before the column existed was sent with
    // `available: false` then and is not sent again until it changes, so
    // the cursors go with the upgrade and the next sync asks for everything.
    // Which token a server's state belongs to is not known yet, and no story
    // map has failed to come.
    void migrationTenMarksStoredServerTitlesAvailableAndForgetsTheCursors()
    {
        QTemporaryDir dataDirectory;
        const QString path = QDir(dataDirectory.path()).filePath("catalog.sqlite");
        {
            // A schema 9 catalog holding a media server's title and where
            // its last sync left off.
            CatalogDatabase seeded(path);
            seeded.migrate();
            QVERIFY(execute(seeded, "DROP TABLE watch_history_cleared"));
            QVERIFY(execute(seeded, "ALTER TABLE remote_titles DROP COLUMN available"));
            QVERIFY(execute(seeded, "ALTER TABLE remote_titles DROP COLUMN story_missed"));
            QVERIFY(execute(seeded, "ALTER TABLE remote_sync DROP COLUMN library_available"));
            QVERIFY(execute(seeded, "ALTER TABLE remote_sync DROP COLUMN token_fingerprint"));
            QVERIFY(execute(seeded, "PRAGMA user_version = 9"));
            QVERIFY(execute(seeded,
                            "INSERT INTO library_roots (id, path, display_name) "
                            "VALUES ('server-1', 'marquee-remote:server-1', 'Den')"));
            QVERIFY(execute(seeded,
                            "INSERT INTO media_items (id, library_root_id, relative_path, "
                            "media_kind, title, sort_title, file_size, modified_at, "
                            "discovered_at, updated_at) VALUES ('r:server-1:m-1', 'server-1', "
                            "'m-1', 'movie', 'Arrival', 'arrival', 1, '2016-01-01T00:00:00Z', "
                            "'2016-01-01T00:00:00Z', '2016-01-01T00:00:00Z')"));
            QVERIFY(execute(seeded,
                            "INSERT INTO remote_titles (media_id, server_id, remote_id) "
                            "VALUES ('r:server-1:m-1', 'server-1', 'm-1')"));
            QVERIFY(execute(seeded,
                            "INSERT INTO remote_sync (server_id, catalog_cursor, synced_at) "
                            "VALUES ('server-1', '1f2e3d.42', '2026-01-01T00:00:00.000Z')"));
        }

        CatalogDatabase catalog(path);
        catalog.migrate();

        QCOMPARE(schemaVersionOf(catalog), kCurrentSchemaVersion);
        QSqlQuery query(catalog.connection());
        QVERIFY(query.exec("SELECT remote_id, available, story_missed FROM remote_titles"));
        QVERIFY(query.next());
        QCOMPARE(query.value(0).toString(), QStringLiteral("m-1"));
        QCOMPARE(query.value(1).toInt(), 1);
        QCOMPARE(query.value(2).toInt(), 0);
        QVERIFY(!query.next());
        QVERIFY(query.exec("SELECT server_id, catalog_cursor, synced_at, library_available, "
                           "token_fingerprint FROM remote_sync"));
        QVERIFY(query.next());
        QCOMPARE(query.value(0).toString(), QStringLiteral("server-1"));
        QVERIFY(query.value(1).isNull());
        QCOMPARE(query.value(2).toString(), QStringLiteral("2026-01-01T00:00:00.000Z"));
        QCOMPARE(query.value(3).toInt(), 1);
        QVERIFY(query.value(4).isNull());
        QVERIFY(!query.next());
    }

    void migrationElevenStartsWithNoClearedHistoryAndKeepsTheProgress()
    {
        QTemporaryDir dataDirectory;
        const QString path = QDir(dataDirectory.path()).filePath("catalog.sqlite");
        {
            // A schema 10 catalog with a profile's progress on a title.
            CatalogDatabase seeded(path);
            seeded.migrate({QStringLiteral("main")});
            QVERIFY(execute(seeded, "DROP TABLE watch_history_cleared"));
            QVERIFY(execute(seeded, "PRAGMA user_version = 10"));
            QVERIFY(execute(seeded, insertMoviesRoot));
            QVERIFY(execute(seeded, insertMediaItem("'movie-a'", "'root-1'")));
            QVERIFY(execute(seeded,
                            "INSERT INTO watch_progress (profile_id, media_id, position_ms, "
                            "duration_ms, completed, updated_at) VALUES ('main', 'movie-a', "
                            "754000, 5400000, 0, '2026-01-01T00:00:00.000Z')"));
        }

        CatalogDatabase catalog(path);
        catalog.migrate({QStringLiteral("main")});

        QCOMPARE(schemaVersionOf(catalog), kCurrentSchemaVersion);
        QVERIFY(tableNames(catalog).contains(QStringLiteral("watch_history_cleared")));
        QCOMPARE(rowCount(catalog, "watch_history_cleared"), 0);
        QSqlQuery query(catalog.connection());
        QVERIFY(query.exec("SELECT position_ms FROM watch_progress WHERE media_id = 'movie-a'"));
        QVERIFY(query.next());
        QCOMPARE(query.value(0).toInt(), 754000);

        // A clear is recorded per root and goes with its root.
        QVERIFY(execute(catalog,
                        "INSERT INTO watch_history_cleared (profile_id, library_root_id, "
                        "cleared_at) VALUES ('main', 'root-1', '2026-02-01T00:00:00.000Z')"));
        QVERIFY(!execute(catalog,
                         "INSERT INTO watch_history_cleared (profile_id, library_root_id, "
                         "cleared_at) VALUES ('main', 'no-such-root', '2026-02-01T00:00:00.000Z')"));
        QVERIFY(execute(catalog, "DELETE FROM library_roots WHERE id = 'root-1'"));
        QCOMPARE(rowCount(catalog, "watch_history_cleared"), 0);
    }

    void upgradedVersionOneCatalogRejectsRowsWithoutAnIdentity()
    {
        QTemporaryDir dataDirectory;
        const QString path = QDir(dataDirectory.path()).filePath("catalog.sqlite");
        QVERIFY(seedVersionOneCatalog(path));

        CatalogDatabase catalog(path);
        catalog.migrate();

        QVERIFY(!execute(catalog,
                         "INSERT INTO library_roots (id, path, display_name) "
                         "VALUES (NULL, '/fixtures/movies', 'Movies')"));
        QVERIFY(execute(catalog, insertMoviesRoot));
        QVERIFY(!execute(catalog, insertMediaItem("NULL", "'root-1'")));

        QCOMPARE(rowCount(catalog, "library_roots"), 1);
        QCOMPARE(rowCount(catalog, "media_items"), 0);
    }

    void refusesToUpgradeAVersionOneCatalogHoldingANullIdentity()
    {
        QTemporaryDir dataDirectory;
        const QString path = QDir(dataDirectory.path()).filePath("catalog.sqlite");
        QVERIFY(seedVersionOneCatalog(path));

        QString seededJournalMode;
        {
            CatalogDatabase seeded(path);
            QVERIFY(execute(seeded, insertMoviesRoot));
            QVERIFY(execute(seeded,
                            "INSERT INTO library_roots (id, path, display_name) "
                            "VALUES (NULL, '/fixtures/shows', 'Shows')"));
            seededJournalMode = journalModeOf(seeded);
        }

        CatalogDatabase catalog(path);
        QVERIFY_EXCEPTION_THROWN(catalog.migrate(), std::runtime_error);

        QCOMPARE(schemaVersionOf(catalog), 1);
        QCOMPARE(tableNames(catalog), QStringList({"library_roots", "media_items"}));
        QCOMPARE(rowCount(catalog, "library_roots"), 2);
        QCOMPARE(journalModeOf(catalog), seededJournalMode);
        QVERIFY(!QFileInfo::exists(path + "-wal"));
    }

    void startupMigratesTheCatalogUnderIsolatedPaths()
    {
        QTemporaryDir runtimeRoot;
        AppPaths::setRuntimeRoot(runtimeRoot.path());
        const auto restorePaths = qScopeGuard([] { AppPaths::clearRuntimeRoot(); });

        {
            ApplicationController controller;
            QVERIFY2(!controller.hasError(), qPrintable(controller.errorMessage()));
        }

        CatalogDatabase catalog(AppPaths::catalogFile());
        QCOMPARE(schemaVersionOf(catalog), kCurrentSchemaVersion);
    }

    void startupLoadsTheReadableFilesOfRootsWithUnreadableEntries()
    {
        MARQUEE_REQUIRE_POSIX_PERMISSIONS();
        QTemporaryDir runtimeRoot;
        AppPaths::setRuntimeRoot(runtimeRoot.path());
        const auto restorePaths = qScopeGuard([] { AppPaths::clearRuntimeRoot(); });

        QTemporaryDir movies;
        QTemporaryDir shows;
        const auto write = [](const QString &root, const QString &relativePath) {
            const QFileInfo target(QDir(root).filePath(relativePath));
            QFile file(target.absoluteFilePath());
            return QDir().mkpath(target.absolutePath()) && file.open(QIODevice::WriteOnly)
                && file.write("media") == 5;
        };
        QVERIFY(write(movies.path(), QStringLiteral("Moon.2009.mkv")));
        QVERIFY(write(movies.path(), QStringLiteral("Broken Movie (2020).mkv")));
        QVERIFY(write(movies.path(), QStringLiteral("Archive/Heat.1995.mkv")));
        const QString locked = QDir(movies.path()).filePath(QStringLiteral("Archive"));
        QVERIFY(QFile::setPermissions(locked, QFileDevice::ExeOwner));
        const auto restoreListing = qScopeGuard([&locked] {
            QFile::setPermissions(locked,
                                  QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                      | QFileDevice::ExeOwner);
        });
        QVERIFY(write(shows.path(), QStringLiteral("Show (2001)/Season 1/Show S01E02.mkv")));
        QVERIFY(write(shows.path(), QStringLiteral("Show (2001)/Season 1/Show S01E01.mkv")));

        // The listing names these two files and the stat refuses them. Set
        // before the controller starts its worker and cleared after it is gone.
        const auto restoreStat = qScopeGuard([] { LibraryScanner::setMediaStatForTest({}); });
        LibraryScanner::setMediaStatForTest(
            [](const QFileInfo &listed) -> std::optional<QFileInfo> {
                if (listed.fileName() == QStringLiteral("Broken Movie (2020).mkv")
                    || listed.fileName() == QStringLiteral("Show S01E01.mkv")) {
                    return std::nullopt;
                }
                return QFileInfo(listed.absoluteFilePath());
            });

        {
            ApplicationController controller;
            QVERIFY2(!controller.hasError(), qPrintable(controller.errorMessage()));
            controller.setTemporaryLibraryRoot(movies.path());
            controller.setTemporaryTvShowsRoot(shows.path());
            QTRY_COMPARE(controller.library()->rowCount(), 1);
            QTRY_COMPARE(controller.shows()->rowCount(), 1);
            QVERIFY2(!controller.hasError(), qPrintable(controller.errorMessage()));
        }

        CatalogDatabase catalog(AppPaths::catalogFile());
        QCOMPARE(rowCount(catalog, "media_items"), 2);
    }

    void startupReportsAnUnwritableCatalogInsteadOfFailing()
    {
        MARQUEE_REQUIRE_POSIX_PERMISSIONS();
        QTemporaryDir runtimeRoot;
        AppPaths::setRuntimeRoot(runtimeRoot.path());
        const auto restorePaths = qScopeGuard([] { AppPaths::clearRuntimeRoot(); });

        AppPaths::ensureDirectories();
        const QString dataDirectory = AppPaths::dataDirectory();
        QVERIFY(QFile::setPermissions(
            dataDirectory, QFileDevice::ReadOwner | QFileDevice::ExeOwner));
        const auto restorePermissions = qScopeGuard([&dataDirectory] {
            QFile::setPermissions(dataDirectory,
                                  QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                      | QFileDevice::ExeOwner);
        });

        ApplicationController controller;

        QVERIFY(controller.hasError());
        QCOMPARE(controller.errorTitle(), QStringLiteral("Library catalog"));
        QVERIFY(!QFileInfo::exists(AppPaths::catalogFile()));
    }

    // Migration 5. The app is not installed anywhere yet, so every stored row
    // is copied to every profile that exists rather than guessing an owner.
    void upgradingGivesEveryProfileACopyOfTheStoredProgress()
    {
        QTemporaryDir dataDirectory;
        const QString path = QDir(dataDirectory.path()).filePath("catalog.sqlite");
        QVERIFY(seedVersionFourCatalog(path));

        // An identity with a quote proves the id is data, not SQL.
        const QString kids = QStringLiteral("kid's");
        CatalogDatabase catalog(path);
        catalog.migrate({QStringLiteral("main"), kids});

        QCOMPARE(schemaVersionOf(catalog), kCurrentSchemaVersion);
        QCOMPARE(rowCount(catalog, "watch_progress"), 4);
        for (const QString &profile : {QStringLiteral("main"), kids}) {
            QCOMPARE(progressOf(catalog, profile, "item-1"),
                     (QVariantList{600000, 7200000, 0}));
            QCOMPARE(progressOf(catalog, profile, "item-2"),
                     (QVariantList{0, 5400000, 1}));
        }

        // A profile created after the upgrade starts with nothing.
        QVERIFY(progressOf(catalog, "created-later", "item-1").isEmpty());

        // The rebuilt table still follows its title away.
        QVERIFY(execute(catalog, "DELETE FROM media_items WHERE id = 'item-1'"));
        QCOMPARE(rowCount(catalog, "watch_progress"), 2);
    }

    void aProfileHasOneRowPerTitle()
    {
        QTemporaryDir dataDirectory;
        const QString path = QDir(dataDirectory.path()).filePath("catalog.sqlite");
        QVERIFY(seedVersionFourCatalog(path));

        CatalogDatabase catalog(path);
        // A repeated identity must not make the copy collide with itself.
        catalog.migrate({QStringLiteral("main"), QStringLiteral("main")});

        QCOMPARE(rowCount(catalog, "watch_progress"), 2);
        QVERIFY(!execute(catalog,
                         "INSERT INTO watch_progress (profile_id, media_id, updated_at) "
                         "VALUES ('main', 'item-1', 'now')"));
    }

    void upgradingTwiceChangesNothingTheSecondTime()
    {
        QTemporaryDir dataDirectory;
        const QString path = QDir(dataDirectory.path()).filePath("catalog.sqlite");
        QVERIFY(seedVersionFourCatalog(path));

        {
            CatalogDatabase catalog(path);
            catalog.migrate({QStringLiteral("main")});
            QVERIFY(execute(catalog,
                            "UPDATE watch_progress SET position_ms = 1 "
                            "WHERE media_id = 'item-1'"));
        }

        // Another profile appearing between launches is not a reason to copy
        // again: the rows now belong to the profile that wrote them.
        CatalogDatabase reopened(path);
        reopened.migrate({QStringLiteral("main"), QStringLiteral("added")});

        QCOMPARE(schemaVersionOf(reopened), kCurrentSchemaVersion);
        QCOMPARE(rowCount(reopened, "watch_progress"), 2);
        QCOMPARE(progressOf(reopened, "main", "item-1").at(0).toLongLong(), 1);
        QVERIFY(progressOf(reopened, "added", "item-1").isEmpty());
    }

    // The profile list can be unknown (profiles.json unreadable). That must not
    // block the library: the old rows are set aside, not dropped, and the
    // per-profile table starts empty.
    void upgradingWithStoredProgressAndNoProfilesSetsTheOldRowsAside()
    {
        QTemporaryDir dataDirectory;
        const QString path = QDir(dataDirectory.path()).filePath("catalog.sqlite");
        QVERIFY(seedVersionFourCatalog(path));

        CatalogDatabase catalog(path);
        catalog.migrate();

        QCOMPARE(schemaVersionOf(catalog), kCurrentSchemaVersion);
        QCOMPARE(rowCount(catalog, "watch_progress"), 0);
        QCOMPARE(rowCount(catalog, "watch_progress_v4_unowned"), 2);
        QCOMPARE(rowCount(catalog, "media_items"), 2);

        // The per-profile table is the real one: it takes rows and follows its
        // title away.
        QVERIFY(execute(catalog,
                        "INSERT INTO watch_progress (profile_id, media_id, updated_at) "
                        "VALUES ('main', 'item-1', 'now')"));
        QVERIFY(!execute(catalog,
                         "INSERT INTO watch_progress (profile_id, media_id, updated_at) "
                         "VALUES ('main', 'item-1', 'again')"));
        QVERIFY(indexNames(catalog).contains(QStringLiteral("watch_progress_media_idx")));
        QVERIFY(execute(catalog, "DELETE FROM media_items WHERE id = 'item-1'"));
        QCOMPARE(rowCount(catalog, "watch_progress"), 0);

        // Running again changes nothing.
        CatalogDatabase reopened(path);
        reopened.migrate({QStringLiteral("main")});
        QCOMPARE(rowCount(reopened, "watch_progress_v4_unowned"), 1);
    }

    // Blank ids are skipped by the copy, so they are no owner either.
    void aListOfOnlyBlankProfileIdsKeepsTheOldRows()
    {
        QTemporaryDir dataDirectory;
        const QString path = QDir(dataDirectory.path()).filePath("catalog.sqlite");
        QVERIFY(seedVersionFourCatalog(path));

        CatalogDatabase catalog(path);
        catalog.migrate({QString()});

        QCOMPARE(schemaVersionOf(catalog), kCurrentSchemaVersion);
        QCOMPARE(rowCount(catalog, "watch_progress_v4_unowned"), 2);
    }

    // An id is data: a NUL inside it must not cut the copy statement short.
    void aProfileIdWithANulIsCopiedWhole()
    {
        QTemporaryDir dataDirectory;
        const QString path = QDir(dataDirectory.path()).filePath("catalog.sqlite");
        QVERIFY(seedVersionFourCatalog(path));

        const QString odd = QString::fromUtf8("a\0b", 3);
        QCOMPARE(odd.size(), 3);
        CatalogDatabase catalog(path);
        catalog.migrate({odd, QStringLiteral("a")});

        QCOMPARE(schemaVersionOf(catalog), kCurrentSchemaVersion);
        QCOMPARE(rowCount(catalog, "watch_progress"), 4);
        QCOMPARE(progressOf(catalog, odd, "item-1"),
                 (QVariantList{600000, 7200000, 0}));
        QCOMPARE(progressOf(catalog, QStringLiteral("a"), "item-2"),
                 (QVariantList{0, 5400000, 1}));
    }

    void aCatalogWithoutProgressUpgradesWithoutProfiles()
    {
        QTemporaryDir dataDirectory;
        const QString path = QDir(dataDirectory.path()).filePath("catalog.sqlite");
        QVERIFY(seedVersionFourCatalog(path));
        {
            CatalogDatabase seeded(path);
            QVERIFY(execute(seeded, "DELETE FROM watch_progress"));
        }

        CatalogDatabase catalog(path);
        catalog.migrate();

        QCOMPARE(schemaVersionOf(catalog), kCurrentSchemaVersion);
        QCOMPARE(rowCount(catalog, "watch_progress"), 0);
    }

    void aFailedProgressMigrationLeavesTheOldCatalogUsable()
    {
        QTemporaryDir dataDirectory;
        const QString path = QDir(dataDirectory.path()).filePath("catalog.sqlite");
        QVERIFY(seedVersionFourCatalog(path));
        {
            // The migration builds watch_progress_v5; a table already holding
            // that name makes it fail after the migration has begun.
            CatalogDatabase seeded(path);
            QVERIFY(execute(seeded, "CREATE TABLE watch_progress_v5 (x INTEGER)"));
        }

        CatalogDatabase catalog(path);
        QVERIFY_EXCEPTION_THROWN(catalog.migrate({QStringLiteral("main")}),
                                 std::runtime_error);

        QCOMPARE(schemaVersionOf(catalog), 4);
        QCOMPARE(rowCount(catalog, "watch_progress"), 2);
        QVERIFY(execute(catalog, "SELECT media_id FROM watch_progress"));

        QVERIFY(execute(catalog, "DROP TABLE watch_progress_v5"));
        catalog.migrate({QStringLiteral("main")});
        QCOMPARE(schemaVersionOf(catalog), kCurrentSchemaVersion);
        QCOMPARE(rowCount(catalog, "watch_progress"), 2);
    }

    // The catalog the release before TMDB wrote: schema 5, with titles and
    // per-profile progress. Dropping what migration 6 adds from a migrated
    // catalog gives that exact shape without restating migrations 1 to 5.
    static bool downgradeToVersionFive(CatalogDatabase &catalog)
    {
        return dropMigrationsAfterEight(catalog)
            && execute(catalog, "DROP TRIGGER media_items_metadata_cleanup")
            && execute(catalog, "DROP TABLE title_cast")
            && execute(catalog, "DROP TABLE title_keyword")
            && execute(catalog, "DROP TABLE title_metadata")
            && execute(catalog, "DROP TABLE episode_metadata")
            && execute(catalog, "PRAGMA user_version = 5");
    }

    void metadataMigrationKeepsTitlesAndWatchProgressOfAVersionFiveCatalog()
    {
        QTemporaryDir dataDirectory;
        const QString path = QDir(dataDirectory.path()).filePath("catalog.sqlite");
        {
            CatalogDatabase seeded(path);
            seeded.migrate({QStringLiteral("main")});
            QVERIFY(execute(seeded, insertMoviesRoot));
            QVERIFY(execute(seeded, insertMediaItem("'item-1'", "'root-1'")));
            QVERIFY(execute(seeded,
                            "INSERT INTO watch_progress (profile_id, media_id, position_ms, "
                            "duration_ms, completed, updated_at) VALUES "
                            "('main', 'item-1', 600000, 7200000, 0, '2026-01-01T00:00:00Z')"));
            QVERIFY(downgradeToVersionFive(seeded));
            QCOMPARE(schemaVersionOf(seeded), 5);
            QVERIFY(!tableNames(seeded).contains("title_metadata"));
        }

        CatalogDatabase catalog(path);
        catalog.migrate({QStringLiteral("main")});

        QCOMPARE(schemaVersionOf(catalog), kCurrentSchemaVersion);
        QCOMPARE(rowCount(catalog, "library_roots"), 1);
        QCOMPARE(rowCount(catalog, "media_items"), 1);
        QCOMPARE(progressOf(catalog, "main", "item-1"), (QVariantList{600000, 7200000, 0}));
        const QStringList metadataTables{"title_metadata", "title_cast", "title_keyword",
                                         "episode_metadata"};
        for (const QString &table : metadataTables) {
            QVERIFY2(tableNames(catalog).contains(table), qPrintable(table));
            QCOMPARE(rowCount(catalog, table), 0);
        }
    }

    void metadataMigrationRunsFromTheOldestSchemaToo()
    {
        QTemporaryDir dataDirectory;
        const QString path = QDir(dataDirectory.path()).filePath("catalog.sqlite");
        QVERIFY(seedVersionFourCatalog(path));

        CatalogDatabase catalog(path);
        catalog.migrate({QStringLiteral("main")});

        QCOMPARE(schemaVersionOf(catalog), kCurrentSchemaVersion);
        QCOMPARE(rowCount(catalog, "media_items"), 2);
        QCOMPARE(progressOf(catalog, "main", "item-1"), (QVariantList{600000, 7200000, 0}));
        QVERIFY(tableNames(catalog).contains("title_metadata"));
    }

    void aFailedMetadataMigrationLeavesTheVersionFiveCatalogUsable()
    {
        QTemporaryDir dataDirectory;
        const QString path = QDir(dataDirectory.path()).filePath("catalog.sqlite");
        {
            CatalogDatabase seeded(path);
            seeded.migrate({QStringLiteral("main")});
            QVERIFY(execute(seeded, insertMoviesRoot));
            QVERIFY(execute(seeded, insertMediaItem("'item-1'", "'root-1'")));
            QVERIFY(downgradeToVersionFive(seeded));
            // The migration creates title_keyword after title_metadata and
            // title_cast; a table holding that name fails it part-way.
            QVERIFY(execute(seeded, "CREATE TABLE title_keyword (x INTEGER)"));
        }

        CatalogDatabase catalog(path);
        QVERIFY_EXCEPTION_THROWN(catalog.migrate({QStringLiteral("main")}), std::runtime_error);

        QCOMPARE(schemaVersionOf(catalog), 5);
        QCOMPARE(rowCount(catalog, "media_items"), 1);
        // The tables the failed run created before it stopped are rolled back.
        QVERIFY(!tableNames(catalog).contains("title_metadata"));
        QVERIFY(!tableNames(catalog).contains("title_cast"));

        QVERIFY(execute(catalog, "DROP TABLE title_keyword"));
        catalog.migrate({QStringLiteral("main")});
        QCOMPARE(schemaVersionOf(catalog), kCurrentSchemaVersion);
        QCOMPARE(rowCount(catalog, "media_items"), 1);
    }

    void deletingAMediaItemTakesItsMovieMetadataAndNothingElse()
    {
        QTemporaryDir dataDirectory;
        CatalogDatabase catalog(QDir(dataDirectory.path()).filePath("catalog.sqlite"));
        catalog.migrate();
        QVERIFY(execute(catalog, insertMoviesRoot));
        QVERIFY(execute(catalog, insertMediaItem("'item-1'", "'root-1'")));
        QVERIFY(execute(catalog, "INSERT INTO title_metadata (owner_key, kind, fetch_state, "
                                 "fetched_at) VALUES ('item-1', 'movie', 'matched', 'x'), "
                                 "('show:Fixture Show|2001', 'show', 'matched', 'x')"));
        QVERIFY(execute(catalog, "INSERT INTO title_cast (owner_key, ordinal, person_id, name, "
                                 "character) VALUES ('item-1', 0, 1, 'Actor', 'Role')"));
        QVERIFY(execute(catalog, "INSERT INTO episode_metadata (media_id, fetched_at) "
                                 "VALUES ('item-1', 'x')"));

        // Removing the movie's media item takes its fetched facts with it, and
        // the cast and episode row behind them; a show is not tied to one file.
        QVERIFY(execute(catalog, "DELETE FROM media_items WHERE id = 'item-1'"));
        QCOMPARE(rowCount(catalog, "title_metadata"), 1);
        QCOMPARE(rowCount(catalog, "title_cast"), 0);
        QCOMPARE(rowCount(catalog, "episode_metadata"), 0);
    }

    void startupWithAnUnreadableProfilesFileStillOpensTheLibrary()
    {
        QTemporaryDir runtimeRoot;
        AppPaths::setRuntimeRoot(runtimeRoot.path());
        const auto restorePaths = qScopeGuard([] { AppPaths::clearRuntimeRoot(); });
        AppPaths::ensureDirectories();
        QVERIFY(seedVersionFourCatalog(AppPaths::catalogFile()));

        {
            QFile file(AppPaths::profilesFile());
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("{ not json");
        }

        {
            ApplicationController controller;
            QCOMPARE(controller.errorTitle(), QStringLiteral("Profiles"));
            QVERIFY(!controller.profiles()->storageError().isEmpty());
        }

        CatalogDatabase catalog(AppPaths::catalogFile());
        QCOMPARE(schemaVersionOf(catalog), kCurrentSchemaVersion);
        QCOMPARE(rowCount(catalog, "media_items"), 2);
        QCOMPARE(rowCount(catalog, "watch_progress_v4_unowned"), 2);
    }

    void startupCopiesStoredProgressToTheProfilesItFinds()
    {
        QTemporaryDir runtimeRoot;
        AppPaths::setRuntimeRoot(runtimeRoot.path());
        const auto restorePaths = qScopeGuard([] { AppPaths::clearRuntimeRoot(); });
        AppPaths::ensureDirectories();
        QVERIFY(seedVersionFourCatalog(AppPaths::catalogFile()));

        QStringList profileIds;
        {
            ApplicationController controller;
            QVERIFY2(!controller.hasError(), qPrintable(controller.errorMessage()));
            for (const Profile &profile : controller.profiles()->profiles()) {
                profileIds.push_back(profile.id);
            }
        }

        QCOMPARE(profileIds.size(), 2);
        CatalogDatabase catalog(AppPaths::catalogFile());
        QCOMPARE(schemaVersionOf(catalog), kCurrentSchemaVersion);
        for (const QString &profile : profileIds) {
            QCOMPARE(progressOf(catalog, profile, "item-1"),
                     (QVariantList{600000, 7200000, 0}));
        }
    }

    // The file a user of the previous release has: schema 9 as main's own
    // code made and filled it. Migrations 10 and 11 add columns and a table
    // and change one value, the cursor; every other value of every row stays.
    void upgradingAVersionNineCatalogKeepsEveryRow()
    {
        QTemporaryDir dataDirectory;
        const QString path = QDir(dataDirectory.path()).filePath("catalog.sqlite");
        QVERIFY(seedVersionNineCatalog(path));

        QHash<QString, QStringList> columns;
        QHash<QString, QStringList> before;
        {
            CatalogDatabase seeded(path);
            for (const QString &table : tableNames(seeded)) {
                columns.insert(table, columnsOf(seeded, table));
            }
            before = versionNineRows(seeded, columns);
        }
        QCOMPARE(columns.keys().size(), 9);
        QCOMPARE(before.value("library_roots").size(), 4);
        QCOMPARE(before.value("media_items").size(), 19);
        QCOMPARE(before.value("watch_progress").size(), 18);
        QCOMPARE(before.value("remote_titles").size(), 6);
        QCOMPARE(before.value("remote_sync").size(), 1);
        QCOMPARE(before.value("title_metadata").size(), 1);
        QCOMPARE(before.value("title_cast").size(), 1);
        QCOMPARE(before.value("title_keyword").size(), 1);
        QCOMPARE(before.value("episode_metadata").size(), 1);

        CatalogDatabase catalog(path);
        catalog.migrate({QStringLiteral("main"), QStringLiteral("kids")});

        QCOMPARE(schemaVersionOf(catalog), kCurrentSchemaVersion);
        QHash<QString, QStringList> after = versionNineRows(catalog, columns);
        // Migration 10 forgets the cursor, so the next sync fetches the
        // whole catalog; the rest of the server's row stays.
        QStringList keptColumns = columns.value("remote_sync");
        keptColumns.removeAll(QStringLiteral("catalog_cursor"));
        QCOMPARE(rowsOf(catalog, "remote_sync", keptColumns),
                 QStringList{"den-server|2026-12-23T09:06:06.693Z"});
        QCOMPARE(rowsOf(catalog, "remote_sync", {"catalog_cursor", "library_available",
                                                  "token_fingerprint"}),
                 QStringList{"NULL|1|NULL"});
        QCOMPARE(before.value("remote_sync"),
                 QStringList{"den-server|1f2e3d.42|2026-12-23T09:06:06.693Z"});
        before.remove("remote_sync");
        after.remove("remote_sync");
        for (auto table = before.constBegin(); table != before.constEnd(); ++table) {
            QCOMPARE(after.value(table.key()), table.value());
        }
        QCOMPARE(rowsOf(catalog, "remote_titles", {"available", "story_missed"}),
                 QStringList(6, QStringLiteral("1|0")));
        QCOMPARE(rowCount(catalog, "watch_history_cleared"), 0);

        // Opening it again changes nothing.
        CatalogDatabase reopened(path);
        reopened.migrate({QStringLiteral("main"), QStringLiteral("kids")});
        QCOMPARE(schemaVersionOf(reopened), kCurrentSchemaVersion);
        QCOMPARE(rowsOf(reopened, "watch_progress", columns.value("watch_progress")),
                 before.value("watch_progress"));
    }

    // On the upgraded file, a clear zeroes the profile's rows at a later time
    // and nobody else's; progress made after it, here or on a device that
    // syncs through a server, stays, and progress from before it that comes
    // late is stored as the clear.
    void aClearOnAnUpgradedCatalogKeepsTheProgressMadeAfterIt()
    {
        QTemporaryDir dataDirectory;
        const QString path = QDir(dataDirectory.path()).filePath("catalog.sqlite");
        QVERIFY(seedVersionNineCatalog(path));
        const QString arrival = "e379a5970ab5354a44987bee032877d011c19b008e18a85a2b9fb4982aa8b182";
        const QString heat = "ac733fc051199d5271025b9cf8a1626b3a19a2d155417b3327cfc440eb104744";
        const QString serverMovie = "r:den-server:m-1";
        const QStringList progressColumns{"profile_id", "media_id", "position_ms",
                                          "duration_ms", "completed", "updated_at"};
        QStringList kidsBefore;
        QHash<QString, QString> mainTimesBefore;
        {
            CatalogDatabase catalog(path);
            catalog.migrate({QStringLiteral("main"), QStringLiteral("kids")});
            for (const QString &row : rowsOf(catalog, "watch_progress", progressColumns)) {
                const QStringList values = row.split(QLatin1Char('|'));
                if (values.at(0) == QLatin1String("kids")) {
                    kidsBefore.push_back(row);
                } else {
                    mainTimesBefore.insert(values.at(1), values.at(5));
                }
            }
        }
        QCOMPARE(kidsBefore.size(), 7);
        QCOMPARE(mainTimesBefore.size(), 11);
        QVERIFY(mainTimesBefore.contains(arrival) && mainTimesBefore.contains(serverMovie));

        CatalogStore store(path);
        store.clearWatchHistory(QStringLiteral("main"),
                                {{QStringLiteral("den-server"), QByteArray("token-a")}});
        QDateTime clearedAt;
        {
            CatalogDatabase catalog(path);
            // One record per root, the offline one and the server included.
            QCOMPARE(rowsOf(catalog, "watch_history_cleared", {"profile_id", "library_root_id"})
                         .size(),
                     4);
            QSqlQuery query(catalog.connection());
            QVERIFY(query.exec("SELECT DISTINCT cleared_at FROM watch_history_cleared"));
            QVERIFY(query.next());
            clearedAt = QDateTime::fromString(query.value(0).toString(), Qt::ISODateWithMs);
            QVERIFY(!query.next());
            QVERIFY(clearedAt.isValid());
            QCOMPARE(rowsOf(catalog, "remote_sync", {"catalog_cursor"}), QStringList{"NULL"});
            QCOMPARE(rowsOf(catalog, "watch_progress", progressColumns).size(), 18);
            for (const QString &row : rowsOf(catalog, "watch_progress", progressColumns)) {
                const QStringList values = row.split(QLatin1Char('|'));
                if (values.at(0) == QLatin1String("kids")) {
                    QVERIFY2(kidsBefore.contains(row), qPrintable(row));
                    continue;
                }
                QCOMPARE(values.at(2), QStringLiteral("0"));
                QCOMPARE(values.at(4), QStringLiteral("0"));
                QVERIFY2(values.at(5) > mainTimesBefore.value(values.at(1)), qPrintable(row));
            }
        }

        // Played here after the clear.
        store.recordWatchProgress(QStringLiteral("main"), arrival, 900000, 6960000, false);
        // A device that was offline sends what it had from before the clear.
        const QDateTime before = clearedAt.addSecs(-3600);
        QVERIFY(!store.mergeWatchProgress(QStringLiteral("main"),
                                          {.mediaId = arrival,
                                           .positionMs = 1234000,
                                           .durationMs = 6960000,
                                           .completed = false,
                                           .updatedAt = before}));
        // ... also for a title this profile had no row for here: it is
        // stored as the clear, so the clear goes back to that device.
        QVERIFY(store.mergeWatchProgress(QStringLiteral("main"),
                                         {.mediaId = heat,
                                          .positionMs = 2000000,
                                          .durationMs = 6600000,
                                          .completed = true,
                                          .updatedAt = before}));
        // The server's copy of its own title from before the clear.
        QVERIFY(!store.mergeWatchProgress(QStringLiteral("main"),
                                          {.mediaId = serverMovie,
                                           .positionMs = 1200000,
                                           .durationMs = 5400000,
                                           .completed = false,
                                           .updatedAt = before}));
        // Another device plays a title after the clear.
        QVERIFY(store.mergeWatchProgress(QStringLiteral("main"),
                                         {.mediaId = serverMovie,
                                          .positionMs = 1500000,
                                          .durationMs = 5400000,
                                          .completed = false,
                                          .updatedAt = clearedAt.addSecs(60)}));

        CatalogDatabase catalog(path);
        QCOMPARE(progressOf(catalog, "main", arrival), (QVariantList{900000, 6960000, 0}));
        QCOMPARE(progressOf(catalog, "main", heat), (QVariantList{0, 6600000, 0}));
        QCOMPARE(progressOf(catalog, "main", serverMovie), (QVariantList{1500000, 5400000, 0}));
        for (const QString &row : rowsOf(catalog, "watch_progress", progressColumns)) {
            if (row.startsWith(QLatin1String("kids|"))) {
                QVERIFY2(kidsBefore.contains(row), qPrintable(row));
            }
        }
    }

    // The app itself opens the schema 9 file next to the profiles it was
    // made with: the profiles, roots, titles and progress are all there.
    void startupUpgradesAVersionNineCatalogAndKeepsTheProfiles()
    {
        QTemporaryDir runtimeRoot;
        AppPaths::setRuntimeRoot(runtimeRoot.path());
        const auto restorePaths = qScopeGuard([] { AppPaths::clearRuntimeRoot(); });
        AppPaths::ensureDirectories();
        QVERIFY(seedVersionNineCatalog(AppPaths::catalogFile()));
        {
            QFile file(AppPaths::profilesFile());
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(R"({"profiles": [
                {"id": "main", "name": "Alex", "maturityLevel": 3,
                 "avatar": {"icon": "person.fill", "colorHex": "3478F6"}},
                {"id": "kids", "name": "Kids", "maturityLevel": 0,
                 "avatar": {"icon": "star.fill", "colorHex": "F6A434"}}],
                "lastSelectedProfileID": "main"})");
        }
        QHash<QString, QStringList> columns;
        QHash<QString, QStringList> before;
        {
            CatalogDatabase seeded(AppPaths::catalogFile());
            for (const QString &table : tableNames(seeded)) {
                columns.insert(table, columnsOf(seeded, table));
            }
            before = versionNineRows(seeded, columns);
        }

        {
            ApplicationController controller;
            QVERIFY2(!controller.hasError(), qPrintable(controller.errorMessage()));
            QStringList ids;
            for (const Profile &profile : controller.profiles()->profiles()) {
                ids.push_back(profile.id);
            }
            QCOMPARE(ids, (QStringList{"main", "kids"}));
        }

        CatalogDatabase catalog(AppPaths::catalogFile());
        QCOMPARE(schemaVersionOf(catalog), kCurrentSchemaVersion);
        for (const QString &table : {QStringLiteral("library_roots"), QStringLiteral("media_items"),
                                     QStringLiteral("watch_progress"),
                                     QStringLiteral("remote_titles"),
                                     QStringLiteral("title_metadata")}) {
            QCOMPARE(rowsOf(catalog, table, columns.value(table)), before.value(table));
        }
        const ProfileStore profiles(AppPaths::profilesFile());
        QCOMPARE(profiles.profiles().size(), 2);
    }
};

QTEST_MAIN(CatalogBootstrapTest)
#include "tst_catalog_bootstrap.moc"
