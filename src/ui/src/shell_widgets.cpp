// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "shell_widgets.hpp"

#include "timeline_model.hpp"

#include <QAccessible>
#include <QHBoxLayout>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace hp::ui {

// ---- Fader --------------------------------------------------------------------------------------

Fader::Fader(QWidget* parent) : QSlider(Qt::Vertical, parent) {
    setRange(kMinTenths, kMaxTenths);
    setSingleStep(5);
    setPageStep(60);
    setTickPosition(QSlider::TicksBothSides);
    setTickInterval(60);
    setValue(0);
    setMinimumHeight(120);
    connect(this, &QSlider::valueChanged, this, [this] {
        QAccessibleValueChangeEvent event(this, decibels());
        QAccessible::updateAccessibility(&event);
    });
}

void Fader::setDecibels(double db) {
    setValue(static_cast<int>(std::lround(std::clamp(db, -60.0, 6.0) * 10.0)));
}

float Fader::linearGain() const noexcept {
    if (value() <= kMinTenths) {
        return 0.0f;
    }
    return static_cast<float>(std::pow(10.0, decibels() / 20.0));
}

QString Fader::valueText() const {
    if (value() <= kMinTenths) {
        return tr("-inf dB");
    }
    return tr("%1 dB").arg(decibels(), 0, 'f', 1);
}

int Fader::tenthsForGain(double linear) noexcept {
    if (!(linear > 0.0) || !std::isfinite(linear)) {
        return kMinTenths;
    }
    const double db = 20.0 * std::log10(linear);
    return static_cast<int>(std::lround(std::clamp(db, -60.0, 6.0) * 10.0));
}

// ---- PositionDisplay ----------------------------------------------------------------------------

PositionDisplay::PositionDisplay(QWidget* parent) : QLabel(parent) {
    setObjectName(QStringLiteral("positionDisplay"));
    setAccessibleName(tr("Position"));
    setFocusPolicy(Qt::TabFocus);
    setMinimumWidth(110);
    setAlignment(Qt::AlignCenter);
    setText(format(0, 48000.0));
}

QString PositionDisplay::format(std::int64_t frame, double sample_rate) {
    const double rate = sample_rate > 0.0 ? sample_rate : 48000.0;
    const auto ms = static_cast<std::int64_t>(static_cast<double>(std::max<std::int64_t>(0, frame)) * 1000.0 / rate);
    const std::int64_t minutes = ms / 60000;
    const std::int64_t seconds = (ms / 1000) % 60;
    const std::int64_t millis = ms % 1000;
    return QStringLiteral("%1:%2.%3")
        .arg(minutes, 2, 10, QLatin1Char('0'))
        .arg(seconds, 2, 10, QLatin1Char('0'))
        .arg(millis, 3, 10, QLatin1Char('0'));
}

void PositionDisplay::setPosition(std::int64_t frame, double sample_rate) {
    const QString t = format(frame, sample_rate);
    if (t != text()) {
        setText(t);
        QAccessibleValueChangeEvent event(this, t);
        QAccessible::updateAccessibility(&event);
    }
}

// ---- TransportBar -------------------------------------------------------------------------------

namespace {

QToolButton* make_button(QWidget* parent, const QString& object_name, const QString& text, const QString& name,
                         const QString& description) {
    auto* b = new QToolButton(parent);
    b->setObjectName(object_name);
    b->setText(text);
    b->setAccessibleName(name);
    b->setAccessibleDescription(description);
    b->setToolTip(description);
    b->setToolButtonStyle(Qt::ToolButtonTextOnly);
    b->setFocusPolicy(Qt::StrongFocus);
    b->setMinimumWidth(56);
    return b;
}

} // namespace

TransportBar::TransportBar(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("transportBar"));
    setAccessibleName(tr("Transport"));
    rewind_ = make_button(this, QStringLiteral("rewindButton"), tr("|<"), tr("Return to start"),
                          tr("Moves the playhead to the start"));
    play_ = make_button(this, QStringLiteral("playButton"), tr("Play"), tr("Play"), tr("Starts playback"));
    play_->setCheckable(true);
    stop_ = make_button(this, QStringLiteral("stopButton"), tr("Stop"), tr("Stop"), tr("Stops playback"));
    record_ = make_button(this, QStringLiteral("recordButton"), tr("Rec"), tr("Record"),
                          tr("Arms recording (no input device is used in this build)"));
    record_->setCheckable(true);
    position_ = new PositionDisplay(this);
    state_ = new QLabel(tr("Stopped"), this);
    state_->setObjectName(QStringLiteral("transportState"));
    state_->setAccessibleName(tr("Transport state"));

    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(6, 4, 6, 4);
    layout->addWidget(rewind_);
    layout->addWidget(play_);
    layout->addWidget(stop_);
    layout->addWidget(record_);
    layout->addSpacing(12);
    layout->addWidget(position_);
    layout->addWidget(state_);
    layout->addStretch(1);

    connect(rewind_, &QToolButton::clicked, this, &TransportBar::rewindRequested);
    connect(play_, &QToolButton::clicked, this, [this](bool checked) {
        if (checked) {
            emit playRequested();
        } else {
            emit stopRequested();
        }
    });
    connect(stop_, &QToolButton::clicked, this, &TransportBar::stopRequested);
    connect(record_, &QToolButton::toggled, this, &TransportBar::recordToggled);
}

