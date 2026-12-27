#include "wicam/windows/capture.hpp"

#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <avrt.h>
#include <combaseapi.h>
#include <Functiondiscoverykeys_devpkey.h>
#include <ksmedia.h>
#include <wrl/client.h>

#include <atomic>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

#pragma comment(lib, "avrt.lib")

namespace wicam::windows {

namespace {
using Microsoft::WRL::ComPtr;

std::string wide_to_utf8(const WCHAR* value) {
    if (!value) return {};
    int length = WideCharToMultiByte(CP_UTF8, 0, value, -1, nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(length > 0 ? length - 1 : 0), '\0');
    if (length > 0) WideCharToMultiByte(CP_UTF8, 0, value, -1, out.data(), length - 1, nullptr, nullptr);
    return out;
}

float pcm_sample(const BYTE* data, const WAVEFORMATEX* format, UINT32 frame, UINT16 channel) {
    const size_t index = static_cast<size_t>(frame) * format->nChannels + channel;
    const bool is_float = format->wFormatTag == WAVE_FORMAT_IEEE_FLOAT ||
        (format->wFormatTag == WAVE_FORMAT_EXTENSIBLE && format->cbSize >= sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX) &&
         reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(format)->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);
    if (is_float && format->wBitsPerSample == 32)
        return reinterpret_cast<const float*>(data)[index];
    if (format->wBitsPerSample == 16)
        return static_cast<float>(reinterpret_cast<const int16_t*>(data)[index]) / 32768.0f;
    if (format->wBitsPerSample == 8)
        return (static_cast<float>(data[index]) - 128.0f) / 128.0f;
    if (format->wBitsPerSample == 32)
        return static_cast<float>(reinterpret_cast<const int32_t*>(data)[index] / 2147483648.0);
    if (format->wBitsPerSample == 24) {
        const BYTE* sample = data + index * 3;
        int32_t value = static_cast<int32_t>(sample[0]) | (static_cast<int32_t>(sample[1]) << 8) |
                        (static_cast<int32_t>(sample[2]) << 16);
        if (value & 0x800000) value |= ~0xffffff;
        return static_cast<float>(value / 8388608.0);
    }
    return 0.0f;
}

} // namespace

std::vector<CaptureDevice> enumerate_audio_devices() {
    std::vector<CaptureDevice> devices;
    const HRESULT com_result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(com_result) && com_result != RPC_E_CHANGED_MODE) return devices;
    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(enumerator.ReleaseAndGetAddressOf())))) {
        if (SUCCEEDED(com_result)) CoUninitialize();
        return devices;
    }
    ComPtr<IMMDeviceCollection> collection;
    if (FAILED(enumerator->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, collection.ReleaseAndGetAddressOf())))
    {
        if (SUCCEEDED(com_result)) CoUninitialize();
        return devices;
    }
    UINT count = 0;
    collection->GetCount(&count);

    ComPtr<IMMDevice> default_device;
    enumerator->GetDefaultAudioEndpoint(eCapture, eConsole, default_device.ReleaseAndGetAddressOf());
    std::wstring default_id;
    if (default_device) {
        LPWSTR id = nullptr;
        if (SUCCEEDED(default_device->GetId(&id)) && id) {
            default_id = id;
            CoTaskMemFree(id);
        }
    }

    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> device;
        if (FAILED(collection->Item(i, device.ReleaseAndGetAddressOf()))) continue;
        LPWSTR id = nullptr;
        if (FAILED(device->GetId(&id)) || !id) continue;
        ComPtr<IPropertyStore> properties;
        std::wstring name;
        if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, properties.ReleaseAndGetAddressOf()))) {
            PROPVARIANT value;
            PropVariantInit(&value);
            if (SUCCEEDED(properties->GetValue(PKEY_Device_FriendlyName, &value)) && value.pwszVal)
                name = value.pwszVal;
            PropVariantClear(&value);
        }
        devices.push_back({name.empty() ? "Unknown microphone" : wide_to_utf8(name.c_str()),
                           wide_to_utf8(id), default_id == id});
        CoTaskMemFree(id);
    }
    if (SUCCEEDED(com_result)) CoUninitialize();
    return devices;
}

class WasapiAudioCapture final : public AudioCapture {
public:
    ~WasapiAudioCapture() override { stop(); }

