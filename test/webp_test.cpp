#undef NDEBUG // keep asserts in Release builds
#include <webp.hpp>

#include <atomic>
#include <cassert>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>
#ifdef _MSC_VER
#include <crtdbg.h>
#endif

// The wrapper must behave exactly like the C API, above all on bad input. libwebp does not use errno, so the
// VP8StatusCode or WebPEncodingError (and the pixels or bytes written) is all there is to compare.
// Deliberate differences (fixes):
//  1. An empty span with a NULL data() is an empty input. C tells NULL (INVALID_PARAM) from an empty buffer.
//  2. More pixels than maxPixels: too_many_pixels, before any allocation. C allocates what the header asks for.
//  3. A NaN quality is invalid_configuration. C lets it through and converts it to int (undefined behaviour).
//  4. A view whose span is too small, or whose stride is shorter than a row, is bad_view. C cannot know the size
//     and reads past the end, or fails with no code. So is a stride over INT_MAX / 2, which C doubles in an int,
//     and a negative one (C: rows from the bottom up).
//  5. AnimationDecoder gives a reason where C returns NULL or 0, and after an error it is finished: hasNext() is
//     false. In C the same frame is tried again, and a loop on WebPAnimDecoderHasMoreFrames never ends.
//  6. An animation is stopped with unsupported_feature before C's int timestamp overflows (undefined behaviour).
//  7. AnimationDecoder owns the file. In C the caller must keep it alive.
//  8. RGBA rows may have any alignment. For lossless C reads them through a uint32_t*: undefined when misaligned.

static_assert(std::is_nothrow_move_constructible_v<webp::AnimationDecoder> && !std::is_copy_constructible_v<webp::AnimationDecoder>);
static_assert(std::is_nothrow_move_assignable_v<webp::AnimationDecoder> && !std::is_copy_assignable_v<webp::AnimationDecoder>);

#ifdef WRAP_MALLOC // the linker sends the calls of libwebp here
int failIn = -1; // that many more calls succeed, then one fails; -1: none will, or it already did
bool failNow() { return failIn >= 0 && failIn-- == 0; }
extern "C" {
void* __real_malloc(std::size_t);
void* __real_calloc(std::size_t, std::size_t);
void* __wrap_malloc(std::size_t n) { return failNow() ? nullptr : __real_malloc(n); }
void* __wrap_calloc(std::size_t n, std::size_t size) { return failNow() ? nullptr : __real_calloc(n, size); }
}
void* unwrappedMalloc(std::size_t n) { return __real_malloc(n); }
#else
void* unwrappedMalloc(std::size_t n) { return std::malloc(n); }
#endif

