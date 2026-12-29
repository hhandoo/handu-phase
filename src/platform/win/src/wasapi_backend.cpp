// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// WASAPI back end: COM and format helpers, endpoint enumeration, the notification client and
// stream opening.

#include "wasapi_internal.hpp"

#include "hp/audio/sample_format.hpp"

#include <propidl.h>
#include <propsys.h>

#include <array>
#include <cstdio>
#include <cwchar>

namespace hp::platform::win {

namespace detail {

namespace {

// KSDATAFORMAT_SUBTYPE_PCM and KSDATAFORMAT_SUBTYPE_IEEE_FLOAT (defined here so that no GUID
// definition library is needed).
constexpr GUID kSubtypePcm = {0x00000001, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
constexpr GUID kSubtypeFloat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
// PKEY_Device_FriendlyName.
constexpr PROPERTYKEY kFriendlyName = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};

} // namespace

std::string to_utf8(const wchar_t* text) {
    if (text == nullptr || *text == L'\0') {
        return {};
    }
    const int needed = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) {
        return {};
    }
    std::string out(static_cast<std::size_t>(needed), '\0');
    (void)WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), needed, nullptr, nullptr);
    out.resize(static_cast<std::size_t>(needed - 1));
    return out;
}

std::wstring from_utf8(const std::string& text) {
    if (text.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    (void)MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), needed);
    return out;
}

bool to_utf8_fixed(const wchar_t* text, char* out, std::size_t capacity, std::uint16_t& length) noexcept {
    length = 0;
    if (capacity == 0) {
        return false;
    }
    out[0] = '\0';
    if (text == nullptr) {
        return true;
    }
    const int written = WideCharToMultiByte(CP_UTF8, 0, text, -1, out, static_cast<int>(capacity), nullptr, nullptr);
    if (written > 0) {
        length = static_cast<std::uint16_t>(written - 1);
        return true;
    }
    // Too long: keep the ASCII prefix (endpoint ids are ASCII) and report the truncation.
    std::size_t n = 0;
    while (n + 1 < capacity && text[n] != L'\0') {
        out[n] = text[n] < 0x80 ? static_cast<char>(text[n]) : '?';
        ++n;
    }
    out[n] = '\0';
    length = static_cast<std::uint16_t>(n);
    return false;
}

std::optional<audio::SampleFormat> sample_format_of(const WAVEFORMATEX* format) noexcept {
    if (format == nullptr) {
        return std::nullopt;
    }
    WORD tag = format->wFormatTag;
    WORD valid = format->wBitsPerSample;
    if (tag == WAVE_FORMAT_EXTENSIBLE && format->cbSize >= 22) {
        const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(format);
        valid = ext->Samples.wValidBitsPerSample;
        if (IsEqualGUID(ext->SubFormat, kSubtypeFloat)) {
            tag = WAVE_FORMAT_IEEE_FLOAT;
        } else if (IsEqualGUID(ext->SubFormat, kSubtypePcm)) {
            tag = WAVE_FORMAT_PCM;
        } else {
            return std::nullopt;
        }
    }
    const WORD bits = format->wBitsPerSample;
    if (tag == WAVE_FORMAT_IEEE_FLOAT && bits == 32) {
        return audio::SampleFormat::Float32;
    }
    if (tag == WAVE_FORMAT_PCM) {
        if (bits == 16) {
            return audio::SampleFormat::Int16;
        }
        if (bits == 24) {
            return audio::SampleFormat::Int24Packed;
        }
        if (bits == 32) {
            return valid == 24 ? audio::SampleFormat::Int24In32 : audio::SampleFormat::Int32;
        }
    }
    return std::nullopt;
}

std::uint32_t channel_mask_of(const WAVEFORMATEX* format) noexcept {
    if (format != nullptr && format->wFormatTag == WAVE_FORMAT_EXTENSIBLE && format->cbSize >= 22) {
        return reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(format)->dwChannelMask;
    }
    return 0;
}

