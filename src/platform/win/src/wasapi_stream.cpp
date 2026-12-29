// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// WASAPI render stream: initialisation (format and period negotiation), the event-driven render
// thread and session notifications.

#include "wasapi_internal.hpp"

#include "hp/audio/sample_format.hpp"
#include "hp/platform/win/win.hpp"
#include "hp/rt/callback_gate.hpp"
#include "hp/rt/fpenv.hpp"

#include <algorithm>
#include <cstring>

namespace hp::platform::win::detail {

namespace {

audio::DisconnectReason map_reason(AudioSessionDisconnectReason reason) noexcept {
    switch (reason) {
    case DisconnectReasonDeviceRemoval:
        return audio::DisconnectReason::DeviceRemoved;
    case DisconnectReasonServerShutdown:
        return audio::DisconnectReason::ServerShutdown;
    case DisconnectReasonFormatChanged:
        return audio::DisconnectReason::FormatChanged;
    case DisconnectReasonSessionLogoff:
        return audio::DisconnectReason::SessionLogoff;
    case DisconnectReasonSessionDisconnected:
        return audio::DisconnectReason::SessionDisconnected;
    case DisconnectReasonExclusiveModeOverride:
        return audio::DisconnectReason::ExclusiveOverride;
    }
    return audio::DisconnectReason::Unknown;
}

audio::OpenResult failure(HRESULT hr, const char* where) {
    audio::OpenResult r;
    r.error = classify_open_error(static_cast<std::int32_t>(hr));
    r.code = static_cast<std::int32_t>(hr);
    r.message = std::string(where) + ": " + hresult_name(static_cast<std::int32_t>(hr));
    return r;
}

audio::OpenResult failure(audio::OpenError error, HRESULT hr, const std::string& message) {
    audio::OpenResult r;
    r.error = error;
    r.code = static_cast<std::int32_t>(hr);
    r.message = message;
    return r;
}

} // namespace

// ---- session notifications ----------------------------------------------------------------------

// The audio service calls OnSessionDisconnected on a thread of its own, and nothing documents
// that UnregisterAudioSessionNotification waits for a call that is already running. A call that
// has passed the gate keeps detach() (and so the stream's destruction) waiting until it is done.
class SessionEvents final : public IAudioSessionEvents {
public:
    explicit SessionEvents(WasapiStream* owner) noexcept : owner_(owner) {}

    /// Not real-time. After it returns, no notification uses the owner any more.
    void detach() noexcept { gate_.close(); }

