-- A catalog at schema 9 as main made it before migrations 10 and 11
-- (8dda67f): created by CatalogDatabase::migrate and filled by
-- CatalogStore with scans of synthetic files, an offline root, a media
-- server's catalog page with its cursor, and progress recorded and merged
-- for the profiles main and kids, plus TMDB rows. One statement per
-- paragraph, for tst_catalog_bootstrap.

PRAGMA foreign_keys = OFF;

BEGIN TRANSACTION;

CREATE TABLE episode_metadata (
                media_id TEXT PRIMARY KEY NOT NULL,
                fetched_at TEXT NOT NULL,
                tmdb_episode_id INTEGER,
                title TEXT,
                overview TEXT,
                air_date TEXT,
                vote_average REAL,
                still_remote_path TEXT,
                still_cache_path TEXT,
                FOREIGN KEY (media_id)
                    REFERENCES media_items(id)
                    ON DELETE CASCADE
            );

INSERT INTO "episode_metadata" VALUES('100c3b0a2d10e67d30f992dec3234424315a648263e6cdb7bb53593985c0ccf4','2026-12-01T00:00:00.000Z',1555,'Magic Xylophone','Bingo and Bluey.','2018-10-01',8.1,NULL,NULL);

CREATE TABLE "library_roots" (
                id TEXT PRIMARY KEY NOT NULL,
                path TEXT NOT NULL UNIQUE,
                display_name TEXT NOT NULL,
                available INTEGER NOT NULL DEFAULT 1,
                last_scan_at TEXT
            );

INSERT INTO "library_roots" VALUES('08fd4774-1159-4fee-b511-1240cc4a13e5','/home/alex/Videos/TV','TV',1,'2026-12-23T09:06:06.686Z');

INSERT INTO "library_roots" VALUES('ff0ddecb-becc-4f07-abd9-45dc44bf413b','/home/alex/Videos/Movies','Movies',1,'2026-12-23T09:06:06.691Z');

INSERT INTO "library_roots" VALUES('5c31312d-85f0-43f7-928e-c3883ec4d61c','/home/alex/Videos/Offline','Offline',0,'2026-12-23T09:06:06.680Z');

INSERT INTO "library_roots" VALUES('den-server','marquee-remote:den-server','Media server',1,'2026-12-23T09:06:06.693Z');

CREATE TABLE "media_items" (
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
                updated_at TEXT NOT NULL, show_name TEXT, season_number INTEGER, episode_number INTEGER, episode_title TEXT, show_poster_path TEXT, show_backdrop_path TEXT, season_poster_path TEXT, episode_still_path TEXT,
                FOREIGN KEY (library_root_id)
                    REFERENCES "library_roots"(id)
                    ON DELETE CASCADE,
                UNIQUE (library_root_id, relative_path)
            );

INSERT INTO "media_items" VALUES('100c3b0a2d10e67d30f992dec3234424315a648263e6cdb7bb53593985c0ccf4','08fd4774-1159-4fee-b511-1240cc4a13e5','Bluey (2018)/Season 1/Bluey S01E01.mkv','episode','Bluey','bluey',2018,NULL,NULL,1,'2026-12-23T09:06:06.559Z','2026-12-23T09:06:06.655Z','2026-12-23T09:06:06.655Z','Bluey',1,1,NULL,NULL,NULL,NULL,NULL);

INSERT INTO "media_items" VALUES('cd1a90fc6c86dd4a2a06cdbd661c0df67ec7daea54aedfa0338dc3990f6de942','08fd4774-1159-4fee-b511-1240cc4a13e5','Bluey (2018)/Season 1/Bluey S01E02.mkv','episode','Bluey','bluey',2018,NULL,NULL,1,'2026-12-23T09:06:06.559Z','2026-12-23T09:06:06.655Z','2026-12-23T09:06:06.655Z','Bluey',1,2,NULL,NULL,NULL,NULL,NULL);

INSERT INTO "media_items" VALUES('3d75a55c066699547133e0dd504f8d2a32da1bff1c726f6debb30d26e44c5802','08fd4774-1159-4fee-b511-1240cc4a13e5','Bluey (2018)/Season 1/Bluey S01E03.mkv','episode','Bluey','bluey',2018,NULL,NULL,1,'2026-12-23T09:06:06.559Z','2026-12-23T09:06:06.655Z','2026-12-23T09:06:06.655Z','Bluey',1,3,NULL,NULL,NULL,NULL,NULL);

