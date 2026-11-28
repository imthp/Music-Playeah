// Player, M11 part: output device, exclusive mode, DoP, ReplayGain settings and the signal path card.
#include "player.hpp"

#include <QCoreApplication>
#include <QMetaObject>
#include <QPointer>
#include <QSettings>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <thread>

#include "core/audio/output.hpp"
#include "core/format.hpp"
#include "platform/exclusive_output.hpp"

namespace mp::app {

using namespace core::audio;

namespace {

QVariantMap line(const QString& label, const QString& value) {
    return QVariantMap{{QStringLiteral("label"), label}, {QStringLiteral("value"), value}};
}

QString khz(int rate) { return QString::fromStdString(core::formatKilohertz(rate)); }

QString formatName(const OutputFormat& f) {
    if (f.format == SampleFormat::S32 && f.validBits == 24) {
        return QStringLiteral("24-bit in 32");
    }
    return QString::fromLatin1(sampleFormatName(f.format));
}

QString dbText(double db) {
    // U+2212 minus, like the rest of the UI's numbers.
    const QString n = QString::number(std::fabs(db), 'f', 1);
    return (db < 0 ? QStringLiteral("−") : db > 0 ? QStringLiteral("+") : QString()) + n + QStringLiteral(" dB");
}

}  // namespace

// ------------------------------------------------------------------ settings

void Player::loadAudioSettings() {
    QSettings s;
    s.beginGroup(QStringLiteral("audio"));
    output_.deviceId = s.value(QStringLiteral("device")).toString().toStdString();
    output_.exclusive = s.value(QStringLiteral("exclusive"), false).toBool() && exclusiveAvailable();
    output_.dop = s.value(QStringLiteral("dop"), false).toBool();
    rg_.mode = replayGainModeFromKey(s.value(QStringLiteral("replayGain"), QStringLiteral("off")).toString().toStdString());
    rg_.preampDb = std::clamp(s.value(QStringLiteral("preampDb"), 0.0).toDouble(), -12.0, 12.0);
    rg_.untaggedDb = std::clamp(s.value(QStringLiteral("untaggedDb"), 0.0).toDouble(), -12.0, 12.0);
    rg_.preventClipping = s.value(QStringLiteral("preventClipping"), true).toBool();
}

void Player::saveAudioSettings() const {
    QSettings s;
    s.beginGroup(QStringLiteral("audio"));
    s.setValue(QStringLiteral("device"), QString::fromStdString(output_.deviceId));
    s.setValue(QStringLiteral("exclusive"), output_.exclusive);
    s.setValue(QStringLiteral("dop"), output_.dop);
    s.setValue(QStringLiteral("replayGain"), QString::fromLatin1(replayGainModeKey(rg_.mode)));
    s.setValue(QStringLiteral("preampDb"), rg_.preampDb);
    s.setValue(QStringLiteral("untaggedDb"), rg_.untaggedDb);
    s.setValue(QStringLiteral("preventClipping"), rg_.preventClipping);
}

bool Player::exclusiveAvailable() const { return platform::exclusiveOutputAvailable(); }

void Player::applyOutput() {
    saveAudioSettings();
    engine_->setOutput(output_);  // the engine reopens the device and carries on from the same place
    emit outputChanged();
}

void Player::setOutputDevice(const QString& id) {
    if (id.toStdString() == output_.deviceId) return;
    output_.deviceId = id.toStdString();
    applyOutput();
}

void Player::setExclusive(bool on) {
    on = on && exclusiveAvailable();
    if (on == output_.exclusive) return;
    output_.exclusive = on;
    applyOutput();
}

void Player::setDop(bool on) {
    if (on == output_.dop) return;
    output_.dop = on;
    applyOutput();
}

QString Player::replayGain() const { return QString::fromLatin1(replayGainModeKey(rg_.mode)); }

void Player::applyReplayGain() {
    saveAudioSettings();
    engine_->setReplayGain(rg_);
    emit replayGainChanged();
}

void Player::setReplayGain(const QString& mode) {
    const auto m = replayGainModeFromKey(mode.toStdString());
    if (m == rg_.mode) return;
    rg_.mode = m;
    applyReplayGain();
}

void Player::setPreampDb(qreal db) {
    db = std::clamp(std::round(db * 2.0) / 2.0, -12.0, 12.0);  // half-dB steps
    if (db == rg_.preampDb) return;
    rg_.preampDb = db;
    applyReplayGain();
}

void Player::setUntaggedDb(qreal db) {
    db = std::clamp(std::round(db * 2.0) / 2.0, -12.0, 12.0);
    if (db == rg_.untaggedDb) return;
    rg_.untaggedDb = db;
    applyReplayGain();
}

void Player::setPreventClipping(bool on) {
    if (on == rg_.preventClipping) return;
    rg_.preventClipping = on;
    applyReplayGain();
}

void Player::refreshDevices() {
    if (listingDevices_) return;
    listingDevices_ = true;
    // miniaudio's device list talks to the audio service (COM on Windows): off the UI thread.
    QPointer<Player> self(this);
    std::thread([self] {
        std::string error;
        const auto devices = AudioOutput::listDevices(error);
        QVariantList list;
        for (const auto& d : devices) {
            list << QVariantMap{{QStringLiteral("id"), QString::fromStdString(d.id)},
                                {QStringLiteral("name"), QString::fromStdString(d.name)},
                                {QStringLiteral("isDefault"), d.isDefault}};
        }
        QMetaObject::invokeMethod(
            QCoreApplication::instance(), [self, list] {
                if (!self) return;
                self->listingDevices_ = false;
                self->outputDevices_ = list;
                emit self->outputDevicesChanged();
            },
            Qt::QueuedConnection);
    }).detach();
}

// ------------------------------------------------------------------ signal path

void Player::handleOutputChanged() { refreshSignalPath(engine_->status()); }

void Player::refreshSignalPath(const EngineStatus& s) {
    // deviceText: the device line under the volume / in Settings.
    QString device;
    if (!s.outputOpen) {
        device = s.exclusiveWanted ? QStringLiteral("Exclusive mode: the device is opened when playback starts")
                                   : QStringLiteral("No audio device");
    } else {
        device = QStringLiteral("%1 · %2 kHz · %3").arg(QString::fromStdString(s.output.deviceName), khz(s.output.sampleRate),
                                                        s.output.exclusive ? QStringLiteral("exclusive, ") + formatName(s.output)
                                                                           : QStringLiteral("shared"));
    }
    const QString note = QString::fromStdString(s.outputNote);

    QVariantList lines;
    if (s.hasTrack) {
        const TrackInfo& info = s.info;
        QStringList source{QString::fromStdString(info.codec)};
        if (info.dsd) {
            source << QStringLiteral("DSD%1").arg(info.sampleRate / 44'100);
        } else {
            if (info.bitDepth > 0) {
                source << QStringLiteral("%1-bit").arg(info.bitDepth);
            } else if (info.bitrateKbps > 0) {
                source << QStringLiteral("%1 kbps").arg(info.bitrateKbps);
            }
            source << khz(info.sampleRate) + QStringLiteral(" kHz");
        }
        source << (info.channels == 1   ? QStringLiteral("mono")
                   : info.channels == 2 ? QStringLiteral("stereo")
                                        : QStringLiteral("%1 channels").arg(info.channels));
        lines << line(QStringLiteral("Source"), source.join(QStringLiteral(" · ")));

        if (rg_.mode != ReplayGainMode::Off) {
            QString gain;
            if (s.dop) {
                gain = QStringLiteral("Not applied to DSD (DoP)");
            } else if (s.gain.source == GainDecision::Source::Untagged) {
                gain = dbText(s.gain.db) + QStringLiteral(" · no tags");
            } else {
                gain = dbText(s.gain.db) + QStringLiteral(" · ") + QString::fromLatin1(gainSourceName(s.gain.source));
                if (s.gain.limited) gain += QStringLiteral(" · limited by peak");
            }
            lines << line(QStringLiteral("ReplayGain"), gain);
        }

        QString resample = QStringLiteral("None");
        const int out = s.output.sampleRate;
        if (s.dop) {
            resample = QStringLiteral("None (DSD as DoP)");
        } else if (info.dsd) {
            resample = QStringLiteral("DSD → PCM %1 kHz").arg(khz(out));
        } else if (out > 0 && info.sampleRate != out) {
            resample = QStringLiteral("%1 → %2 kHz").arg(khz(info.sampleRate), khz(out));
        }
        lines << line(QStringLiteral("Resample"), resample);

        if (s.outputOpen) {
            lines << line(QStringLiteral("Output"), QStringLiteral("%1 · %2 · %3 / %4 kHz")
                                                        .arg(QString::fromStdString(s.output.deviceName),
                                                             QString::fromStdString(s.output.api), formatName(s.output),
                                                             khz(out)));
        }
        QStringList why;
        for (const auto& r : s.path.reasons) why << QString::fromStdString(r);
        lines << line(QStringLiteral("Result"), s.path.bitPerfect ? QStringLiteral("Bit-perfect") : why.join(QStringLiteral(" · ")));
        if (!note.isEmpty()) {
            lines << line(QStringLiteral("Note"), note);
        }
    }

    // One string of everything shown, so the 10 Hz poll only emits when something really changed.
    QString key = device + QLatin1Char('|') + note + QLatin1Char('|') + (s.path.bitPerfect ? QLatin1Char('1') : QLatin1Char('0'));
    for (const auto& l : lines) key += QLatin1Char('|') + l.toMap().value(QStringLiteral("value")).toString();
    if (key == pathKey_) return;
    pathKey_ = key;

    const bool outputMoved = device != deviceText_ || note != outputNote_;
    deviceText_ = device;
    outputNote_ = note;
    signalPath_ = lines;
    bitPerfect_ = s.hasTrack && s.path.bitPerfect;
    emit signalPathChanged();
    if (outputMoved) emit outputChanged();
}

}  // namespace mp::app