    ULONG STDMETHODCALLTYPE AddRef() override { return refs_.fetch_add(1, std::memory_order_relaxed) + 1; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG left = refs_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (left == 0) {
            delete this;
        }
        return left;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (out == nullptr) {
            return E_POINTER;
        }
        if (iid == detail::iid_of<IUnknown>() || iid == detail::iid_of<IAudioSessionEvents>()) {
            *out = static_cast<IAudioSessionEvents*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE OnDisplayNameChanged(LPCWSTR, LPCGUID) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnIconPathChanged(LPCWSTR, LPCGUID) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnSimpleVolumeChanged(float, BOOL, LPCGUID) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnChannelVolumeChanged(DWORD, float*, DWORD, LPCGUID) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnGroupingParamChanged(LPCGUID, LPCGUID) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnStateChanged(AudioSessionState) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnSessionDisconnected(AudioSessionDisconnectReason reason) override {
        if (gate_.enter()) {
            if (void (*hook)() = session_notification_hook.load(std::memory_order_acquire); hook != nullptr) {
                hook();
            }
            owner_->post(audio::StreamEventKind::Disconnected, map_reason(reason), S_OK);
            gate_.leave();
        }
        return S_OK;
    }

private:
    ~SessionEvents() = default;
    std::atomic<ULONG> refs_{1};
    WasapiStream* const owner_;
    rt::CallbackGate gate_;
};

// ---- stream -------------------------------------------------------------------------------------

WasapiStream::WasapiStream(const WasapiOptions& options, audio::IRenderCallback& callback)
    : options_(options), callback_(callback), events_(options.stream_event_capacity == 0 ? 64 : options.stream_event_capacity) {}

WasapiStream::~WasapiStream() {
    stop();
    release();
}

void WasapiStream::post(audio::StreamEventKind kind, audio::DisconnectReason reason, HRESULT code) noexcept {
    audio::StreamEvent e;
    e.kind = kind;
    e.reason = reason;
    e.code = static_cast<std::int32_t>(code);
    e.ticks = qpc_now();
    if (!events_.try_push(e)) {
        events_dropped_.fetch_add(1, std::memory_order_relaxed);
    }
}

IAudioSessionEvents* WasapiStream::session_events() const noexcept { return session_events_; }

void WasapiStream::fail(HRESULT hr) noexcept {
    const bool lost = hr == AUDCLNT_E_DEVICE_INVALIDATED || hr == AUDCLNT_E_RESOURCES_INVALIDATED ||
                      hr == AUDCLNT_E_SERVICE_NOT_RUNNING;
    post(lost ? audio::StreamEventKind::DeviceLost : audio::StreamEventKind::Error, audio::DisconnectReason::Unknown, hr);
}

audio::OpenResult WasapiStream::initialize(IMMDevice* device, const audio::StreamRequest& request) {
    release();
    {
        LPWSTR id = nullptr;
        if (SUCCEEDED(device->GetId(&id)) && id != nullptr) {
            format_.device_id = to_utf8(id);
        }
        CoTaskMemFree(id);
    }
    HRESULT hr = activate_client(device, client_, client3_);
    if (FAILED(hr)) {
        return failure(hr, "activate audio client");
    }
    CoTaskMemPtr<WAVEFORMATEX> mix;
    hr = client_->GetMixFormat(&mix.p);
    if (FAILED(hr) || mix.p == nullptr) {
        return failure(FAILED(hr) ? hr : E_POINTER, "read the mix format");
    }
    REFERENCE_TIME default_period = 0;
    REFERENCE_TIME min_period = 0;
    hr = client_->GetDevicePeriod(&default_period, &min_period);
    if (FAILED(hr)) {
        return failure(hr, "read the device period");
    }
    format_.mode = request.mode;
    format_.channels = request.channels == 0 ? 2 : std::min<std::uint32_t>(request.channels, 8);
    format_.device_channels = mix.p->nChannels;
    if (format_.device_channels == 0) {
        return failure(audio::OpenError::UnsupportedFormat, E_FAIL, "mix format has no channels");
    }
    audio::OpenResult result = request.mode == audio::ShareMode::Exclusive
                                   ? initialize_exclusive(device, request, mix.p, min_period)
                                   : initialize_shared(device, request, mix.p, default_period);
    if (!result.ok()) {
        release();
        return result;
    }
    result = finish_initialize(request);
    if (!result.ok()) {
        release();
    }
    return result;
}

audio::OpenResult WasapiStream::initialize_shared(IMMDevice* device, const audio::StreamRequest& request,
                                                  const WAVEFORMATEX* mix, REFERENCE_TIME default_period) {
    const std::optional<audio::SampleFormat> mix_format = sample_format_of(mix);
    if (!mix_format) {
        return failure(audio::OpenError::UnsupportedFormat, AUDCLNT_E_UNSUPPORTED_FORMAT,
                       "the shared-mode mix format is not one this back end converts");
    }
    const std::uint32_t mix_rate = mix->nSamplesPerSec;
    const bool convert = request.sample_rate != 0 && request.sample_rate != mix_rate && request.allow_rate_conversion;

    if (convert) {
        // System sample-rate conversion: the legacy initialisation path with conversion flags.
        const WAVEFORMATEXTENSIBLE wanted = make_format(audio::SampleFormat::Float32, request.sample_rate,
                                                        mix->nChannels, channel_mask_of(mix));
        const DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                            AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        const HRESULT hr = client_->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 0, 0,
                                               reinterpret_cast<const WAVEFORMATEX*>(&wanted), nullptr);
        if (FAILED(hr)) {
            return failure(hr, "initialise shared stream with rate conversion");
        }
        format_.device_format = audio::SampleFormat::Float32;
        format_.sample_rate = request.sample_rate;
        format_.period_frames = audio::hns_to_frames(default_period, request.sample_rate);
        format_.rate_converted = true;
        return audio::OpenResult{audio::OpenError::None, 0, {}, {}};
    }

    format_.device_format = *mix_format;
    format_.sample_rate = mix_rate;
    if (client3_) {
        UINT32 default_frames = 0;
        UINT32 fundamental = 0;
        UINT32 min_frames = 0;
        UINT32 max_frames = 0;
        HRESULT hr = client3_->GetSharedModeEnginePeriod(mix, &default_frames, &fundamental, &min_frames, &max_frames);
        if (SUCCEEDED(hr)) {
            UINT32 period = audio::choose_shared_period(request.period_frames, fundamental, min_frames, max_frames);
            if (period == 0) {
                period = default_frames;
            }
            hr = client3_->InitializeSharedAudioStream(AUDCLNT_STREAMFLAGS_EVENTCALLBACK, period, mix, nullptr);
            if (hr == AUDCLNT_E_ENGINE_PERIODICITY_LOCKED) {
                // Another stream fixed the engine period: use it (and say so).
                CoTaskMemPtr<WAVEFORMATEX> current;
                UINT32 locked = 0;
                if (SUCCEEDED(client3_->GetCurrentSharedModeEnginePeriod(&current.p, &locked)) && locked != 0) {
                    hr = activate_client(device, client_, client3_);
                    if (SUCCEEDED(hr) && client3_) {
                        period = locked;
                        hr = client3_->InitializeSharedAudioStream(AUDCLNT_STREAMFLAGS_EVENTCALLBACK, period, mix,
                                                                    nullptr);
                        format_.period_locked = SUCCEEDED(hr);
                    }
                }
            }
            if (SUCCEEDED(hr)) {
                format_.period_frames = period;
                return audio::OpenResult{audio::OpenError::None, 0, {}, {}};
            }
        }
        // Fall back to the standard shared-mode path on a fresh client.
        hr = activate_client(device, client_, client3_);
        if (FAILED(hr)) {
            return failure(hr, "re-activate audio client");
        }
    }
    const HRESULT hr = client_->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 0, 0, mix, nullptr);
    if (FAILED(hr)) {
        return failure(hr, "initialise shared stream");
    }
    format_.period_frames = audio::hns_to_frames(default_period, mix_rate);
    return audio::OpenResult{audio::OpenError::None, 0, {}, {}};
}

audio::OpenResult WasapiStream::initialize_exclusive(IMMDevice* device, const audio::StreamRequest& request,
                                                     const WAVEFORMATEX* mix, REFERENCE_TIME min_period) {
    if (!options_.allow_exclusive) {
        return failure(audio::OpenError::ExclusiveNotAllowed, AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED,
                       "exclusive mode is not enabled in the back-end options");
    }
    const std::uint32_t rate = request.sample_rate != 0 ? request.sample_rate : mix->nSamplesPerSec;
    const std::uint32_t channels = mix->nChannels;
    const std::uint32_t mask = channel_mask_of(mix);
    std::optional<WAVEFORMATEXTENSIBLE> chosen;
    for (const audio::SampleFormat f : audio::kExclusiveFormatOrder) {
        const WAVEFORMATEXTENSIBLE candidate = make_format(f, rate, channels, mask);
        if (client_->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, reinterpret_cast<const WAVEFORMATEX*>(&candidate),
                                       nullptr) == S_OK) {
            chosen = candidate;
            format_.device_format = f;
            break;
        }
    }
    if (!chosen) {
        return failure(audio::OpenError::UnsupportedFormat, AUDCLNT_E_UNSUPPORTED_FORMAT,
                       "no exclusive-mode format at " + std::to_string(rate) + " Hz");
    }
    const std::uint32_t min_frames = audio::hns_to_frames(min_period, rate);
    const std::uint32_t period = audio::choose_exclusive_period(request.period_frames, min_frames);
    REFERENCE_TIME duration = audio::frames_to_hns(period, rate);
    const auto* wfx = reinterpret_cast<const WAVEFORMATEX*>(&*chosen);
    HRESULT hr = client_->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, duration, duration,
                                     wfx, nullptr);
    if (hr == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED) {
        // The device wants an aligned buffer: read the size it offers, then initialise a new client
        // with exactly that duration.
        UINT32 aligned = 0;
        hr = client_->GetBufferSize(&aligned);
        if (FAILED(hr) || aligned == 0) {
            return failure(FAILED(hr) ? hr : AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED, "read the aligned buffer size");
        }
        hr = activate_client(device, client_, client3_);
        if (FAILED(hr)) {
            return failure(hr, "re-activate audio client for alignment");
        }
        duration = audio::frames_to_hns(aligned, rate);
        hr = client_->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, duration, duration,
                                 wfx, nullptr);
        format_.aligned_retry = true;
    }
    if (FAILED(hr)) {
        return failure(hr, "initialise exclusive stream");
    }
    format_.sample_rate = rate;
    format_.period_frames = period;
    return audio::OpenResult{audio::OpenError::None, 0, {}, {}};
}