// Every C++ allocation goes through here: to see the biggest one, and to make big ones fail.
#if defined(__GNUC__) && !defined(__clang__) // GCC inlines only one of the pair and takes free() for a mismatch
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif
std::atomic<std::size_t> largest{0}, failOver{SIZE_MAX};
void* operator new(std::size_t n)
{
    if (n > largest)
        largest = n;
    void* const p = n > failOver ? nullptr : unwrappedMalloc(n ? n : 1);
    if (!p)
        throw std::bad_alloc();
    return p;
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

namespace {

using webp::Bytes;
using webp::decode_errc;
using webp::encode_errc;
using webp::EncodeOptions;
using webp::Image;
using webp::ImageView;
using webp::PixelFormat;
using In = webp::span<const std::uint8_t>;

int compared = 0, errors = 0, damagedButOk = 0;
constexpr std::size_t kMaxPixels = 1 << 16; // for damaged headers, so that C does not allocate gigabytes
constexpr PixelFormat kFormats[] = {PixelFormat::RGB, PixelFormat::RGBA, PixelFormat::BGR, PixelFormat::BGRA};

// The wrapper's error is exactly this code, with its message.
bool is(const webp::Error& e, std::error_code code) { return e.code == code && e.message == code.message() && !e.message.empty(); }
bool is(const webp::Error& e, VP8StatusCode s) { return is(e, static_cast<decode_errc>(s)); }

// --- Pictures and files ----------------------------------------------------------------------------------------------

enum class Kind { Smooth, Noise };
// RGBA or BGRA with every kind of alpha, or (opaque) any format.
Image picture(int width, int height, Kind kind, bool alpha, PixelFormat format = PixelFormat::RGBA)
{
    const std::size_t bpp = webp::bytesPerPixel(format);
    Image i{{}, width, height, static_cast<std::size_t>(width) * bpp, format};
    std::uint32_t seed = 1;
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            seed = seed * 1664525u + 1013904223u;
            const std::uint32_t c = kind == Kind::Noise ? seed >> 8 : static_cast<std::uint32_t>(x * 5 + (y * 7 << 8) + (x * y << 16));
            for (std::size_t b = 0; b < 3; ++b)
                i.pixels.push_back(static_cast<std::uint8_t>(c >> (8 * b)));
            if (bpp == 4)
                i.pixels.push_back(static_cast<std::uint8_t>(alpha ? (x + y) * 13 : 255)); // the first pixel is transparent
        }
    return i;
}

EncodeOptions lossless(bool exact = false)
{
    EncodeOptions o;
    o.lossless = true;
    o.exact = exact;
    return o;
}

Bytes cat(std::initializer_list<Bytes> parts)
{
    Bytes all;
    for (const Bytes& p : parts)
        all.insert(all.end(), p.begin(), p.end());
    return all;
}
Bytes from(const Bytes& b, std::size_t first) { return Bytes(b.begin() + static_cast<std::ptrdiff_t>(first), b.end()); }
Bytes cut(const Bytes& b, std::size_t n) { return Bytes(b.begin(), b.begin() + static_cast<std::ptrdiff_t>(n)); }
Bytes tag(std::string_view s) { return Bytes(s.begin(), s.end()); }
Bytes le(std::size_t value, int size)
{
    Bytes v;
    for (int i = 0; i < size; ++i)
        v.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    return v;
}

// Hand-made containers (RFC 9649).
Bytes chunk(std::string_view name, const Bytes& body) { return cat({tag(name), le(body.size(), 4), body, Bytes(body.size() % 2)}); }
Bytes riff(const Bytes& chunks) { return chunk("RIFF", cat({tag("WEBP"), chunks})); }
Bytes vp8x(int flags, int width, int height)
{
    return chunk("VP8X", cat({le(static_cast<std::size_t>(flags), 4), le(static_cast<std::size_t>(width) - 1, 3), le(static_cast<std::size_t>(height) - 1, 3)}));
}
Bytes anim(int loops) { return chunk("ANIM", cat({le(0xFF00FF00, 4), le(static_cast<std::size_t>(loops), 2)})); }
// The image chunks of a still file made by encode(): after RIFF, and after VP8X if there is one.
Bytes imageChunks(const Bytes& file) { return from(file, file[15] == 'X' ? 30 : 12); }
constexpr int kDispose = 1, kNoBlend = 2;
Bytes anmf(int x, int y, const Image& i, int duration, int flags, const Bytes& file)
{
    const auto u = [](int v) { return static_cast<std::size_t>(v); };
    return chunk("ANMF", cat({le(u(x / 2), 3), le(u(y / 2), 3), le(u(i.width - 1), 3), le(u(i.height - 1), 3), le(u(duration), 3), le(u(flags), 1), imageChunks(file)}));
}

// --- info() and decode() against the C API ---------------------------------------------------------------------------

// Where C needs a pointer: never NULL (fix 1).
const std::uint8_t kNone = 0;
const std::uint8_t* c(const Bytes& b) { return b.empty() ? &kNone : b.data(); }

void sameInfo(const Bytes& file)
{
    ++compared;
    WebPBitstreamFeatures f;
    const VP8StatusCode raw = WebPGetFeatures(c(file), file.size(), &f);
    const auto ours = webp::info(file);
    if (raw != VP8_STATUS_OK) {
        ++errors;
        assert(!ours && is(ours.error(), raw));
        return;
    }
    assert(ours && ours->width == f.width && ours->height == f.height && ours->hasAlpha == (f.has_alpha != 0));
    assert(ours->hasAnimation == (f.has_animation != 0) && static_cast<int>(ours->compression) == f.format);
}

// C decodes into its own memory, the wrapper into a vector. Returns the pixels, empty on an error.
Bytes sameDecode(const Bytes& file, PixelFormat format = PixelFormat::RGBA, std::size_t maxPixels = kMaxPixels)
{
    ++compared;
    const auto ours = webp::decode(file, maxPixels, format);
    WebPBitstreamFeatures f;
    if (WebPGetFeatures(c(file), file.size(), &f) == VP8_STATUS_OK && static_cast<std::uint64_t>(f.width) * static_cast<std::uint64_t>(f.height) > maxPixels) {
        ++errors;
        assert(!ours && is(ours.error(), decode_errc::too_many_pixels)); // fix 2
        return {};
    }
    WebPDecoderConfig config;
    assert(WebPInitDecoderConfig(&config));
    config.output.colorspace = static_cast<WEBP_CSP_MODE>(format);
    const VP8StatusCode raw = WebPDecode(c(file), file.size(), &config);
    if (raw != VP8_STATUS_OK) {
        ++errors;
        assert(!ours && is(ours.error(), raw));
        WebPFreeDecBuffer(&config.output);
        return {};
    }
    const WebPRGBABuffer& b = config.output.u.RGBA;
    assert(ours && ours->width == config.output.width && ours->height == config.output.height && ours->format == format);
    assert(ours->stride == static_cast<std::size_t>(b.stride) && ours->pixels.size() == b.size);
    assert(std::memcmp(ours->pixels.data(), b.rgba, b.size) == 0);
    WebPFreeDecBuffer(&config.output);
    return ours->pixels;
}

// --- encode() against the C API --------------------------------------------------------------------------------------

struct CEncoded {
    WebPEncodingError error;
    Bytes file;
};
CEncoded cEncode(const ImageView& v, const EncodeOptions& o)
{
    WebPConfig config;
    assert(WebPConfigInit(&config));
    config.lossless = o.lossless;
    config.quality = o.quality;
    config.near_lossless = o.nearLossless;
    config.alpha_quality = o.alphaQuality;
    config.exact = o.exact;
    if (!WebPValidateConfig(&config))
        return {VP8_ENC_ERROR_INVALID_CONFIGURATION, {}};
    WebPPicture p;
    assert(WebPPictureInit(&p));
    WebPMemoryWriter w;
    WebPMemoryWriterInit(&w);
    p.use_argb = o.lossless;
    p.width = v.width;
    p.height = v.height;
    p.writer = WebPMemoryWrite;
    p.custom_ptr = &w;
    int ok = 0;
    switch (v.format) {
    case PixelFormat::RGB: ok = WebPPictureImportRGB(&p, v.pixels.data(), static_cast<int>(v.stride)); break;
    case PixelFormat::RGBA: ok = WebPPictureImportRGBA(&p, v.pixels.data(), static_cast<int>(v.stride)); break;
    case PixelFormat::BGR: ok = WebPPictureImportBGR(&p, v.pixels.data(), static_cast<int>(v.stride)); break;
    case PixelFormat::BGRA: ok = WebPPictureImportBGRA(&p, v.pixels.data(), static_cast<int>(v.stride)); break;
    }
    ok = ok && WebPEncode(&config, &p);
    assert(ok == (p.error_code == VP8_ENC_OK));
    CEncoded r{p.error_code, {}};
    if (ok)
        r.file.assign(w.mem, w.mem + w.size);
    WebPPictureFree(&p);
    WebPMemoryWriterClear(&w);
    return r;
}

Bytes sameEncode(const ImageView& v, const EncodeOptions& o = {})
{
    ++compared;
    const CEncoded raw = cEncode(v, o);
    const auto ours = webp::encode(v, o);
    if (raw.error != VP8_ENC_OK) {
        ++errors;
        assert(!ours && is(ours.error(), static_cast<encode_errc>(raw.error)));
        return {};
    }
    assert(ours && *ours == raw.file);
    return *ours;
}

void encoding()
{
    // Every size around the 2 x 2 chroma and 16 x 16 macroblock edges, every format, tight and padded rows. The vector
    // has exactly the size the view needs, so AddressSanitizer sees any read past it.
    for (const int width : {1, 2, 3, 15, 16, 17, 33})
        for (const int height : {1, 2, 3, 16, 17})
            for (const PixelFormat format : kFormats)
                for (const bool alpha : {false, true})
                    for (const EncodeOptions& o : {EncodeOptions{}, lossless(), lossless(true)}) {
                        const Image tight = picture(width, height, Kind::Smooth, alpha, format);
                        const Bytes file = sameEncode(tight, o);
                        Bytes padded;
                        const std::size_t stride = tight.stride + 5;
                        for (std::size_t y = 0; y < static_cast<std::size_t>(height); ++y) {
                            padded.resize(y * stride, 0xEE);
                            const auto row = tight.pixels.begin() + static_cast<std::ptrdiff_t>(y * tight.stride);
                            padded.insert(padded.end(), row, row + static_cast<std::ptrdiff_t>(tight.stride));
                        }
                        const Bytes exact(padded.begin(), padded.end()); // capacity() == size()
                        assert(*webp::encode({exact, width, height, stride, format}, o) == file); // fix 8: most rows misaligned
                        const Bytes back = sameDecode(file, format);
                        assert(back.size() == tight.pixels.size());
                        if (o.exact)
                            assert(back == tight.pixels); // truly lossless
                        // fix 4: one byte too few
                        const auto r = webp::encode({In(exact).first(exact.size() - 1), width, height, stride, format}, o);
                        assert(!r && is(r.error(), encode_errc::bad_view));
                    }

    const Image image = picture(33, 17, Kind::Noise, true);

    // C's one-call functions, which use quality 70 for lossless.
    {
        std::uint8_t* out = nullptr;
        std::size_t n = WebPEncodeRGBA(image.pixels.data(), 33, 17, 33 * 4, 42, &out);
        EncodeOptions o;
        o.quality = 42;
        assert(n > 0 && *webp::encode(image, o) == Bytes(out, out + n));
        WebPFree(out);
        n = WebPEncodeLosslessBGRA(image.pixels.data(), 33, 17, 33 * 4, &out);
        o = lossless();
        o.quality = 70;
        assert(n > 0 && *webp::encode({image.pixels, 33, 17, 33 * 4, PixelFormat::BGRA}, o) == Bytes(out, out + n));
        WebPFree(out);
    }

    // Without exact, lossless changes the color of transparent pixels (as in C), and nothing else.
    {
        const Bytes back = webp::decode(*webp::encode(image, lossless()), kMaxPixels)->pixels;
        assert(back != image.pixels);
        for (std::size_t p = 0; p < back.size(); p += 4)
            assert(back[p + 3] == image.pixels[p + 3] && (back[p + 3] == 0 || std::memcmp(&back[p], &image.pixels[p], 4) == 0));
    }

    // The defaults are those of C. For a lossy file exact matters where whole blocks are transparent.
    {
        WebPConfig config;
        assert(WebPConfigInit(&config));
        EncodeOptions o;
        assert(o.lossless == (config.lossless != 0) && o.quality == config.quality && o.exact == (config.exact != 0));
        assert(o.nearLossless == config.near_lossless && o.alphaQuality == config.alpha_quality);
        Image clear = image;
        for (std::size_t p = 3; p < clear.pixels.size(); p += 4)
            clear.pixels[p] = 0;
        const Bytes changed = sameEncode(clear, o);
        o.exact = true;
        assert(sameEncode(clear, o) != changed);
    }

    // Every option, in and out of range, alone and several at once: each one must reach C.
    std::set<std::string> files; // not Bytes: GCC 15 warns inside its own operator<=>
    const float inf = std::numeric_limits<float>::infinity();
    for (const bool ll : {false, true})
        for (const float quality : {-inf, -1.f, -0.f, 0.f, 50.f, 100.f, 100.5f, inf})
            for (const int nearLossless : {INT_MIN, -1, 0, 60, 100, 101, INT_MAX})
                for (const int alphaQuality : {INT_MIN, -1, 0, 60, 100, 101, INT_MAX}) {
                    const Bytes file = sameEncode(image, {ll, quality, nearLossless, alphaQuality, false});
                    files.emplace(file.begin(), file.end());
                }
    assert(files.size() > 10);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    for (const bool ll : {false, true}) {
        const auto r = webp::encode(image, {ll, nan}); // fix 3
        assert(!r && is(r.error(), encode_errc::invalid_configuration));
    }

    // Dimensions: 16383 a side is the limit. With several errors the options come first, then the size, then the view.
    const Bytes line(16384 * 4, 0x55);
    const auto at = [&line](int w, int h) { return ImageView{line, w, h, w > 0 ? static_cast<std::size_t>(w) * 4 : 4, PixelFormat::RGBA}; };
    for (const EncodeOptions& o : {EncodeOptions{}, lossless(), EncodeOptions{false, -1.f}}) {
        assert(sameEncode(at(16383, 1), o).empty() == (o.quality < 0));
        assert(sameEncode(at(1, 16383), o).empty() == (o.quality < 0));
        for (const ImageView& v : {at(16384, 1), at(1, 16384), at(0, 1), at(1, 0), at(0, 0), at(-1, 1), at(1, -1), at(-1, -1)})
            assert(sameEncode(v, o).empty());
    }
    for (const int bad : {0, -1, INT_MIN, 16384, INT_MAX})
        for (const auto& r : {webp::encode({{}, bad, 1, 0, PixelFormat::RGB}), webp::encode({{}, 1, bad, 0, PixelFormat::RGB})})
            assert(!r && is(r.error(), encode_errc::bad_dimension));

    // fix 4: views C would read past, or fail on without a code
    const std::size_t tooWide = std::size_t{INT_MAX / 2} + 1;
    for (const ImageView& v : {ImageView{{}, 1, 1, 4, PixelFormat::RGBA}, ImageView{line, 16383, 2, 16383 * 4, PixelFormat::RGBA},
                               ImageView{line, 2, 2, 7, PixelFormat::RGBA}, ImageView{line, 2, 2, 5, PixelFormat::BGR}, ImageView{line, 2, 2, 0, PixelFormat::RGB},
                               ImageView{line, 1, 1, tooWide, PixelFormat::RGBA}, ImageView{line, 2, 2, SIZE_MAX, PixelFormat::RGBA},
                               ImageView{line, 2, 2, static_cast<std::size_t>(-8), PixelFormat::RGBA}, ImageView{line, 1, 16383, tooWide - 1, PixelFormat::RGBA}}) {
        const auto r = webp::encode(v);
        assert(!r && is(r.error(), encode_errc::bad_view));
    }
    assert(webp::encode({line, 1, 1, tooWide - 1, PixelFormat::RGBA}));

    // No memory for the output vector: the exception gets out and nothing leaks (LeakSanitizer).
    failOver = 100;
    bool thrown = false;
    try {
        (void)webp::encode(image);
    } catch (const std::bad_alloc&) {
        thrown = true;
    }
    failOver = SIZE_MAX;
    assert(thrown);
}

// --- Files that are cut or damaged -----------------------------------------------------------------------------------

template <class Same>
void everyByteFlipped(const Bytes& file, Same same)
{
    Bytes bad = file;
    for (std::size_t i = 0; i < file.size(); ++i)
        for (const int mask : {0x01, 0x80, 0xFF}) {
            bad[i] = static_cast<std::uint8_t>(file[i] ^ mask);
            same(bad);
            bad[i] = file[i];
        }
}

void decoding()
{
    std::vector<Bytes> files, bare;
    for (const Kind kind : {Kind::Smooth, Kind::Noise})
        for (const bool alpha : {false, true})
            for (const EncodeOptions& o : {EncodeOptions{}, lossless()}) {
                files.push_back(*webp::encode(picture(kind == Kind::Noise ? 17 : 35, 19, kind, alpha), o));
                bare.push_back(from(files.back(), files.back()[15] == 'X' ? 30 : 20)); // "ALPH..." or a bitstream alone: C takes them
            }
    files.push_back(*webp::encode(picture(1, 1, Kind::Smooth, false)));
    // Extended format with chunks to skip, one of odd size.
    const Image image = picture(20, 9, Kind::Smooth, false);
    files.push_back(riff(cat({vp8x(0, 20, 9), chunk("ICCP", Bytes(7, 1)), chunk("????", {}), imageChunks(*webp::encode(image)), chunk("EXIF", Bytes(3, 2))})));

    for (const Bytes& file : files) {
        const Bytes whole = sameDecode(file);
        assert(!whole.empty());
        for (const PixelFormat format : kFormats)
            assert(!sameDecode(file, format).empty());
        sameInfo(file);
        assert(sameDecode(cat({file, Bytes(100, 0xAA)})) == whole); // bytes after the RIFF are ignored
        // A file with a RIFF header is never accepted when cut, not even by one byte.
        for (std::size_t n = 0; n < file.size(); ++n) {
            sameInfo(cut(file, n));
            assert(sameDecode(cut(file, n)).empty());
        }
        everyByteFlipped(file, [&whole](const Bytes& bad) {
            sameInfo(bad);
            const Bytes pixels = sameDecode(bad);
            damagedButOk += !pixels.empty() && pixels != whole;
        });
    }
    assert(damagedButOk > 1000); // no checksum in WebP: documented in webp.hpp and the README

    // Without the RIFF header C cannot see that a few bytes are missing at the end; the picture is still whole.
    for (const Bytes& file : bare) {
        const Bytes whole = sameDecode(file);
        assert(!whole.empty());
        for (std::size_t n = 0; n < file.size(); ++n) {
            sameInfo(cut(file, n));
            const Bytes pixels = sameDecode(cut(file, n));
            assert(pixels.empty() || (pixels == whole && file.size() - n <= 2));
        }
        everyByteFlipped(file, [](const Bytes& bad) { sameInfo(bad), sameDecode(bad); });
    }

    // fix 1: empty input, with and without a pointer; not WebP at all
    assert(is(webp::info({}).error(), decode_errc::not_enough_data) && is(webp::decode({}, 1).error(), decode_errc::bitstream_error));
    assert(is(webp::info(In(&kNone, std::size_t{0})).error(), decode_errc::not_enough_data));
    for (const Bytes& foreign : {Bytes(1), Bytes(100), Bytes(100, 0xFF), tag("GIF89a, and enough bytes for a header"), tag("RIFF????WAVEfmt 0123456789012345")})
        sameInfo(foreign), sameDecode(foreign);

    // compression, by name. A file cut before the picture is Undefined, though it is no animation.
    assert(webp::info(files[0])->compression == webp::Compression::Lossy && webp::info(files[1])->compression == webp::Compression::Lossless);
    const auto noPicture = webp::info(cut(files.back(), 30));
    assert(noPicture && noPicture->compression == webp::Compression::Undefined && !noPicture->hasAnimation);

    // An animation is not a still picture.
    const Bytes animation = riff(cat({vp8x(ANIMATION_FLAG, 20, 9), anim(0), anmf(0, 0, image, 5, 0, *webp::encode(image))}));
    sameDecode(animation);
    assert(is(webp::decode(animation, kMaxPixels).error(), decode_errc::unsupported_feature));

    // fix 2: the limit, exactly and one below
    sameDecode(files[0], PixelFormat::RGB, 35 * 19);
    assert(is(webp::decode(files[0], 35 * 19 - 1).error(), decode_errc::too_many_pixels) && is(webp::decode(files[0], 0).error(), decode_errc::too_many_pixels));

    // One pixel wider than C can encode, but a lossless header can say it, and C decodes it.
    Bytes widest = *webp::encode({Bytes(16383 * 3, 7), 16383, 1, 16383 * 3, PixelFormat::RGB}, lossless());
    assert(widest[21] == 0xFE && (widest[22] & 0x3F) == 0x3F); // width - 1 in 14 bits
    widest[21] = 0xFF;
    sameInfo(widest);
    assert(sameDecode(widest).size() == 16384 * 4);

    // Forged sizes, with no limit from the caller: nothing big is allocated for what is not a still picture, and
    // C's error comes back. Two lossless headers of 16384 x 16384 with nothing behind them are over the limit.
    const Bytes huge = chunk("VP8L", cat({{0x2F}, Bytes(3, 0xFF), {0x0F}}));
    largest = 0;
    for (const Bytes& file : {riff(vp8x(0, 1 << 24, 255)), riff(cat({vp8x(0, 1 << 24, 255), huge})), riff(vp8x(ANIMATION_FLAG, 1 << 24, 255)), riff(vp8x(ANIMATION_FLAG, 16384, 16384)),
                              riff(cat({vp8x(ANIMATION_FLAG, 1 << 24, 255), Bytes(64)}))}) {
        sameInfo(file);
        assert(sameDecode(file, PixelFormat::RGBA, SIZE_MAX).empty());
    }
    for (const Bytes& file : {riff(huge), riff(cat({vp8x(0, 16384, 16384), huge}))}) {
        sameInfo(file);
        assert(is(webp::decode(file, std::size_t{16384} * 16384 - 1).error(), decode_errc::too_many_pixels));
    }
    assert(largest < 1000);
}

// --- Animations ------------------------------------------------------------------------------------------------------

enum class Damage { None, Cut, Flipped };
// Returns the number of frames decoded.
int sameAnimation(const Bytes& file, Damage damage, PixelFormat format = PixelFormat::RGBA)
{
    ++compared;
    auto ours = webp::AnimationDecoder::create(file, kMaxPixels, format);
    WebPBitstreamFeatures f;
    const VP8StatusCode status = WebPGetFeatures(c(file), file.size(), &f);
    if (status != VP8_STATUS_OK || static_cast<std::uint64_t>(f.width) * static_cast<std::uint64_t>(f.height) > kMaxPixels) {
        ++errors;
        assert(!ours && (status != VP8_STATUS_OK ? is(ours.error(), status) : is(ours.error(), decode_errc::too_many_pixels)));
        return 0;
    }
    WebPAnimDecoderOptions options;
    assert(WebPAnimDecoderOptionsInit(&options));
    options.color_mode = static_cast<WEBP_CSP_MODE>(format);
    const WebPData data{file.data(), file.size()};
    WebPAnimDecoder* const raw = WebPAnimDecoderNew(&data, &options);
    if (!raw) {
        ++errors;
        assert(!ours && damage != Damage::None); // fix 5: the reason
        assert(is(ours.error(), decode_errc::not_enough_data) || (damage == Damage::Flipped && is(ours.error(), decode_errc::bitstream_error)));
        return 0;
    }
    assert(ours);
    WebPAnimInfo i;
    assert(WebPAnimDecoderGetInfo(raw, &i));
    const webp::AnimationInfo info = ours->info();
    assert(info.width == static_cast<int>(i.canvas_width) && info.height == static_cast<int>(i.canvas_height));
    assert(info.width == f.width && info.height == f.height); // the size that was checked against maxPixels
    assert(info.loopCount == static_cast<int>(i.loop_count) && info.frameCount == static_cast<int>(i.frame_count));

    int frames = 0;
    while (WebPAnimDecoderHasMoreFrames(raw)) {
        assert(ours->hasNext());
        std::uint8_t* canvas = nullptr;
        int timestamp = 0;
        const int ok = WebPAnimDecoderGetNext(raw, &canvas, &timestamp);
        const auto frame = ours->next();
        if (!ok) {
            ++errors;
            assert(!frame && is(frame.error(), decode_errc::bitstream_error) && damage != Damage::None);
            assert(WebPAnimDecoderHasMoreFrames(raw)); // C would go on forever; fix 5
            break;
        }
        ++frames;
        assert(frame && frame->timestamp == timestamp && frame->image.width == info.width && frame->image.height == info.height);
        assert(frame->image.format == format && frame->image.stride == i.canvas_width * std::size_t{4});
        assert(frame->image.pixels.size() == frame->image.stride * i.canvas_height && std::memcmp(frame->image.pixels.data(), canvas, frame->image.pixels.size()) == 0);
    }
    WebPAnimDecoderDelete(raw);
    assert(!ours->hasNext());
    const auto past = ours->next();
    assert(!past && is(past.error(), decode_errc::invalid_param));
    return frames;
}

void animations()
{
    const Image full = picture(24, 18, Kind::Smooth, false), part = picture(11, 7, Kind::Noise, true);
    const Bytes a = *webp::encode(full), b = *webp::encode(part), d = *webp::encode(part, lossless());
    // Offsets, blending, disposal, alpha, lossy and lossless frames.
    const Bytes file = riff(cat({vp8x(ANIMATION_FLAG | ALPHA_FLAG, 24, 18), anim(3), anmf(0, 0, full, 40, 0, a), anmf(2, 4, part, 0, kDispose, b),
                                 anmf(12, 10, part, 70, kNoBlend, d), anmf(8, 8, part, 0xFFFFFF, 0, d), anmf(0, 0, part, 1, kDispose, b)}));
    assert(sameAnimation(file, Damage::None) == 5 && sameAnimation(file, Damage::None, PixelFormat::BGRA) == 5);
    assert(sameAnimation(a, Damage::None) == 1 && sameAnimation(d, Damage::None) == 1); // a still picture is one frame
    assert(sameAnimation(from(a, 20), Damage::None) == 1);
    for (std::size_t n = 0; n < file.size(); ++n)
        assert(sameAnimation(cut(file, n), Damage::Cut) == 0);
    everyByteFlipped(file, [](const Bytes& bad) { sameAnimation(bad, Damage::Flipped); });

    using webp::AnimationDecoder;
    assert(is(AnimationDecoder::create({}, 1).error(), decode_errc::not_enough_data));
    for (const PixelFormat format : {PixelFormat::RGB, PixelFormat::BGR})
        assert(is(AnimationDecoder::create(file, kMaxPixels, format).error(), decode_errc::invalid_param));
    assert(AnimationDecoder::create(file, 24 * 18) && is(AnimationDecoder::create(file, 24 * 18 - 1).error(), decode_errc::too_many_pixels));

    // rewind(), and moves in the middle: the file and the canvas move along.
    AnimationDecoder first = *AnimationDecoder::create(file, kMaxPixels);
    std::vector<Bytes> canvases;
    std::vector<int> timestamps;
    while (first.hasNext()) {
        const webp::Frame f = webp::orThrow(first.next());
        canvases.emplace_back(f.image.pixels.begin(), f.image.pixels.end());
        timestamps.push_back(f.timestamp);
    }
    assert((timestamps == std::vector<int>{40, 40, 110, 110 + 0xFFFFFF, 111 + 0xFFFFFF}));
    first.rewind();
    AnimationDecoder other = *AnimationDecoder::create(d, kMaxPixels); // assigned over while it is alive
    for (std::size_t n = 0; n < canvases.size(); ++n) {
        AnimationDecoder& from = n % 2 ? other : first;
        AnimationDecoder& to = n % 2 ? first : other;
        to = std::move(from);
        const webp::Frame f = webp::orThrow(to.next());
        assert(Bytes(f.image.pixels.begin(), f.image.pixels.end()) == canvases[n] && f.timestamp == timestamps[n]);
        const webp::AnimationInfo i = from.info(); // NOLINT: a moved-from decoder is defined
        assert(!from.hasNext() && i.width == 0 && i.height == 0 && i.loopCount == 0 && i.frameCount == 0);
        from.rewind();
        assert(is(from.next().error(), decode_errc::invalid_param));
    }

    // A move to itself, as in v[i] = std::move(v[j]) with i == j, changes nothing.
    first = *AnimationDecoder::create(file, kMaxPixels);
    AnimationDecoder& same = first;
    first = std::move(same);
    const std::vector<Bytes> reuse(20, Bytes(file.size())); // overwrites the file, had it been freed
    for (const Bytes& canvas : canvases) {
        const webp::Frame f = webp::orThrow(first.next());
        assert(Bytes(f.image.pixels.begin(), f.image.pixels.end()) == canvas);
    }

    // fix 6: 128 of the longest frames fit into C's int, 129 do not.
    const Image dot = picture(1, 1, Kind::Smooth, false);
    const Bytes dotFile = *webp::encode(dot, lossless());
    Bytes frames;
    for (int n = 0; n < 129; ++n)
        frames = cat({frames, anmf(0, 0, dot, 0xFFFFFF, 0, dotFile)});
    AnimationDecoder longest = *AnimationDecoder::create(riff(cat({vp8x(ANIMATION_FLAG, 1, 1), anim(0), frames})), 1);
    for (int round = 0; round < 2; ++round) {
        longest.rewind(); // the time starts again too
        for (int n = 1; n <= 128; ++n)
            assert(longest.next()->timestamp == n * 0xFFFFFF);
    }
    assert(longest.hasNext() && is(longest.next().error(), decode_errc::unsupported_feature) && !longest.hasNext());

    if constexpr (sizeof(std::size_t) == 4) // more than C ever allocates there; a 64-bit system may give 17 GB
        assert(is(AnimationDecoder::create(riff(cat({vp8x(ANIMATION_FLAG, 30000, 20000), anim(0), anmf(0, 0, dot, 1, 0, dotFile)})), SIZE_MAX).error(), decode_errc::out_of_memory));
}

// --- Out of memory ---------------------------------------------------------------------------------------------------

#ifdef WRAP_MALLOC
// Each allocation of C fails in turn: the only quick way to an error inside the import, WebPEncode or the decoder.
// Not compared with a good file: libwebp 1.6.0 misses one of these errors, and then the wrapper gives what C gives.
void failedAllocations()
{
    int failures = 0;
    for (const PixelFormat format : {PixelFormat::RGBA, PixelFormat::BGR})
        for (const EncodeOptions& o : {EncodeOptions{}, lossless()}) {
            const Image image = picture(33, 17, Kind::Noise, true, format);
            for (bool failed = true; failed; ++failures) {
                failIn = failures;
                const CEncoded raw = cEncode(image, o);
                failed = failIn < 0;
                failIn = failures;
                const auto ours = webp::encode(image, o);
                assert(failed == (failIn < 0));
                failIn = -1;
                assert(raw.error != VP8_ENC_OK ? !ours && is(ours.error(), static_cast<encode_errc>(raw.error)) : ours && *ours == raw.file);
            }
            assert(failures > 5);
            failures = 0;
        }

    const Bytes file = *webp::encode(picture(33, 17, Kind::Noise, true), lossless());
    bool created = false;
    for (bool failed = true; failed; ++failures) {
        failIn = failures;
        auto decoder = webp::AnimationDecoder::create(file, kMaxPixels);
        assert(decoder ? failIn >= 0 : is(decoder.error(), decode_errc::out_of_memory)); // fix 5
        if (!decoder)
            continue;
        created = true;
        const auto frame = decoder->next();
        failed = failIn < 0;
        failIn = -1;
        assert(failed ? !frame && is(frame.error(), decode_errc::bitstream_error) && !decoder->hasNext() : frame.has_value());
    }
    assert(created && failures > 5);
}
#endif

// --- Errors ----------------------------------------------------------------------------------------------------------

template <class T>
bool throwsSame(webp::Result<T> r)
{
    const std::error_code code = r.error().code;
    try {
        (void)webp::orThrow(std::move(r));
    } catch (const std::system_error& e) {
        return e.code() == code && e.what() == code.message(); // the text once, not twice
    }
    return false;
}

void errorCodes()
{
    // The same number in C, but never equal.
    static_assert(static_cast<int>(decode_errc::out_of_memory) == static_cast<int>(encode_errc::out_of_memory));
    assert(make_error_code(decode_errc::out_of_memory) != make_error_code(encode_errc::out_of_memory));
    assert(webp::decode_category() != webp::encode_category());
    assert(std::string_view(webp::decode_category().name()) == "webp decode" && std::string_view(webp::encode_category().name()) == "webp encode");
    // Every C code has its own text, and only those.
    const auto ownTexts = [](const std::error_category& category, int end) {
        std::set<std::string> texts;
        for (int code = -1; code < end; ++code)
            texts.insert(category.message(code));
        return static_cast<int>(texts.size()) == end + 1 && category.message(0) == "unknown error" && category.message(end) == "unknown error";
    };
    assert(ownTexts(webp::decode_category(), VP8_STATUS_NOT_ENOUGH_DATA + 1) && ownTexts(webp::encode_category(), VP8_ENC_ERROR_LAST));

    assert(throwsSame(webp::decode({}, 1)) && throwsSame(webp::encode({{}, 0, 0, 0, PixelFormat::RGB})));
    assert(webp::orThrow(webp::info(*webp::encode(picture(3, 2, Kind::Smooth, false)))).width == 3);
}

// The very first calls to libwebp, from several threads at once: its one-time setup must not disturb the results.
void threads()
{
    std::vector<Bytes> files(4);
    std::vector<std::thread> pool;
    for (Bytes& file : files)
        pool.emplace_back([&file] {
            const Image image = picture(65, 33, Kind::Noise, true);
            file = *webp::encode(image);
            const Bytes other = *webp::encode(image, lossless(true));
            assert(webp::decode(other, kMaxPixels)->pixels == image.pixels && webp::decode(file, kMaxPixels));
        });
    for (std::thread& t : pool)
        t.join();
    for (const Bytes& file : files)
        assert(file == cEncode(picture(65, 33, Kind::Noise, true), {}).file);
}

} // namespace

int main()
{
#ifdef _MSC_VER // a failed assert prints and exits instead of opening a dialog
    _set_error_mode(_OUT_TO_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
#endif

    threads();
    errorCodes();
    encoding();
    std::printf("encode same as C API: %d cases (%d errors)\n", compared, errors);
    decoding();
    std::printf("and info, decode: %d cases (%d errors); %d damaged files decode to a wrong picture without an error\n", compared, errors, damagedButOk);
    animations();
#ifdef WRAP_MALLOC
    failedAllocations();
#endif
    std::printf("and animations: %d cases (%d errors)\nall tests passed\n", compared, errors);
}
