/*
 * Fooyin
 * Copyright © 2026, zakius <zakius.rolkash@gmail.com>
 *
 * Fooyin is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * Fooyin is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Fooyin.  If not, see <http://www.gnu.org/licenses/>.
 *
 */

#include "subsonicplaylists.h"
#include "subsonicprovider.h"
#include "testutils.h"

#include "core/database/dbschema.h"
#include <core/coresettings.h>
#include <core/engine/audioloader.h>
#include <core/internalcoresettings.h>
#include <core/library/librarymanager.h>
#include <core/network/networkaccessmanager.h>
#include <core/playlist/playlist.h>
#include <core/playlist/playlisthandler.h>
#include <utils/database/dbconnectionhandler.h>
#include <utils/database/dbconnectionpool.h>
#include <utils/database/dbconnectionprovider.h>
#include <utils/settings/settingsmanager.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrlQuery>

#include <gtest/gtest.h>

#include <cstring>
#include <map>
#include <numeric>

using namespace Qt::StringLiterals;
using namespace std::chrono_literals;

namespace Fooyin::Testing {
namespace {
void ensureApplication()
{
    QStandardPaths::setTestModeEnabled(true);
    if(!QCoreApplication::instance()) {
        static int argc{1};
        static char name[]  = "subsonicplaylisttest";
        static char* argv[] = {name, nullptr};
        new QCoreApplication(argc, argv);
    }
}

bool waitFor(const std::function<bool()>& condition)
{
    QElapsedTimer timer;
    timer.start();
    while(!condition() && timer.elapsed() < 5000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }
    return condition();
}

void processEventsFor(std::chrono::milliseconds duration)
{
    QElapsedTimer timer;
    timer.start();
    while(timer.elapsed() < duration.count()) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }
}

//! A reply with a body that finishes after @p delay.
class Reply : public QNetworkReply
{
public:
    Reply(const QNetworkRequest& request, QNetworkAccessManager::Operation operation, QByteArray body,
          std::chrono::milliseconds delay, QObject* parent)
        : QNetworkReply{parent}
        , m_body{std::move(body)}
    {
        setRequest(request);
        setUrl(request.url());
        setOperation(operation);
        QIODevice::open(ReadOnly | Unbuffered);
        QTimer::singleShot(delay, this, [this]() {
            setAttribute(QNetworkRequest::HttpStatusCodeAttribute, 200);
            setFinished(true);
            Q_EMIT finished();
        });
    }

    void abort() override { }

    [[nodiscard]] bool isSequential() const override
    {
        return true;
    }

    [[nodiscard]] qint64 bytesAvailable() const override
    {
        return m_body.size() + QNetworkReply::bytesAvailable();
    }

protected:
    qint64 readData(char* data, qint64 maxSize) override
    {
        const qint64 size = std::min<qint64>(m_body.size(), maxSize);
        std::memcpy(data, m_body.constData(), size);
        m_body.remove(0, size);
        return size;
    }

private:
    QByteArray m_body;
};

//! A server with playlists, as the Subsonic API describes them.
class PlaylistServer : public NetworkAccessManager
{
public:
    struct ServerPlaylist
    {
        QString name;
        QString owner{u"alice"_s};
        QStringList songs;
    };

    struct Call
    {
        QString method;
        QUrlQuery params;
        bool post{false};
        qsizetype urlLength{0};
    };

    using NetworkAccessManager::NetworkAccessManager;

    bool formPost{false};
    //! Changes to existing playlists are refused, as for a user who may not change them.
    bool refuseEdits{false};
    //! getPlaylists answers this much later, as a slow server would.
    std::chrono::milliseconds getPlaylistsDelay{0};
    std::map<QString, ServerPlaylist> playlists;
    std::vector<Call> calls;
    std::map<QString, int> answers;

    [[nodiscard]] std::vector<Call> callsOf(const QString& method) const
    {
        std::vector<Call> result;
        std::ranges::copy_if(calls, std::back_inserter(result),
                             [&method](const Call& call) { return call.method == method; });
        return result;
    }

    [[nodiscard]] qsizetype unanswered() const
    {
        return std::ssize(calls)
             - std::accumulate(answers.cbegin(), answers.cend(), 0,
                               [](int sum, const auto& answer) { return sum + answer.second; });
    }

