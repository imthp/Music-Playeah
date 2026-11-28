#include "appearance_controller.hpp"

#include <QDir>
#include <QFile>
#include <QFontDatabase>
#include <QImage>
#include <QSettings>
#include <QVariantMap>

#include <algorithm>

#include "art_provider.hpp"
#include "core/appearance/color.hpp"

namespace mp::app {

namespace ca = core::appearance;

namespace {

constexpr auto kAccent = "appearance/accent";
constexpr auto kMatchArt = "appearance/matchArt";
constexpr auto kProgress = "appearance/progressStyle";
constexpr auto kFontDisplay = "appearance/fontDisplay";
constexpr auto kFontUi = "appearance/fontUi";
constexpr int kCoverTries = 6;

QColor toQColor(ca::Rgb c) { return QColor(c.r, c.g, c.b); }

std::optional<ca::Rgb> parse(const QString& hex) { return ca::parseHex(hex.trimmed().toStdString()); }

}  // namespace

AppearanceController::AppearanceController(QObject* parent) : QObject(parent) {
    QSettings s;
    accentChoice_ = s.value(kAccent).toString();
    if (!parse(accentChoice_)) {
        accentChoice_ = QString::fromStdString(ca::toHex(ca::kDefaultAccent));
    }
    matchArt_ = s.value(kMatchArt, false).toBool();
    progressStyle_ = s.value(kProgress, QStringLiteral("bar")).toString() == QLatin1String("waveform") ? QStringLiteral("waveform")
                                                                                                       : QStringLiteral("bar");
    fontDisplay_ = s.value(kFontDisplay).toString();
    fontUi_ = s.value(kFontUi).toString();

    coverRetry_.setSingleShot(true);
    coverRetry_.setInterval(1500);
    connect(&coverRetry_, &QTimer::timeout, this, &AppearanceController::loadArtAccent);
}

void AppearanceController::setAccentChoice(const QString& hex) {
    const auto rgb = parse(hex);
    if (!rgb) {
        return;
    }
    const QString norm = QString::fromStdString(ca::toHex(*rgb));
    if (norm == accentChoice_) {
        return;
    }
    accentChoice_ = norm;
    QSettings().setValue(kAccent, norm);
    emit accentChanged();
}

void AppearanceController::setMatchArt(bool on) {
    if (on == matchArt_) {
        return;
    }
    matchArt_ = on;
    QSettings().setValue(kMatchArt, on);
    if (on) {
        coverTries_ = 0;
        loadArtAccent();
    }
    emit accentChanged();
}

QColor AppearanceController::accent() const {
    if (matchArt_ && artAccent_.isValid()) {
        return artAccent_;
    }
    return toQColor(ca::usableAccent(parse(accentChoice_).value_or(ca::kDefaultAccent)));
}

QVariantList AppearanceController::presets() const {
    QVariantList out;
    for (const auto& p : ca::presets()) {
        out << QVariantMap{{QStringLiteral("name"), QString::fromUtf8(p.name)},
                           {QStringLiteral("color"), QString::fromStdString(ca::toHex(p.color))}};
    }
    return out;
}

void AppearanceController::setProgressStyle(const QString& style) {
    const QString s = style == QLatin1String("waveform") ? QStringLiteral("waveform") : QStringLiteral("bar");
    if (s == progressStyle_) {
        return;
    }
    progressStyle_ = s;
    QSettings().setValue(kProgress, s);
    emit progressStyleChanged();
}

QString AppearanceController::familyOrBundled(const QString& family) const {
    if (family.isEmpty()) {
        return bundledFont();
    }
    // A font that was uninstalled since it was chosen falls back to Inter (D45); the choice itself is kept.
    return QFontDatabase::families().contains(family, Qt::CaseInsensitive) ? family : bundledFont();
}

QString AppearanceController::fontDisplay() const { return familyOrBundled(fontDisplay_); }
QString AppearanceController::fontUi() const { return familyOrBundled(fontUi_); }

void AppearanceController::setFontDisplay(const QString& family) {
    const QString f = family == bundledFont() ? QString() : family;
    if (f == fontDisplay_) return;
    fontDisplay_ = f;
    QSettings().setValue(kFontDisplay, f);
    emit fontsChanged();
}

void AppearanceController::setFontUi(const QString& family) {
    const QString f = family == bundledFont() ? QString() : family;
    if (f == fontUi_) return;
    fontUi_ = f;
    QSettings().setValue(kFontUi, f);
    emit fontsChanged();
}

void AppearanceController::resetFonts() {
    fontDisplay_.clear();
    fontUi_.clear();
    QSettings s;
    s.remove(kFontDisplay);
    s.remove(kFontUi);
    emit fontsChanged();
}

QStringList AppearanceController::fontFamilies() const {
    QStringList all = QFontDatabase::families();
    all.erase(std::remove_if(all.begin(), all.end(),
                             [&](const QString& f) {
                                 return f.startsWith(QLatin1Char('@')) || f.compare(bundledFont(), Qt::CaseInsensitive) == 0 ||
                                        QFontDatabase::isPrivateFamily(f);
                             }),
              all.end());
    all.removeDuplicates();
    std::sort(all.begin(), all.end(), [](const QString& a, const QString& b) { return a.compare(b, Qt::CaseInsensitive) < 0; });
    all.prepend(bundledFont());
    return all;
}

QString AppearanceController::usableColor(const QString& hex) const {
    const auto rgb = parse(hex);
    return rgb ? QString::fromStdString(ca::toHex(ca::usableAccent(*rgb))) : QString();
}

QString AppearanceController::colorFromHsl(qreal hue, qreal saturation, qreal lightness) const {
    return QString::fromStdString(ca::toHex(ca::fromHsl({hue, saturation, lightness})));
}

QVariantMap AppearanceController::hslOf(const QString& hex) const {
    const auto rgb = parse(hex);
    if (!rgb) {
        return {};
    }
    const ca::Hsl h = ca::toHsl(*rgb);
    return {{QStringLiteral("h"), h.h}, {QStringLiteral("s"), h.s}, {QStringLiteral("l"), h.l}};
}

void AppearanceController::setCoverHash(const QString& hash) {
    if (hash == coverHash_) {
        return;
    }
    coverHash_ = hash;
    coverTries_ = 0;
    coverRetry_.stop();
    if (matchArt_) {
        loadArtAccent();
    }
}

void AppearanceController::loadArtAccent() {
    const QColor before = artAccent_;
    artAccent_ = QColor();
    if (!coverHash_.isEmpty()) {
        // The thumbnails the art provider writes (D9): the player bar asks for one as soon as the track starts, so the
        // file usually exists; on a cold start it may take a moment.
        const QDir cache(ArtProvider::defaultCacheFolder());
        QImage image;
        for (const int size : {256, 600}) {
            const QString file = cache.filePath(QStringLiteral("%1_%2.jpg").arg(coverHash_).arg(size));
            if (QFile::exists(file) && image.load(file)) {
                break;
            }
        }
        if (!image.isNull()) {
            const QImage small =
                image.scaled(48, 48, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGBA8888);
            if (const auto c = ca::accentFromPixels(small.constBits(), small.width(), small.height(),
                                                    static_cast<int>(small.bytesPerLine()))) {
                artAccent_ = toQColor(*c);
            }
        } else if (++coverTries_ < kCoverTries) {
            coverRetry_.start();
        }
    }
    if (artAccent_ != before) {
        emit accentChanged();
    }
}

}  // namespace mp::app
