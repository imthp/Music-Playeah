#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "core/library/database.hpp"

namespace mp::core::library {

// Several artists in one tag ("Lorn, Dolor"), M7b, D79. The tag text stays as written everywhere it is shown; splitting
// only adds links, so the album also shows on each person's page. Best evidence first:
//  1. a rule for this exact text (artist_splits): the user's, or MusicBrainz's artist credit;
//  2. separators that always mean "and": ";" (also how multi-value tags arrive, tag_reader), " / ", "feat.", "ft.",
//     "featuring";
//  3. "," and "&" only when every part is an artist of its own in the library ("Earth, Wind & Fire" stays whole).
// "Various Artists" is never split.
// Between 1 and 2: the file's own ARTISTS / ALBUMARTISTS tag (Picard writes the separate names there), for the text it
// came with, while that text is not corrected (M7b, D85).
//
// Roles (D85): a credit line can name the composer too ("Bach; Dunedin Consort, John Butt", a common classical style).
// A part that names the composer of the same track (its COMPOSER tag or its work's composer) is not linked as an
// artist; the track is on that composer's page already. Unless it is the only name left (a composer playing their own
// music), and never for the user's own rule.

// The people one artist text names, in order. One element (the text itself, trimmed) when it is one artist; empty for an
// empty text. `isKnown(normalizedName)` says whether a name is an artist on its own in the library (rule 3); `rule`
// returns the stored rule's parts for a normalized text, or an empty list when there is none.
std::vector<std::string> splitArtistText(std::string_view text, const std::function<bool(const std::string&)>& isKnown,
                                         const std::function<std::vector<std::string>(const std::string&)>& rule = {});

// True when `part` names the same person as `composer`: the same name, the surname alone ("Bach"), or the surname with
// matching given names or initials ("J.S. Bach" for "Johann Sebastian Bach", not "C.P.E. Bach"). "Bach, Johann
// Sebastian" counts as written the other way round. Exposed for tests.
bool namesComposer(std::string_view part, std::string_view composer);

// Rebuilds the links of every track and album from the effective tags (v_tags) and the rules: `credits` rows with role
// 'artist' (source 'split') for track artists, `album_artists` for album artists. Creates artist rows for parts that
// have none. Runs inside the caller's transaction (resolveEntities calls it; so does setArtistSplit). Cheap: one split
// per distinct artist text.
void rebuildArtistLinks(Database& db);

// The rule for one text. `parts` empty: remove the rule (back to the automatic split); one part: keep the text whole;
// several: these people. Tracks whose artist or album artist is this text get their links again. Own transaction.
// `source`: "manual" or "musicbrainz" (a MusicBrainz rule never replaces a manual one).
void setArtistSplit(Database& db, std::string_view text, const std::vector<std::string>& parts, std::string_view source);

struct ArtistSplitState {
    std::string text;
    std::vector<std::string> parts;  // as the library splits it now
    std::string rule;                // "" (automatic), "manual", "musicbrainz", "discogs" or "tag" (the file's ARTISTS)
    std::vector<std::string> composerParts;  // parts not linked because they name the composer (albumId given)
};
// How a text is split now (rule, tag or automatic), for the edit form. With `albumId`, also which parts name a composer
// of that album's tracks.
ArtistSplitState artistSplit(Database& db, std::string_view text, std::int64_t albumId = 0);

}  // namespace mp::core::library