    bool start(const AudioCaptureOptions& options, AudioCaptureCallback callback) override {
        stop();
        { std::lock_guard lock(error_mutex_); error_.clear(); }
        if (options.sample_rate == 0 || options.channels == 0 || options.channels > 2 || !callback)
            return fail("microphone capture requires a positive sample rate, one or two channels, and callback");
        callback_ = std::move(callback);
        options_ = options;
        running_.store(true);
        {
            std::lock_guard lock(startup_mutex_);
            startup_complete_ = false;
            startup_ok_ = false;
        }
        thread_ = std::thread(&WasapiAudioCapture::capture_loop, this);
        std::unique_lock lock(startup_mutex_);
        if (!startup_cv_.wait_for(lock, std::chrono::seconds(10), [this] { return startup_complete_; })) {
            lock.unlock();
            stop();
            return fail("timed out while starting WASAPI capture");
        }
        const bool started = startup_ok_;
        lock.unlock();
        if (!started) stop();
        return started;
    }

    void stop() override {
        running_.store(false);
        {
            std::lock_guard lock(event_mutex_);
            if (event_) SetEvent(event_);
        }
        if (thread_.joinable()) thread_.join();
    }

    bool is_running() const override { return running_.load(); }

    std::optional<std::string> last_error() const override {
        std::lock_guard lock(error_mutex_);
        return error_.empty() ? std::optional<std::string>{} : std::optional<std::string>{error_};
    }

private:
    bool fail(const std::string& message) {
        std::lock_guard lock(error_mutex_);
        error_ = message;
        return false;
    }

