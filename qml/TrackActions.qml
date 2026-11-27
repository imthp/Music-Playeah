pragma Singleton
import QtQuick
import MusicPlayeah

// Hands "what the user pointed at" from any row, card or header to the one menu in Main.qml (M5), and shows toasts.
// Rows call trackMenu() / albumMenu() / workMenu() on right-click or the "more" button; the menu turns the spec into tracks
// at the moment an action is chosen (so a row never needs the whole track list).
QtObject {
    // spec: {title, ids: [trackId...]} | {title, album: id} | {title, work: id, album: id}, optional `playlist`:
    // {id, itemId, position, count} when the row is a playlist row (adds Move up / Move down / Remove).
    signal menuRequested(var spec)
    signal toast(string text)

    function trackMenu(trackId, title, playlist) {
        if (!trackId) return;
        menuRequested({ title: title || "", ids: [trackId], playlist: playlist || null });
    }
    function albumMenu(albumId, title) {
        if (!albumId) return;
        menuRequested({ title: title || "", album: albumId, playlist: null });
    }
    function workMenu(workId, albumId, title) {
        if (!workId || !albumId) return;
        menuRequested({ title: title || "", work: workId, album: albumId, playlist: null });
    }
    // Track maps (as Library.albumTracks() returns them) for a spec.
    function resolve(spec) {
        if (spec.ids) return Library.tracksByIds(spec.ids);
        if (spec.work) return Library.workTracks(spec.work, spec.album);
        if (spec.album) return Library.albumTracks(spec.album);
        return [];
    }
}
