// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_plugin_api: sample-accurate events exchanged with a plugin during processing.

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

namespace hp::plugin {

enum class EventType : std::uint8_t {
    NoteOn = 0,
    NoteOff = 1,
    NoteChoke = 2,
    NoteEnd = 3,        ///< output only: the plugin finished a voice
    NoteExpression = 4,
    ParamValue = 5,
    Midi = 6,
};

/// Note expression kinds (the CLAP set, which covers the others the project plans to support).
enum class NoteExpression : std::uint8_t {
    Volume = 0,
    Pan = 1,
    Tuning = 2,
    Vibrato = 3,
    Expression = 4,
    Brightness = 5,
    Pressure = 6,
};

/// One event. A plain value type so that event lists can live in preallocated arrays. Fields
/// that do not apply to the type are ignored; -1 in port, channel, key or note_id means "any".
struct Event {
    std::uint32_t time = 0; ///< sample offset inside the block, 0 <= time < frames
    EventType type = EventType::NoteOn;
    NoteExpression expression = NoteExpression::Volume;
    std::uint8_t midi[3] = {0, 0, 0};
    std::int16_t port = 0;
    std::int16_t channel = 0;
    std::int16_t key = 0;
    std::int32_t note_id = -1;
    std::uint32_t param_id = 0;
    double value = 0.0; ///< velocity (0..1), expression value or parameter value

    [[nodiscard]] static Event note_on(std::uint32_t time, std::int16_t key, double velocity,
                                       std::int16_t channel = 0, std::int32_t note_id = -1) noexcept {
        Event e;
        e.time = time;
        e.type = EventType::NoteOn;
        e.key = key;
        e.channel = channel;
        e.note_id = note_id;
        e.value = velocity;
        return e;
    }
    [[nodiscard]] static Event note_off(std::uint32_t time, std::int16_t key, double velocity = 0.0,
                                        std::int16_t channel = 0, std::int32_t note_id = -1) noexcept {
        Event e = note_on(time, key, velocity, channel, note_id);
        e.type = EventType::NoteOff;
        return e;
    }
    [[nodiscard]] static Event param(std::uint32_t time, std::uint32_t id, double value) noexcept {
        Event e;
        e.time = time;
        e.type = EventType::ParamValue;
        e.param_id = id;
        e.port = -1;
        e.channel = -1;
        e.key = -1;
        e.value = value;
        return e;
    }
};

/// Fixed-capacity event list. Allocates once in the constructor; push() never allocates, locks
/// or throws, so it may be used on real-time threads. A full list counts the dropped event.
class EventBuffer {
public:
    explicit EventBuffer(std::size_t capacity)
        : storage_(std::make_unique<Event[]>(capacity)), capacity_(capacity) {}

    /// Real-time. Appends `event`; returns false (and counts it) when the list is full.
    bool push(const Event& event) noexcept {
        if (size_ == capacity_) {
            ++dropped_;
            return false;
        }
        storage_[size_++] = event;
        return true;
    }
    /// Real-time.
    void clear() noexcept { size_ = 0; }

    [[nodiscard]] std::span<const Event> events() const noexcept { return {storage_.get(), size_}; }
    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }
    [[nodiscard]] bool empty() const noexcept { return size_ == 0; }
    /// Events refused since construction.
    [[nodiscard]] std::uint64_t dropped() const noexcept { return dropped_; }

private:
    std::unique_ptr<Event[]> storage_;
    std::size_t capacity_ = 0;
    std::size_t size_ = 0;
    std::uint64_t dropped_ = 0;
};

} // namespace hp::plugin