WAVEFORMATEXTENSIBLE make_format(audio::SampleFormat format, std::uint32_t rate, std::uint32_t channels,
                                 std::uint32_t channel_mask) noexcept {
    WAVEFORMATEXTENSIBLE x{};
    const std::uint32_t bytes = audio::container_bytes(format);
    x.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    x.Format.nChannels = static_cast<WORD>(channels);
    x.Format.nSamplesPerSec = rate;
    x.Format.wBitsPerSample = static_cast<WORD>(bytes * 8);
    x.Format.nBlockAlign = static_cast<WORD>(bytes * channels);
    x.Format.nAvgBytesPerSec = rate * bytes * channels;
    x.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    x.Samples.wValidBitsPerSample = static_cast<WORD>(audio::valid_bits(format));
    if (channel_mask == 0) {
        channel_mask = channels == 1 ? SPEAKER_FRONT_CENTER
                       : channels == 2 ? (SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT)
                                       : 0u;
    }
    x.dwChannelMask = channel_mask;
    x.SubFormat = audio::is_float(format) ? kSubtypeFloat : kSubtypePcm;
    return x;
}

HRESULT activate_client(IMMDevice* device, ComPtr<IAudioClient>& client, ComPtr<IAudioClient3>& client3) noexcept {
    client.Reset();
    client3.Reset();
    HRESULT hr = device->Activate(detail::iid_of<IAudioClient3>(), CLSCTX_ALL, nullptr,
                                  reinterpret_cast<void**>(client3.ReleaseAndGetAddressOf()));
    if (SUCCEEDED(hr)) {
        return client3.As(&client);
    }
    return device->Activate(detail::iid_of<IAudioClient>(), CLSCTX_ALL, nullptr,
                            reinterpret_cast<void**>(client.ReleaseAndGetAddressOf()));
}

namespace {

std::string friendly_name(IMMDevice* device) {
    ComPtr<IPropertyStore> store;
    if (FAILED(device->OpenPropertyStore(STGM_READ, store.GetAddressOf()))) {
        return {};
    }
    PROPVARIANT value;
    PropVariantInit(&value);
    std::string name;
    if (SUCCEEDED(store->GetValue(kFriendlyName, &value)) && value.vt == VT_LPWSTR) {
        name = to_utf8(value.pwszVal);
    }
    (void)PropVariantClear(&value);
    return name;
}

audio::DeviceState map_state(DWORD state) noexcept {
    switch (state) {
    case DEVICE_STATE_ACTIVE:
        return audio::DeviceState::Active;
    case DEVICE_STATE_DISABLED:
        return audio::DeviceState::Disabled;
    case DEVICE_STATE_UNPLUGGED:
        return audio::DeviceState::Unplugged;
    default:
        return audio::DeviceState::NotPresent;
    }
}

/// IMMNotificationClient that only copies events into a bounded lock-free queue. It owns the
/// queue, so a notification that races with unregistration still has somewhere to write.
class NotificationClient final : public IMMNotificationClient {
public:
    explicit NotificationClient(std::size_t capacity) : queue_(capacity == 0 ? 64 : capacity) {}

    bool pop(audio::DeviceEvent& event) noexcept { return queue_.try_pop(event); }
    [[nodiscard]] std::uint64_t dropped() const noexcept { return dropped_.load(std::memory_order_relaxed); }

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
        if (iid == detail::iid_of<IUnknown>() || iid == detail::iid_of<IMMNotificationClient>()) {
            *out = static_cast<IMMNotificationClient*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR id, DWORD state) override {
        audio::DeviceEvent e;
        e.kind = audio::DeviceEventKind::StateChanged;
        e.state = map_state(state);
        push(e, id);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR id) override {
        audio::DeviceEvent e;
        e.kind = audio::DeviceEventKind::Added;
        push(e, id);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR id) override {
        audio::DeviceEvent e;
        e.kind = audio::DeviceEventKind::Removed;
        push(e, id);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR id) override {
        audio::DeviceEvent e;
        e.kind = audio::DeviceEventKind::DefaultChanged;
        e.flow = flow == eCapture ? audio::Flow::Capture : audio::Flow::Render;
        e.console_role = role == eConsole;
        push(e, id);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR id, const PROPERTYKEY) override {
        audio::DeviceEvent e;
        e.kind = audio::DeviceEventKind::PropertyChanged;
        push(e, id);
        return S_OK;
    }

private:
    ~NotificationClient() = default;

