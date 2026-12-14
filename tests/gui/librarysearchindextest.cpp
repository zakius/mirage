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

#include "gui/search/librarysearchindex.h"

#include <core/scripting/trackqueryfilter.h>
#include <core/track.h>

#include <gtest/gtest.h>

using namespace Qt::StringLiterals;

namespace Fooyin::Testing {
namespace {
Track makeTrack(int id, const QString& path, const QString& artist, const QString& title, const QString& album)
{
    Track track{path};
    track.setId(id);
    track.setArtists({artist});
    track.setTitle(title);
    track.setAlbum(album);
    return track;
}

std::vector<int> ids(const PlaylistTrackList& tracks)
{
    std::vector<int> result;
    for(const auto& track : tracks) {
        result.push_back(track.track.id());
    }
    return result;
}
} // namespace

TEST(LibrarySearchIndexTest, FindsWhatTheQueryFilterFinds)
{
    Track romanized = makeTrack(5, u"/music/yoru/01.flac"_s, u"ヨルシカ"_s, u"夜に駆ける"_s, u"Single"_s);
    romanized.addExtraTag(u"TITLELATIN"_s, u"Yoru ni Kakeru"_s);
    const PlaylistTrackList tracks = PlaylistTrack::fromTracks(
        {makeTrack(0, u"/music/Love Song/01 Love Song.flac"_s, u"Love Spells"_s, u"Love Song"_s, u"Night Time"_s),
         makeTrack(1, u"/music/glove/02.flac"_s, u"Gloved"_s, u"Rock-n-Roll"_s, u"The Dream"_s),
         makeTrack(2, u"/music/cafe/03.flac"_s, u"Café Tacvba"_s, u"Dreamer"_s, u"Night"_s),
         makeTrack(3, u"/music/x/04.flac"_s, u"xlove love"_s, u"Nightingale"_s, u"Thé"_s),
         makeTrack(4, u"/music/y/05.flac"_s, u"Ásgeir"_s, u"On"_s, u"Dream On"_s), romanized},
        {});

    const QStringList searches{u"l"_s,
                               u"lo"_s,
                               u"love"_s,
                               u"LOVE"_s,
                               u"ove"_s,
                               u"love song"_s,
                               u"song love"_s,
                               uR"("love song")"_s,
                               uR"("ove so")"_s,
                               u"n"_s,
                               u"roll"_s,
                               u"cafe"_s,
                               u"asgeir"_s,
                               u"the"_s,
                               u"dream on"_s,
                               u"kakeru"_s,
                               u"夜"_s,
                               u"music"_s,
                               u"flac"_s,
                               u"  "_s,
                               u"-"_s,
                               u"love OR dream"_s,
                               u"artist:love"_s,
                               u"title:dream"_s,
                               u"love SORT BY title"_s,
                               u"%artist% HAS love"_s};

    LibrarySearchIndex index;
    for(const QString& search : searches) {
        TrackQueryFilter filter;
        EXPECT_EQ(ids(filter.filter(search, tracks)), ids(index.filter(search, tracks))) << search.toStdString();
    }
}

TEST(LibrarySearchIndexTest, MatchesTheTracksItIsGiven)
{
    const PlaylistTrackList before = PlaylistTrack::fromTracks(
        {makeTrack(0, u"/a.flac"_s, u"Love"_s, u"A"_s, u"A"_s), makeTrack(1, u"/b.flac"_s, u"Night"_s, u"B"_s, u"B"_s)},
        {});
    const PlaylistTrackList after
        = PlaylistTrack::fromTracks({makeTrack(0, u"/a.flac"_s, u"Love"_s, u"A"_s, u"A"_s)}, {});

    LibrarySearchIndex index;
    EXPECT_EQ(std::vector<int>{0}, ids(index.filter(u"love"_s, before)));
    EXPECT_EQ(std::vector<int>{1}, ids(index.filter(u"night"_s, before)));
    // A library of another size is indexed again
    EXPECT_EQ(std::vector<int>{}, ids(index.filter(u"night"_s, after)));
}
} // namespace Fooyin::Testing