INSERT INTO "media_items" VALUES('4e4fb250e721d4fa3b3fe1a610ff898ea180ae49d065b0177d800b933fc14a6a','08fd4774-1159-4fee-b511-1240cc4a13e5','Bluey (2018)/Season 2/Bluey S02E01.mkv','episode','Bluey','bluey',2018,NULL,NULL,1,'2026-12-23T09:06:06.560Z','2026-12-23T09:06:06.655Z','2026-12-23T09:06:06.655Z','Bluey',2,1,NULL,NULL,NULL,NULL,NULL);

INSERT INTO "media_items" VALUES('e531667083d5d35cbe643a056bdb23cee85cef8685f56007a37067659989b7b5','08fd4774-1159-4fee-b511-1240cc4a13e5','Bluey (2018)/Season 2/Bluey S02E02.mkv','episode','Bluey','bluey',2018,NULL,NULL,1,'2026-12-23T09:06:06.575Z','2026-12-23T09:06:06.655Z','2026-12-23T09:06:06.655Z','Bluey',2,2,NULL,NULL,NULL,NULL,NULL);

INSERT INTO "media_items" VALUES('19563cffb8a5c92f648ab509a10c932f6b550705cb16a7e02ed8c170ee9bf0d6','08fd4774-1159-4fee-b511-1240cc4a13e5','Bluey (2018)/Season 2/Bluey S02E03.mkv','episode','Bluey','bluey',2018,NULL,NULL,1,'2026-12-23T09:06:06.575Z','2026-12-23T09:06:06.655Z','2026-12-23T09:06:06.655Z','Bluey',2,3,NULL,NULL,NULL,NULL,NULL);

INSERT INTO "media_items" VALUES('01cb9e885455676a442d28453e56aa6e5e701c34648a0e905b66039fc2363308','ff0ddecb-becc-4f07-abd9-45dc44bf413b','Alien (1979)/Alien (1979).mkv','movie','Alien','alien',1979,NULL,NULL,1,'2026-12-23T09:06:06.558Z','2026-12-23T09:06:06.676Z','2026-12-23T09:06:06.676Z',NULL,NULL,NULL,NULL,NULL,NULL,NULL,NULL);

INSERT INTO "media_items" VALUES('e379a5970ab5354a44987bee032877d011c19b008e18a85a2b9fb4982aa8b182','ff0ddecb-becc-4f07-abd9-45dc44bf413b','Arrival (2016)/Arrival (2016).mkv','movie','Arrival','arrival',2016,NULL,NULL,1,'2026-12-23T09:06:06.558Z','2026-12-23T09:06:06.676Z','2026-12-23T09:06:06.676Z',NULL,NULL,NULL,NULL,NULL,NULL,NULL,NULL);

INSERT INTO "media_items" VALUES('ac733fc051199d5271025b9cf8a1626b3a19a2d155417b3327cfc440eb104744','ff0ddecb-becc-4f07-abd9-45dc44bf413b','Heat (1995)/Heat (1995).mkv','movie','Heat','heat',1995,NULL,NULL,1,'2026-12-23T09:06:06.558Z','2026-12-23T09:06:06.676Z','2026-12-23T09:06:06.676Z',NULL,NULL,NULL,NULL,NULL,NULL,NULL,NULL);

INSERT INTO "media_items" VALUES('fc1a7dcf5ea33cfbfb0f756d474c9e37828dc614c1f069d9c088ac39dc7785d2','ff0ddecb-becc-4f07-abd9-45dc44bf413b','Paddington (2014)/Paddington (2014).mkv','movie','Paddington','paddington',2014,NULL,NULL,1,'2026-12-23T09:06:06.559Z','2026-12-23T09:06:06.676Z','2026-12-23T09:06:06.676Z',NULL,NULL,NULL,NULL,NULL,NULL,NULL,NULL);

INSERT INTO "media_items" VALUES('48bfd653b99098ad2824a72ec421d697b1570a365c16612c74aa23137b6718f3','ff0ddecb-becc-4f07-abd9-45dc44bf413b','The Iron Giant (1999)/The Iron Giant (1999).mkv','movie','The Iron Giant','the iron giant',1999,NULL,NULL,1,'2026-12-23T09:06:06.559Z','2026-12-23T09:06:06.676Z','2026-12-23T09:06:06.676Z',NULL,NULL,NULL,NULL,NULL,NULL,NULL,NULL);

INSERT INTO "media_items" VALUES('3be44a1bb8d07e03e3c43602ccba1c3c9a2bf0bf14060bc8510bcc6b2d0b4d31','ff0ddecb-becc-4f07-abd9-45dc44bf413b','Up (2009)/Up (2009).mkv','movie','Up','up',2009,NULL,NULL,1,'2026-12-23T09:06:06.559Z','2026-12-23T09:06:06.676Z','2026-12-23T09:06:06.676Z',NULL,NULL,NULL,NULL,NULL,NULL,NULL,NULL);

