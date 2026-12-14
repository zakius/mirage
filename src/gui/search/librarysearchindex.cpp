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

#include "librarysearchindex.h"

#include <core/scripting/scriptparser.h>
#include <utils/stringutils.h>

namespace Fooyin {
PlaylistTrackList LibrarySearchIndex::filter(const QString& search, const PlaylistTrackList& tracks)
{
    const ScriptSearchOptions options = TrackQueryFilter::defaultSearchOptions();
    // Other scripts may read more than the track's metadata, which changes without the library changing
    if(search.isEmpty() || options.script != QLatin1StringView{TrackQueryFilter::DefaultSearchScript}) {
        return TrackQueryFilter{options}.filter(search, tracks);
    }

    // Literal terms, all of which must match, as ScriptRuntime::filterQuery tells them from a query
    ScriptParser parser;
    std::vector<std::pair<QString, bool>> terms; // the folded term and whether it is quoted (a phrase)
    const ParsedScript query = parser.parseQuery(search);
    if(!ScriptParser::canEvaluateAsQuery(query)) {
        terms.emplace_back(search.trimmed(), false);
    }
    else {
        for(const auto& expr : query.expressions) {
            if(expr.type != Expr::Literal && expr.type != Expr::QuotedLiteral) {
                return TrackQueryFilter{options}.filter(search, tracks);
            }
            terms.emplace_back(std::get<QString>(expr.value), expr.type == Expr::QuotedLiteral);
        }
    }
    // An empty term matches every track
    std::erase_if(terms, [](const auto& term) { return term.first.isEmpty(); });
    for(auto& term : terms) {
        term.first = Utils::foldForSearch(term.first);
    }

    const std::scoped_lock lock{m_mutex};

    if(m_texts.size() != tracks.size() || m_options.script != options.script) {
        m_options = options;
        m_texts.clear();
        m_texts.reserve(tracks.size());
        const ParsedScript script = parser.parse(options.script);
        for(const PlaylistTrack& track : tracks) {
            m_texts.push_back(Utils::foldForSearch(parser.evaluate(script, track.track)));
        }
    }

    PlaylistTrackList matches;
    for(size_t i{0}; i < tracks.size(); ++i) {
        if(std::ranges::all_of(terms, [this, i, &options](const auto& term) {
               return TrackQueryFilter::matchesFoldedSearch(m_texts[i], term.first, options.mode, term.second);
           })) {
            matches.push_back(tracks[i]);
        }
    }
    return matches;
}
} // namespace Fooyin
