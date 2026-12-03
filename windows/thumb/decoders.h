#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <objidl.h>
#include <thumbcache.h>

// 从 IStream 解码缩略图，返回 32bpp DIBSection HBITMAP 及 alpha 类型。
// max_size 为长边目标最大像素（来自 IThumbnailProvider::GetThumbnail 的 cx）。
HRESULT DecodeThumbnailFromStream(
    IStream* stream,
    UINT max_size,
    HBITMAP* out_bmp,
    WTS_ALPHATYPE* out_alpha);