INSERT INTO "media_items" VALUES('95e96f3faa3348c58c530fd59ec5494e188391c4991b910f2fe50c860d5e3b7e','5c31312d-85f0-43f7-928e-c3883ec4d61c','Solaris (1972)/Solaris (1972).mkv','movie','Solaris','solaris',1972,NULL,NULL,1,'2026-12-23T09:06:06.575Z','2026-12-23T09:06:06.680Z','2026-12-23T09:06:06.680Z',NULL,NULL,NULL,NULL,NULL,NULL,NULL,NULL);

INSERT INTO "media_items" VALUES('r:den-server:m-1','den-server','m-1','movie','Server Movie 1','Server Movie 1',2001,NULL,NULL,1001,'2026-01-01T00:00:00.000Z','2026-12-23T09:06:06.693Z','2026-12-23T09:06:06.693Z',NULL,NULL,NULL,NULL,NULL,NULL,NULL,NULL);

INSERT INTO "media_items" VALUES('r:den-server:m-2','den-server','m-2','movie','Server Movie 2','Server Movie 2',2002,NULL,NULL,1002,'2026-01-02T00:00:00.000Z','2026-12-23T09:06:06.693Z','2026-12-23T09:06:06.693Z',NULL,NULL,NULL,NULL,NULL,NULL,NULL,NULL);

INSERT INTO "media_items" VALUES('r:den-server:m-3','den-server','m-3','movie','Server Movie 3','Server Movie 3',2003,NULL,NULL,1003,'2026-01-03T00:00:00.000Z','2026-12-23T09:06:06.693Z','2026-12-23T09:06:06.693Z',NULL,NULL,NULL,NULL,NULL,NULL,NULL,NULL);

INSERT INTO "media_items" VALUES('r:den-server:m-4','den-server','m-4','movie','Server Movie 4','Server Movie 4',2004,NULL,NULL,1004,'2026-01-04T00:00:00.000Z','2026-12-23T09:06:06.693Z','2026-12-23T09:06:06.693Z',NULL,NULL,NULL,NULL,NULL,NULL,NULL,NULL);

INSERT INTO "media_items" VALUES('r:den-server:e-1','den-server','e-1','episode','Server Show','Server Show',0,NULL,NULL,500,'1970-01-01T00:00:00.000Z','2026-12-23T09:06:06.693Z','2026-12-23T09:06:06.693Z','Server Show',1,1,'Part 1',NULL,NULL,NULL,NULL);

INSERT INTO "media_items" VALUES('r:den-server:e-2','den-server','e-2','episode','Server Show','Server Show',0,NULL,NULL,500,'1970-01-01T00:00:00.000Z','2026-12-23T09:06:06.693Z','2026-12-23T09:06:06.693Z','Server Show',1,2,'Part 2',NULL,NULL,NULL,NULL);

CREATE TABLE remote_sync (
                server_id TEXT PRIMARY KEY NOT NULL,
                catalog_cursor TEXT,
                synced_at TEXT,
                FOREIGN KEY (server_id)
                    REFERENCES library_roots(id)
                    ON DELETE CASCADE
            );

INSERT INTO "remote_sync" VALUES('den-server','1f2e3d.42','2026-12-23T09:06:06.693Z');

CREATE TABLE remote_titles (
                media_id TEXT PRIMARY KEY NOT NULL,
                server_id TEXT NOT NULL,
                remote_id TEXT NOT NULL,
                maturity_level INTEGER,
                duration_ms INTEGER NOT NULL DEFAULT 0,
                direct_play INTEGER NOT NULL DEFAULT 1,
                story INTEGER NOT NULL DEFAULT 0,
                overview TEXT,
                genres TEXT NOT NULL DEFAULT '[]',
                certification TEXT,
                rating REAL,
                director TEXT,
                cast_json TEXT NOT NULL DEFAULT '[]',
                collection TEXT,
                episode_overview TEXT,
                air_date TEXT,
                has_poster INTEGER NOT NULL DEFAULT 0,
                has_fanart INTEGER NOT NULL DEFAULT 0,
                has_thumb INTEGER NOT NULL DEFAULT 0,
                poster_cache TEXT,
                fanart_cache TEXT,
                thumb_cache TEXT,
                subtitles TEXT NOT NULL DEFAULT '',
                UNIQUE (server_id, remote_id),
                FOREIGN KEY (media_id)
                    REFERENCES media_items(id)
                    ON DELETE CASCADE
            );

