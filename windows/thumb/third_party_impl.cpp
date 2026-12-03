// 单独编译第三方单头文件解码器，避免与主代码警告级别冲突。
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN

// stb_image：开启 PNG 是为了让 stb_image 编译出 stbi_zlib_decode_buffer 给 tinyexr 复用
#define STBI_NO_JPEG
#define STBI_NO_BMP
#define STBI_NO_PSD
#define STBI_NO_GIF
#define STBI_NO_PIC
#define STBI_NO_PNM
#define STBI_NO_STDIO
#define STB_IMAGE_IMPLEMENTATION
#include "third_party/stb_image.h"

// tinyexr 只读不写，提供 stbi_zlib_compress 占位以免引用 stb_image_write.h
extern "C" unsigned char* stbi_zlib_compress(
    unsigned char* /*data*/,
    int /*data_len*/,
    int* out_len,
    int /*quality*/) {
  if (out_len) *out_len = 0;
  return nullptr;
}

// tinyexr：复用 stb_image 的 zlib 解压，零额外压缩库依赖
#define TINYEXR_USE_MINIZ (0)
#define TINYEXR_USE_STB_ZLIB (1)
#define TINYEXR_IMPLEMENTATION
#include "third_party/tinyexr.h"
