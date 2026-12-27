#include "wicam/linux/v4l2_writer.hpp"

#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <limits>
#include <vector>

namespace wicam::linux {

V4L2Writer::V4L2Writer(std::string device, uint32_t width, uint32_t height)
    : device_(std::move(device)), width_(width), height_(height) {}

V4L2Writer::~V4L2Writer() { close(); }

bool V4L2Writer::fail(const std::string& message) {
    error_ = message;
    return false;
}

bool V4L2Writer::open() {
    close();
    error_.clear();
    if (width_ == 0 || height_ == 0 || (width_ & 1u))
        return fail("invalid YUYV output dimensions");

    fd_ = ::open(device_.c_str(), O_RDWR | O_NONBLOCK);
    if (fd_ < 0) return fail("open " + device_ + ": " + std::strerror(errno));

    v4l2_capability capability{};
    if (::ioctl(fd_, VIDIOC_QUERYCAP, &capability) < 0) {
        const std::string message = "VIDIOC_QUERYCAP " + device_ + ": " + std::strerror(errno);
        close();
        return fail(message);
    }
    const uint32_t caps = (capability.capabilities & V4L2_CAP_DEVICE_CAPS)
        ? capability.device_caps : capability.capabilities;
    if (!(caps & V4L2_CAP_VIDEO_OUTPUT)) {
        close();
        return fail("device does not advertise V4L2 video output capability");
    }

    v4l2_format format{};
    format.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    format.fmt.pix.width = width_;
    format.fmt.pix.height = height_;
    format.fmt.pix.pixelformat = V4L2_PIX_FMT_YUYV;
    format.fmt.pix.field = V4L2_FIELD_NONE;
    format.fmt.pix.bytesperline = width_ * 2u;
    const uint64_t requested_size = static_cast<uint64_t>(width_) * height_ * 2u;
    if (requested_size > std::numeric_limits<uint32_t>::max()) {
        close();
        return fail("requested V4L2 frame size overflows sizeimage");
    }
    format.fmt.pix.sizeimage = static_cast<uint32_t>(requested_size);

    if (::ioctl(fd_, VIDIOC_S_FMT, &format) < 0) {
        const std::string message = "VIDIOC_S_FMT " + device_ + ": " + std::strerror(errno);
        close();
        return fail(message);
    }

    if (format.fmt.pix.pixelformat != V4L2_PIX_FMT_YUYV) {
        close();
        return fail("device did not accept YUYV output format");
    }
    if (format.fmt.pix.width == 0 || format.fmt.pix.height == 0 ||
        (format.fmt.pix.width & 1u)) {
        close();
        return fail("device returned invalid YUYV dimensions");
    }
    width_ = format.fmt.pix.width;
    height_ = format.fmt.pix.height;
    bytes_per_line_ = format.fmt.pix.bytesperline;
    if (bytes_per_line_ == 0) bytes_per_line_ = width_ * 2u;
    if (bytes_per_line_ < width_ * 2u) {
        close();
        return fail("device returned a YUYV stride smaller than width * 2");
    }
    const uint64_t minimum_size = static_cast<uint64_t>(bytes_per_line_) * height_;
    size_image_ = format.fmt.pix.sizeimage ? format.fmt.pix.sizeimage : static_cast<size_t>(minimum_size);
    if (minimum_size > size_image_) {
        close();
        return fail("device returned sizeimage smaller than stride * height");
    }
    return true;
}

void V4L2Writer::close() {
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    bytes_per_line_ = 0;
    size_image_ = 0;
}

bool V4L2Writer::write_yuyv(const uint8_t* pixels, size_t size, uint32_t source_stride) {
    if (fd_ < 0) return fail("V4L2 device is not open");
    if (!pixels) return fail("null YUYV frame buffer");
    if (source_stride == 0) source_stride = width_ * 2u;
    if (source_stride < width_ * 2u) return fail("source YUYV stride is too small");
    const uint64_t required = static_cast<uint64_t>(source_stride) * height_;
    if (required > size) return fail("source YUYV buffer is smaller than stride * height");

    const uint8_t* output = pixels;
    std::vector<uint8_t> packed;
    if (source_stride != bytes_per_line_ || size < size_image_) {
        packed.assign(size_image_, 0);
        for (uint32_t row = 0; row < height_; ++row)
            std::memcpy(packed.data() + static_cast<size_t>(row) * bytes_per_line_,
                        pixels + static_cast<size_t>(row) * source_stride,
                        width_ * 2u);
        output = packed.data();
    }

    size_t written = 0;
    while (written < size_image_) {
        ssize_t result = ::write(fd_, output + written, size_image_ - written);
        if (result > 0) {
            written += static_cast<size_t>(result);
            continue;
        }
        if (result < 0 && errno == EINTR) continue;
        if (result < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            pollfd output_ready{fd_, POLLOUT, 0};
            int ready;
            do { ready = ::poll(&output_ready, 1, 100); } while (ready < 0 && errno == EINTR);
            if (ready > 0 && (output_ready.revents & POLLOUT)) continue;
            return fail(ready == 0 ? "V4L2 output remained busy" :
                                     "poll V4L2 output: " + std::string(std::strerror(errno)));
        }
        return fail("write V4L2 frame: " + std::string(std::strerror(errno)));
    }
    error_.clear();
    return true;
}

V4L2FrameSink::V4L2FrameSink(std::string device, uint32_t width, uint32_t height)
    : writer_(std::move(device), width, height) {}

bool V4L2FrameSink::open() { return writer_.open(); }

bool V4L2FrameSink::write(const wicam::media::VideoFrame& frame, std::string& error) {
    wicam::media::YuyvFrame converted;
    if (!converter_.convert(frame, writer_.width(), writer_.height(),
                            writer_.bytes_per_line(), writer_.size_image(), converted, error))
        return false;
    if (!writer_.write_yuyv(converted.bytes.data(), converted.bytes.size(), converted.stride)) {
        error = writer_.error();
        return false;
    }
    error.clear();
    return true;
}

} // namespace wicam::linux