void TransportBar::setPlaying(bool playing) {
    play_->setChecked(playing);
    state_->setText(playing ? tr("Playing") : tr("Stopped"));
}

// ---- TrackListModel -----------------------------------------------------------------------------

TrackListModel::TrackListModel(QObject* parent) : QAbstractListModel(parent) {}

void TrackListModel::setTracks(const TimelineModel* model) {
    beginResetModel();
    rows_.clear();
    if (model != nullptr) {
        for (const TimelineTrack& t : model->tracks) {
            Row r;
            r.name = QString::fromStdString(t.name);
            switch (t.role) {
            case TrackRole::audio: r.kind = tr("Audio track"); break;
            case TrackRole::instrument: r.kind = tr("Instrument track"); break;
            case TrackRole::bus: r.kind = tr("Bus"); break;
            }
            r.muted = t.mute;
            r.soloed = t.solo;
            rows_.push_back(r);
        }
    }
    endResetModel();
}

void TrackListModel::setFlags(int row, bool armed, bool muted, bool soloed) {
    if (row < 0 || row >= rowCount()) {
        return;
    }
    Row& r = rows_[static_cast<std::size_t>(row)];
    r.armed = armed;
    r.muted = muted;
    r.soloed = soloed;
    const QModelIndex i = index(row);
    emit dataChanged(i, i);
}

int TrackListModel::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : static_cast<int>(rows_.size());
}

QString TrackListModel::describe(const Row& row) {
    QStringList parts{row.kind};
    if (row.armed) {
        parts << tr("armed");
    }
    if (row.muted) {
        parts << tr("muted");
    }
    if (row.soloed) {
        parts << tr("soloed");
    }
    return parts.join(QStringLiteral(", "));
}

QVariant TrackListModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() >= rowCount()) {
        return {};
    }
    const Row& r = rows_[static_cast<std::size_t>(index.row())];
    switch (role) {
    case Qt::DisplayRole:
    case Qt::AccessibleTextRole: return r.name;
    case Qt::ToolTipRole:
    case Qt::AccessibleDescriptionRole: return describe(r);
    default: return {};
    }
}

// ---- MixerStrip ---------------------------------------------------------------------------------

namespace {

QToolButton* make_toggle(QWidget* parent, const QString& letter, const QString& name, const QString& tip) {
    auto* b = new QToolButton(parent);
    b->setText(letter);
    b->setCheckable(true);
    b->setAccessibleName(name);
    b->setToolTip(tip);
    b->setFocusPolicy(Qt::StrongFocus);
    b->setFixedWidth(26);
    return b;
}

} // namespace

MixerStrip::MixerStrip(const QString& name, bool master, QWidget* parent) : QWidget(parent), name_(name) {
    setObjectName(master ? QStringLiteral("masterStrip") : QStringLiteral("strip:%1").arg(name));
    setAccessibleName(tr("Channel %1").arg(name));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);
    auto* label = new QLabel(name, this);
    label->setAlignment(Qt::AlignCenter);
    label->setMaximumWidth(84);
    layout->addWidget(label);
    if (!master) {
        auto* toggles = new QHBoxLayout;
        arm_ = make_toggle(this, tr("R"), tr("Arm %1").arg(name), tr("Record arm"));
        mute_ = make_toggle(this, tr("M"), tr("Mute %1").arg(name), tr("Mute"));
        solo_ = make_toggle(this, tr("S"), tr("Solo %1").arg(name), tr("Solo"));
        toggles->addWidget(arm_);
        toggles->addWidget(mute_);
        toggles->addWidget(solo_);
        layout->addLayout(toggles);
        for (QToolButton* b : {arm_, mute_, solo_}) {
            connect(b, &QToolButton::toggled, this, &MixerStrip::changed);
        }
    }
    fader_ = new Fader(this);
    fader_->setObjectName(master ? QStringLiteral("masterFader") : QStringLiteral("fader:%1").arg(name));
    fader_->setAccessibleName(tr("Volume %1").arg(name));
    layout->addWidget(fader_, 1, Qt::AlignHCenter);
    value_ = new QLabel(fader_->valueText(), this);
    value_->setAlignment(Qt::AlignCenter);
    layout->addWidget(value_);
    connect(fader_, &QSlider::valueChanged, this, [this] {
        value_->setText(fader_->valueText());
        emit changed();
    });
    setFixedWidth(92);
}

} // namespace hp::ui
