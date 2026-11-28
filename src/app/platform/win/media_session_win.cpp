// Windows implementation of platform/media_session.hpp (D10, D101): System Media Transport Controls through C++/WinRT
// (headers from the Windows SDK, no extra package), plus the fixed AppUserModelID and a process check. Only built when
// WIN32 (see src/app/CMakeLists.txt). Windows calls stay in this folder (D22).
#include "platform/media_session.hpp"

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QWindow>

#include <atomic>
#include <chrono>
#include <cwchar>
#include <memory>
#include <mutex>
#include <thread>

#include <windows.h>
#include <unknwn.h>  // before winrt/base.h: lets C++/WinRT use the classic COM interop interface
#include <shobjidl.h>
#include <systemmediatransportcontrolsinterop.h>
#include <tlhelp32.h>

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Media.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.Storage.Streams.h>

namespace mp::app::platform {

namespace {

namespace wf = winrt::Windows::Foundation;
namespace wm = winrt::Windows::Media;
namespace ws = winrt::Windows::Storage;

constexpr wchar_t kAppUserModelId[] = L"MusicPlayeah";

winrt::hstring hs(const QString& s) { return winrt::hstring(reinterpret_cast<const wchar_t*>(s.utf16()), static_cast<winrt::hstring::size_type>(s.size())); }

wf::TimeSpan span(qint64 ms) { return std::chrono::duration_cast<wf::TimeSpan>(std::chrono::milliseconds(ms < 0 ? 0 : ms)); }

// What the cover thread shares with the session: the display updater and which cover is wanted now, so a slow load for
// an earlier track never replaces the current one, and nothing is touched after the session is gone.
struct Shared {
    std::mutex mutex;
    bool alive = true;
    std::uint64_t generation = 0;
    wm::SystemMediaTransportControls smtc{nullptr};
};

class SmtcSession final : public MediaSession {
public:
    explicit SmtcSession(QWindow* window) : shared_(std::make_shared<Shared>()) {
        receiver_ = new QObject();  // lives on the UI thread; button events are posted to it
        try {
            try {
                winrt::init_apartment(winrt::apartment_type::single_threaded);  // Qt has usually done this already
            } catch (const winrt::hresult_error&) {
            }
            const auto hwnd = reinterpret_cast<HWND>(window->winId());
            auto interop = winrt::get_activation_factory<wm::SystemMediaTransportControls, ::ISystemMediaTransportControlsInterop>();
            wm::SystemMediaTransportControls smtc{nullptr};
            const winrt::guid iid = winrt::guid_of<wm::SystemMediaTransportControls>();
            winrt::check_hresult(interop->GetForWindow(hwnd, reinterpret_cast<const GUID&>(iid), winrt::put_abi(smtc)));
            smtc.IsEnabled(true);
            smtc.IsPlayEnabled(true);
            smtc.IsPauseEnabled(true);
            smtc.IsStopEnabled(true);
            smtc.IsNextEnabled(true);
            smtc.IsPreviousEnabled(true);
            smtc.PlaybackStatus(wm::MediaPlaybackStatus::Closed);

            QPointer<QObject> target = receiver_;
            buttonToken_ = smtc.ButtonPressed([this, target](const wm::SystemMediaTransportControls&,
                                                             const wm::SystemMediaTransportControlsButtonPressedEventArgs& args) {
                Command cmd = Command::Toggle;
                switch (args.Button()) {
                    case wm::SystemMediaTransportControlsButton::Play: cmd = Command::Play; break;
                    case wm::SystemMediaTransportControlsButton::Pause: cmd = Command::Pause; break;
                    case wm::SystemMediaTransportControlsButton::Stop: cmd = Command::Stop; break;
                    case wm::SystemMediaTransportControlsButton::Next: cmd = Command::Next; break;
                    case wm::SystemMediaTransportControlsButton::Previous: cmd = Command::Previous; break;
                    default: return;
                }
                post(target, [this, cmd] { if (onCommand) onCommand(cmd); });
            });
            seekToken_ = smtc.PlaybackPositionChangeRequested(
                [this, target](const wm::SystemMediaTransportControls&, const wm::PlaybackPositionChangeRequestedEventArgs& args) {
                    const qint64 ms = std::chrono::duration_cast<std::chrono::milliseconds>(args.RequestedPlaybackPosition()).count();
                    post(target, [this, ms] { if (onSeek) onSeek(ms); });
                });
            std::lock_guard lock(shared_->mutex);
            shared_->smtc = smtc;
            ok_ = true;
        } catch (const winrt::hresult_error& e) {
            qWarning() << "Media session not available:" << QString::fromWCharArray(e.message().c_str());
        }
    }

    ~SmtcSession() override {
        wm::SystemMediaTransportControls smtc{nullptr};
        {
            std::lock_guard lock(shared_->mutex);
            shared_->alive = false;
            smtc = shared_->smtc;
            shared_->smtc = nullptr;
        }
        if (smtc) {
            try {
                smtc.ButtonPressed(buttonToken_);
                smtc.PlaybackPositionChangeRequested(seekToken_);
                smtc.DisplayUpdater().ClearAll();
                smtc.DisplayUpdater().Update();
                smtc.IsEnabled(false);
            } catch (const winrt::hresult_error&) {
            }
        }
        delete receiver_;  // queued button events for it are dropped with it
    }

    bool available() const override { return ok_; }