    void push(audio::DeviceEvent& e, LPCWSTR id) noexcept {
        std::uint16_t length = 0;
        e.id_truncated = !to_utf8_fixed(id, e.id.data(), e.id.size(), length);
        e.id_length = length;
        if (!queue_.try_push(e)) {
            dropped_.fetch_add(1, std::memory_order_relaxed);
        }
    }

    std::atomic<ULONG> refs_{1};
    rt::MpscQueue<audio::DeviceEvent> queue_;
    std::atomic<std::uint64_t> dropped_{0};
};

} // namespace

} // namespace detail

using detail::ComPtr;

std::string hresult_name(std::int32_t code) {
    const auto hr = static_cast<HRESULT>(code);
    switch (hr) {
    case S_OK:
        return "S_OK";
    case S_FALSE:
        return "S_FALSE";
    case E_INVALIDARG:
        return "E_INVALIDARG";
    case E_OUTOFMEMORY:
        return "E_OUTOFMEMORY";
    case E_POINTER:
        return "E_POINTER";
    case E_NOTFOUND:
        return "E_NOTFOUND";
    case E_ACCESSDENIED:
        return "E_ACCESSDENIED";
    case AUDCLNT_E_NOT_INITIALIZED:
        return "AUDCLNT_E_NOT_INITIALIZED";
    case AUDCLNT_E_ALREADY_INITIALIZED:
        return "AUDCLNT_E_ALREADY_INITIALIZED";
    case AUDCLNT_E_WRONG_ENDPOINT_TYPE:
        return "AUDCLNT_E_WRONG_ENDPOINT_TYPE";
    case AUDCLNT_E_DEVICE_INVALIDATED:
        return "AUDCLNT_E_DEVICE_INVALIDATED";
    case AUDCLNT_E_NOT_STOPPED:
        return "AUDCLNT_E_NOT_STOPPED";
    case AUDCLNT_E_BUFFER_TOO_LARGE:
        return "AUDCLNT_E_BUFFER_TOO_LARGE";
    case AUDCLNT_E_UNSUPPORTED_FORMAT:
        return "AUDCLNT_E_UNSUPPORTED_FORMAT";
    case AUDCLNT_E_INVALID_SIZE:
        return "AUDCLNT_E_INVALID_SIZE";
    case AUDCLNT_E_DEVICE_IN_USE:
        return "AUDCLNT_E_DEVICE_IN_USE";
    case AUDCLNT_E_BUFFER_OPERATION_PENDING:
        return "AUDCLNT_E_BUFFER_OPERATION_PENDING";
    case AUDCLNT_E_SERVICE_NOT_RUNNING:
        return "AUDCLNT_E_SERVICE_NOT_RUNNING";
    case AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED:
        return "AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED";
    case AUDCLNT_E_ENDPOINT_CREATE_FAILED:
        return "AUDCLNT_E_ENDPOINT_CREATE_FAILED";
    case AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED:
        return "AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED";
    case AUDCLNT_E_BUFFER_SIZE_ERROR:
        return "AUDCLNT_E_BUFFER_SIZE_ERROR";
    case AUDCLNT_E_INVALID_DEVICE_PERIOD:
        return "AUDCLNT_E_INVALID_DEVICE_PERIOD";
    case AUDCLNT_E_ENGINE_PERIODICITY_LOCKED:
        return "AUDCLNT_E_ENGINE_PERIODICITY_LOCKED";
    case AUDCLNT_E_RESOURCES_INVALIDATED:
        return "AUDCLNT_E_RESOURCES_INVALIDATED";
    default:
        break;
    }
    std::array<char, 16> text{};
    (void)std::snprintf(text.data(), text.size(), "0x%08X", static_cast<unsigned>(hr));
    return text.data();
}

