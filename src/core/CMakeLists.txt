# Qt-free core (D3). Nothing in here may include a Qt header.

find_package(Threads REQUIRED)

# ---- FFmpeg (decoding, resampling) ----
# vcpkg's FindFFMPEG wrapper sets FFMPEG_INCLUDE_DIRS / FFMPEG_LIBRARY_DIRS / FFMPEG_LIBRARIES.
# Without vcpkg (Linux later, D22) fall back to the system's pkg-config files.
find_package(FFMPEG QUIET)
add_library(mp_ffmpeg INTERFACE)
if(FFMPEG_FOUND)
  target_include_directories(mp_ffmpeg INTERFACE ${FFMPEG_INCLUDE_DIRS})
  target_link_directories(mp_ffmpeg INTERFACE ${FFMPEG_LIBRARY_DIRS})
  target_link_libraries(mp_ffmpeg INTERFACE ${FFMPEG_LIBRARIES})
else()
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(MP_FFMPEG REQUIRED IMPORTED_TARGET libavformat libavcodec libswresample libavutil)
  target_link_libraries(mp_ffmpeg INTERFACE PkgConfig::MP_FFMPEG)
endif()

# ---- miniaudio (audio output) ----
# vcpkg ships only the single header; its implementation is compiled once, here,
# without our warning flags since it's third-party code.
find_path(MINIAUDIO_INCLUDE_DIR miniaudio.h REQUIRED)
add_library(mp_miniaudio STATIC audio/miniaudio_impl.cpp)
target_include_directories(mp_miniaudio SYSTEM PUBLIC ${MINIAUDIO_INCLUDE_DIR})
# Only the low-level device API is used. Same switches for every file that includes the header.
target_compile_definitions(mp_miniaudio PUBLIC
  MA_NO_DECODING MA_NO_ENCODING MA_NO_GENERATION MA_NO_RESOURCE_MANAGER MA_NO_NODE_GRAPH MA_NO_ENGINE)
if(MSVC)
  target_compile_options(mp_miniaudio PRIVATE /W0 /utf-8)
  if(MP_ASAN)
    target_compile_options(mp_miniaudio PRIVATE /fsanitize=address)
  endif()
endif()
target_link_libraries(mp_miniaudio PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
if(UNIX)
  target_link_libraries(mp_miniaudio PUBLIC m)
endif()

# ---- SQLite (library database) ----
# vcpkg exports unofficial::sqlite3::sqlite3. Without vcpkg (Linux later, D22) use CMake's FindSQLite3.
find_package(unofficial-sqlite3 CONFIG QUIET)
add_library(mp_sqlite INTERFACE)
if(unofficial-sqlite3_FOUND)
  target_link_libraries(mp_sqlite INTERFACE unofficial::sqlite3::sqlite3)
else()
  find_package(SQLite3 REQUIRED)
  target_link_libraries(mp_sqlite INTERFACE SQLite::SQLite3)
endif()

# ---- TagLib (tags and audio properties) ----
# vcpkg's port ships a CMake config; its target is TagLib::tag (older ports: TagLib::TagLib).
# Without vcpkg fall back to pkg-config. Sources include <taglib/...> either way.
add_library(mp_taglib INTERFACE)
find_package(TagLib CONFIG QUIET)
if(TagLib_FOUND)
  if(TARGET TagLib::tag)
    target_link_libraries(mp_taglib INTERFACE TagLib::tag)
  elseif(TARGET TagLib::TagLib)
    target_link_libraries(mp_taglib INTERFACE TagLib::TagLib)
  else()
    message(FATAL_ERROR "TagLib was found but exports neither TagLib::tag nor TagLib::TagLib")
  endif()
else()
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(MP_TAGLIB REQUIRED IMPORTED_TARGET taglib)
  target_link_libraries(mp_taglib INTERFACE PkgConfig::MP_TAGLIB)
endif()

# ---- nlohmann/json (MusicBrainz answers, milestone 7) ----
# vcpkg: "nlohmann-json" exports nlohmann_json::nlohmann_json. Header-only, used only inside library/musicbrainz.cpp and library/discogs.cpp.
find_package(nlohmann_json CONFIG REQUIRED)

# ---- core library ----
add_library(mp_core STATIC
  format.cpp
  format.hpp
  version.hpp
  audio/track_info.hpp
  audio/frame_ring.cpp
  audio/frame_ring.hpp
  audio/renderer.cpp
  audio/renderer.hpp
  audio/decoder.cpp
  audio/decoder.hpp
  audio/output.cpp
  audio/output.hpp
  audio/engine.cpp
  audio/engine.hpp
  audio/waveform.cpp
  audio/waveform.hpp
  audio/sample_format.cpp
  audio/sample_format.hpp
  audio/output_backend.hpp
  audio/replaygain.cpp
  audio/replaygain.hpp
  audio/dop.cpp
  audio/dop.hpp
  audio/signal_path.cpp
  audio/signal_path.hpp
  appearance/color.cpp
  appearance/color.hpp
  discord/discord_ipc.cpp
  discord/discord_ipc.hpp
  text.cpp
  text.hpp
  util/bounded_queue.hpp
  playback/list_diff.hpp
  playback/play_queue.cpp
  playback/play_queue.hpp
  playback/play_tracker.cpp
  playback/play_tracker.hpp
  lastfm/discovery.cpp
  lastfm/discovery.hpp
  lastfm/history_import.cpp
  lastfm/history_import.hpp
  lastfm/lastfm.cpp
  lastfm/lastfm.hpp
  lastfm/md5.cpp
  lastfm/md5.hpp
  lastfm/scrobble_queue.cpp
  lastfm/scrobble_queue.hpp
  library/art.cpp
  library/art.hpp
  library/album_links.cpp
  library/album_links.hpp
  library/artist_info.cpp
  library/artist_info.hpp
  library/artist_split.cpp
  library/artist_split.hpp
  library/composer_suggest.cpp
  library/composer_suggest.hpp
  library/database.cpp
  library/database.hpp
  library/discogs.cpp
  library/discogs.hpp
  library/schema.cpp
  library/tag_reader.cpp
  library/tag_reader.hpp
  library/entities.cpp
  library/entities.hpp
  library/library.cpp
  library/library.hpp
  library/history.cpp
  library/history.hpp
  library/likes.cpp
  library/likes.hpp
  library/musicbrainz.cpp
  library/musicbrainz.hpp
  library/online_cache.cpp
  library/online_cache.hpp
  library/overrides.cpp
  library/overrides.hpp
  library/playlist_io.cpp
  library/playlist_io.hpp
  library/playlists.cpp
  library/playlists.hpp
  library/release.hpp
  library/release_match.cpp
  library/release_match.hpp
  library/scanner.cpp
  library/scanner.hpp
  library/search.cpp
  library/search.hpp
  library/search_load.cpp
  library/suggest.cpp
  library/suggest.hpp
  library/search_load.hpp
  library/work_identity.cpp
  library/work_identity.hpp
  library/work_parser.cpp
  library/work_parser.hpp
  library/work_edits.cpp
  library/work_edits.hpp
  library/work_tree.cpp
  library/work_tree.hpp
  library/works.cpp
  library/works.hpp
)
target_include_directories(mp_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_features(mp_core PUBLIC cxx_std_20)
target_link_libraries(mp_core
  PUBLIC Threads::Threads
  PRIVATE mp_options mp_ffmpeg mp_miniaudio mp_sqlite mp_taglib nlohmann_json::nlohmann_json)
