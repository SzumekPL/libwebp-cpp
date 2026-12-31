#ifdef _WIN32
#include <windows.h> // without NOMINMAX on purpose: its macros (min, max, RGB) must not break webp.hpp
#endif
#include <webp.hpp>

int main()
{
    const webp::Bytes pixels{255, 0, 0, 255, 0, 255, 0, 128}; // 2 x 1, RGBA
    int width = 2; // not a constant: the call from the README must not narrow it
    const auto file = webp::encode({pixels, width, 1, width * webp::bytesPerPixel(webp::PixelFormat::RGBA), webp::PixelFormat::RGBA}, {true});
    if (!file)
        return 1;
    const auto image = webp::decode(*file, 2);
    if (!image || image->pixels != pixels)
        return 1;
    auto animation = webp::AnimationDecoder::create(*file, 2); // the demux library is linked too
    return animation && animation->next() ? 0 : 1;
}
