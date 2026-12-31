#pragma once
// C++17/C++23 RAII wrapper for libwebp 1.6.0: info, decode, encode and an AnimationDecoder. Errors carry the
// library's own codes as std::error_code: webp::decode_errc (VP8StatusCode), webp::encode_errc (WebPEncodingError).

#include <webp/decode.h>
#include <webp/demux.h>
#include <webp/encode.h>

#include <climits>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

namespace webp {

// Everything up to Bytes is shared by the C++17 and C++23 variants below: one category object each, so error
// codes compare equal in a program that mixes both standards.

// Two enums with two categories: C uses the same numbers for both, so a decoding error must never compare equal
// to an encoding error. Values and names are those of C; negative ones are the wrapper's own.
enum class decode_errc {
    too_many_pixels = -1, // width * height is over the caller's maxPixels
    out_of_memory = VP8_STATUS_OUT_OF_MEMORY,
    invalid_param = VP8_STATUS_INVALID_PARAM,
    bitstream_error = VP8_STATUS_BITSTREAM_ERROR,
    unsupported_feature = VP8_STATUS_UNSUPPORTED_FEATURE,
    suspended = VP8_STATUS_SUSPENDED,
    user_abort = VP8_STATUS_USER_ABORT,
    not_enough_data = VP8_STATUS_NOT_ENOUGH_DATA,
};
enum class encode_errc {
    bad_view = -1, // ImageView::pixels is too small for the other fields, or the stride is shorter than a row
    out_of_memory = VP8_ENC_ERROR_OUT_OF_MEMORY,
    bitstream_out_of_memory = VP8_ENC_ERROR_BITSTREAM_OUT_OF_MEMORY,
    null_parameter = VP8_ENC_ERROR_NULL_PARAMETER,
    invalid_configuration = VP8_ENC_ERROR_INVALID_CONFIGURATION,
    bad_dimension = VP8_ENC_ERROR_BAD_DIMENSION,
    partition0_overflow = VP8_ENC_ERROR_PARTITION0_OVERFLOW,
    partition_overflow = VP8_ENC_ERROR_PARTITION_OVERFLOW,
    bad_write = VP8_ENC_ERROR_BAD_WRITE,
    file_too_big = VP8_ENC_ERROR_FILE_TOO_BIG,
    user_abort = VP8_ENC_ERROR_USER_ABORT,
};

} // namespace webp

template <>
struct std::is_error_code_enum<webp::decode_errc> : std::true_type {};
template <>
struct std::is_error_code_enum<webp::encode_errc> : std::true_type {};

