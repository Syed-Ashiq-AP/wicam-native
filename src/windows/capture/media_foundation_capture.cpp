#include "wicam/windows/capture.hpp"

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <atomic>
#include <algorithm>
#include <chrono>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

extern "C" {
#include <libswscale/swscale.h>
}

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mf.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "ole32.lib")

namespace wicam::windows {

namespace {

using Microsoft::WRL::ComPtr;

std::wstring to_wide(std::string_view value) {
    if (value.empty()) return {};
    int length = MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), out.data(), length);
    return out;
}

std::string from_wide(const WCHAR* value) {
    if (!value) return {};
    int length = WideCharToMultiByte(CP_UTF8, 0, value, -1, nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(length ? length - 1 : 0), '\0');
    if (length > 0) WideCharToMultiByte(CP_UTF8, 0, value, -1, out.data(), length - 1, nullptr, nullptr);
    return out;
}

uint64_t qpc_now_ns() {
    LARGE_INTEGER counter{}, frequency{};
    if (!QueryPerformanceCounter(&counter) || !QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0)
        return 0;
    return static_cast<uint64_t>((static_cast<long double>(counter.QuadPart) * 1000000000.0L) /
                                 static_cast<long double>(frequency.QuadPart));
}

} // namespace

std::vector<CaptureDevice> enumerate_video_devices() {
    std::vector<CaptureDevice> devices;
    const HRESULT com_result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(com_result) && com_result != RPC_E_CHANGED_MODE) return devices;
    if (FAILED(MFStartup(MF_VERSION))) {
        if (SUCCEEDED(com_result)) CoUninitialize();
        return devices;
    }
    ComPtr<IMFAttributes> attributes;
    if (FAILED(MFCreateAttributes(attributes.ReleaseAndGetAddressOf(), 1))) {
        MFShutdown();
        if (SUCCEEDED(com_result)) CoUninitialize();
        return devices;
    }
    if (FAILED(attributes->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
                                   MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID))) {
        MFShutdown();
        if (SUCCEEDED(com_result)) CoUninitialize();
        return devices;
    }

    IMFActivate** activates = nullptr;
    UINT32 count = 0;
    if (FAILED(MFEnumDeviceSources(attributes.Get(), &activates, &count))) {
        MFShutdown();
        if (SUCCEEDED(com_result)) CoUninitialize();
        return devices;
    }
    for (UINT32 i = 0; i < count; ++i) {
        WCHAR* name = nullptr;
        UINT32 name_size = 0;
        WCHAR* id = nullptr;
        UINT32 id_size = 0;
        if (SUCCEEDED(activates[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME,
                                                       &name, &name_size)) &&
            SUCCEEDED(activates[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK,
                                                       &id, &id_size))) {
            devices.push_back({from_wide(name), from_wide(id), i == 0});
        }
        if (name) CoTaskMemFree(name);
        if (id) CoTaskMemFree(id);
        activates[i]->Release();
    }
    CoTaskMemFree(activates);
    MFShutdown();
    if (SUCCEEDED(com_result)) CoUninitialize();
    return devices;
}

class MediaFoundationVideoCapture final : public VideoCapture {
public:
    ~MediaFoundationVideoCapture() override { stop(); }

    bool start(const CaptureOptions& options, VideoCaptureCallback callback) override {
        stop();
        { std::lock_guard lock(error_mutex_); error_.clear(); }
        if (options.width == 0 || options.height == 0 || options.fps == 0 ||
            (options.width & 1) != 0 || (options.height & 1) != 0 || !callback)
            return fail("camera width and height must be positive even values, FPS positive, and callback set");
        callback_ = std::move(callback);
        options_ = options;
        capture_epoch_ns_ = qpc_now_ns();
        const HRESULT com_result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(com_result) && com_result != RPC_E_CHANGED_MODE) return fail("CoInitializeEx failed");
        com_initialized_ = SUCCEEDED(com_result);
        if (FAILED(MFStartup(MF_VERSION))) return fail("Media Foundation startup failed");
        mf_started_ = true;