INSERT INTO "remote_titles" VALUES('r:den-server:m-1','den-server','m-1',1,5400000,1,0,NULL,'["Drama"]',NULL,NULL,NULL,'[]',NULL,NULL,NULL,1,0,0,NULL,NULL,NULL,'');

INSERT INTO "remote_titles" VALUES('r:den-server:m-2','den-server','m-2',2,5400000,1,0,NULL,'["Drama"]',NULL,NULL,NULL,'[]',NULL,NULL,NULL,1,0,0,NULL,NULL,NULL,'');

INSERT INTO "remote_titles" VALUES('r:den-server:m-3','den-server','m-3',3,5400000,1,0,NULL,'["Drama"]',NULL,NULL,NULL,'[]',NULL,NULL,NULL,1,0,0,NULL,NULL,NULL,'');

INSERT INTO "remote_titles" VALUES('r:den-server:m-4','den-server','m-4',0,5400000,1,1,NULL,'["Drama"]',NULL,NULL,NULL,'[]',NULL,NULL,NULL,1,0,0,NULL,NULL,NULL,'');

INSERT INTO "remote_titles" VALUES('r:den-server:e-1','den-server','e-1',0,1500000,1,0,NULL,'[]',NULL,NULL,NULL,'[]',NULL,NULL,NULL,0,0,0,NULL,NULL,NULL,'');

INSERT INTO "remote_titles" VALUES('r:den-server:e-2','den-server','e-2',0,1500000,1,0,NULL,'[]',NULL,NULL,NULL,'[]',NULL,NULL,NULL,0,0,0,NULL,NULL,NULL,'');

CREATE TABLE title_cast (
                owner_key TEXT NOT NULL,
                ordinal INTEGER NOT NULL,
                person_id INTEGER NOT NULL,
                name TEXT NOT NULL,
                profile_path TEXT,
                character TEXT NOT NULL,
                PRIMARY KEY (owner_key, ordinal),
                FOREIGN KEY (owner_key)
                    REFERENCES title_metadata(owner_key)
                    ON DELETE CASCADE
            );

INSERT INTO "title_cast" VALUES('e379a5970ab5354a44987bee032877d011c19b008e18a85a2b9fb4982aa8b182',0,1,'Amy Adams',NULL,'Louise Banks');

CREATE TABLE title_keyword (
                owner_key TEXT NOT NULL,
                keyword_id INTEGER NOT NULL,
                name TEXT NOT NULL,
                PRIMARY KEY (owner_key, keyword_id),
                FOREIGN KEY (owner_key)
                    REFERENCES title_metadata(owner_key)
                    ON DELETE CASCADE
            );

INSERT INTO "title_keyword" VALUES('e379a5970ab5354a44987bee032877d011c19b008e18a85a2b9fb4982aa8b182',4565,'alien contact');

CREATE TABLE title_metadata (
                owner_key TEXT PRIMARY KEY NOT NULL,
                kind TEXT NOT NULL,
                fetch_state TEXT NOT NULL,
                fetched_at TEXT NOT NULL,
                tmdb_id INTEGER,
                overview TEXT,
                genres TEXT NOT NULL DEFAULT '[]',
                director TEXT,
                certification TEXT,
                vote_average REAL,
                vote_count INTEGER,
                popularity REAL,
                collection_id INTEGER,
                collection_name TEXT,
                similar_tmdb_ids TEXT NOT NULL DEFAULT '[]',
                recommended_tmdb_ids TEXT NOT NULL DEFAULT '[]',
                release_date TEXT,
                runtime_minutes INTEGER,
                poster_remote_path TEXT,
                backdrop_remote_path TEXT,
                poster_cache_path TEXT,
                backdrop_cache_path TEXT
            , matcher_version INTEGER NOT NULL DEFAULT 0, rematch_attempted_at TEXT);

INSERT INTO "title_metadata" VALUES('e379a5970ab5354a44987bee032877d011c19b008e18a85a2b9fb4982aa8b182','movie','matched','2026-12-01T00:00:00.000Z',329865,'A linguist meets visitors.','["Drama","Science Fiction"]','Denis Villeneuve','PG-13',7.6,18000,40.5,NULL,NULL,'[]','[]','2016-11-11',116,NULL,NULL,NULL,NULL,3,NULL);