namespace webp {

// name() "webp decode". libwebp has no texts for its codes: message() is this table.
inline const std::error_category& decode_category() noexcept
{
    struct Category : std::error_category {
        const char* name() const noexcept override { return "webp decode"; }
        std::string message(int c) const override
        {
            switch (static_cast<decode_errc>(c)) {
            case decode_errc::too_many_pixels: return "image has more pixels than allowed";
            case decode_errc::out_of_memory: return "out of memory";
            case decode_errc::invalid_param: return "invalid parameter";
            case decode_errc::bitstream_error: return "corrupt data or not a WebP file";
            case decode_errc::unsupported_feature: return "unsupported feature";
            case decode_errc::suspended: return "suspended, more data needed";
            case decode_errc::user_abort: return "aborted";
            case decode_errc::not_enough_data: return "data is cut short";
            }
            return "unknown error";
        }
    };
    static const Category c;
    return c;
}

// name() "webp encode"; message() as above.
inline const std::error_category& encode_category() noexcept
{
    struct Category : std::error_category {
        const char* name() const noexcept override { return "webp encode"; }
        std::string message(int c) const override
        {
            switch (static_cast<encode_errc>(c)) {
            case encode_errc::bad_view: return "pixel buffer too small for the width, height, stride and format";
            case encode_errc::out_of_memory: return "out of memory";
            case encode_errc::bitstream_out_of_memory: return "out of memory while writing bits";
            case encode_errc::null_parameter: return "null parameter";
            case encode_errc::invalid_configuration: return "invalid options";
            case encode_errc::bad_dimension: return "width or height is not in 1..16383";
            case encode_errc::partition0_overflow: return "partition 0 is over 512 KB";
            case encode_errc::partition_overflow: return "partition is over 16 MB";
            case encode_errc::bad_write: return "write error";
            case encode_errc::file_too_big: return "file is over 4 GB";
            case encode_errc::user_abort: return "aborted";
            }
            return "unknown error";
        }
    };
    static const Category c;
    return c;
}

inline std::error_code make_error_code(decode_errc e) noexcept { return {static_cast<int>(e), decode_category()}; }
inline std::error_code make_error_code(encode_errc e) noexcept { return {static_cast<int>(e), encode_category()}; }

struct Error {
    std::error_code code; // compare: e.code == webp::decode_errc::bitstream_error
    std::string message;  // code.message(): libwebp gives no other text
};

// The order of the bytes in memory. Alpha is not premultiplied.
enum class PixelFormat { RGB = MODE_RGB, RGBA = MODE_RGBA, BGR = MODE_BGR, BGRA = MODE_BGRA };

constexpr std::size_t bytesPerPixel(PixelFormat f) noexcept
{
    return f == PixelFormat::RGB || f == PixelFormat::BGR ? 3 : 4;
}

enum class Compression { Undefined = 0, Lossy = 1, Lossless = 2 }; // WebPBitstreamFeatures::format

struct Info {
    int width;  // of the canvas for an animation
    int height;
    bool hasAlpha;
    bool hasAnimation;
    Compression compression; // Undefined for an animation (each frame has its own) and when data ends before the picture
};

struct EncodeOptions {
    bool lossless = false;
    float quality = 75;     // 0..100. Lossy: 0 is the smallest file. Lossless: the effort, 100 is slowest and smallest
    int nearLossless = 100; // 0..100, only with lossless: below 100 pixels change slightly for a smaller file
    int alphaQuality = 100; // 0..100, only without lossless: below 100 alpha is lossy too
    bool exact = false;     // keep the color of fully transparent pixels; without it even lossless changes them
};

struct AnimationInfo {
    int width; // of the canvas: every frame is this big
    int height;
    int loopCount; // 0: repeat forever
    int frameCount;
};

using Bytes = std::vector<std::uint8_t>;

} // namespace webp

// C++23: std::expected and std::span. Older: the header-only tl::expected and span-lite (which
// itself uses std::span in C++20), fetched by CMake and installed next to this header.
// Each variant opens its own inline namespace, so a program mixing C++17 and C++23 targets gets
// distinct symbols instead of one inline function name with two different return types.
#if __has_include(<version>)
#include <version>
#endif
#if defined(__cpp_lib_expected) && __cpp_lib_expected >= 202202L
#include <expected>
#include <span>
namespace webp { inline namespace cxx23 {
using std::expected;
using std::span;
using std::unexpected;
#else
#include <nonstd/span.hpp>
#include <tl/expected.hpp>
namespace webp { inline namespace cxx17 {
using nonstd::span;
using tl::expected;
using tl::unexpected;
#endif

template <class T>
using Result = expected<T, Error>;

// The exception API for every function: throws std::system_error(code, message).
template <class T>
T orThrow(Result<T> r)
{
    if (!r) {
        const Error& e = r.error();
        if (e.message == e.code.message())
            throw std::system_error(e.code); // what() would repeat the same text twice
        throw std::system_error(e.code, e.message);
    }
    if constexpr (!std::is_void_v<T>)
        return std::move(*r);
}

// Pixels owned by someone else. Row y starts at pixels[y * stride]; the last row needs no padding after it.
struct ImageView {
    span<const std::uint8_t> pixels;
    int width;
    int height;
    std::size_t stride; // bytes from one row to the next, at least width * bytesPerPixel(format)
    PixelFormat format;
};

// A decoded picture that owns its pixels, with no padding between the rows.
struct Image {
    Bytes pixels;
    int width = 0;
    int height = 0;
    std::size_t stride = 0;
    PixelFormat format = PixelFormat::RGBA;