    [[nodiscard]] bool changed() const
    {
        return std::ranges::any_of(calls, [](const Call& call) {
            return call.method == "createPlaylist"_L1 || call.method == "updatePlaylist"_L1
                || call.method == "deletePlaylist"_L1;
        });
    }

protected:
    QNetworkReply* createRequest(Operation operation, const QNetworkRequest& request, QIODevice* outgoingData) override
    {
        const QString method = request.url().path().section(u'/', -1);
        const bool post      = operation == PostOperation;
        QUrlQuery params{request.url()};
        if(post) {
            params = QUrlQuery{QString::fromUtf8(outgoingData->readAll())};
        }
        calls.push_back(
            {.method = method, .params = params, .post = post, .urlLength = request.url().toString().size()});

        const QJsonObject response = handle(method, params);
        const QByteArray data
            = QJsonDocument{QJsonObject{{u"subsonic-response"_s, response}}}.toJson(QJsonDocument::Compact);
        auto* reply = new Reply(request, operation, data, method == "getPlaylists"_L1 ? getPlaylistsDelay : 0ms, this);
        QObject::connect(reply, &QNetworkReply::finished, this, [this, method]() { ++answers[method]; });
        return reply;
    }

private:
    static QJsonObject ok(QJsonObject object = {})
    {
        object.insert(u"status"_s, u"ok"_s);
        object.insert(u"version"_s, u"1.16.1"_s);
        return object;
    }

    static QJsonObject error(int code, const QString& message)
    {
        return {{u"status"_s, u"failed"_s},
                {u"version"_s, u"1.16.1"_s},
                {u"error"_s, QJsonObject{{u"code"_s, code}, {u"message"_s, message}}}};
    }

    static QStringList values(const QUrlQuery& params, const QString& key)
    {
        return params.allQueryItemValues(key, QUrl::FullyDecoded);
    }

    //! What getPlaylists says about the playlist @p id. Its "changed" changes with the playlist, as a server's date
    //! does.
    QJsonObject playlistSummary(const QString& id) const
    {
        const ServerPlaylist& playlist = playlists.at(id);
        const QString changed = QString::number(qHash(QStringList{playlist.name, playlist.owner} + playlist.songs));
        return {{u"id"_s, id},
                {u"name"_s, playlist.name},
                {u"owner"_s, playlist.owner},
                {u"songCount"_s, playlist.songs.size()},
                {u"changed"_s, changed}};
    }

    QJsonObject playlistObject(const QString& id) const
    {
        QJsonArray entries;
        for(const QString& song : playlists.at(id).songs) {
            entries.append(QJsonObject{{u"id"_s, song}, {u"title"_s, QString{u"Song "_s + song}}});
        }
        QJsonObject playlist = playlistSummary(id);
        playlist.insert(u"entry"_s, entries);
        return playlist;
    }

    QJsonObject handle(const QString& method, const QUrlQuery& params)
    {
        const QString id = params.queryItemValue(u"playlistId"_s, QUrl::FullyDecoded);

        if(method == "getUser"_L1) {
            return ok({{u"user"_s, QJsonObject{{u"username"_s, u"alice"_s}}}});
        }
        if(method == "getOpenSubsonicExtensions"_L1) {
            QJsonArray extensions;
            if(formPost) {
                extensions.append(QJsonObject{{u"name"_s, u"formPost"_s}, {u"versions"_s, QJsonArray{1}}});
            }
            return ok({{u"openSubsonicExtensions"_s, extensions}});
        }
        if(method == "getPlaylists"_L1) {
            QJsonArray list;
            for(const auto& [playlistId, playlist] : playlists) {
                list.append(playlistSummary(playlistId));
            }
            return ok({{u"playlists"_s, QJsonObject{{u"playlist"_s, list}}}});
        }
        if(method == "getPlaylist"_L1) {
            const QString playlistId = params.queryItemValue(u"id"_s);
            if(!playlists.contains(playlistId)) {
                return error(70, u"Playlist not found"_s);
            }
            return ok({{u"playlist"_s, playlistObject(playlistId)}});
        }
        if(method == "createPlaylist"_L1) {
            if(!id.isEmpty()) {
                if(!playlists.contains(id)) {
                    return error(70, u"Playlist not found"_s);
                }
                if(refuseEdits) {
                    return error(50, u"Not authorized"_s);
                }
                playlists.at(id).songs = values(params, u"songId"_s);
                return ok({{u"playlist"_s, playlistObject(id)}});
            }
            const QString newId = QString::number(m_nextId++);
            playlists[newId]    = {.name  = params.queryItemValue(u"name"_s, QUrl::FullyDecoded),
                                   .owner = u"alice"_s,
                                   .songs = values(params, u"songId"_s)};
            return ok({{u"playlist"_s, playlistObject(newId)}});
        }
        if(method == "updatePlaylist"_L1) {
            if(!playlists.contains(id)) {
                return error(70, u"Playlist not found"_s);
            }
            if(params.hasQueryItem(u"name"_s)) {
                playlists.at(id).name = params.queryItemValue(u"name"_s, QUrl::FullyDecoded);
            }
            playlists.at(id).songs.append(values(params, u"songIdToAdd"_s));
            return ok();
        }
        if(method == "deletePlaylist"_L1) {
            playlists.erase(params.queryItemValue(u"id"_s));
            return ok();
        }
        return error(0, u"Unknown method"_s);
    }