    void setMetadata(const Metadata& m) override {
        if (!ok_) return;
        std::uint64_t generation = 0;
        try {
            std::lock_guard lock(shared_->mutex);
            generation = ++shared_->generation;
            auto du = shared_->smtc.DisplayUpdater();
            du.Type(wm::MediaPlaybackType::Music);
            auto music = du.MusicProperties();
            music.Title(hs(m.title));
            music.Artist(hs(m.artist));
            music.AlbumTitle(hs(m.album));
            music.AlbumArtist(hs(m.albumArtist.isEmpty() ? m.artist : m.albumArtist));
            du.Thumbnail(nullptr);
            du.Update();
        } catch (const winrt::hresult_error& e) {
            qWarning() << "Media session metadata:" << QString::fromWCharArray(e.message().c_str());
            return;
        }
        if (!m.coverFile.isEmpty()) {
            loadCover(QDir::toNativeSeparators(m.coverFile), generation);
        }
    }

    void clearMetadata() override {
        if (!ok_) return;
        try {
            std::lock_guard lock(shared_->mutex);
            ++shared_->generation;
            shared_->smtc.DisplayUpdater().ClearAll();
            shared_->smtc.DisplayUpdater().Update();
            shared_->smtc.PlaybackStatus(wm::MediaPlaybackStatus::Closed);
        } catch (const winrt::hresult_error&) {
        }
    }

    void setState(State s) override {
        if (!ok_) return;
        try {
            std::lock_guard lock(shared_->mutex);
            shared_->smtc.PlaybackStatus(s == State::Playing  ? wm::MediaPlaybackStatus::Playing
                                         : s == State::Paused ? wm::MediaPlaybackStatus::Paused
                                                              : wm::MediaPlaybackStatus::Stopped);
        } catch (const winrt::hresult_error&) {
        }
    }

    void setPosition(qint64 positionMs, qint64 durationMs) override {
        if (!ok_) return;
        try {
            wm::SystemMediaTransportControlsTimelineProperties tl;
            tl.StartTime(span(0));
            tl.MinSeekTime(span(0));
            tl.Position(span(std::min(positionMs, durationMs > 0 ? durationMs : positionMs)));
            tl.MaxSeekTime(span(durationMs));
            tl.EndTime(span(durationMs));
            std::lock_guard lock(shared_->mutex);
            shared_->smtc.UpdateTimelineProperties(tl);
        } catch (const winrt::hresult_error&) {
        }
    }

    void setCanGoNext(bool can) override {
        if (!ok_) return;
        try {
            std::lock_guard lock(shared_->mutex);
            shared_->smtc.IsNextEnabled(can);
        } catch (const winrt::hresult_error&) {
        }
    }

    void setCanGoPrevious(bool can) override {
        if (!ok_) return;
        try {
            std::lock_guard lock(shared_->mutex);
            shared_->smtc.IsPreviousEnabled(can);
        } catch (const winrt::hresult_error&) {
        }
    }

private:
    template <typename F>
    static void post(const QPointer<QObject>& target, F&& f) {
        // Called on a WinRT worker thread. QPointer is only read here; the receiver is deleted on the UI thread after the
        // handlers are removed, and a queued call whose context is gone is dropped by Qt.
        if (QObject* t = target.data()) {
            QMetaObject::invokeMethod(t, std::forward<F>(f), Qt::QueuedConnection);
        }
    }

    // StorageFile is asynchronous and blocking on it is not allowed on the UI (STA) thread: a short-lived thread loads the
    // file and sets the thumbnail if this is still the wanted cover.
    void loadCover(const QString& path, std::uint64_t generation) {
        std::weak_ptr<Shared> weak = shared_;
        const std::wstring file = path.toStdWString();
        std::thread([weak, file, generation] {
            try {
                winrt::init_apartment(winrt::apartment_type::multi_threaded);
                auto storage = ws::StorageFile::GetFileFromPathAsync(winrt::hstring(file)).get();
                auto ref = ws::Streams::RandomAccessStreamReference::CreateFromFile(storage);
                auto shared = weak.lock();
                if (!shared) return;
                std::lock_guard lock(shared->mutex);
                if (!shared->alive || shared->generation != generation || !shared->smtc) return;
                auto du = shared->smtc.DisplayUpdater();
                du.Thumbnail(ref);
                du.Update();
            } catch (const winrt::hresult_error&) {
                // No cover in the overlay; the text is there.
            }
            winrt::uninit_apartment();
        }).detach();
    }

    std::shared_ptr<Shared> shared_;
    QObject* receiver_ = nullptr;
    winrt::event_token buttonToken_{};
    winrt::event_token seekToken_{};
    bool ok_ = false;
};

}  // namespace

std::unique_ptr<MediaSession> MediaSession::create(QWindow* window) {
    if (window == nullptr) {
        return nullptr;
    }
    return std::make_unique<SmtcSession>(window);
}

void setAppIdentity() { SetCurrentProcessExplicitAppUserModelID(kAppUserModelId); }

bool isProcessRunning(const QString& exeName) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        return false;
    }
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    bool found = false;
    const std::wstring wanted = exeName.toStdWString();
    for (BOOL more = Process32FirstW(snap, &entry); more && !found; more = Process32NextW(snap, &entry)) {
        found = _wcsicmp(entry.szExeFile, wanted.c_str()) == 0;
    }
    CloseHandle(snap);
    return found;
}

QString discordIpcName(int n) { return QStringLiteral("discord-ipc-%1").arg(n); }

}  // namespace mp::app::platform
