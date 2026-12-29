// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Widgets of the shell: transport bar, track list model, mixer strips and fader.
//
// Every interactive control has an accessible name that says what it acts on ("Mute Kick",
// "Volume Kick"); the fader and the position display have custom accessible interfaces
// (accessibility.cpp) that report their values in user terms (decibels, time).

#pragma once

#include <QAbstractListModel>
#include <QLabel>
#include <QSlider>
#include <QString>
#include <QToolButton>
#include <QWidget>

#include <cstdint>
#include <vector>

namespace hp::ui {

struct TimelineModel;

/// Volume fader: the slider value is tenths of a decibel, from -60.0 dB (shown as minus infinity,
/// silence) to +6.0 dB.
class Fader final : public QSlider {
    Q_OBJECT
public:
    static constexpr int kMinTenths = -600;
    static constexpr int kMaxTenths = 60;

    explicit Fader(QWidget* parent = nullptr);

    [[nodiscard]] double decibels() const noexcept { return value() / 10.0; }
    void setDecibels(double db);
    /// Linear gain of the current value (0 at the minimum).
    [[nodiscard]] float linearGain() const noexcept;
    /// "-6.0 dB", or "-inf dB" at the minimum.
    [[nodiscard]] QString valueText() const;

    [[nodiscard]] static int tenthsForGain(double linear) noexcept;
};

/// Time display of the transport ("00:01.250").
class PositionDisplay final : public QLabel {
    Q_OBJECT
public:
    explicit PositionDisplay(QWidget* parent = nullptr);
    void setPosition(std::int64_t frame, double sample_rate);
    [[nodiscard]] QString valueText() const { return text(); }
    [[nodiscard]] static QString format(std::int64_t frame, double sample_rate);
};

class TransportBar final : public QWidget {
    Q_OBJECT
public:
    explicit TransportBar(QWidget* parent = nullptr);

    [[nodiscard]] QToolButton* playButton() const noexcept { return play_; }
    [[nodiscard]] QToolButton* stopButton() const noexcept { return stop_; }
    [[nodiscard]] QToolButton* recordButton() const noexcept { return record_; }
    [[nodiscard]] QToolButton* rewindButton() const noexcept { return rewind_; }
    [[nodiscard]] PositionDisplay* position() const noexcept { return position_; }

    void setPlaying(bool playing);

signals:
    void playRequested();
    void stopRequested();
    void rewindRequested();
    void recordToggled(bool on);

private:
    QToolButton* rewind_;
    QToolButton* play_;
    QToolButton* stop_;
    QToolButton* record_;
    PositionDisplay* position_;
    QLabel* state_;
};

/// Rows of the track list: one per track, named after the track.
class TrackListModel final : public QAbstractListModel {
    Q_OBJECT
public:
    explicit TrackListModel(QObject* parent = nullptr);

    void setTracks(const TimelineModel* model);
    void setFlags(int row, bool armed, bool muted, bool soloed);

    [[nodiscard]] int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;

private:
    struct Row {
        QString name;
        QString kind;
        bool armed = false;
        bool muted = false;
        bool soloed = false;
    };
    [[nodiscard]] static QString describe(const Row& row);
    std::vector<Row> rows_;
};

/// One mixer channel strip: name, arm/mute/solo toggles, fader and its value label.
class MixerStrip final : public QWidget {
    Q_OBJECT
public:
    /// The master strip has only a fader; its toggle accessors return null.
    MixerStrip(const QString& name, bool master, QWidget* parent = nullptr);

    [[nodiscard]] QToolButton* armButton() const noexcept { return arm_; }
    [[nodiscard]] QToolButton* muteButton() const noexcept { return mute_; }
    [[nodiscard]] QToolButton* soloButton() const noexcept { return solo_; }
    [[nodiscard]] Fader* fader() const noexcept { return fader_; }
    [[nodiscard]] const QString& trackName() const noexcept { return name_; }

signals:
    void changed();

private:
    QString name_;
    QToolButton* arm_ = nullptr;
    QToolButton* mute_ = nullptr;
    QToolButton* solo_ = nullptr;
    Fader* fader_ = nullptr;
    QLabel* value_ = nullptr;
};

} // namespace hp::ui