audio::OpenResult WasapiStream::finish_initialize(const audio::StreamRequest& request) {
    (void)request;
    buffer_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (buffer_event_ == nullptr || stop_event_ == nullptr) {
        return failure(HRESULT_FROM_WIN32(GetLastError()), "create events");
    }
    HRESULT hr = client_->SetEventHandle(buffer_event_);
    if (FAILED(hr)) {
        return failure(hr, "set the event handle");
    }
    UINT32 buffer = 0;
    hr = client_->GetBufferSize(&buffer);
    if (FAILED(hr) || buffer == 0) {
        return failure(FAILED(hr) ? hr : E_FAIL, "read the buffer size");
    }
    format_.buffer_frames = buffer;
    if (format_.mode == audio::ShareMode::Exclusive) {
        format_.period_frames = buffer; // event-driven exclusive mode: one buffer per event
    }
    if (format_.period_frames == 0 || format_.period_frames > buffer) {
        format_.period_frames = buffer;
    }
    REFERENCE_TIME latency = 0;
    if (SUCCEEDED(client_->GetStreamLatency(&latency))) {
        format_.output_latency_frames = buffer + audio::hns_to_frames(latency, format_.sample_rate);
    } else {
        format_.output_latency_frames = buffer;
    }
    hr = client_->GetService(detail::iid_of<IAudioRenderClient>(), reinterpret_cast<void**>(render_.ReleaseAndGetAddressOf()));
    if (FAILED(hr)) {
        return failure(hr, "get the render client");
    }
    if (SUCCEEDED(client_->GetService(detail::iid_of<IAudioSessionControl>(),
                                      reinterpret_cast<void**>(session_.ReleaseAndGetAddressOf())))) {
        session_events_ = new SessionEvents(this);
        if (FAILED(session_->RegisterAudioSessionNotification(session_events_))) {
            session_events_->detach();
            session_events_->Release();
            session_events_ = nullptr;
        }
    }
    frame_bytes_ = audio::container_bytes(format_.device_format) * format_.device_channels;
    chunk_frames_ = format_.mode == audio::ShareMode::Exclusive ? buffer : format_.period_frames;
    format_.max_callback_frames = chunk_frames_;
    scratch_.assign(static_cast<std::size_t>(chunk_frames_) * format_.channels, 0.0f);
    rows_.resize(format_.channels);
    for (std::uint32_t c = 0; c < format_.channels; ++c) {
        rows_[c] = scratch_.data() + static_cast<std::size_t>(c) * chunk_frames_;
    }
    budget_ticks_ = static_cast<std::uint64_t>(static_cast<double>(format_.period_frames) /
                                               static_cast<double>(format_.sample_rate) *
                                               static_cast<double>(qpc_frequency()));
    initialized_ = true;
    return audio::OpenResult{audio::OpenError::None, 0, {}, format_};
}