    operator ImageView() const { return {pixels, width, height, stride, format}; }
};

struct Frame {
    ImageView image; // the whole canvas; valid until the next call on the AnimationDecoder or its end
    int timestamp;   // in ms from the start, as in C: when this frame ends and the next one replaces it
};

namespace detail {

inline unexpected<Error> fail(std::error_code code) { return unexpected<Error>(Error{code, code.message()}); }
inline unexpected<Error> fail(VP8StatusCode s) { return fail(static_cast<decode_errc>(s)); }
inline unexpected<Error> fail(WebPEncodingError e) { return fail(static_cast<encode_errc>(e)); }

// C treats NULL and an empty buffer as different errors, and an empty std::vector may give either.
inline const std::uint8_t* notNull(span<const std::uint8_t> data)
{
    static const std::uint8_t none = 0;
    return data.empty() ? &none : data.data();
}

inline bool over(std::size_t maxPixels, const WebPBitstreamFeatures& f)
{
    return static_cast<std::uint64_t>(f.width) * static_cast<std::uint64_t>(f.height) > maxPixels;
}

struct Free {
    void operator()(WebPAnimDecoder* d) const noexcept { WebPAnimDecoderDelete(d); }
    void operator()(WebPPicture* p) const noexcept { WebPPictureFree(p); }             // what *p owns
    void operator()(WebPMemoryWriter* w) const noexcept { WebPMemoryWriterClear(w); } // what *w owns
};

} // namespace detail

// What the header of a file says, without decoding (WebPGetFeatures): what follows can still be cut or corrupt.
// Errors: not_enough_data (cut before the size is known; empty), bitstream_error (corrupt or not WebP).
inline Result<Info> info(span<const std::uint8_t> data)
{
    WebPBitstreamFeatures f;
    const VP8StatusCode status = WebPGetFeatures(detail::notNull(data), data.size(), &f);
    if (status != VP8_STATUS_OK)
        return detail::fail(status);
    return Info{f.width, f.height, f.has_alpha != 0, f.has_animation != 0, static_cast<Compression>(f.format)};
}

// Decodes a still picture (WebPDecode). maxPixels limits width * height, because the size in the header can be
// forged: a file of 100 bytes may ask for 1 GB. It is checked before anything is allocated.
// It is not a limit on memory. While it runs, C takes up to about 6 bytes per pixel besides the output, and a forged
// file with a million pixels can make it take 1.3 GB for code tables (65536 groups of 20 KB).
// Errors: too_many_pixels, not_enough_data (cut short), bitstream_error (corrupt, not WebP, empty, or cut inside
// the header), unsupported_feature (an animation: use AnimationDecoder), out_of_memory.
// A file with a RIFF header that is cut anywhere is always an error. But WebP has no checksum: damaged pixel data
// often decodes to a wrong picture without any error, as in C.
// Like any std::vector, the output can throw std::bad_alloc.
inline Result<Image> decode(span<const std::uint8_t> data, std::size_t maxPixels,
                            PixelFormat format = PixelFormat::RGBA)
{
    WebPDecoderConfig config;
    if (!WebPInitDecoderConfig(&config)) // webp/decode.h and the library are of different versions
        return detail::fail(VP8_STATUS_INVALID_PARAM);
    const std::uint8_t* const bytes = detail::notNull(data);
    const WebPBitstreamFeatures& f = config.input;
    Image image;
    image.format = format;
    if (WebPGetFeatures(bytes, data.size(), &config.input) == VP8_STATUS_OK) {
        if (detail::over(maxPixels, f))
            return detail::fail(decode_errc::too_many_pixels);
        // A still picture has 14 bits for each side (WEBP_MAX_DIMENSION, one less, is the encoder's limit), but
        // the header of a cut file may claim more. For such a file, and for an animation, nothing is allocated:
        // WebPDecode reports the error before it looks at the output buffer.
        constexpr int longestSide = 16384;
        if (!f.has_animation && f.width <= longestSide && f.height <= longestSide) {
            image.width = f.width;
            image.height = f.height;
            image.stride = static_cast<std::size_t>(f.width) * bytesPerPixel(format);
            image.pixels.resize(image.stride * static_cast<std::size_t>(f.height)); // at most 2^30
        }
    }
    config.output.colorspace = static_cast<WEBP_CSP_MODE>(format);
    config.output.is_external_memory = 1;
    config.output.u.RGBA.rgba = image.pixels.data();
    config.output.u.RGBA.stride = static_cast<int>(image.stride);
    config.output.u.RGBA.size = image.pixels.size();
    const VP8StatusCode status = WebPDecode(bytes, data.size(), &config);
    if (status != VP8_STATUS_OK)
        return detail::fail(status);
    return image;
}

// Encodes one picture into a WebP file (WebPEncode with the default WebPConfig and these options).
// Errors: invalid_configuration (an option out of range), bad_dimension (a side not in 1..16383), bad_view,
// out_of_memory, partition0_overflow (lossy, a huge picture with a lot of detail), ... The first in this order.
// libwebp 1.6.0 misses one of its own failed allocations (VP8LResidualImage): out of memory can also give a file
// that does not decode, without an error.
// Like any std::vector, the output can throw std::bad_alloc.
inline Result<Bytes> encode(const ImageView& image, const EncodeOptions& options = {})
{
    WebPConfig config;
    WebPPicture picture;
    if (!WebPConfigInit(&config) || !WebPPictureInit(&picture)) // webp/encode.h and the library differ in version
        return detail::fail(VP8_ENC_ERROR_INVALID_CONFIGURATION);
    config.lossless = options.lossless;
    config.quality = options.quality;
    config.near_lossless = options.nearLossless;
    config.alpha_quality = options.alphaQuality;
    config.exact = options.exact;
    if (!(options.quality >= 0) || !WebPValidateConfig(&config)) // C lets a NaN quality through
        return detail::fail(VP8_ENC_ERROR_INVALID_CONFIGURATION);

    if (image.width < 1 || image.width > WEBP_MAX_DIMENSION || image.height < 1 || image.height > WEBP_MAX_DIMENSION)
        return detail::fail(VP8_ENC_ERROR_BAD_DIMENSION);
    const std::size_t row = static_cast<std::size_t>(image.width) * bytesPerPixel(image.format);
    if (image.stride < row || image.stride > INT_MAX / 2 || // C computes 2 * stride in an int
        std::uint64_t{image.stride} * static_cast<unsigned>(image.height - 1) + row > image.pixels.size())
        return detail::fail(encode_errc::bad_view);

    WebPMemoryWriter out;
    WebPMemoryWriterInit(&out);
    const std::unique_ptr<WebPMemoryWriter, detail::Free> freeOut(&out);
    const std::unique_ptr<WebPPicture, detail::Free> freePicture(&picture);
    picture.use_argb = options.lossless;
    picture.width = image.width;
    picture.height = image.height;
    picture.writer = WebPMemoryWrite;
    picture.custom_ptr = &out;
    // For lossless C reads RGBA through a uint32_t*, undefined when a row is not aligned to 4 bytes. BGRA is copied
    // as bytes: take RGBA for BGRA there, and swap red and blue in the copy.
    const bool swapLater = options.lossless && image.format == PixelFormat::RGBA;
    const auto importPixels = image.format == PixelFormat::RGB                  ? WebPPictureImportRGB
                              : image.format == PixelFormat::RGBA && !swapLater ? WebPPictureImportRGBA
                              : image.format == PixelFormat::BGR                ? WebPPictureImportBGR
                                                                                : WebPPictureImportBGRA;
    if (!importPixels(&picture, image.pixels.data(), static_cast<int>(image.stride)))
        return detail::fail(picture.error_code);
    if (swapLater)
        for (std::uint32_t *p = picture.argb, *end = p + picture.argb_stride * image.height; p != end; ++p)
            *p = (*p & 0xFF00FF00) | (*p >> 16 & 0xFF) | (*p & 0xFF) << 16;
    if (!WebPEncode(&config, &picture))
        return detail::fail(picture.error_code);
    return Bytes(out.mem, out.mem + out.size);
}

// Decodes an animation frame by frame into full canvases (WebPAnimDecoder). A still picture is one frame.
// Owns the file, because C reads it until the end. Move-only. After an error or a move from it, hasNext() is
// false, info() is all zeros and next() gives invalid_param.
class AnimationDecoder {
public:
    // Move the file in to avoid a copy. maxPixels limits width * height of the canvas, as in decode(); the
    // decoder keeps 8 bytes per pixel, and next() takes as much on top as decode(). format: RGBA or BGRA.
    // Errors: invalid_param (another format), too_many_pixels, not_enough_data (cut short, empty),
    // bitstream_error (corrupt or not WebP), out_of_memory.
    static Result<AnimationDecoder> create(Bytes file, std::size_t maxPixels, PixelFormat format = PixelFormat::RGBA)
    {
        WebPAnimDecoderOptions options;
        if ((format != PixelFormat::RGBA && format != PixelFormat::BGRA) || !WebPAnimDecoderOptionsInit(&options))
            return detail::fail(VP8_STATUS_INVALID_PARAM);
        options.color_mode = static_cast<WEBP_CSP_MODE>(format);

        AnimationDecoder d;
        d.file_ = std::make_unique<const Bytes>(std::move(file));
        d.format_ = format;
        const WebPData data{detail::notNull(*d.file_), d.file_->size()};
        WebPBitstreamFeatures f;
        const VP8StatusCode status = WebPGetFeatures(data.bytes, data.size, &f);
        if (status != VP8_STATUS_OK)
            return detail::fail(status);
        if (detail::over(maxPixels, f))
            return detail::fail(decode_errc::too_many_pixels);
        d.decoder_.reset(WebPAnimDecoderNew(&data, &options));
        if (!d.decoder_) { // C does not say why; the demuxer can
            WebPDemuxState state;
            WebPDemuxDelete(WebPDemuxPartial(&data, &state));
            return detail::fail(state == WEBP_DEMUX_PARSE_ERROR ? VP8_STATUS_BITSTREAM_ERROR
                                : state == WEBP_DEMUX_DONE      ? VP8_STATUS_OUT_OF_MEMORY
                                                                : VP8_STATUS_NOT_ENOUGH_DATA);
        }
        return d;
    }

