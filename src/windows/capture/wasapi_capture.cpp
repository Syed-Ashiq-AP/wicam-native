#include "wicam/windows/capture.hpp"

#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <avrt.h>
#include <combaseapi.h>
#include <Functiondiscoverykeys_devpkey.h>
#include <wrl/client.h>

#include <atomic>
#include <deque>
#include <mutex>
#include <thread>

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

} // namespace

std::vector<CaptureDevice> enumerate_audio_devices() {
    std::vector<CaptureDevice> devices;
    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(enumerator.ReleaseAndGetAddressOf())))) return devices;
    ComPtr<IMMDeviceCollection> collection;
    if (FAILED(enumerator->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, collection.ReleaseAndGetAddressOf())))
        return devices;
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
    return devices;
}

class WasapiAudioCapture final : public AudioCapture {
public:
    ~WasapiAudioCapture() override { stop(); }

    bool start(const AudioCaptureOptions& options, AudioCaptureCallback callback) override {
        stop();
        callback_ = std::move(callback);
        options_ = options;
        HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) return fail("CoInitializeEx failed");

        ComPtr<IMMDeviceEnumerator> enumerator;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                    IID_PPV_ARGS(enumerator.ReleaseAndGetAddressOf()))))
            return fail("WASAPI device enumerator unavailable");

        ComPtr<IMMDevice> device;
        if (!options.device_id.empty()) {
            std::wstring id;
            int length = MultiByteToWideChar(CP_UTF8, 0, options.device_id.c_str(), -1, nullptr, 0);
            id.resize(static_cast<size_t>(length > 0 ? length : 0));
            if (length > 0) MultiByteToWideChar(CP_UTF8, 0, options.device_id.c_str(), -1, id.data(), length);
            hr = enumerator->GetDevice(id.c_str(), device.ReleaseAndGetAddressOf());
        } else {
            hr = enumerator->GetDefaultAudioEndpoint(eCapture, eConsole, device.ReleaseAndGetAddressOf());
        }
        if (FAILED(hr) || !device) return fail("microphone unavailable or permission denied");

        if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                    reinterpret_cast<void**>(client_.ReleaseAndGetAddressOf()))))
            return fail("could not activate WASAPI capture client");

        WAVEFORMATEXTENSIBLE requested{};
        requested.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        requested.Format.nChannels = options.channels;
        requested.Format.nSamplesPerSec = options.sample_rate;
        requested.Format.wBitsPerSample = 32;
        requested.Format.nBlockAlign = options.channels * 4;
        requested.Format.nAvgBytesPerSec = options.sample_rate * requested.Format.nBlockAlign;
        requested.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
        requested.Samples.wValidBitsPerSample = 32;
        requested.dwChannelMask = options.channels == 1 ? SPEAKER_FRONT_CENTER : SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
        requested.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;

        REFERENCE_TIME duration = 20 * REFTIMES_PER_MILLISEC;
        if (FAILED(client_->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                       duration, 0, &requested.Format, nullptr)))
            return fail("WASAPI does not accept the requested 48 kHz float format");

        if (FAILED(client_->GetService(IID_PPV_ARGS(capture_.ReleaseAndGetAddressOf()))))
            return fail("could not create IAudioCaptureClient");
        if (FAILED(client_->GetBufferSize(&buffer_frames_)))
            return fail("could not obtain WASAPI buffer size");

        event_ = CreateEvent(nullptr, FALSE, FALSE, nullptr);
        if (!event_) return fail("could not create WASAPI wake event");
        if (FAILED(client_->SetEventHandle(event_))) return fail("could not set WASAPI capture event");
        if (FAILED(client_->Start())) return fail("WASAPI capture start failed");

        running_.store(true);
        thread_ = std::thread(&WasapiAudioCapture::capture_loop, this);
        return true;
    }

    void stop() override {
        running_.store(false);
        if (event_) SetEvent(event_);
        if (thread_.joinable()) thread_.join();
        if (client_) client_->Stop();
        capture_.Reset();
        client_.Reset();
        if (event_) {
            CloseHandle(event_);
            event_ = nullptr;
        }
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
        while (running_.load()) {
            DWORD wait = WaitForSingleObject(event_, 100);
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
                if (FAILED(hr)) break;
                if (frames != 0 && !(flags & AUDCLNT_BUFFERFLAGS_SILENT)) {
                    auto pcm = std::make_shared<std::vector<float>>(static_cast<size_t>(frames) * options_.channels);
                    const float* src = reinterpret_cast<const float*>(data);
                    std::copy_n(src, pcm->size(), pcm->begin());

                    wicam::media::AudioFrame frame;
                    frame.sample_rate = options_.sample_rate;
                    frame.channels = options_.channels;
                    frame.sample_format = wicam::media::AudioSampleFormat::Float32Interleaved;
                    frame.frame_count = frames;
                    frame.timestamp_ns = performance * 100ULL;
                    frame.samples = pcm;
                    if (frame.valid()) callback_(std::move(frame));
                }
                capture_->ReleaseBuffer(frames);
                capture_->GetNextPacketSize(&packet_frames);
            }
        }
    }

    AudioCaptureOptions options_;
    AudioCaptureCallback callback_;
    ComPtr<IAudioClient> client_;
    ComPtr<IAudioCaptureClient> capture_;
    UINT32 buffer_frames_{0};
    HANDLE event_{nullptr};
    std::atomic_bool running_{false};
    std::thread thread_;
    mutable std::mutex error_mutex_;
    std::string error_;
};

std::unique_ptr<AudioCapture> create_wasapi_capture() {
    return std::make_unique<WasapiAudioCapture>();
}

} // namespace wicam::windows