    int m_nextId{100};
};

Track libraryTrack(const QString& libraryPath, int number)
{
    Track track{libraryPath + u"/song/"_s + QString::number(number)};
    track.setId(number);
    track.setTitle(u"Song %1"_s.arg(number));
    track.generateHash();
    return track;
}

QStringList songNumbers(int first, int last)
{
    QStringList songs;
    for(int number{first}; number <= last; ++number) {
        songs.append(QString::number(number));
    }
    return songs;
}

class SubsonicPlaylistTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ensureApplication();
        ASSERT_TRUE(m_dir.isValid());

        m_settings = std::make_unique<SettingsManager>(m_dir.filePath(u"settings.ini"_s));
        m_settings->createSetting<Settings::Core::ShuffleAlbumsGroupScript>(u"%album%"_s,
                                                                            u"Playback/ShuffleAlbumsGroupScript"_s);
        m_settings->createSetting<Settings::Core::ShuffleAlbumsSortScript>(u"%track%"_s,
                                                                           u"Playback/ShuffleAlbumsSortScript"_s);

        DbConnection::DbParams params;
        params.type     = u"QSQLITE"_s;
        params.filePath = m_dir.filePath(u"mirage.db"_s);
        m_dbPool        = DbConnectionPool::create(params, u"subsonic-playlist-test"_s);
        m_dbHandler     = std::make_unique<DbConnectionHandler>(m_dbPool);
        DbSchema schema{DbConnectionProvider{m_dbPool}};
        ASSERT_NE(DbSchema::UpgradeResult::Failed, schema.upgradeDatabase(22, u"://dbschema.xml"_s));

        m_server                    = std::make_shared<PlaylistServer>(m_settings.get());
        m_server->playlists[u"1"_s] = {.name = u"Mix"_s, .owner = u"alice"_s, .songs = {u"1"_s, u"2"_s}};

