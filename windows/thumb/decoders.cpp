#define NOMINMAX
#define WIN32_LEAN_AND_MEAN

#include "decoders.h"

#include <wincodec.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

// 声明 stb_image / tinyexr 的 C 接口（实现编译在 third_party_impl.cpp 中）
extern "C" {
unsigned char* stbi_load_from_memory(unsigned char const* buffer, int len, int* x, int* y, int* channels_in_file, int desired_channels);
float* stbi_loadf_from_memory(unsigned char const* buffer, int len, int* x, int* y, int* channels_in_file, int desired_channels);
void stbi_image_free(void* retval_from_stbi_load);

int LoadEXRFromMemory(float** out_rgba, int* width, int* height, const unsigned char* memory, size_t size, const char** err);
void FreeEXRErrorMessage(const char* msg);
}

namespace {

template <typename T>
class ComPtr {
 public:
  ComPtr() = default;
  ~ComPtr() { Reset(); }
  ComPtr(const ComPtr&) = delete;
  ComPtr& operator=(const ComPtr&) = delete;

  T** operator&() {
    Reset();
    return &ptr_;
  }
  T* operator->() const { return ptr_; }
  T* Get() const { return ptr_; }
  explicit operator bool() const { return ptr_ != nullptr; }

  void Reset() {
    if (ptr_) {
      ptr_->Release();
      ptr_ = nullptr;
    }
  }