    AnimationInfo info() const noexcept
    {
        WebPAnimInfo i{};
        (void)WebPAnimDecoderGetInfo(decoder_.get(), &i); // leaves the zeros when decoder_ is null
        return {static_cast<int>(i.canvas_width), static_cast<int>(i.canvas_height), static_cast<int>(i.loop_count),
                static_cast<int>(i.frame_count)};
    }

    bool hasNext() const noexcept { return WebPAnimDecoderHasMoreFrames(decoder_.get()) != 0; }

    // Decodes the next frame onto the canvas. Errors: invalid_param (hasNext() is false), bitstream_error (C gives
    // no reason: also when it is out of memory), unsupported_feature (over 24 days from the start).
    Result<Frame> next()
    {
        if (!hasNext())
            return detail::fail(VP8_STATUS_INVALID_PARAM);
        // C adds the duration of the frame, under 2^24 ms, to the last timestamp in an int.
        const bool tooLong = timestamp_ > INT_MAX - 0xFFFFFF;
        std::uint8_t* canvas = nullptr;
        if (tooLong || !WebPAnimDecoderGetNext(decoder_.get(), &canvas, &timestamp_)) {
            decoder_.reset(); // else hasNext() stays true, and a loop that skips errors never ends
            return detail::fail(tooLong ? VP8_STATUS_UNSUPPORTED_FEATURE : VP8_STATUS_BITSTREAM_ERROR);
        }
        const AnimationInfo i = info();
        const std::size_t stride = static_cast<std::size_t>(i.width) * 4;
        return Frame{{{canvas, stride * static_cast<std::size_t>(i.height)}, i.width, i.height, stride, format_},
                     timestamp_};
    }

    // Starts again from the first frame.
    void rewind() noexcept
    {
        WebPAnimDecoderReset(decoder_.get());
        timestamp_ = 0;
    }

private:
    AnimationDecoder() = default;
    std::unique_ptr<const Bytes> file_; // decoder_ points into it. Not a plain Bytes: a self-move may empty that
    std::unique_ptr<WebPAnimDecoder, detail::Free> decoder_;
    PixelFormat format_ = PixelFormat::RGBA;
    int timestamp_ = 0;
};

}} // namespace webp::cxx23 or webp::cxx17