        m_libraryManager = std::make_unique<LibraryManager>(m_dbPool, m_settings.get());
        m_library        = std::make_unique<StubMusicLibrary>();
        m_handler        = std::make_unique<PlaylistHandler>(m_dbPool, std::make_shared<AudioLoader>(), m_library.get(),
                                                             m_settings.get());
        m_provider       = std::make_unique<Subsonic::SubsonicProvider>(m_server, m_dbPool);
        m_mirror = std::make_unique<Subsonic::PlaylistMirror>(m_provider.get(), m_libraryManager.get(), m_library.get(),
                                                              m_handler.get());
        m_mirror->setPushDelay(10ms);
    }

    void TearDown() override
    {
        m_mirror.reset();
        m_handler.reset();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }

    //! Adds the server as a library and applies its playlists.
    void addServer(const std::vector<int>& songs = {1, 2, 3})
    {
        addAccount(songs);
        sync();
    }

    //! Adds the server as a library whose fetched tracks are @p songs, without syncing its playlists.
    void addAccount(const std::vector<int>& songs)
    {
        m_libraryPath = Subsonic::SubsonicProvider::libraryPath(m_account);
        ASSERT_TRUE(m_provider->saveAccount(m_libraryPath, m_account));
        bool answered{false};
        m_provider->fetchServerInfo(m_libraryPath, m_account, [&answered]() { answered = true; });
        ASSERT_TRUE(waitFor([&answered]() { return answered; }));
        m_libraryId = m_libraryManager->addLibrary(m_libraryPath, u"Server"_s);
        ASSERT_GT(m_libraryId, 0);

        TrackList tracks;
        for(const int number : songs) {
            tracks.push_back(libraryTrack(m_libraryPath, number));
        }
        m_library->setLibraryTracks(tracks);
    }

    //! Applies the tracks of a finished library fetch of @p songs, as the library does.
    void finishFetch(const std::vector<int>& songs)
    {
        TrackList tracks;
        for(const int number : songs) {
            tracks.push_back(libraryTrack(m_libraryPath, number));
        }
        m_library->setLibraryTracks(tracks);
        Q_EMIT m_provider->tracksFetched(m_libraryPath);
        Q_EMIT m_library->scanFinished(1, ScanRequest::Library, false);
    }

    //! Syncs the server's playlists and waits until every request of the sync has its answer.
    void sync()
    {
        const int before = m_server->answers[u"getPlaylists"_s];
        m_mirror->syncPlaylists(m_libraryPath);
        ASSERT_TRUE(waitFor(
            [this, before]() { return m_server->answers[u"getPlaylists"_s] > before && m_server->unanswered() == 0; }));
        processEventsFor(50ms);
    }

    Playlist* playlistNamed(const QString& name) const
    {
        return m_handler->playlistByName(name);
    }

    QTemporaryDir m_dir;
    std::unique_ptr<SettingsManager> m_settings;
    DbConnectionPoolPtr m_dbPool;
    std::unique_ptr<DbConnectionHandler> m_dbHandler;
    std::shared_ptr<PlaylistServer> m_server;
    std::unique_ptr<LibraryManager> m_libraryManager;
    std::unique_ptr<StubMusicLibrary> m_library;
    std::unique_ptr<PlaylistHandler> m_handler;
    std::unique_ptr<Subsonic::SubsonicProvider> m_provider;
    std::unique_ptr<Subsonic::PlaylistMirror> m_mirror;
    Subsonic::Account m_account{.url      = QUrl{u"http://music.test:4533"_s},
                                .username = u"alice"_s,
                                .password = u"pw"_s,
                                .scrobble = {}};
    QString m_libraryPath;
    int m_libraryId{-1};
};
} // namespace

TEST_F(SubsonicPlaylistTest, MirrorsTheServersPlaylists)
{
    addServer();
    auto* playlist = playlistNamed(u"Mix"_s);
    ASSERT_NE(nullptr, playlist);
    EXPECT_EQ(2, playlist->trackCount());
    EXPECT_FALSE(playlist->isLocked());
    EXPECT_FALSE(m_server->changed());
}

TEST_F(SubsonicPlaylistTest, RemovingTheServerLeavesItsPlaylistsAlone)
{
    addServer();
    auto* playlist = playlistNamed(u"Mix"_s);
    ASSERT_NE(nullptr, playlist);

    // As the plugin does, the account goes first; the library then deletes the server's tracks
    QObject::connect(m_libraryManager.get(), &LibraryManager::libraryAboutToBeRemoved, m_provider.get(),
                     [this](const LibraryInfo& library) { m_provider->removeAccount(library.path); });
    const TrackList tracks = m_library->libraryTracks();
    ASSERT_TRUE(m_libraryManager->removeLibrary(m_libraryId));
    m_handler->handleTracksDeleted(tracks);
    EXPECT_EQ(0, playlist->trackCount());

    processEventsFor(100ms);
    EXPECT_FALSE(m_server->changed());
    EXPECT_EQ((QStringList{u"1"_s, u"2"_s}), m_server->playlists.at(u"1"_s).songs);
}