void WasapiStream::release() noexcept {
    if (session_events_ != nullptr) {
        session_events_->detach();
        if (session_) {
            (void)session_->UnregisterAudioSessionNotification(session_events_);
        }
        session_events_->Release();
        session_events_ = nullptr;
    }
    session_.Reset();
    render_.Reset();
    client3_.Reset();
    client_.Reset();
    if (buffer_event_ != nullptr) {
        CloseHandle(buffer_event_);
        buffer_event_ = nullptr;
    }
    if (stop_event_ != nullptr) {
        CloseHandle(stop_event_);
        stop_event_ = nullptr;
    }
    initialized_ = false;
}

bool WasapiStream::start() {
    if (!initialized_ || running()) {
        return false;
    }
    ResetEvent(stop_event_);
    // Hand the whole free part of the buffer to the device as silence before starting.
    UINT32 padding = 0;
    if (format_.mode == audio::ShareMode::Shared) {
        (void)client_->GetCurrentPadding(&padding);
    }
    const UINT32 free_frames = format_.buffer_frames > padding ? format_.buffer_frames - padding : 0;
    if (free_frames != 0) {
        BYTE* data = nullptr;
        HRESULT hr = render_->GetBuffer(free_frames, &data);
        if (SUCCEEDED(hr)) {
            hr = render_->ReleaseBuffer(free_frames, AUDCLNT_BUFFERFLAGS_SILENT);
        }
        if (FAILED(hr)) {
            fail(hr);
            return false;
        }
    }
    stream_frame_ = 0;
    running_.store(true, std::memory_order_release);
    thread_ = std::thread([this] { render_loop(); });
    const HRESULT hr = client_->Start();
    if (FAILED(hr)) {
        fail(hr);
        stop();
        return false;
    }
    post(audio::StreamEventKind::Started, audio::DisconnectReason::Unknown, S_OK);
    return true;
}

void WasapiStream::stop() {
    if (!thread_.joinable()) {
        running_.store(false, std::memory_order_release);
        return;
    }
    SetEvent(stop_event_);
    thread_.join();
    if (client_) {
        (void)client_->Stop();
        // Drop whatever is still queued, so that a later start() hands the device a buffer of
        // silence again instead of replaying stale data (and, in exclusive mode, can get the
        // whole buffer at all).
        (void)client_->Reset();
    }
    running_.store(false, std::memory_order_release);
    post(audio::StreamEventKind::Stopped, audio::DisconnectReason::Unknown, S_OK);
}

