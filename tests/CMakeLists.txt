find_package(Catch2 3 CONFIG REQUIRED)
include(Catch)

add_executable(core_tests
  test_format.cpp
  test_frame_ring.cpp
  test_renderer.cpp
  test_decoder.cpp
  test_engine.cpp
  wav_writer.hpp
  library_fixtures.hpp
  test_text.cpp
  test_bounded_queue.cpp
  test_database.cpp
  test_tag_reader.cpp
  test_scanner.cpp
  test_work_identity.cpp
  test_work_parser.cpp
  test_work_tree.cpp
  test_works.cpp
  test_art.cpp
  test_likes.cpp
  test_search.cpp
  test_play_queue.cpp
  test_list_diff.cpp
  test_playlists.cpp
  test_playlist_io.cpp
  test_play_tracker.cpp
  test_history.cpp
  test_overrides.cpp
  test_musicbrainz.cpp
  test_metadata_7b.cpp
  test_lastfm.cpp
  test_lastfm_import.cpp
  test_history_external.cpp
  test_discovery.cpp
  test_artist_info.cpp
  test_suggest.cpp
  test_color.cpp
  test_waveform.cpp
  test_discord_ipc.cpp
  test_audiophile.cpp
  fake_output.hpp
)
# mp_taglib: the library tests write tags into generated WAV files with TagLib itself.
target_link_libraries(core_tests PRIVATE mp_core mp_options mp_taglib Catch2::Catch2WithMain)
catch_discover_tests(core_tests)
mp_copy_asan_runtime(core_tests)