    void capture_loop() {
        const HRESULT com_result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (FAILED(com_result)) {
            fail("WASAPI capture thread could not initialize its COM STA");
            complete_startup(false);
            running_.store(false);
            return;
        }

        HRESULT hr = S_OK;
        ComPtr<IMMDeviceEnumerator> enumerator;
        ComPtr<IMMDevice> device;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                    IID_PPV_ARGS(enumerator.ReleaseAndGetAddressOf())))) {
            fail("WASAPI device enumerator unavailable");
            finish_capture(com_result, false);
            return;
        }
        if (!options_.device_id.empty()) {
            std::wstring id;
            const int length = MultiByteToWideChar(CP_UTF8, 0, options_.device_id.c_str(), -1, nullptr, 0);
            id.resize(static_cast<size_t>(length > 0 ? length : 0));
            if (length > 0) MultiByteToWideChar(CP_UTF8, 0, options_.device_id.c_str(), -1, id.data(), length);
            hr = enumerator->GetDevice(id.c_str(), device.ReleaseAndGetAddressOf());
        } else {
            hr = enumerator->GetDefaultAudioEndpoint(eCapture, eConsole, device.ReleaseAndGetAddressOf());
        }
        if (FAILED(hr) || !device) {
            fail(options_.device_id.empty() ? "default microphone unavailable or permission denied"
                : "requested microphone device identifier was not found or permission was denied");
            finish_capture(com_result, false);
            return;
        }
        if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                    reinterpret_cast<void**>(client_.ReleaseAndGetAddressOf())))) {
            fail("could not activate WASAPI capture client");
            finish_capture(com_result, false);
            return;
        }
        if (FAILED(client_->GetMixFormat(&source_format_)) || !source_format_) {
            fail("WASAPI could not determine the microphone mix format");
            finish_capture(com_result, false);
            return;
        }
        // REFERENCE_TIME uses 100 ns units, so 10,000 units are one millisecond.
        constexpr REFERENCE_TIME duration = 20 * 10'000;
        if (FAILED(client_->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                       duration, 0, source_format_, nullptr)) ||
            FAILED(client_->GetService(IID_PPV_ARGS(capture_.ReleaseAndGetAddressOf()))) ||
            FAILED(client_->GetBufferSize(&buffer_frames_))) {
            fail("WASAPI could not initialize the microphone mix format or capture buffer");
            finish_capture(com_result, false);
            return;
        }
        bool event_ready = false;
        {
            std::lock_guard lock(event_mutex_);
            event_ = CreateEvent(nullptr, FALSE, FALSE, nullptr);
            event_ready = event_ && SUCCEEDED(client_->SetEventHandle(event_));
        }
        if (!event_ready) {
            fail("could not create or set the WASAPI capture wake event");
            finish_capture(com_result, false);
            return;
        }
        if (FAILED(client_->Start())) {
            fail("WASAPI capture start failed");
            finish_capture(com_result, false);
            return;
        }
        complete_startup(true);

        while (running_.load()) {
            HANDLE event = nullptr;
            { std::lock_guard lock(event_mutex_); event = event_; }
            const DWORD wait = WaitForSingleObject(event, 100);
            if (wait == WAIT_FAILED) {
                fail("WASAPI wait failed");
                running_.store(false);
                break;
            }

            UINT32 packet_frames = 0;
            HRESULT hr = capture_->GetNextPacketSize(&packet_frames);
            if (FAILED(hr)) {
                fail("WASAPI microphone capture packet failed");
                running_.store(false);
                break;
            }
            while (packet_frames != 0) {
                BYTE* data = nullptr;
                UINT32 frames = 0;
                DWORD flags = 0;
                UINT64 position = 0;
                UINT64 performance = 0;
                hr = capture_->GetBuffer(&data, &frames, &flags, &position, &performance);
                if (FAILED(hr)) {
                    fail("WASAPI microphone device was removed or capture failed");
                    running_.store(false);
                    break;
                }
                std::vector<BYTE> packet_bytes;
                if (frames != 0 && !(flags & AUDCLNT_BUFFERFLAGS_SILENT)) {
                    const size_t byte_count = static_cast<size_t>(frames) * source_format_->nBlockAlign;
                    if (!data) {
                        capture_->ReleaseBuffer(frames);
                        fail("WASAPI returned a null non-silent microphone packet");
                        running_.store(false);
                        break;
                    }
                    packet_bytes.assign(data, data + byte_count);
                }
                hr = capture_->ReleaseBuffer(frames);
                if (FAILED(hr)) {
                    fail("WASAPI could not release a microphone packet buffer");
                    running_.store(false);
                    break;
                }
                hr = capture_->GetNextPacketSize(&packet_frames);
                if (FAILED(hr)) {
                    fail("WASAPI microphone device was removed or capture failed");
                    running_.store(false);
                    break;
                }
                if (frames != 0) {
                    auto source_pcm = std::make_shared<std::vector<float>>(
                        static_cast<size_t>(frames) * source_format_->nChannels);
                    if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                        std::fill(source_pcm->begin(), source_pcm->end(), 0.0f);
                    } else {
                        for (UINT32 sample = 0; sample < frames; ++sample)
                            for (UINT16 channel = 0; channel < source_format_->nChannels; ++channel)
                                (*source_pcm)[static_cast<size_t>(sample) * source_format_->nChannels + channel] =
                                    pcm_sample(packet_bytes.data(), source_format_, sample, channel);
                    }
                    auto frame = convert_audio_samples(source_pcm->data(), frames,
                        source_format_->nSamplesPerSec, source_format_->nChannels,
                        options_.sample_rate, options_.channels,
                        ((flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) || performance == 0) && next_timestamp_ns_ != 0
                            ? next_timestamp_ns_ : performance * 100ULL);
                    if (frame.valid()) {
                        next_timestamp_ns_ = frame.timestamp_ns +
                            static_cast<uint64_t>(frame.frame_count) * 1000000000ULL / frame.sample_rate;
                        callback_(std::move(frame));
                    }
                }
            }
        }
        finish_capture(com_result, true);
    }

    void complete_startup(bool ok) {
        {
            std::lock_guard lock(startup_mutex_);
            if (!startup_complete_) { startup_ok_ = ok; startup_complete_ = true; }
        }
        startup_cv_.notify_all();
    }

    void finish_capture(HRESULT com_result, bool was_started) {
        complete_startup(was_started);
        if (was_started && client_) client_->Stop();
        capture_.Reset();
        client_.Reset();
        {
            std::lock_guard lock(event_mutex_);
            if (event_) { CloseHandle(event_); event_ = nullptr; }
        }
        if (source_format_) { CoTaskMemFree(source_format_); source_format_ = nullptr; }
        running_.store(false);
        if (SUCCEEDED(com_result)) CoUninitialize();
    }

    AudioCaptureOptions options_;
    AudioCaptureCallback callback_;
    ComPtr<IAudioClient> client_;
    ComPtr<IAudioCaptureClient> capture_;
    WAVEFORMATEX* source_format_{nullptr};
    UINT32 buffer_frames_{0};
    HANDLE event_{nullptr};
    std::mutex event_mutex_;
    std::atomic_bool running_{false};
    std::thread thread_;
    std::mutex startup_mutex_;
    std::condition_variable startup_cv_;
    bool startup_complete_{false};
    bool startup_ok_{false};
    uint64_t next_timestamp_ns_{0};
    mutable std::mutex error_mutex_;
    std::string error_;
};

std::unique_ptr<AudioCapture> create_wasapi_capture() {
    return std::make_unique<WasapiAudioCapture>();
}

} // namespace wicam::windows