TEST_F(SubsonicPlaylistTest, FetchesOnlyPlaylistsThatChanged)
{
    m_server->playlists[u"2"_s] = {.name = u"Other"_s, .songs = {u"3"_s}};
    addServer();
    ASSERT_EQ(2, m_server->callsOf(u"getPlaylist"_s).size());

    sync();
    EXPECT_EQ(2, m_server->callsOf(u"getPlaylist"_s).size());

    m_server->playlists.at(u"1"_s).songs = {u"2"_s};
    sync();
    ASSERT_EQ(3, m_server->callsOf(u"getPlaylist"_s).size());
    EXPECT_EQ(u"1"_s, m_server->callsOf(u"getPlaylist"_s).back().params.queryItemValue(u"id"_s));
    ASSERT_EQ(1, playlistNamed(u"Mix"_s)->trackCount());
    EXPECT_EQ(2, playlistNamed(u"Mix"_s)->tracks().front().id());

    // A local edit is fetched again once sent, so a sync applies what the server made of it
    m_handler->appendToPlaylist(playlistNamed(u"Other"_s)->id(), {libraryTrack(m_libraryPath, 1)});
    ASSERT_TRUE(waitFor([this]() { return m_server->playlists.at(u"2"_s).songs.size() == 2; }));
    sync();
    EXPECT_EQ(4, m_server->callsOf(u"getPlaylist"_s).size());
}

TEST_F(SubsonicPlaylistTest, EditsTheServerRefusesAreUndone)
{
    m_server->refuseEdits = true;
    addServer();
    auto* playlist = playlistNamed(u"Mix"_s);
    // As many songs as the server has, so only the edit tells them apart
    m_handler->replacePlaylistTracks(playlist->id(), {libraryTrack(m_libraryPath, 1), libraryTrack(m_libraryPath, 3)});
    ASSERT_TRUE(waitFor([this]() { return !m_server->callsOf(u"createPlaylist"_s).empty(); }));

    ASSERT_TRUE(waitFor([playlist]() { return playlist->tracks().at(1).id() == 2; }));
    sync();
    EXPECT_EQ(2, playlist->tracks().at(1).id());
    EXPECT_EQ((QStringList{u"1"_s, u"2"_s}), m_server->playlists.at(u"1"_s).songs);
}

TEST_F(SubsonicPlaylistTest, EntriesOfRemovedTracksComeBackOnSync)
{
    addServer();
    m_handler->handleTracksDeleted({libraryTrack(m_libraryPath, 2)});
    ASSERT_EQ(1, playlistNamed(u"Mix"_s)->trackCount());

    sync();
    EXPECT_EQ(2, playlistNamed(u"Mix"_s)->trackCount());
}

TEST_F(SubsonicPlaylistTest, RemovingUnavailableTracksIsNotAnEdit)
{
    addServer();
    m_handler->handleTracksDeleted({libraryTrack(m_libraryPath, 2)});
    EXPECT_EQ(1, playlistNamed(u"Mix"_s)->trackCount());

    processEventsFor(100ms);
    EXPECT_FALSE(m_server->changed());
}

TEST_F(SubsonicPlaylistTest, EditsReachTheServer)
{
    addServer();
    auto* playlist = playlistNamed(u"Mix"_s);
    m_handler->appendToPlaylist(playlist->id(), {libraryTrack(m_libraryPath, 3)});

    ASSERT_TRUE(waitFor([this]() { return m_server->playlists.at(u"1"_s).songs.size() == 3; }));
    EXPECT_EQ((QStringList{u"1"_s, u"2"_s, u"3"_s}), m_server->playlists.at(u"1"_s).songs);
}

TEST_F(SubsonicPlaylistTest, UndoingARemovalCreatesThePlaylistAgain)
{
    addServer();
    auto* playlist = playlistNamed(u"Mix"_s);
    const UId id   = playlist->id();

    m_handler->removePlaylist(id);
    ASSERT_TRUE(waitFor([this]() { return m_server->playlists.empty(); }));

    ASSERT_NE(nullptr, m_handler->restorePlaylist(id));
    ASSERT_TRUE(waitFor([this]() { return m_server->playlists.size() == 1; }));
    const auto& [serverId, restored] = *m_server->playlists.begin();
    EXPECT_EQ(u"Mix"_s, restored.name);
    EXPECT_EQ((QStringList{u"1"_s, u"2"_s}), restored.songs);

    // It stays mirrored
    sync();
    ASSERT_NE(nullptr, m_handler->playlistById(id));
    EXPECT_EQ(m_libraryPath + u"/playlist/"_s + serverId,
              m_handler->playlistById(id)->extraProperties().value(u"SubsonicPlaylist"_s));
    EXPECT_EQ(1, m_server->playlists.size());
}

