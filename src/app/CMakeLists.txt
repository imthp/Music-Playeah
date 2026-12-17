find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui Qml Quick Network Widgets)
qt_standard_project_setup(REQUIRES 6.5)

qt_add_executable(music_playeah
  main.cpp
  appinfo.cpp
  appinfo.hpp
  art_provider.cpp
  art_provider.hpp
  online_client.cpp
  online_client.hpp
  player.cpp
  player_output.cpp
  player.hpp
  queue_model.cpp
  queue_model.hpp
  library_controller.cpp
  library_controller_browse.cpp
  library_controller_playlists.cpp
  library_controller_history.cpp
  library_controller_metadata.cpp
  library_controller_curation.cpp
  library_controller_discover.cpp
  lastfm_controller.cpp
  lastfm_controller_loved.cpp
  lastfm_controller.hpp
  library_controller.hpp
  library_util.hpp
  appearance_controller.cpp
  appearance_controller.hpp
  waveform_controller.cpp
  waveform_controller.hpp
  system_controller.cpp
  system_controller.hpp
  discord_presence.cpp
  discord_presence.hpp
)

# One implementation of each platform/*.hpp per OS (D22). Windows API calls live only in platform/win/.
if(WIN32)
  target_sources(music_playeah PRIVATE
    platform/win/window_style_win.cpp
    platform/win/media_session_win.cpp
    platform/win/wasapi_exclusive_win.cpp)
  # Icon and version information of the exe (M10, D104).
  set(MP_APP_ICO "${CMAKE_SOURCE_DIR}/assets/icons/app.ico")
  configure_file(platform/win/app.rc.in ${CMAKE_CURRENT_BINARY_DIR}/app.rc @ONLY)
  target_sources(music_playeah PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/app.rc)
else()
  target_sources(music_playeah PRIVATE
    platform/generic/window_style_generic.cpp
    platform/generic/media_session_generic.cpp
    platform/generic/exclusive_output_generic.cpp)