 private:
  T* ptr_ = nullptr;
};

uint16_t ReadBE16(const uint8_t* p) {
  return static_cast<uint16_t>((uint16_t(p[0]) << 8) | uint16_t(p[1]));
}

uint32_t ReadBE32(const uint8_t* p) {
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
         (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

uint16_t ReadLE16(const uint8_t* p) {
  return static_cast<uint16_t>(uint16_t(p[0]) | (uint16_t(p[1]) << 8));
}

bool SeekSet(IStream* s, uint64_t pos) {
  LARGE_INTEGER li;
  li.QuadPart = static_cast<LONGLONG>(pos);
  return SUCCEEDED(s->Seek(li, STREAM_SEEK_SET, nullptr));
}

bool ReadExact(IStream* s, void* dst, ULONG bytes) {
  auto* out = static_cast<uint8_t*>(dst);
  ULONG total = 0;
  while (total < bytes) {
    ULONG got = 0;
    HRESULT hr = s->Read(out + total, bytes - total, &got);
    if (FAILED(hr) || got == 0) return false;
    total += got;
  }
  return true;
}

bool ReadStreamAll(IStream* s, size_t max_bytes, std::vector<uint8_t>& out) {
  if (!SeekSet(s, 0)) return false;
  out.clear();
  uint8_t chunk[65536];
  for (;;) {
    ULONG got = 0;
    HRESULT hr = s->Read(chunk, sizeof(chunk), &got);
    if (FAILED(hr)) return false;
    if (got == 0) break;
    if (out.size() + got > max_bytes) return false;
    out.insert(out.end(), chunk, chunk + got);
  }
  return !out.empty();
}

void ComputeScaledSize(UINT src_w, UINT src_h, UINT max_size, UINT& dst_w, UINT& dst_h) {
  if (max_size == 0 || (src_w <= max_size && src_h <= max_size)) {
    dst_w = src_w;
    dst_h = src_h;
    return;
  }
  if (src_w >= src_h) {
    dst_w = max_size;
    dst_h = std::max<UINT>(1, static_cast<UINT>(
        (static_cast<uint64_t>(src_h) * max_size + src_w / 2) / src_w));
  } else {
    dst_h = max_size;
    dst_w = std::max<UINT>(1, static_cast<UINT>(
        (static_cast<uint64_t>(src_w) * max_size + src_h / 2) / src_h));
  }
}

HBITMAP CreateTopDown32BppDib(UINT w, UINT h, void** out_bits) {
  BITMAPINFO bmi = {};
  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmi.bmiHeader.biWidth = static_cast<LONG>(w);
  bmi.bmiHeader.biHeight = -static_cast<LONG>(h);  // top-down
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;
  return CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS, out_bits, nullptr, 0);
}

// 把任何 IWICBitmapSource 缩放到不超过 max_size，转为 PBGRA32 或 BGR32，输出 HBITMAP
HRESULT BitmapSourceToHBitmap(
    IWICImagingFactory* factory,
    IWICBitmapSource* source,
    UINT max_size,
    bool force_opaque,
    bool swap_rb,
    HBITMAP* out_bmp,
    WTS_ALPHATYPE* out_alpha) {
  UINT src_w = 0, src_h = 0;
  HRESULT hr = source->GetSize(&src_w, &src_h);
  if (FAILED(hr) || src_w == 0 || src_h == 0 || src_w > 32768 || src_h > 32768) {
    return E_FAIL;
  }

  UINT dst_w = src_w, dst_h = src_h;
  ComputeScaledSize(src_w, src_h, max_size, dst_w, dst_h);

  ComPtr<IWICFormatConverter> converter;
  hr = factory->CreateFormatConverter(&converter);
  if (FAILED(hr)) return hr;

  WICPixelFormatGUID src_fmt = {};
  source->GetPixelFormat(&src_fmt);

  // 检查原始格式是否含 Alpha（除非调用方明确要求不透明）
  bool has_alpha = false;
  if (!force_opaque) {
    ComPtr<IWICComponentInfo> comp_info;
    ComPtr<IWICPixelFormatInfo> fmt_info;
    if (SUCCEEDED(factory->CreateComponentInfo(src_fmt, &comp_info)) &&
        SUCCEEDED(comp_info->QueryInterface(IID_PPV_ARGS(&fmt_info)))) {
      UINT channels = 0;
      if (SUCCEEDED(fmt_info->GetChannelCount(&channels)) && channels == 4) {
        // 进一步排除明确无 alpha 的 32bpp 格式（如 32bppBGR / 32bppCMYK 等）
        if (src_fmt != GUID_WICPixelFormat32bppBGR &&
            src_fmt != GUID_WICPixelFormat32bppCMYK) {
          has_alpha = true;
        }
      }
    }
  }

  const REFWICPixelFormatGUID target_fmt =
      has_alpha ? GUID_WICPixelFormat32bppPBGRA : GUID_WICPixelFormat32bppBGR;

  hr = converter->Initialize(
      source, target_fmt, WICBitmapDitherTypeNone, nullptr, 0.0,
      WICBitmapPaletteTypeCustom);
  if (FAILED(hr)) return hr;

  IWICBitmapSource* final_src = converter.Get();
  ComPtr<IWICBitmapScaler> scaler;
  if (dst_w != src_w || dst_h != src_h) {
    hr = factory->CreateBitmapScaler(&scaler);
    if (SUCCEEDED(hr) &&
        SUCCEEDED(scaler->Initialize(
            converter.Get(), dst_w, dst_h, WICBitmapInterpolationModeFant))) {
      final_src = scaler.Get();
    } else {
      dst_w = src_w;
      dst_h = src_h;
    }
  }

  void* bits = nullptr;
  HBITMAP hbmp = CreateTopDown32BppDib(dst_w, dst_h, &bits);
  if (!hbmp || !bits) {
    if (hbmp) DeleteObject(hbmp);
    return E_OUTOFMEMORY;
  }

  const UINT stride = dst_w * 4;
  hr = final_src->CopyPixels(nullptr, stride, stride * dst_h, static_cast<BYTE*>(bits));
  if (FAILED(hr)) {
    DeleteObject(hbmp);
    return hr;
  }

  auto* px = static_cast<uint8_t*>(bits);
  const size_t pixel_count = static_cast<size_t>(dst_w) * dst_h;
  if (swap_rb) {
    for (size_t i = 0; i < pixel_count; ++i) {
      std::swap(px[i * 4 + 0], px[i * 4 + 2]);
    }
  }
  if (!has_alpha) {
    // 确保 Alpha 字节为 255，避免某些渲染路径异常
    for (size_t i = 0; i < pixel_count; ++i) {
      px[i * 4 + 3] = 255;
    }
  }

  *out_bmp = hbmp;
  *out_alpha = has_alpha ? WTSAT_ARGB : WTSAT_RGB;
  return S_OK;
}

HRESULT DecodeWicStream(
    IStream* stream,
    UINT max_size,
    bool force_opaque,
    bool swap_rb,
    HBITMAP* out_bmp,
    WTS_ALPHATYPE* out_alpha) {
  ComPtr<IWICImagingFactory> factory;
  HRESULT hr = CoCreateInstance(
      CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
      IID_PPV_ARGS(&factory));
  if (FAILED(hr)) return hr;

  ComPtr<IWICBitmapDecoder> decoder;
  hr = factory->CreateDecoderFromStream(
      stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder);
  if (FAILED(hr)) return hr;

  ComPtr<IWICBitmapFrameDecode> frame;
  hr = decoder->GetFrame(0, &frame);
  if (FAILED(hr)) return hr;

  return BitmapSourceToHBitmap(
      factory.Get(), frame.Get(), max_size, force_opaque, swap_rb,
      out_bmp, out_alpha);
}

// 把内存中已经解码好的 32bpp PBGRA/BGR buffer 经过 WIC 缩放后输出 HBITMAP
HRESULT PbgraBufferToHBitmap(
    const uint8_t* pbgra,
    UINT src_w,
    UINT src_h,
    bool has_alpha,
    UINT max_size,
    HBITMAP* out_bmp,
    WTS_ALPHATYPE* out_alpha) {
  UINT dst_w = src_w, dst_h = src_h;
  ComputeScaledSize(src_w, src_h, max_size, dst_w, dst_h);

  // 如果尺寸无需缩放，直接拷贝进 DIBSection，不必绕 WIC
  if (dst_w == src_w && dst_h == src_h) {
    void* bits = nullptr;
    HBITMAP hbmp = CreateTopDown32BppDib(dst_w, dst_h, &bits);
    if (!hbmp || !bits) {
      if (hbmp) DeleteObject(hbmp);
      return E_OUTOFMEMORY;
    }
    std::memcpy(bits, pbgra, static_cast<size_t>(dst_w) * dst_h * 4);
    *out_bmp = hbmp;
    *out_alpha = has_alpha ? WTSAT_ARGB : WTSAT_RGB;
    return S_OK;
  }

  ComPtr<IWICImagingFactory> factory;
  HRESULT hr = CoCreateInstance(
      CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
      IID_PPV_ARGS(&factory));
  if (FAILED(hr)) return hr;

  const REFWICPixelFormatGUID fmt =
      has_alpha ? GUID_WICPixelFormat32bppPBGRA : GUID_WICPixelFormat32bppBGR;

  ComPtr<IWICBitmap> wic_bmp;
  const UINT src_stride = src_w * 4;
  hr = factory->CreateBitmapFromMemory(
      src_w, src_h, fmt, src_stride, src_stride * src_h,
      const_cast<BYTE*>(pbgra), &wic_bmp);
  if (FAILED(hr)) return hr;

  return BitmapSourceToHBitmap(
      factory.Get(), wic_bmp.Get(), max_size, !has_alpha, false,
      out_bmp, out_alpha);
}

// -----------------------------------------------------------------------------
// PSD / PSB：只读 Image Resources 里的内嵌 JPEG (8BIM ID 1036 / 1033)
// -----------------------------------------------------------------------------
HRESULT DecodePsdFromStream(
    IStream* stream,
    UINT max_size,
    HBITMAP* out_bmp,
    WTS_ALPHATYPE* out_alpha) {
  if (!SeekSet(stream, 0)) return E_FAIL;

  uint8_t header[26];
  if (!ReadExact(stream, header, sizeof(header))) return E_FAIL;
  if (std::memcmp(header, "8BPS", 4) != 0) return E_FAIL;
  const uint16_t version = ReadBE16(header + 4);
  if (version != 1 && version != 2) return E_FAIL;

  uint8_t len_buf[4];
  if (!ReadExact(stream, len_buf, 4)) return E_FAIL;
  const uint32_t cm_len = ReadBE32(len_buf);
  if (cm_len > 16u * 1024u * 1024u) return E_FAIL;
  if (!SeekSet(stream, 26ull + 4ull + cm_len)) return E_FAIL;

  if (!ReadExact(stream, len_buf, 4)) return E_FAIL;
  const uint32_t ir_len = ReadBE32(len_buf);
  if (ir_len == 0 || ir_len > 64u * 1024u * 1024u) return E_FAIL;

  std::vector<uint8_t> ir(ir_len);
  if (!ReadExact(stream, ir.data(), ir_len)) return E_FAIL;

  const uint8_t* jpeg_ptr = nullptr;
  uint32_t jpeg_len = 0;
  bool swap_rb = false;

  size_t pos = 0;
  while (pos + 12 <= ir.size()) {
    if (std::memcmp(ir.data() + pos, "8BIM", 4) != 0) break;
    const uint16_t id = ReadBE16(ir.data() + pos + 4);
    size_t p = pos + 6;

    const uint8_t name_len = ir[p];
    p += 1 + name_len;
    if ((name_len % 2) == 0) p += 1;

    if (p + 4 > ir.size()) break;
    const uint32_t data_len = ReadBE32(ir.data() + p);
    p += 4;
    if (p + data_len > ir.size()) break;

    if ((id == 1036 || id == 1033) && data_len > 28) {
      const uint32_t format = ReadBE32(ir.data() + p);
      if (format == 1) {
        const uint8_t* candidate = ir.data() + p + 28;
        const uint32_t candidate_len = data_len - 28;
        if (candidate_len > 3 && candidate[0] == 0xFF && candidate[1] == 0xD8) {
          jpeg_ptr = candidate;
          jpeg_len = candidate_len;
          swap_rb = (id == 1033);
          if (id == 1036) break;  // 1036 优先
        }
      }
    }

    pos = p + data_len;
    if ((data_len % 2) != 0) pos += 1;
  }

  if (!jpeg_ptr || jpeg_len == 0) return E_FAIL;

  ComPtr<IWICImagingFactory> factory;
  HRESULT hr = CoCreateInstance(
      CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
      IID_PPV_ARGS(&factory));
  if (FAILED(hr)) return hr;

  ComPtr<IWICStream> wic_stream;
  hr = factory->CreateStream(&wic_stream);
  if (FAILED(hr)) return hr;

  hr = wic_stream->InitializeFromMemory(const_cast<BYTE*>(jpeg_ptr), jpeg_len);
  if (FAILED(hr)) return hr;

  return DecodeWicStream(
      wic_stream.Get(), max_size, /*force_opaque=*/true, swap_rb,
      out_bmp, out_alpha);
}

// -----------------------------------------------------------------------------
// 浮点 RGBA（EXR / HDR）-> Reinhard 色调映射 + sRGB -> 32bpp PBGRA/BGR
// -----------------------------------------------------------------------------
inline uint8_t LinearHdrToSrgbByte(float v) {
  if (!(v > 0.0f)) return 0;  // 拦截负数和 NaN
  // Reinhard tone mapping
  const float mapped = v / (1.0f + v);
  // 精确 sRGB 传递函数
  float srgb;
  if (mapped <= 0.0031308f) {
    srgb = mapped * 12.92f;
  } else {
    srgb = 1.055f * std::pow(mapped, 1.0f / 2.4f) - 0.055f;
  }
  const int iv = static_cast<int>(srgb * 255.0f + 0.5f);
  return static_cast<uint8_t>(std::clamp(iv, 0, 255));
}

HRESULT FloatRgbaToHBitmap(
    const float* rgba,
    int w,
    int h,
    bool check_alpha,
    UINT max_size,
    HBITMAP* out_bmp,
    WTS_ALPHATYPE* out_alpha) {
  if (w <= 0 || h <= 0 || w > 32768 || h > 32768) return E_FAIL;
  const size_t count = static_cast<size_t>(w) * static_cast<size_t>(h);
  std::vector<uint8_t> pbgra(count * 4);

  bool has_alpha = false;
  if (check_alpha) {
    for (size_t i = 0; i < count; ++i) {
      const float a = rgba[i * 4 + 3];
      if (a < 0.998f) {
        has_alpha = true;
        break;
      }
    }
  }

  for (size_t i = 0; i < count; ++i) {
    uint8_t r = LinearHdrToSrgbByte(rgba[i * 4 + 0]);
    uint8_t g = LinearHdrToSrgbByte(rgba[i * 4 + 1]);
    uint8_t b = LinearHdrToSrgbByte(rgba[i * 4 + 2]);
    uint8_t a = 255;
    if (has_alpha) {
      const float fa = std::clamp(rgba[i * 4 + 3], 0.0f, 1.0f);
      a = static_cast<uint8_t>(fa * 255.0f + 0.5f);
      r = static_cast<uint8_t>((uint32_t(r) * a + 127) / 255);
      g = static_cast<uint8_t>((uint32_t(g) * a + 127) / 255);
      b = static_cast<uint8_t>((uint32_t(b) * a + 127) / 255);
    }
    pbgra[i * 4 + 0] = b;
    pbgra[i * 4 + 1] = g;
    pbgra[i * 4 + 2] = r;
    pbgra[i * 4 + 3] = a;
  }

  return PbgraBufferToHBitmap(
      pbgra.data(), static_cast<UINT>(w), static_cast<UINT>(h),
      has_alpha, max_size, out_bmp, out_alpha);
}

HRESULT DecodeExrFromStream(
    IStream* stream,
    UINT max_size,
    HBITMAP* out_bmp,
    WTS_ALPHATYPE* out_alpha) {
  std::vector<uint8_t> buf;
  if (!ReadStreamAll(stream, 256ull * 1024ull * 1024ull, buf)) return E_FAIL;

  float* rgba = nullptr;
  int w = 0, h = 0;
  const char* err = nullptr;
  const int ret = LoadEXRFromMemory(&rgba, &w, &h, buf.data(), buf.size(), &err);
  if (err) FreeEXRErrorMessage(err);
  if (ret != 0 || !rgba) {
    if (rgba) std::free(rgba);
    return E_FAIL;
  }

  HRESULT hr = FloatRgbaToHBitmap(
      rgba, w, h, /*check_alpha=*/true, max_size, out_bmp, out_alpha);
  std::free(rgba);
  return hr;
}

HRESULT DecodeHdrFromStream(
    IStream* stream,
    UINT max_size,
    HBITMAP* out_bmp,
    WTS_ALPHATYPE* out_alpha) {
  std::vector<uint8_t> buf;
  if (!ReadStreamAll(stream, 128ull * 1024ull * 1024ull, buf)) return E_FAIL;

  int w = 0, h = 0, comp = 0;
  float* rgba = stbi_loadf_from_memory(
      buf.data(), static_cast<int>(buf.size()), &w, &h, &comp, 4);
  if (!rgba) return E_FAIL;

  HRESULT hr = FloatRgbaToHBitmap(
      rgba, w, h, /*check_alpha=*/false, max_size, out_bmp, out_alpha);
  stbi_image_free(rgba);
  return hr;
}

bool LooksLikeTgaHeader(const uint8_t* h, size_t len) {
  if (len < 18) return false;
  const uint8_t cmap_type = h[1];
  const uint8_t img_type = h[2];
  if (cmap_type > 1) return false;
  if (img_type != 1 && img_type != 2 && img_type != 3 &&
      img_type != 9 && img_type != 10 && img_type != 11) {
    return false;
  }
  const uint16_t w = ReadLE16(h + 12);
  const uint16_t height = ReadLE16(h + 14);
  const uint8_t bpp = h[16];
  if (w == 0 || height == 0 || w > 32768 || height > 32768) return false;
  if (bpp != 8 && bpp != 15 && bpp != 16 && bpp != 24 && bpp != 32) return false;
  return true;
}

HRESULT DecodeTgaFromStream(
    IStream* stream,
    UINT max_size,
    HBITMAP* out_bmp,
    WTS_ALPHATYPE* out_alpha) {
  std::vector<uint8_t> buf;
  if (!ReadStreamAll(stream, 128ull * 1024ull * 1024ull, buf)) return E_FAIL;
  if (!LooksLikeTgaHeader(buf.data(), buf.size())) return E_FAIL;

  int w = 0, h = 0, comp = 0;
  uint8_t* rgba = stbi_load_from_memory(
      buf.data(), static_cast<int>(buf.size()), &w, &h, &comp, 4);
  if (!rgba || w <= 0 || h <= 0 || w > 32768 || h > 32768) {
    if (rgba) stbi_image_free(rgba);
    return E_FAIL;
  }

  const size_t count = static_cast<size_t>(w) * static_cast<size_t>(h);
  std::vector<uint8_t> pbgra(count * 4);

  bool has_alpha = false;
  if (comp == 4) {
    for (size_t i = 0; i < count; ++i) {
      if (rgba[i * 4 + 3] < 255) {
        has_alpha = true;
        break;
      }
    }
  }

  for (size_t i = 0; i < count; ++i) {
    uint8_t r = rgba[i * 4 + 0];
    uint8_t g = rgba[i * 4 + 1];
    uint8_t b = rgba[i * 4 + 2];
    uint8_t a = has_alpha ? rgba[i * 4 + 3] : 255;
    if (has_alpha) {
      r = static_cast<uint8_t>((uint32_t(r) * a + 127) / 255);
      g = static_cast<uint8_t>((uint32_t(g) * a + 127) / 255);
      b = static_cast<uint8_t>((uint32_t(b) * a + 127) / 255);
    }
    pbgra[i * 4 + 0] = b;
    pbgra[i * 4 + 1] = g;
    pbgra[i * 4 + 2] = r;
    pbgra[i * 4 + 3] = a;
  }
  stbi_image_free(rgba);

  return PbgraBufferToHBitmap(
      pbgra.data(), static_cast<UINT>(w), static_cast<UINT>(h),
      has_alpha, max_size, out_bmp, out_alpha);
}

bool IsJxlMagic(const uint8_t* head, ULONG len) {
  if (len >= 2 && head[0] == 0xFF && head[1] == 0x0A) return true;
  static const uint8_t kJxlBox[12] = {
      0x00, 0x00, 0x00, 0x0C, 'J', 'X', 'L', ' ', 0x0D, 0x0A, 0x87, 0x0A};
  return len >= 12 && std::memcmp(head, kJxlBox, 12) == 0;
}

}  // namespace

HRESULT DecodeThumbnailFromStream(
    IStream* stream,
    UINT max_size,
    HBITMAP* out_bmp,
    WTS_ALPHATYPE* out_alpha) {
  if (!stream || !out_bmp || !out_alpha) return E_INVALIDARG;
  *out_bmp = nullptr;
  *out_alpha = WTSAT_UNKNOWN;

  if (!SeekSet(stream, 0)) return E_FAIL;

  uint8_t head[16] = {};
  ULONG got = 0;
  if (FAILED(stream->Read(head, sizeof(head), &got)) || got < 4) return E_FAIL;

  // 1. PSD / PSB
  if (std::memcmp(head, "8BPS", 4) == 0) {
    return DecodePsdFromStream(stream, max_size, out_bmp, out_alpha);
  }

  // 2. EXR
  if (head[0] == 0x76 && head[1] == 0x2F && head[2] == 0x31 && head[3] == 0x01) {
    return DecodeExrFromStream(stream, max_size, out_bmp, out_alpha);
  }

  // 3. HDR (Radiance)
  if ((got >= 10 && std::memcmp(head, "#?RADIANCE", 10) == 0) ||
      (got >= 6 && std::memcmp(head, "#?RGBE", 6) == 0)) {
    return DecodeHdrFromStream(stream, max_size, out_bmp, out_alpha);
  }

  // 4. JXL -> 尝试走本机系统 WIC
  if (IsJxlMagic(head, got)) {
    if (!SeekSet(stream, 0)) return E_FAIL;
    return DecodeWicStream(
        stream, max_size, /*force_opaque=*/false, /*swap_rb=*/false,
        out_bmp, out_alpha);
  }

  // 5. TGA（无固定魔数，按头校验后走 stbi）
  return DecodeTgaFromStream(stream, max_size, out_bmp, out_alpha);
}