TEST_F(SubsonicPlaylistTest, SendsLargePlaylistsInBatchesWithoutFormPost)
{
    std::vector<int> songs(251);
    std::iota(songs.begin(), songs.end(), 1);
    m_server->playlists[u"1"_s].songs = songNumbers(1, 250);
    addServer(songs);
    auto* playlist = playlistNamed(u"Mix"_s);
    ASSERT_EQ(250, playlist->trackCount());

    m_handler->appendToPlaylist(playlist->id(), {libraryTrack(m_libraryPath, 251)});
    ASSERT_TRUE(waitFor([this]() { return m_server->callsOf(u"updatePlaylist"_s).size() == 3; }));
    processEventsFor(50ms);

    EXPECT_EQ(songNumbers(1, 251), m_server->playlists.at(u"1"_s).songs);
    for(const auto& call : m_server->calls) {
        EXPECT_FALSE(call.post);
        EXPECT_LT(call.urlLength, 4000);
    }
}

TEST_F(SubsonicPlaylistTest, SendsLargePlaylistsAsOneFormWithFormPost)
{
    m_server->formPost = true;
    std::vector<int> songs(251);
    std::iota(songs.begin(), songs.end(), 1);
    m_server->playlists[u"1"_s].songs = songNumbers(1, 250);
    addServer(songs);
    auto* playlist = playlistNamed(u"Mix"_s);

    m_handler->appendToPlaylist(playlist->id(), {libraryTrack(m_libraryPath, 251)});
    ASSERT_TRUE(waitFor([this]() { return m_server->callsOf(u"updatePlaylist"_s).size() == 1; }));

    EXPECT_EQ(songNumbers(1, 251), m_server->playlists.at(u"1"_s).songs);
    const auto creates = m_server->callsOf(u"createPlaylist"_s);
    ASSERT_EQ(1, creates.size());
    EXPECT_TRUE(creates.front().post);
    // The credentials are in the form too, not in the URL
    EXPECT_TRUE(creates.front().params.hasQueryItem(u"t"_s));
    EXPECT_LT(creates.front().urlLength, 100);
}

TEST_F(SubsonicPlaylistTest, ASyncInFlightKeepsAPlaylistCreatedMeanwhile)
{
    addServer();
    m_server->getPlaylistsDelay = 300ms;
    m_mirror->syncPlaylists(m_libraryPath);

    auto* created = m_handler->createPlaylist(u"New"_s, {libraryTrack(m_libraryPath, 3)});
    ASSERT_NE(nullptr, created);
    ASSERT_TRUE(waitFor([created]() { return created->hasExtraProperty(u"SubsonicPlaylist"_s); }));

    processEventsFor(500ms);
    EXPECT_NE(nullptr, playlistNamed(u"New"_s));
    EXPECT_EQ(2, m_server->playlists.size());
}

TEST_F(SubsonicPlaylistTest, SearchAndFilterResultsStayOnThisMachine)
{
    addServer();
    m_mirror->syncPlaylists(m_libraryPath);
    ASSERT_TRUE(waitFor([this]() { return playlistNamed(u"Mix"_s) != nullptr; }));

    m_handler->createPlaylist(u"Search Results"_s, {libraryTrack(m_libraryPath, 3)});
    m_handler->createPlaylist(u"Filter Results (1)"_s, {libraryTrack(m_libraryPath, 3)});
    processEventsFor(300ms);
    EXPECT_EQ(1, m_server->playlists.size());
}

TEST_F(SubsonicPlaylistTest, ComparesOwnersWithoutCase)
{
    m_server->playlists[u"1"_s].owner = u"Alice"_s;
    m_server->playlists[u"2"_s]       = {.name = u"Bob's"_s, .owner = u"bob"_s, .songs = {u"3"_s}};
    addServer();

    ASSERT_NE(nullptr, playlistNamed(u"Mix"_s));
    EXPECT_FALSE(playlistNamed(u"Mix"_s)->isLocked());
    ASSERT_NE(nullptr, playlistNamed(u"Bob's"_s));
    EXPECT_TRUE(playlistNamed(u"Bob's"_s)->isLocked());
}