endif()
target_sources(music_playeah PRIVATE platform/window_style.hpp platform/media_session.hpp platform/exclusive_output.hpp)
target_include_directories(music_playeah PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

# Theme.qml is a singleton: this property must be set in the same directory
# that calls qt_add_qml_module, before that call.
set(MP_QML_DIR ${CMAKE_SOURCE_DIR}/qml)
set_source_files_properties(${MP_QML_DIR}/Theme.qml PROPERTIES
  QT_QML_SINGLETON_TYPE TRUE
  QT_RESOURCE_ALIAS Theme.qml
)
set_source_files_properties(${MP_QML_DIR}/Main.qml PROPERTIES
  QT_RESOURCE_ALIAS Main.qml
)
set_source_files_properties(${MP_QML_DIR}/LibraryTest.qml PROPERTIES
  QT_RESOURCE_ALIAS LibraryTest.qml
)
set_source_files_properties(${MP_QML_DIR}/VScrollBar.qml PROPERTIES
  QT_RESOURCE_ALIAS VScrollBar.qml
)
set_source_files_properties(${MP_QML_DIR}/BrowseTest.qml PROPERTIES
  QT_RESOURCE_ALIAS BrowseTest.qml
)

set_source_files_properties(${MP_QML_DIR}/RoundedImage.qml PROPERTIES
  QT_RESOURCE_ALIAS RoundedImage.qml
)
set_source_files_properties(${MP_QML_DIR}/Icon.qml PROPERTIES
  QT_RESOURCE_ALIAS Icon.qml
)
set_source_files_properties(${MP_QML_DIR}/LineSlider.qml PROPERTIES
  QT_RESOURCE_ALIAS LineSlider.qml
)
set_source_files_properties(${MP_QML_DIR}/Chip.qml PROPERTIES
  QT_RESOURCE_ALIAS Chip.qml
)
set_source_files_properties(${MP_QML_DIR}/SearchField.qml PROPERTIES
  QT_RESOURCE_ALIAS SearchField.qml
)
set_source_files_properties(${MP_QML_DIR}/AlbumCard.qml PROPERTIES
  QT_RESOURCE_ALIAS AlbumCard.qml
)
set_source_files_properties(${MP_QML_DIR}/AlbumsPage.qml PROPERTIES
  QT_RESOURCE_ALIAS AlbumsPage.qml
)
set_source_files_properties(${MP_QML_DIR}/Sidebar.qml PROPERTIES
  QT_RESOURCE_ALIAS Sidebar.qml
)
set_source_files_properties(${MP_QML_DIR}/TransportBar.qml PROPERTIES
  QT_RESOURCE_ALIAS TransportBar.qml
)

set_source_files_properties(${MP_QML_DIR}/RoundedImage.qml PROPERTIES
  QT_RESOURCE_ALIAS RoundedImage.qml
)

set_source_files_properties(${MP_QML_DIR}/PillButton.qml PROPERTIES
  QT_RESOURCE_ALIAS PillButton.qml
)
set_source_files_properties(${MP_QML_DIR}/TrackRow.qml PROPERTIES
  QT_RESOURCE_ALIAS TrackRow.qml
)
set_source_files_properties(${MP_QML_DIR}/WorkHeader.qml PROPERTIES
  QT_RESOURCE_ALIAS WorkHeader.qml
)
set_source_files_properties(${MP_QML_DIR}/AlbumPage.qml PROPERTIES
  QT_RESOURCE_ALIAS AlbumPage.qml
)
set_source_files_properties(${MP_QML_DIR}/LinkText.qml PROPERTIES
  QT_RESOURCE_ALIAS LinkText.qml
)

set_source_files_properties(${MP_QML_DIR}/NowPlaying.qml PROPERTIES
  QT_RESOURCE_ALIAS NowPlaying.qml
)

set_source_files_properties(${MP_QML_DIR}/WorkTitles.js PROPERTIES
  QT_RESOURCE_ALIAS WorkTitles.js
)

set_source_files_properties(${MP_QML_DIR}/PlayingBars.qml PROPERTIES
  QT_RESOURCE_ALIAS PlayingBars.qml
)

set_source_files_properties(${MP_QML_DIR}/Format.js PROPERTIES
  QT_RESOURCE_ALIAS Format.js
)

set_source_files_properties(${MP_QML_DIR}/LikeState.qml PROPERTIES
  QT_RESOURCE_ALIAS LikeState.qml
)

set_source_files_properties(${MP_QML_DIR}/HeartButton.qml PROPERTIES
  QT_RESOURCE_ALIAS HeartButton.qml
)

set_source_files_properties(${MP_QML_DIR}/Avatar.qml PROPERTIES
  QT_RESOURCE_ALIAS Avatar.qml
)

set_source_files_properties(${MP_QML_DIR}/TopBar.qml PROPERTIES
  QT_RESOURCE_ALIAS TopBar.qml
)

set_source_files_properties(${MP_QML_DIR}/SegmentedControl.qml PROPERTIES
  QT_RESOURCE_ALIAS SegmentedControl.qml
)

set_source_files_properties(${MP_QML_DIR}/SongRow.qml PROPERTIES
  QT_RESOURCE_ALIAS SongRow.qml
)

set_source_files_properties(${MP_QML_DIR}/WorkRow.qml PROPERTIES
  QT_RESOURCE_ALIAS WorkRow.qml
)

set_source_files_properties(${MP_QML_DIR}/PersonRow.qml PROPERTIES
  QT_RESOURCE_ALIAS PersonRow.qml
)

set_source_files_properties(${MP_QML_DIR}/AlbumRow.qml PROPERTIES
  QT_RESOURCE_ALIAS AlbumRow.qml
)

set_source_files_properties(${MP_QML_DIR}/ArtistBio.qml PROPERTIES
  QT_RESOURCE_ALIAS ArtistBio.qml
)
set_source_files_properties(${MP_QML_DIR}/ForYouPage.qml PROPERTIES
  QT_RESOURCE_ALIAS ForYouPage.qml
)
set_source_files_properties(${MP_QML_DIR}/ArtistPage.qml PROPERTIES
  QT_RESOURCE_ALIAS ArtistPage.qml
)

set_source_files_properties(${MP_QML_DIR}/ComposerPage.qml PROPERTIES
  QT_RESOURCE_ALIAS ComposerPage.qml
)

set_source_files_properties(${MP_QML_DIR}/LikedPage.qml PROPERTIES
  QT_RESOURCE_ALIAS LikedPage.qml
)

set_source_files_properties(${MP_QML_DIR}/SearchPage.qml PROPERTIES
  QT_RESOURCE_ALIAS SearchPage.qml
)

set_source_files_properties(${MP_QML_DIR}/WorkPage.qml PROPERTIES
  QT_RESOURCE_ALIAS WorkPage.qml
)

set_source_files_properties(${MP_QML_DIR}/SmoothScroll.qml PROPERTIES
  QT_RESOURCE_ALIAS SmoothScroll.qml
)

set_source_files_properties(${MP_QML_DIR}/TrackActions.qml PROPERTIES
  QT_QML_SINGLETON_TYPE TRUE
  QT_RESOURCE_ALIAS TrackActions.qml
)
set_source_files_properties(${MP_QML_DIR}/TrackMenu.qml PROPERTIES
  QT_RESOURCE_ALIAS TrackMenu.qml
)
set_source_files_properties(${MP_QML_DIR}/Toast.qml PROPERTIES
  QT_RESOURCE_ALIAS Toast.qml
)
set_source_files_properties(${MP_QML_DIR}/QueuePanel.qml PROPERTIES
  QT_RESOURCE_ALIAS QueuePanel.qml
)
set_source_files_properties(${MP_QML_DIR}/PlaylistPage.qml PROPERTIES
  QT_RESOURCE_ALIAS PlaylistPage.qml
)
set_source_files_properties(${MP_QML_DIR}/StatsPage.qml PROPERTIES
  QT_RESOURCE_ALIAS StatsPage.qml
)
set_source_files_properties(${MP_QML_DIR}/FixMetadataDialog.qml PROPERTIES
  QT_RESOURCE_ALIAS FixMetadataDialog.qml
)
set_source_files_properties(${MP_QML_DIR}/CoverDialog.qml PROPERTIES
  QT_RESOURCE_ALIAS CoverDialog.qml
)
set_source_files_properties(${MP_QML_DIR}/ModalFrame.qml PROPERTIES
  QT_RESOURCE_ALIAS ModalFrame.qml
  )
set_source_files_properties(${MP_QML_DIR}/AlbumMenu.qml PROPERTIES
  QT_RESOURCE_ALIAS AlbumMenu.qml
)
set_source_files_properties(${MP_QML_DIR}/ActionMenu.qml PROPERTIES
  QT_RESOURCE_ALIAS ActionMenu.qml
)
set_source_files_properties(${MP_QML_DIR}/ComposerDialog.qml PROPERTIES
  QT_RESOURCE_ALIAS ComposerDialog.qml
)
set_source_files_properties(${MP_QML_DIR}/WorkPickerDialog.qml PROPERTIES
  QT_RESOURCE_ALIAS WorkPickerDialog.qml
)
set_source_files_properties(${MP_QML_DIR}/ToggleRow.qml PROPERTIES
  QT_RESOURCE_ALIAS ToggleRow.qml
)
set_source_files_properties(${MP_QML_DIR}/FontPickerDialog.qml PROPERTIES
  QT_RESOURCE_ALIAS FontPickerDialog.qml
)
set_source_files_properties(${MP_QML_DIR}/WaveformBars.qml PROPERTIES
  QT_RESOURCE_ALIAS WaveformBars.qml
)
set_source_files_properties(${MP_QML_DIR}/SettingsPage.qml PROPERTIES
  QT_RESOURCE_ALIAS SettingsPage.qml
)

qt_add_qml_module(music_playeah
  URI MusicPlayeah
  VERSION 1.0
  QML_FILES
    ${MP_QML_DIR}/Main.qml
    ${MP_QML_DIR}/LibraryTest.qml
    ${MP_QML_DIR}/BrowseTest.qml
    ${MP_QML_DIR}/VScrollBar.qml
    ${MP_QML_DIR}/Theme.qml
    ${MP_QML_DIR}/Icon.qml
    ${MP_QML_DIR}/RoundedImage.qml
    ${MP_QML_DIR}/RoundedImage.qml
    ${MP_QML_DIR}/LineSlider.qml
    ${MP_QML_DIR}/Chip.qml
    ${MP_QML_DIR}/SearchField.qml
    ${MP_QML_DIR}/AlbumCard.qml
    ${MP_QML_DIR}/AlbumsPage.qml
    ${MP_QML_DIR}/Sidebar.qml
    ${MP_QML_DIR}/TransportBar.qml
    ${MP_QML_DIR}/PillButton.qml
    ${MP_QML_DIR}/TrackRow.qml
    ${MP_QML_DIR}/WorkHeader.qml
    ${MP_QML_DIR}/AlbumPage.qml
    ${MP_QML_DIR}/LinkText.qml
    ${MP_QML_DIR}/NowPlaying.qml
    ${MP_QML_DIR}/WorkTitles.js
    ${MP_QML_DIR}/PlayingBars.qml
    ${MP_QML_DIR}/Format.js
    ${MP_QML_DIR}/LikeState.qml
    ${MP_QML_DIR}/HeartButton.qml
    ${MP_QML_DIR}/Avatar.qml
    ${MP_QML_DIR}/TopBar.qml
    ${MP_QML_DIR}/SegmentedControl.qml
    ${MP_QML_DIR}/SongRow.qml
    ${MP_QML_DIR}/WorkRow.qml
    ${MP_QML_DIR}/PersonRow.qml
    ${MP_QML_DIR}/AlbumRow.qml
    ${MP_QML_DIR}/ArtistPage.qml
    ${MP_QML_DIR}/ArtistBio.qml
    ${MP_QML_DIR}/ForYouPage.qml
    ${MP_QML_DIR}/ComposerPage.qml
    ${MP_QML_DIR}/LikedPage.qml
    ${MP_QML_DIR}/SearchPage.qml
    ${MP_QML_DIR}/WorkPage.qml
    ${MP_QML_DIR}/SmoothScroll.qml
    ${MP_QML_DIR}/TrackActions.qml
    ${MP_QML_DIR}/TrackMenu.qml
    ${MP_QML_DIR}/Toast.qml
    ${MP_QML_DIR}/QueuePanel.qml
    ${MP_QML_DIR}/PlaylistPage.qml
    ${MP_QML_DIR}/StatsPage.qml
    ${MP_QML_DIR}/FixMetadataDialog.qml
    ${MP_QML_DIR}/CoverDialog.qml
    ${MP_QML_DIR}/ModalFrame.qml
    ${MP_QML_DIR}/AlbumMenu.qml
    ${MP_QML_DIR}/ActionMenu.qml
    ${MP_QML_DIR}/ComposerDialog.qml
    ${MP_QML_DIR}/WorkPickerDialog.qml
    ${MP_QML_DIR}/SettingsPage.qml
    ${MP_QML_DIR}/ToggleRow.qml
    ${MP_QML_DIR}/FontPickerDialog.qml
    ${MP_QML_DIR}/WaveformBars.qml
)

qt_add_resources(music_playeah "icons"
  PREFIX "/"
  BASE ${CMAKE_SOURCE_DIR}/assets
  FILES
    ${CMAKE_SOURCE_DIR}/assets/icons/app.png
)

qt_add_resources(music_playeah "fonts"
  PREFIX "/"
  BASE ${CMAKE_SOURCE_DIR}/assets
  FILES
    ${CMAKE_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf
    ${CMAKE_SOURCE_DIR}/assets/fonts/Inter-Medium.ttf
    ${CMAKE_SOURCE_DIR}/assets/fonts/Inter-SemiBold.ttf
    ${CMAKE_SOURCE_DIR}/assets/fonts/Inter-Bold.ttf
)

target_link_libraries(music_playeah PRIVATE
  mp_core
  mp_options
  Qt6::Core Qt6::Gui Qt6::Qml Qt6::Quick Qt6::Network Qt6::Widgets
)

if(WIN32)
  # dwmapi: dark title bar. windowsapp: C++/WinRT (media session, M10). shell32: AppUserModelID.
  # ole32 + avrt: WASAPI exclusive output and its "Pro Audio" thread priority (M11).
  target_link_libraries(music_playeah PRIVATE dwmapi windowsapp shell32 ole32 avrt)

  # Copy Qt's DLLs and plugins next to the exe so it runs straight from the build folder.
  find_program(MP_WINDEPLOYQT windeployqt
    HINTS "${Qt6_DIR}/../../../bin" NO_DEFAULT_PATH)
  if(MP_WINDEPLOYQT)
    add_custom_command(TARGET music_playeah POST_BUILD
      COMMAND "${MP_WINDEPLOYQT}"
              --no-translations --no-system-d3d-compiler --no-opengl-sw
              --qmldir "${MP_QML_DIR}"
              "$<TARGET_FILE:music_playeah>"
      COMMENT "windeployqt")
  else()
    message(WARNING "windeployqt not found; run it by hand to run the app outside Qt's bin folder")
  endif()
endif()

mp_copy_asan_runtime(music_playeah)
