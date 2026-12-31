<p align="center">
  <img width="592" src="docs/logo.svg" alt="libwebp-cpp: webp images for modern C++">
</p>

<p align="center">
  <img src="https://img.shields.io/badge/C%2B%2B-17%20%7C%2023-06b6d4?style=flat-square" alt="C++17 and C++23">
  <img src="https://img.shields.io/badge/libwebp-1.6.0-a3e635?style=flat-square" alt="libwebp 1.6.0">
  <img src="https://img.shields.io/badge/wrapper-one%20header-0ea5e9?style=flat-square" alt="the wrapper is one header">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-3fb950?style=flat-square" alt="MIT license"></a>
</p>

<p align="center">
  <a href="#-quick-start">Quick start</a> ·
  <a href="#-api">API</a> ·
  <a href="#-errors">Errors</a> ·
  <a href="#-differences-from-the-c-api">Differences from C</a>
</p>

<h1></h1>

<img align="right" width="50%" src="docs/typed.svg" alt="The same job: 22 lines in C, 4 with libwebp-cpp">

**The libwebp you know, without the pain of C.**

A small C++17/C++23 wrapper for [libwebp](https://chromium.googlesource.com/webm/libwebp) 1.6.0, the C library that reads and writes WebP images.

- **Easy:** pixels in a `std::vector` in, a file in a `std::vector` out.
- **Safe:** C handles free themselves, and a size limit protects you from false headers.
- **Clear:** errors are values (`std::expected`), or exceptions with `webp::orThrow`.
- **Small:** one header, C++17 or C++23.
- **Tested:** 73301 cases compared with the C library.

<br clear="right">

## 🚀 Quick start

### Step 1. Add it to your project

<details>
<summary><b>As a subfolder</b></summary>
<br>

```cmake
add_subdirectory(libwebp-cpp)
target_link_libraries(my_app PRIVATE libwebp_cpp::libwebp_cpp)
```

</details>

<details>
<summary><b>As an installed package</b></summary>
<br>

First `cmake --install build --prefix <folder>`, then:

```cmake
find_package(libwebp_cpp CONFIG REQUIRED) # with -DCMAKE_PREFIX_PATH=<folder>
target_link_libraries(my_app PRIVATE libwebp_cpp::libwebp_cpp)
```

The install puts the headers `webp/*.h` and the two C++17 headers in the subfolder `libwebp_cpp` and names the C library `libwebp_cpp_c`, so it does not overwrite the files of a system libwebp.

</details>

### Step 2. Use it

```cpp
#include <webp.hpp>
#include <cstdint>
#include <cstdio>
#include <vector>

int main()
{
    int width = 100, height = 50;
    const auto format = webp::PixelFormat::RGB;
    const std::size_t stride = width * webp::bytesPerPixel(format); // one row after another
    const std::vector<std::uint8_t> pixels(height * stride, 200);

    auto file = webp::encode({pixels, width, height, stride, format}); // lossy, quality 75
    if (!file) {
        std::fprintf(stderr, "encode: %s\n", file.error().message.c_str());
        return 1;
    }
    auto image = webp::decode(*file, 10'000'000); // at most 10 Mpx: the size in the header can be false
    if (!image) {
        std::fprintf(stderr, "decode: %s\n", image.error().message.c_str());
        return 1;
    }
    std::printf("%zu bytes, %d x %d\n", file->size(), image->width, image->height);
}
```

Lossless and with an animation, here with exceptions (`webp::orThrow` throws `std::system_error`):

```cpp
webp::EncodeOptions options;
options.lossless = true;
options.exact = true; // also keep the color of fully transparent pixels
std::vector<std::uint8_t> file = webp::orThrow(webp::encode(image, options)); // webp::Image or webp::ImageView

auto animation = webp::orThrow(webp::AnimationDecoder::create(std::move(file), 10'000'000));
int start = 0;
while (animation.hasNext()) {
    const webp::Frame frame = webp::orThrow(animation.next());
    show(frame.image, start, frame.timestamp); // the whole image, visible from start to timestamp (ms)
    start = frame.timestamp;
}
```

## 📖 API

| Call | What it does |
|---|---|
| `webp::info(data)` | Reads only the header (`WebPGetFeatures`): `width`, `height`, `hasAlpha`, `hasAnimation`, `compression`. |
| `webp::decode(data, maxPixels, format = RGBA)` | Decodes a still image (`WebPDecode`) to `webp::Image`. More pixels than `maxPixels` is the error `too_many_pixels`, before anything is allocated. |
| `webp::encode(view, options = {})` | Writes an image as a WebP file (`WebPEncode`) and returns `webp::Bytes`. |
| `webp::AnimationDecoder::create(file, maxPixels, format = RGBA)` | Opens an animation (`WebPAnimDecoder`) and takes over the file. `format` is `RGBA` or `BGRA`. |
| `AnimationDecoder::info()` | `width`, `height`, `loopCount` (0: without end), `frameCount`. |
| `AnimationDecoder::hasNext()`, `next()` | The next frame as a `webp::Frame`: the whole finished image (`image`) and `timestamp`. |
| `AnimationDecoder::rewind()` | Goes back to the first frame. |
| `webp::EncodeOptions` | `lossless = false`, `quality = 75`, `nearLossless = 100`, `alphaQuality = 100`, `exact = false`. |
| `webp::Image` | An image that owns its pixels: `pixels`, `width`, `height`, `stride`, `format`. It changes into an `ImageView` by itself. |
| `webp::ImageView` | The same with pixels owned by someone else (`webp::span<const std::uint8_t>`). Row `y` starts at `pixels[y * stride]`. |
| `webp::PixelFormat` | `RGB`, `RGBA`, `BGR`, `BGRA`: the order of bytes in memory. The color is not multiplied by alpha. |
| `webp::bytesPerPixel(format)` | 3 or 4, as `std::size_t`. Count the `stride` as `width * bytesPerPixel(format)`: a plain `width * 3` with an `int` does not compile in braces (narrowing of the type). |
| `webp::Bytes` | `std::vector<std::uint8_t>` |
| `webp::Result<T>` | `webp::expected<T, webp::Error>` |
| `webp::expected`, `webp::span` | `std::expected` and `std::span` when the standard library has them (C++23, C++20); in C++17 `tl::expected` and `nonstd::span` (span-lite) with almost the same interface. |
| `webp::orThrow(result)` | Returns the value or throws `std::system_error` with the same code. |

<details>
<summary><b>Good to know: quality, animations, memory</b></summary>
<br>

- `quality` 0–100: in lossy mode the quality, in lossless mode the amount of work (100 is the slowest and the smallest file). `nearLossless` below 100 works only with `lossless` and changes pixels a little. `alphaQuality` below 100 works only without `lossless` and also makes the alpha channel lossy.
- Without `exact` even the lossless mode changes the color of fully transparent pixels (C works like this).
- A side of an image that you write: 1–16383 pixels. The last row in an `ImageView` does not have to be filled up to `stride`.
- `timestamp` is, as in C, the time of the **end** of a frame, in milliseconds from the start of the animation.
- `frame.image` points to the memory of the decoder and is valid until the next call on it or until it is destroyed.
- `AnimationDecoder` shows a still image as one frame with `timestamp` 0.
- You can move an `AnimationDecoder`, but you cannot copy it. An object after a move or after an error has no next frame (`hasNext()` is `false`), `info()` is only zeros, and `next()` returns `invalid_param`.
- `compression` is `Undefined` for an animation (each frame has its own) and when the data ends before the image.
- In an animation `maxPixels` is about the whole canvas. The decoder keeps 8 bytes for each pixel.
- `maxPixels` is not a memory limit. While they work, `decode` (besides the result) and `next()` take up to about 6 more bytes for each pixel, and a specially prepared file with a million pixels can make C take 1.3 GB for code tables (65536 groups of 20 KB). C gives no way to limit this: for files from a source you do not trust, limit the memory of the process.

</details>

## 🚨 Errors

`result.error()` is `webp::Error { std::error_code code; std::string message; }`. In C decoding and encoding have separate codes with the same numbers, so here are two types and two categories: `webp::decode_errc` (`"webp decode"`, values of `VP8StatusCode`) and `webp::encode_errc` (`"webp encode"`, values of `WebPEncodingError`). An error of one kind is never equal to an error of the other. Compare like this: `e.code == webp::decode_errc::bitstream_error`. `message` is `code.message()`, because libwebp has no texts of its own.

| `webp::decode_errc` | When |
|---|---|
| `too_many_pixels` | the image has more pixels than `maxPixels` (a code of the wrapper, -1) |
| `not_enough_data` | the data ends too early; `info` and `AnimationDecoder` also for empty data |
| `bitstream_error` | the data is damaged or this is not WebP; `decode` also for data that is empty or cut in the header; in `next()` every error of a frame, because C does not give the reason |
| `unsupported_feature` | an animation in `decode`; in `next()` an animation longer than 24 days |
| `invalid_param` | `next()` when there is no next frame; `AnimationDecoder` with a format other than `RGBA` and `BGRA` |
| `out_of_memory` | libwebp did not get memory; C also reports some damage of the alpha channel like this |

| `webp::encode_errc` | When |
|---|---|
| `invalid_configuration` | an option out of range, or `quality` is NaN |
| `bad_dimension` | a side outside 1–16383 |
| `bad_view` | `pixels` too short for the given size, `stride` shorter than a row or longer than `INT_MAX / 2` (a code of the wrapper, -1) |
| `partition0_overflow` | lossy mode, a huge image with many details |
| `out_of_memory`, `bitstream_out_of_memory` | libwebp did not get memory |

When there are several errors at once, `encode` reports the first one in this order: options, size, `bad_view`. The other values from C are in both types to make them complete, but this API does not normally return them.

## 🩹 Cut and damaged files

- A file with a RIFF header (so every normal `.webp` file) cut in any place is always an error, also when one byte is missing. You never get a partly decoded image.
- C also accepts a plain VP8/VP8L stream without RIFF. There 1–2 missing bytes at the end can pass without an error; in the tests the image was complete anyway.
- **WebP has no checksum.** Damaged bytes in the image data very often give a wrong image without any error, the same in C. If this matters, keep your own checksum of the file.
- Bytes after the end of RIFF are ignored, as in C.

## 🔍 Differences from the C API

The wrapper returns exactly the same as the C API. The test checks this mostly on bad data: in 73301 cases (17261 of them end with an error) it compares the error code with the code from C, and every byte of the result. It uses lossy and lossless images and images with alpha, animations built byte by byte, files cut in every place, every byte damaged in three ways, false sizes, options and sizes out of range. The differences below are there on purpose. They are fixes:

<details>
<summary><b>Show all 8 differences</b></summary>
<br>

1. **An empty `webp::span` with `data() == nullptr`** is empty data. C tells apart `NULL` (`INVALID_PARAM`) and an empty buffer, and an empty `std::vector` can have one or the other.
2. **`maxPixels`.** C allocates as much as the header says: a file of 100 bytes can ask for 1 GB.
3. **`quality` NaN** is `invalid_configuration`. C lets NaN through and converts it to `int` (undefined behavior).
4. **A too small buffer or a wrong `stride`** (`encode`) is `bad_view`. C does not know the size of the buffer and reads outside it, or ends without an error code. A negative `stride` (in C an image from the bottom) is not available.
5. **Errors of an animation have a reason**, and C returns only `NULL` or 0. After an error of a frame, `hasNext()` is `false`; in C a loop on `WebPAnimDecoderHasMoreFrames` would try the same frame without end.
6. **An animation longer than `INT_MAX` ms** is `unsupported_feature`. C adds the times of the frames in an `int` and overflows it.
7. **`AnimationDecoder` owns the file.** In C the caller must keep it as long as the decoder lives.
8. **RGBA rows with any alignment.** In lossless mode C reads them through `uint32_t*`, which is undefined behavior for an address that cannot be divided by 4. The wrapper copies them byte by byte; the result is the same.

</details>

## 🔧 For developers

<details>
<summary><b>Build and test</b></summary>
<br>

You need CMake 3.24 or newer and a compiler with C++17 or newer. CMake downloads libwebp with FetchContent (git, the release tag from the first `GIT_TAG` in `CMakeLists.txt`) and builds only the static library with the encoder, the decoder and the demuxer, without programs and without libwebpmux. It also downloads two headers that replace missing types in C++17: [tl::expected](https://github.com/TartanLlama/expected) v1.3.1 and [span-lite](https://github.com/martinmoene/span-lite) v0.11.0. C++23 does not use them.

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
```

```powershell
cmake --build build --config Release
```

```powershell
ctest --test-dir build -C Release --output-on-failure
```

</details>

<details>
<summary><b>CI</b></summary>
<br>

- **CI** (`.github/workflows/ci.yml`) builds the project and runs the tests on every push to `main` and every PR: GCC and Clang on Ubuntu, MSVC on Windows, in Debug and Release (C++23), GCC in C++17, and GCC with ASan and UBSan (leaks, double free, access outside a buffer, undefined behavior). After the tests it installs the package and builds `test/consumer` with `find_package`, like another project would.
- **Upstream** (`.github/workflows/upstream.yml`) checks every Monday if there is a newer libwebp release tag. If yes, it updates the first `GIT_TAG`, builds, runs the tests and opens an issue `Upstream <tag>: tests passed/failed` with the result and a ready change for `CMakeLists.txt` (one issue for each release). You can also start it by hand (Actions → Upstream → Run workflow).

</details>

## 🚧 Limits

- Not supported: writing animations, decoding in parts, YUV input and output, cropping and scaling while decoding, metadata (ICC, EXIF, XMP) and libwebpmux, your own write functions, encoding in many threads, a target size or PSNR, a choice of the compression method (`method` has the default value 4), formats with color multiplied by alpha.
- The time to decode a whole animation grows with the square of the number of frames, because C looks for each frame from the start of the list. For files from a source you do not trust, check `info().frameCount` before you start.
- You can use separate objects in many threads at the same time. Use one `AnimationDecoder` in only one thread at a time.
- When there is no memory, `encode` can in rare cases return, without an error, a file that does not decode. libwebp 1.6.0 loses one of its failed allocations (`VP8LResidualImage`), and the wrapper returns the same as C.
- The result is a normal `std::vector`: when there is no memory for it, it throws `std::bad_alloc`.

## 📄 License

libwebp uses a BSD license with three conditions (file `COPYING` in its source) and a separate permission to use patents (file `PATENTS`), and it is linked statically here. The wrapper itself uses the MIT license (file `LICENSE`). The two C++17 headers installed with the package have their own licenses: tl::expected CC0, span-lite Boost Software License 1.0.

---

🤖 AI model used: Claude Opus 5.6 eXtra