        ComPtr<IMFAttributes> attributes;
        if (FAILED(MFCreateAttributes(attributes.ReleaseAndGetAddressOf(), 1))) return fail("could not create Media Foundation attributes");
        if (FAILED(attributes->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
                                      MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID)))
            return fail("could not configure camera enumeration");

        IMFActivate** activates = nullptr;
        UINT32 count = 0;
        if (FAILED(MFEnumDeviceSources(attributes.Get(), &activates, &count))) {
            if (activates) CoTaskMemFree(activates);
            return fail("camera enumeration failed");
        }
        if (count == 0) {
            if (activates) CoTaskMemFree(activates);
            return fail("no camera capture device is available");
        }

        IMFActivate* selected = nullptr;
        if (!options.device_id.empty()) {
            for (UINT32 i = 0; i < count; ++i) {
                WCHAR* id = nullptr;
                UINT32 size = 0;
                if (SUCCEEDED(activates[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK,
                                                               &id, &size))) {
                    if (from_wide(id) == options.device_id) selected = activates[i];
                    CoTaskMemFree(id);
                    if (selected) break;
                }
            }
        }
        if (!options.device_id.empty() && !selected) {
            for (UINT32 i = 0; i < count; ++i) activates[i]->Release();
            CoTaskMemFree(activates);
            return fail("requested camera device identifier was not found");
        }
        if (!selected) selected = activates[0];

        ComPtr<IMFMediaSource> source;
        if (FAILED(selected->ActivateObject(IID_PPV_ARGS(source.ReleaseAndGetAddressOf())))) {
            for (UINT32 i = 0; i < count; ++i) activates[i]->Release();
            CoTaskMemFree(activates);
            return fail("selected camera is unavailable or permission was denied");
        }

        ComPtr<IMFAttributes> reader_attributes;
        if (FAILED(MFCreateAttributes(reader_attributes.ReleaseAndGetAddressOf(), 1))) {
            for (UINT32 i = 0; i < count; ++i) activates[i]->Release();
            CoTaskMemFree(activates);
            return fail("could not create source reader attributes");
        }
        if (FAILED(reader_attributes->SetUINT32(MF_READWRITE_DISABLE_CONVERT_TO_H264, TRUE))) {
            for (UINT32 i = 0; i < count; ++i) activates[i]->Release();
            CoTaskMemFree(activates);
            return fail("could not configure camera source reader");
        }

        if (FAILED(MFCreateSourceReaderFromMediaSource(source.Get(), reader_attributes.Get(),
                                                       reader_.ReleaseAndGetAddressOf()))) {
            for (UINT32 i = 0; i < count; ++i) activates[i]->Release();
            CoTaskMemFree(activates);
            return fail("could not create camera source reader");
        }

        ComPtr<IMFMediaType> media_type;
        if (FAILED(MFCreateMediaType(media_type.ReleaseAndGetAddressOf())) ||
            FAILED(media_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)) ||
            FAILED(media_type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12)) ||
            FAILED(MFSetAttributeSize(media_type.Get(), MF_MT_FRAME_SIZE, options.width, options.height)) ||
            FAILED(MFSetAttributeRatio(media_type.Get(), MF_MT_FRAME_RATE, options.fps, 1))) {
            for (UINT32 i = 0; i < count; ++i) activates[i]->Release();
            CoTaskMemFree(activates);
            return fail("could not construct the requested NV12 camera media type");
        }
        if (FAILED(reader_->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM,
                                               nullptr, media_type.Get()))) {
            for (UINT32 i = 0; i < count; ++i) activates[i]->Release();
            CoTaskMemFree(activates);
            return fail("camera cannot negotiate the requested dimensions, frame rate, and NV12 format");
        }

        for (UINT32 i = 0; i < count; ++i) activates[i]->Release();
        CoTaskMemFree(activates);

        ComPtr<IMFMediaType> negotiated_type;
        if (FAILED(reader_->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM,
                                                negotiated_type.ReleaseAndGetAddressOf())))
            return fail("could not read negotiated camera media type");
        LONG negotiated_stride = 0;
        UINT32 stride_attribute = 0;
        if (SUCCEEDED(negotiated_type->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride_attribute)))
            negotiated_stride = static_cast<LONG>(stride_attribute);
        else if (FAILED(MFGetStrideForBitmapInfoHeader(MFVideoFormat_NV12.Data1,
                                                       options.width, &negotiated_stride)))
            return fail("camera did not report a usable NV12 frame stride");
        if (negotiated_stride <= 0) return fail("camera reported an unsupported negative NV12 frame stride");
        y_stride_ = negotiated_stride;

        running_.store(true);
        thread_ = std::thread(&MediaFoundationVideoCapture::capture_loop, this);
        return true;
    }

    void stop() override {
        running_.store(false);
        if (reader_) reader_->Flush(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
        if (thread_.joinable()) thread_.join();
        reader_.Reset();
        if (mf_started_) {
            MFShutdown();
            mf_started_ = false;
        }
        if (com_initialized_) { CoUninitialize(); com_initialized_ = false; }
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
        const HRESULT com_result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(com_result) && com_result != RPC_E_CHANGED_MODE) {
            fail("capture thread COM initialization failed");
            running_.store(false);
            return;
        }
        SwsContext* converter = nullptr;
        while (running_.load()) {
            DWORD stream_flags = 0;
            LONGLONG timestamp = 0;
            ComPtr<IMFSample> sample;
            HRESULT hr = reader_->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0,
                                             nullptr, &stream_flags, &timestamp,
                                             sample.ReleaseAndGetAddressOf());
            if (FAILED(hr)) {
                fail("Media Foundation camera read failed");
                running_.store(false);
                break;
            }
            if (stream_flags & MF_SOURCE_READERF_ERROR) {
                fail("Media Foundation reported a fatal camera reader error");
                running_.store(false);
                break;
            }
            if (stream_flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
                fail("camera capture format changed; restart capture to renegotiate the frame type");
                running_.store(false);
                break;
            }
            if (stream_flags & MF_SOURCE_READERF_ENDOFSTREAM) {
                fail("camera stream ended unexpectedly");
                running_.store(false);
                break;
            }
            if (!sample) continue;

            ComPtr<IMFMediaBuffer> buffer;
            if (FAILED(sample->ConvertToContiguousBuffer(buffer.ReleaseAndGetAddressOf()))) continue;
            BYTE* data = nullptr;
            DWORD max_length = 0;
            DWORD current_length = 0;
            if (FAILED(buffer->Lock(&data, &max_length, &current_length))) continue;

            const LONG y_stride = y_stride_;
            const int uv_stride = y_stride;
            const uint64_t required_bytes = static_cast<uint64_t>(y_stride) * options_.height * 3 / 2;
            if (current_length < required_bytes) {
                buffer->Unlock();
                fail("camera returned a truncated NV12 frame buffer");
                running_.store(false);
                break;
            }

            converter = sws_getCachedContext(converter,
                static_cast<int>(options_.width), static_cast<int>(options_.height), AV_PIX_FMT_NV12,
                static_cast<int>(options_.width), static_cast<int>(options_.height), AV_PIX_FMT_YUV420P,
                SWS_BILINEAR, nullptr, nullptr, nullptr);
            if (!converter) {
                buffer->Unlock();
                fail("could not create NV12-to-YUV420P converter");
                running_.store(false);
                break;
            }

            auto owner = std::make_shared<std::vector<uint8_t>>(current_length);
            std::copy_n(data, current_length, owner->begin());
            buffer->Unlock();

            auto yuv_owner = std::make_shared<std::vector<uint8_t>>(
                options_.width * options_.height * 3 / 2);
            uint8_t* y_data = yuv_owner->data();
            uint8_t* u_data = y_data + options_.width * options_.height;
            uint8_t* v_data = u_data + options_.width * options_.height / 4;
            uint8_t* destination_planes[4]{y_data, u_data, v_data, nullptr};
            int destination_strides[4]{static_cast<int>(options_.width),
                                       static_cast<int>(options_.width / 2),
                                       static_cast<int>(options_.width / 2), 0};
            const uint8_t* source_planes[4]{owner->data(),
                                             owner->data() + static_cast<size_t>(y_stride) * options_.height,
                                             nullptr, nullptr};
            int source_strides[4]{static_cast<int>(y_stride), static_cast<int>(uv_stride), 0, 0};
            if (sws_scale(converter, source_planes, source_strides, 0,
                          static_cast<int>(options_.height), destination_planes, destination_strides) <= 0) {
                fail("NV12-to-YUV420P frame conversion failed");
                running_.store(false);
                break;
            }

            wicam::media::VideoFrame frame;
            frame.width = options_.width;
            frame.height = options_.height;
            frame.pixel_format = wicam::media::PixelFormat::Yuv420p;
            frame.timestamp_ns = timestamp >= 0
                ? capture_epoch_ns_ + static_cast<uint64_t>(timestamp) * 100ULL
                : capture_epoch_ns_;
            frame.owner = yuv_owner;
            frame.planes = {{
                {y_data, static_cast<int32_t>(options_.width), options_.width, options_.height},
                {u_data, static_cast<int32_t>(options_.width / 2), options_.width / 2, options_.height / 2},
                {v_data, static_cast<int32_t>(options_.width / 2), options_.width / 2, options_.height / 2}
            }};
            if (frame.valid()) callback_(std::move(frame));
        }
        if (converter) sws_freeContext(converter);
        if (SUCCEEDED(com_result)) CoUninitialize();
    }

    CaptureOptions options_;
    VideoCaptureCallback callback_;
    ComPtr<IMFSourceReader> reader_;
    std::atomic_bool running_{false};
    std::thread thread_;
    mutable std::mutex error_mutex_;
    std::string error_;
    uint64_t capture_epoch_ns_{0};
    LONG y_stride_{0};
    bool mf_started_{false};
    bool com_initialized_{false};
};

std::unique_ptr<VideoCapture> create_media_foundation_capture() {
    return std::make_unique<MediaFoundationVideoCapture>();
}

} // namespace wicam::windows