TEST_F(SubsonicPlaylistTest, SigningInAsAnotherUserLocksTheirPlaylistsAnew)
{
    m_server->playlists[u"2"_s] = {.name = u"Bob's"_s, .owner = u"bob"_s, .songs = {u"3"_s}};
    addServer();
    ASSERT_FALSE(playlistNamed(u"Mix"_s)->isLocked());
    ASSERT_TRUE(playlistNamed(u"Bob's"_s)->isLocked());

    // The settings page keeps the library path when the user name changes
    Subsonic::Account bob{m_account};
    bob.username = u"bob"_s;
    ASSERT_TRUE(m_provider->saveAccount(m_libraryPath, bob));
    sync();
    EXPECT_TRUE(playlistNamed(u"Mix"_s)->isLocked());
    EXPECT_FALSE(playlistNamed(u"Bob's"_s)->isLocked());
}

TEST_F(SubsonicPlaylistTest, SyncsLockReadOnlyPlaylistsAgain)
{
    m_server->playlists[u"2"_s] = {.name = u"Bob's"_s, .owner = u"bob"_s, .songs = {u"3"_s}};
    addServer();
    auto* playlist = playlistNamed(u"Bob's"_s);
    ASSERT_TRUE(playlist->isLocked());

    m_handler->setPlaylistLocked(playlist->id(), false);
    sync();
    EXPECT_TRUE(playlist->isLocked());
}

TEST_F(SubsonicPlaylistTest, PlaylistsGoneFromTheServerAreRemoved)
{
    m_server->playlists[u"2"_s] = {.name = u"Bob's"_s, .owner = u"bob"_s, .songs = {u"3"_s}};
    addServer();
    ASSERT_NE(nullptr, playlistNamed(u"Bob's"_s));

    m_server->playlists.clear();
    m_mirror->syncPlaylists(m_libraryPath);
    ASSERT_TRUE(waitFor([this]() { return !playlistNamed(u"Mix"_s) && !playlistNamed(u"Bob's"_s); }));
    EXPECT_TRUE(m_server->callsOf(u"deletePlaylist"_s).empty());
}

TEST_F(SubsonicPlaylistTest, SyncsOnStartWithoutWaitingForTheLibraryFetch)
{
    // Song 2 is new on the server, so the library has only what an earlier fetch stored
    addAccount({1});
    m_library->emitTracksLoaded();
    ASSERT_TRUE(waitFor([this]() { return playlistNamed(u"Mix"_s) != nullptr; }));
    auto* playlist = playlistNamed(u"Mix"_s);
    ASSERT_EQ(2, playlist->trackCount());
    EXPECT_EQ(1, playlist->tracks().at(0).id());
    EXPECT_EQ(m_libraryPath + u"/song/2"_s, playlist->tracks().at(1).filepath());
    EXPECT_NE(2, playlist->tracks().at(1).id());

    // The finished fetch brings the library's track
    finishFetch({1, 2});
    ASSERT_TRUE(waitFor([playlist]() { return playlist->tracks().at(1).id() == 2; }));
    EXPECT_EQ(2, playlist->trackCount());
    processEventsFor(100ms);
    EXPECT_FALSE(m_server->changed());
}

TEST_F(SubsonicPlaylistTest, EditsUnsavedAtExitSurviveTheSyncOnStart)
{
    addServer();
    auto* playlist = playlistNamed(u"Mix"_s);
    ASSERT_NE(nullptr, playlist);
    // The push has not happened when the app closes
    m_mirror->setPushDelay(1h);
    m_handler->replacePlaylistTracks(playlist->id(), {libraryTrack(m_libraryPath, 1)});

    // The next start
    m_mirror = std::make_unique<Subsonic::PlaylistMirror>(m_provider.get(), m_libraryManager.get(), m_library.get(),
                                                          m_handler.get());
    m_mirror->setPushDelay(10ms);
    Q_EMIT m_handler->playlistsPopulated();
    processEventsFor(200ms);
    EXPECT_EQ(1, playlist->trackCount());

    finishFetch({1, 2, 3});
    ASSERT_TRUE(waitFor([this]() { return m_server->playlists.at(u"1"_s).songs.size() == 1; }));
    EXPECT_EQ(1, playlist->trackCount());
}