audio::OpenError classify_open_error(std::int32_t code) noexcept {
    const auto hr = static_cast<HRESULT>(code);
    if (SUCCEEDED(hr)) {
        return audio::OpenError::None;
    }
    switch (hr) {
    case E_NOTFOUND:
    case AUDCLNT_E_ENDPOINT_CREATE_FAILED:
        return audio::OpenError::NotFound;
    case AUDCLNT_E_DEVICE_IN_USE:
        return audio::OpenError::DeviceInUse;
    case AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED:
        return audio::OpenError::ExclusiveNotAllowed;
    case AUDCLNT_E_UNSUPPORTED_FORMAT:
        return audio::OpenError::UnsupportedFormat;
    case AUDCLNT_E_INVALID_DEVICE_PERIOD:
    case AUDCLNT_E_BUFFER_SIZE_ERROR:
    case AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED:
        return audio::OpenError::InvalidPeriod;
    case AUDCLNT_E_DEVICE_INVALIDATED:
    case AUDCLNT_E_RESOURCES_INVALIDATED:
    case AUDCLNT_E_SERVICE_NOT_RUNNING:
        return audio::OpenError::DeviceInvalidated;
    default:
        return audio::OpenError::Other;
    }
}

struct WasapiBackend::Impl {
    detail::MtaUsage mta; // first: destroyed after the enumerator and the notification client
    WasapiOptions options;
    HRESULT init_hr = E_FAIL;
    ComPtr<IMMDeviceEnumerator> enumerator;
    detail::NotificationClient* client = nullptr;
    bool registered = false;
};

WasapiBackend::WasapiBackend(const WasapiOptions& options) : impl_(std::make_unique<Impl>()) {
    impl_->options = options;
    const detail::ComInit com;
    if (!com.usable()) {
        impl_->init_hr = com.result();
        return;
    }
    impl_->init_hr = CoCreateInstance(detail::device_enumerator_clsid(), nullptr, CLSCTX_ALL, detail::iid_of<IMMDeviceEnumerator>(),
                                      reinterpret_cast<void**>(impl_->enumerator.GetAddressOf()));
    impl_->client = new detail::NotificationClient(options.device_event_capacity);
    if (SUCCEEDED(impl_->init_hr)) {
        impl_->registered = SUCCEEDED(impl_->enumerator->RegisterEndpointNotificationCallback(impl_->client));
    }
}

WasapiBackend::~WasapiBackend() {
    const detail::ComInit com;
    if (impl_->registered && impl_->enumerator) {
        (void)impl_->enumerator->UnregisterEndpointNotificationCallback(impl_->client);
    }
    impl_->enumerator.Reset();
    if (impl_->client != nullptr) {
        impl_->client->Release();
        impl_->client = nullptr;
    }
}

bool WasapiBackend::ok() const noexcept {
    return impl_->enumerator != nullptr;
}

std::int32_t WasapiBackend::init_error() const noexcept {
    return SUCCEEDED(impl_->init_hr) ? 0 : static_cast<std::int32_t>(impl_->init_hr);
}

bool WasapiBackend::notifications_registered() const noexcept {
    return impl_->registered;
}

void* WasapiBackend::notification_client_for_test() noexcept {
    return static_cast<IMMNotificationClient*>(impl_->client);
}

bool WasapiBackend::poll_device_event(audio::DeviceEvent& event) {
    return impl_->client != nullptr && impl_->client->pop(event);
}

std::uint64_t WasapiBackend::device_events_dropped() const noexcept {
    return impl_->client != nullptr ? impl_->client->dropped() : 0;
}

std::string WasapiBackend::default_device_id() {
    if (!ok()) {
        return {};
    }
    const detail::ComInit com;
    ComPtr<IMMDevice> device;
    if (FAILED(impl_->enumerator->GetDefaultAudioEndpoint(eRender, eConsole, device.GetAddressOf()))) {
        return {};
    }
    LPWSTR id = nullptr;
    std::string out;
    if (SUCCEEDED(device->GetId(&id))) {
        out = detail::to_utf8(id);
    }
    CoTaskMemFree(id);
    return out;
}

