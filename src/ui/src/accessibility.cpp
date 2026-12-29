// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "accessibility.hpp"

#include "shell_widgets.hpp"

#include <QAccessible>
#include <QAccessibleWidget>

namespace hp::ui {

namespace {

class FaderAccessible final : public QAccessibleWidget, public QAccessibleValueInterface {
public:
    explicit FaderAccessible(Fader* fader) : QAccessibleWidget(fader, QAccessible::Slider) {}

    [[nodiscard]] Fader* fader() const { return static_cast<Fader*>(widget()); }

    void* interface_cast(QAccessible::InterfaceType t) override {
        if (t == QAccessible::ValueInterface) {
            return static_cast<QAccessibleValueInterface*>(this);
        }
        return QAccessibleWidget::interface_cast(t);
    }

    [[nodiscard]] QString text(QAccessible::Text t) const override {
        if (t == QAccessible::Value) {
            return fader()->valueText();
        }
        return QAccessibleWidget::text(t);
    }

    // Value interface, in decibels. The minimum (-60 dB) means silence.
    [[nodiscard]] QVariant currentValue() const override { return fader()->decibels(); }
    void setCurrentValue(const QVariant& value) override { fader()->setDecibels(value.toDouble()); }
    [[nodiscard]] QVariant maximumValue() const override { return Fader::kMaxTenths / 10.0; }
    [[nodiscard]] QVariant minimumValue() const override { return Fader::kMinTenths / 10.0; }
    [[nodiscard]] QVariant minimumStepSize() const override { return 0.1; }
};

class PositionAccessible final : public QAccessibleWidget {
public:
    explicit PositionAccessible(PositionDisplay* display) : QAccessibleWidget(display, QAccessible::StaticText) {}

    [[nodiscard]] QString text(QAccessible::Text t) const override {
        if (t == QAccessible::Value) {
            return static_cast<PositionDisplay*>(widget())->valueText();
        }
        if (t == QAccessible::Description) {
            return QObject::tr("Playhead position in minutes, seconds and milliseconds");
        }
        return QAccessibleWidget::text(t);
    }
};

QAccessibleInterface* factory(const QString& class_name, QObject* object) {
    if (object == nullptr || !object->isWidgetType()) {
        return nullptr;
    }
    if (class_name == QLatin1String("hp::ui::Fader")) {
        return new FaderAccessible(static_cast<Fader*>(object));
    }
    if (class_name == QLatin1String("hp::ui::PositionDisplay")) {
        return new PositionAccessible(static_cast<PositionDisplay*>(object));
    }
    return nullptr;
}

} // namespace

void install_accessibility() {
    static const bool installed = [] {
        QAccessible::installFactory(&factory);
        return true;
    }();
    (void)installed;
}

} // namespace hp::ui
