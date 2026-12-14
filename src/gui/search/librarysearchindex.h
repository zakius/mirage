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

#pragma once

#include "fygui_export.h"

#include <core/playlist/playlist.h>
#include <core/scripting/trackqueryfilter.h>

#include <mutex>

namespace Fooyin {
/*!
 * The folded search text of the library's tracks, built on the first search and kept until the library changes, so
 * that each key of a search as you type only matches it. The owner replaces the index when the library changes.
 * Searches with a query, or with a search script other than the default one, run TrackQueryFilter. Thread-safe.
 */
class FYGUI_EXPORT LibrarySearchIndex
{
public:
    // The tracks matching search, as TrackQueryFilter finds them; tracks are the library's, in its order
    [[nodiscard]] PlaylistTrackList filter(const QString& search, const PlaylistTrackList& tracks);

private:
    std::mutex m_mutex;
    ScriptSearchOptions m_options;
    std::vector<QString> m_texts;
};
} // namespace Fooyin