bool WasapiBackend::enumerate(std::vector<audio::DeviceInfo>& out) {
    out.clear();
    if (!ok()) {
        return false;
    }
    const detail::ComInit com;
    const std::string default_id = default_device_id();
    ComPtr<IMMDeviceCollection> collection;
    if (FAILED(impl_->enumerator->EnumAudioEndpoints(eRender, DEVICE_STATEMASK_ALL, collection.GetAddressOf()))) {
        return false;
    }
    UINT count = 0;
    if (FAILED(collection->GetCount(&count))) {
        return false;
    }
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> device;
        if (FAILED(collection->Item(i, device.GetAddressOf()))) {
            continue;
        }
        audio::DeviceInfo info;
        LPWSTR id = nullptr;
        if (SUCCEEDED(device->GetId(&id))) {
            info.id = detail::to_utf8(id);
        }
        CoTaskMemFree(id);
        DWORD state = 0;
        (void)device->GetState(&state);
        info.state = detail::map_state(state);
        info.flow = audio::Flow::Render;
        info.name = detail::friendly_name(device.Get());
        info.is_default = !info.id.empty() && info.id == default_id;
        if (info.state == audio::DeviceState::Active) {
            // Query formats and periods only: no stream is initialised or started.
            ComPtr<IAudioClient> client;
            ComPtr<IAudioClient3> client3;
            if (SUCCEEDED(detail::activate_client(device.Get(), client, client3))) {
                detail::CoTaskMemPtr<WAVEFORMATEX> mix;
                if (SUCCEEDED(client->GetMixFormat(&mix.p)) && mix.p != nullptr) {
                    info.mix_rate = mix.p->nSamplesPerSec;
                    info.mix_channels = mix.p->nChannels;
                    info.mix_format = detail::sample_format_of(mix.p).value_or(audio::SampleFormat::Float32);
                    if (client3) {
                        UINT32 d = 0;
                        UINT32 f = 0;
                        UINT32 mn = 0;
                        UINT32 mx = 0;
                        if (SUCCEEDED(client3->GetSharedModeEnginePeriod(mix.p, &d, &f, &mn, &mx))) {
                            info.low_latency_shared = true;
                            info.shared_fundamental_frames = f;
                            info.shared_min_frames = mn;
                            info.shared_max_frames = mx;
                        }
                    }
                }
                REFERENCE_TIME def = 0;
                REFERENCE_TIME mn = 0;
                if (SUCCEEDED(client->GetDevicePeriod(&def, &mn)) && info.mix_rate != 0) {
                    info.default_period_frames = audio::hns_to_frames(def, info.mix_rate);
                    info.min_period_frames = audio::hns_to_frames(mn, info.mix_rate);
                }
            }
        }
        out.push_back(std::move(info));
    }
    return true;
}

audio::OpenResult WasapiBackend::open(const audio::StreamRequest& request, audio::IRenderCallback& callback,
                                      std::unique_ptr<audio::IAudioStream>& stream) {
    stream.reset();
    audio::OpenResult result;
    if (!ok()) {
        result.error = audio::OpenError::NotFound;
        result.code = static_cast<std::int32_t>(impl_->init_hr);
        result.message = "no audio device enumerator: " + hresult_name(result.code);
        return result;
    }
    if (request.mode == audio::ShareMode::Exclusive && !impl_->options.allow_exclusive) {
        result.error = audio::OpenError::ExclusiveNotAllowed;
        result.message = "exclusive mode is not enabled in the back-end options";
        return result;
    }
    const detail::ComInit com;
    ComPtr<IMMDevice> device;
    HRESULT hr = S_OK;
    if (request.device_id.empty()) {
        hr = impl_->enumerator->GetDefaultAudioEndpoint(eRender, eConsole, device.GetAddressOf());
    } else {
        const std::wstring id = detail::from_utf8(request.device_id);
        hr = impl_->enumerator->GetDevice(id.c_str(), device.GetAddressOf());
    }
    if (FAILED(hr)) {
        result.error = audio::OpenError::NotFound;
        result.code = static_cast<std::int32_t>(hr);
        result.message = "find the device: " + hresult_name(result.code);
        return result;
    }
    DWORD state = 0;
    if (FAILED(device->GetState(&state)) || state != DEVICE_STATE_ACTIVE) {
        result.error = audio::OpenError::NotFound;
        result.message = std::string("the device is ") + audio::to_string(detail::map_state(state));
        return result;
    }
    auto created = std::make_unique<detail::WasapiStream>(impl_->options, callback);
    result = created->initialize(device.Get(), request);
    if (result.ok()) {
        created->set_device_name(detail::friendly_name(device.Get()));
        result.format = created->format();
        stream = std::move(created);
    }
    return result;
}

} // namespace hp::platform::win