audio::StreamCounters WasapiStream::counters() const noexcept {
    audio::StreamCounters c;
    c.callbacks = callbacks_.load(std::memory_order_relaxed);
    c.frames = frames_.load(std::memory_order_relaxed);
    c.underruns = underruns_.load(std::memory_order_relaxed);
    c.wait_timeouts = timeouts_.load(std::memory_order_relaxed);
    c.events_dropped = events_dropped_.load(std::memory_order_relaxed);
    c.nonzero_output_blocks = nonzero_blocks_.load(std::memory_order_relaxed);
    c.mmcss = mmcss_.load(std::memory_order_relaxed);
    return c;
}

void WasapiStream::render_loop() noexcept {
    const ComInit com;
    set_thread_name(L"hp-audio-render");
    std::optional<MmcssScope> mmcss;
    if (options_.mmcss) {
        mmcss.emplace(options_.mmcss_task);
        mmcss_.store(mmcss->ok() ? 1 : 0, std::memory_order_relaxed);
    }
    const rt::ScopedFlushDenormals ftz;
    const bool exclusive = format_.mode == audio::ShareMode::Exclusive;
    const HANDLE waits[2] = {stop_event_, buffer_event_};
    bool first = true;
    bool underrun = false;
    for (;;) {
        const DWORD w = WaitForMultipleObjects(2, waits, FALSE, options_.wait_timeout_ms);
        if (w == WAIT_OBJECT_0) {
            break;
        }
        if (w == WAIT_TIMEOUT) {
            timeouts_.fetch_add(1, std::memory_order_relaxed);
            post(audio::StreamEventKind::Stalled, audio::DisconnectReason::Unknown, S_OK);
            continue;
        }
        if (w != WAIT_OBJECT_0 + 1) {
            fail(HRESULT_FROM_WIN32(GetLastError()));
            break;
        }
        const std::uint64_t wake = qpc_now();
        UINT32 frames = format_.buffer_frames;
        if (!exclusive) {
            UINT32 padding = 0;
            const HRESULT hr = client_->GetCurrentPadding(&padding);
            if (FAILED(hr)) {
                fail(hr);
                break;
            }
            if (!first && padding == 0) {
                underrun = true; // everything queued was played: the device ran dry
                underruns_.fetch_add(1, std::memory_order_relaxed);
            }
            frames = format_.buffer_frames > padding ? format_.buffer_frames - padding : 0;
        }
        if (frames == 0) {
            continue;
        }
        BYTE* data = nullptr;
        HRESULT hr = client_ ? render_->GetBuffer(frames, &data) : E_POINTER;
        if (FAILED(hr)) {
            fail(hr);
            break;
        }
        // After an underrun (or a late wake-up) `frames` spans several periods, rendered as several
        // blocks from this one wake-up: each block is due one period after the previous one.
        std::uint32_t done = 0;
        std::uint32_t block_index = 0;
        while (done < frames) {
            const std::uint32_t n = std::min(chunk_frames_, frames - done);
            for (float* row : rows_) {
                std::memset(row, 0, sizeof(float) * n);
            }
            audio::RenderBlock block;
            block.out = rows_.data();
            block.channels = format_.channels;
            block.frames = n;
            block.stream_frame = stream_frame_;
            block.sample_rate = static_cast<double>(format_.sample_rate);
            block.wake_ticks = wake;
            block.budget_ticks = audio::block_budget_ticks(budget_ticks_, block_index);
            block.first_block = first;
            block.device_underrun = underrun;
            callback_.render(block);
            if (!audio::is_digital_silence(rows_.data(), format_.channels, n)) {
                nonzero_blocks_.fetch_add(1, std::memory_order_relaxed);
            }
            audio::write_interleaved(rows_.data(), format_.channels, n, data + static_cast<std::size_t>(done) * frame_bytes_,
                                     format_.device_format, format_.device_channels);
            stream_frame_ += n;
            done += n;
            ++block_index;
            first = false;
            underrun = false;
            callbacks_.fetch_add(1, std::memory_order_relaxed);
        }
        hr = render_->ReleaseBuffer(frames, 0);
        if (FAILED(hr)) {
            fail(hr);
            break;
        }
        frames_.fetch_add(frames, std::memory_order_relaxed);
    }
}

} // namespace hp::platform::win::detail
