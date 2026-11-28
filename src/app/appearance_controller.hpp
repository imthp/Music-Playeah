#pragma once

#include <QColor>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

namespace mp::app {

// Exposed to QML as the singleton `Appearance` (M10, SPEC §10 "Appearance options", D14, D45, D99).
// Theme.qml reads `accent`, `fontDisplay` and `fontUi` from here, so components never change. All choices are
// remembered (QSettings, group "appearance").
class AppearanceController : public QObject {
    Q_OBJECT
    QML_NAMED_ELEMENT(Appearance)
    QML_SINGLETON

    // The colour the user picked ("#RRGGBB", a preset or custom). Setting it stores what was given; `accent` is the
    // usable form (made lighter when it would not read on the dark UI).
    Q_PROPERTY(QString accentChoice READ accentChoice WRITE setAccentChoice NOTIFY accentChanged)
    // "Match album art": while on, `accent` follows the playing track's cover (grey covers keep the chosen colour).
    Q_PROPERTY(bool matchArt READ matchArt WRITE setMatchArt NOTIFY accentChanged)
    // What Theme.accent uses.
    Q_PROPERTY(QColor accent READ accent NOTIFY accentChanged)
    // True while `accent` comes from the cover.
    Q_PROPERTY(bool accentFromArt READ accentFromArt NOTIFY accentChanged)
    // [{name, color}] in order; the first is the default.
    Q_PROPERTY(QVariantList presets READ presets CONSTANT)
    // "bar" (default, always works) or "waveform" (D15, D100).
    Q_PROPERTY(QString progressStyle READ progressStyle WRITE setProgressStyle NOTIFY progressStyleChanged)
    // Effective families: the saved one when it is installed, else the bundled Inter.
    Q_PROPERTY(QString fontDisplay READ fontDisplay WRITE setFontDisplay NOTIFY fontsChanged)
    Q_PROPERTY(QString fontUi READ fontUi WRITE setFontUi NOTIFY fontsChanged)
    Q_PROPERTY(QString bundledFont READ bundledFont CONSTANT)

public:
    explicit AppearanceController(QObject* parent = nullptr);

    QString accentChoice() const { return accentChoice_; }
    void setAccentChoice(const QString& hex);
    bool matchArt() const { return matchArt_; }
    void setMatchArt(bool on);
    QColor accent() const;
    bool accentFromArt() const { return matchArt_ && artAccent_.isValid(); }
    QVariantList presets() const;
    QString progressStyle() const { return progressStyle_; }
    void setProgressStyle(const QString& style);
    QString fontDisplay() const;
    void setFontDisplay(const QString& family);
    QString fontUi() const;
    void setFontUi(const QString& family);
    QString bundledFont() const { return QStringLiteral("Inter"); }

    // The bundled Inter first, then every installed family (sorted, no duplicates, no vertical "@" families).
    Q_INVOKABLE QStringList fontFamilies() const;
    // "#RRGGBB" as it would be used (made readable), or "" when `hex` is not a colour. For the custom colour preview.
    Q_INVOKABLE QString usableColor(const QString& hex) const;
    // Hue 0..360, saturation and lightness 0..1 -> "#RRGGBB" (the custom picker's sliders).
    Q_INVOKABLE QString colorFromHsl(qreal hue, qreal saturation, qreal lightness) const;
    // "#RRGGBB" -> {h, s, l} for placing the sliders, or {} when not a colour.
    Q_INVOKABLE QVariantMap hslOf(const QString& hex) const;
    Q_INVOKABLE void resetFonts();

    // The playing album's art hash (main.cpp passes Player.current.albumArtHash on every track change).
    void setCoverHash(const QString& hash);

signals:
    void accentChanged();
    void progressStyleChanged();
    void fontsChanged();

private:
    void loadArtAccent();
    QString familyOrBundled(const QString& family) const;

    QString accentChoice_;
    bool matchArt_ = false;
    QColor artAccent_;  // invalid = none (grey cover, no cover, or not loaded yet)
    QString coverHash_;
    int coverTries_ = 0;
    QTimer coverRetry_;  // the thumbnail file may not exist yet when a track starts
    QString progressStyle_ = QStringLiteral("bar");
    QString fontDisplay_;
    QString fontUi_;
};

}  // namespace mp::app