CREATE TABLE "watch_progress" (
            profile_id TEXT NOT NULL,
            media_id TEXT NOT NULL,
            position_ms INTEGER NOT NULL DEFAULT 0,
            duration_ms INTEGER NOT NULL DEFAULT 0,
            completed INTEGER NOT NULL DEFAULT 0,
            updated_at TEXT NOT NULL,
            PRIMARY KEY (profile_id, media_id),
            FOREIGN KEY (media_id)
                REFERENCES media_items(id)
                ON DELETE CASCADE
        );

INSERT INTO "watch_progress" VALUES('main','r:den-server:m-2',602000,5400000,0,'2026-12-23T09:06:06.705Z');

INSERT INTO "watch_progress" VALUES('kids','r:den-server:m-3',303000,1500000,0,'2026-12-23T09:06:06.705Z');

INSERT INTO "watch_progress" VALUES('main','r:den-server:m-4',604000,5400000,1,'2026-12-23T09:06:06.705Z');

INSERT INTO "watch_progress" VALUES('main','r:den-server:e-2',606000,5400000,0,'2026-12-23T09:06:06.705Z');

INSERT INTO "watch_progress" VALUES('kids','r:den-server:e-2',306000,1500000,0,'2026-12-23T09:06:06.706Z');

INSERT INTO "watch_progress" VALUES('main','e379a5970ab5354a44987bee032877d011c19b008e18a85a2b9fb4982aa8b182',608000,5400000,1,'2026-12-23T09:06:06.706Z');

INSERT INTO "watch_progress" VALUES('kids','100c3b0a2d10e67d30f992dec3234424315a648263e6cdb7bb53593985c0ccf4',309000,1500000,0,'2026-12-23T09:06:06.706Z');

INSERT INTO "watch_progress" VALUES('main','19563cffb8a5c92f648ab509a10c932f6b550705cb16a7e02ed8c170ee9bf0d6',610000,5400000,0,'2026-12-23T09:06:06.706Z');

INSERT INTO "watch_progress" VALUES('main','4e4fb250e721d4fa3b3fe1a610ff898ea180ae49d065b0177d800b933fc14a6a',612000,5400000,1,'2026-12-23T09:06:06.706Z');

INSERT INTO "watch_progress" VALUES('kids','4e4fb250e721d4fa3b3fe1a610ff898ea180ae49d065b0177d800b933fc14a6a',312000,1500000,0,'2026-12-23T09:06:06.706Z');

INSERT INTO "watch_progress" VALUES('main','e531667083d5d35cbe643a056bdb23cee85cef8685f56007a37067659989b7b5',614000,5400000,0,'2026-12-23T09:06:06.706Z');

INSERT INTO "watch_progress" VALUES('kids','ac733fc051199d5271025b9cf8a1626b3a19a2d155417b3327cfc440eb104744',315000,1500000,0,'2026-12-23T09:06:06.706Z');

INSERT INTO "watch_progress" VALUES('main','fc1a7dcf5ea33cfbfb0f756d474c9e37828dc614c1f069d9c088ac39dc7785d2',616000,5400000,1,'2026-12-23T09:06:06.706Z');

INSERT INTO "watch_progress" VALUES('main','48bfd653b99098ad2824a72ec421d697b1570a365c16612c74aa23137b6718f3',618000,5400000,0,'2026-12-23T09:06:06.706Z');

INSERT INTO "watch_progress" VALUES('kids','48bfd653b99098ad2824a72ec421d697b1570a365c16612c74aa23137b6718f3',318000,1500000,0,'2026-12-23T09:06:06.707Z');

INSERT INTO "watch_progress" VALUES('main','r:den-server:m-1',1200000,5400000,0,'2026-12-20T10:00:00.000Z');

INSERT INTO "watch_progress" VALUES('main','95e96f3faa3348c58c530fd59ec5494e188391c4991b910f2fe50c860d5e3b7e',3600000,9000000,0,'2026-11-30T21:00:00.000Z');

INSERT INTO "watch_progress" VALUES('kids','fc1a7dcf5ea33cfbfb0f756d474c9e37828dc614c1f069d9c088ac39dc7785d2',0,5700000,1,'2026-12-02T18:00:00.000Z');

CREATE INDEX media_items_sort_title_idx ON media_items(sort_title);

CREATE INDEX media_items_root_idx ON media_items(library_root_id);

CREATE INDEX media_items_show_idx ON media_items(show_name);

CREATE INDEX watch_progress_media_idx ON watch_progress(media_id);

CREATE TRIGGER media_items_metadata_cleanup
            AFTER DELETE ON media_items
            BEGIN
                DELETE FROM title_metadata WHERE owner_key = old.id;
            END;

CREATE INDEX remote_titles_server_idx ON remote_titles(server_id);

PRAGMA user_version = 9;

COMMIT;