TEST_F(SubsonicPlaylistTest, SyncsAgainPeriodically)
{
    m_mirror->setResyncInterval(100ms);
    addAccount({1, 2, 3});
    m_library->emitTracksLoaded();
    ASSERT_TRUE(waitFor([this]() { return playlistNamed(u"Mix"_s) != nullptr; }));

    m_server->playlists.at(u"1"_s).songs = {u"3"_s};
    m_server->playlists[u"2"_s]          = {.name = u"New Release Mix"_s, .songs = {u"1"_s, u"2"_s}};
    ASSERT_TRUE(waitFor(
        [this]() { return playlistNamed(u"New Release Mix"_s) && playlistNamed(u"Mix"_s)->trackCount() == 1; }));
    EXPECT_EQ(3, playlistNamed(u"Mix"_s)->tracks().front().id());
    EXPECT_EQ(2, playlistNamed(u"New Release Mix"_s)->trackCount());

    m_server->playlists.erase(u"2"_s);
    ASSERT_TRUE(waitFor([this]() { return playlistNamed(u"New Release Mix"_s) == nullptr; }));
    EXPECT_FALSE(m_server->changed());
}

TEST_F(SubsonicPlaylistTest, ResultsPlaylistsWithAServerLinkStayOnThisMachine)
{
    addServer();
    // Linked by a build before results stayed local; the server has since deleted it
    auto* results = m_handler->createPlaylist(u"Search Results"_s, {libraryTrack(m_libraryPath, 3)});
    ASSERT_NE(nullptr, results);
    results->setExtraProperty(u"SubsonicPlaylist"_s, m_libraryPath + u"/playlist/20"_s);
    results->setExtraProperty(u"SubsonicUnsaved"_s, u"1"_s);
    // One still on the server is not mirrored
    m_server->playlists[u"21"_s] = {.name = u"Filter Results"_s, .songs = {u"1"_s}};

    m_mirror->syncPlaylists(m_libraryPath);
    ASSERT_TRUE(waitFor([results]() { return !results->hasExtraProperty(u"SubsonicPlaylist"_s); }));
    processEventsFor(200ms);
    ASSERT_EQ(results, playlistNamed(u"Search Results"_s));
    EXPECT_EQ(1, results->trackCount());
    EXPECT_FALSE(results->hasExtraProperty(u"SubsonicUnsaved"_s));
    EXPECT_EQ(nullptr, playlistNamed(u"Filter Results"_s));

    // Its edits stay here too
    m_handler->appendToPlaylist(results->id(), {libraryTrack(m_libraryPath, 1)});
    processEventsFor(200ms);
    EXPECT_FALSE(m_server->changed());
    EXPECT_EQ(2, m_server->playlists.size());
}
TEST_F(SubsonicPlaylistTest, SongsThatLeftTheLibraryStreamFromTheServer)
{
    addServer();
    auto* playlist = playlistNamed(u"Mix"_s);
    ASSERT_NE(nullptr, playlist);

    // A scan disables a song the server no longer lists in its library; its playlist still has it
    Track disabled = libraryTrack(m_libraryPath, 2);
    disabled.setLibraryId(-1);
    disabled.setIsEnabled(false);
    m_library->setLibraryTracks({libraryTrack(m_libraryPath, 1), libraryTrack(m_libraryPath, 3)});
    m_library->emitTracksUpdatedForTests({disabled});
    ASSERT_TRUE(waitFor([playlist]() { return !playlist->tracks().at(1).isEnabled(); }));

    sync();
    ASSERT_EQ(2, playlist->trackCount());
    EXPECT_TRUE(playlist->tracks().at(1).isEnabled());
    EXPECT_EQ(m_libraryPath + u"/song/2"_s, playlist->tracks().at(1).filepath());
    EXPECT_FALSE(m_server->changed());
}

TEST_F(SubsonicPlaylistTest, SyncingALargeLibraryIsQuick)
{
    std::vector<int> songs(6000);
    std::iota(songs.begin(), songs.end(), 1);
    for(int id{1}; id <= 20; ++id) {
        m_server->playlists[QString::number(id)]
            = {.name = u"Mix %1"_s.arg(id), .songs = songNumbers((id * 200) + 1, (id * 200) + 200)};
    }
    m_server->playlists[u"21"_s] = {.name = u"Liked"_s, .songs = songNumbers(1, 1500)};
    addAccount(songs);

    QElapsedTimer timer;
    timer.start();
    sync();
    sync();
    EXPECT_LT(timer.elapsed(), 3000);
    EXPECT_EQ(1500, playlistNamed(u"Liked"_s)->trackCount());
}
} // namespace Fooyin::Testing
