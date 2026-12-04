#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dwmapi.h>
#include <objbase.h>
#include <shellapi.h>
#include <wincodec.h>

#include "WebView2.h"
#include "ui_backend.h"
#include "../../core/pack/pack_crypto.h"
#include "../../core/pack/pack_json.h"
#include "../../core/nexus/nexus_client.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

constexpr UINT WM_APP_MINIMIZE      = WM_APP + 1;
constexpr UINT WM_APP_MAXIMIZE      = WM_APP + 2;
constexpr UINT WM_APP_CLOSE         = WM_APP + 3;
constexpr UINT WM_APP_START_DRAG    = WM_APP + 4;
constexpr UINT WM_APP_BROWSER_OPEN   = WM_APP + 20;
constexpr UINT WM_APP_BROWSER_NAV    = WM_APP + 21;
constexpr UINT WM_APP_BROWSER_CLOSE  = WM_APP + 22;
constexpr UINT WM_APP_BROWSER_HUD    = WM_APP + 23;
constexpr UINT WM_APP_BROWSER_DL_CMD = WM_APP + 24;
constexpr UINT_PTR kSplashTimerId = 1001;
constexpr float kSplashDurationSec = 1.6f;

HWND g_hwnd = nullptr;
HWND g_splashHwnd = nullptr;
int  g_cmdShow = SW_SHOW;
bool g_mainRevealed = false;
ICoreWebView2Controller* g_controller = nullptr;
ICoreWebView2* g_webview = nullptr;
std::wstring g_targetUrl;

// ---- NATIVE 100% TRANSPARENT FLOATING DESKTOP SPLASH (UpdateLayeredWindow + 60 FPS Specular Light) ----
struct DesktopSplashState {
    int imgW = 0;
    int imgH = 0;
    int pad  = 44;
    int W    = 0;
    int H    = 0;
    int posX = 0;
    int posY = 0;
    std::vector<uint8_t> srcBgra;   // padded W*H*4 straight-alpha BGRA
    std::vector<float>   shadowA;   // precomputed soft drop-shadow alpha [0..1]
    std::vector<float>   haloA;     // precomputed warm golden rim glow alpha [0..1]
    HDC     hdcMem  = nullptr;
    HBITMAP hBmp    = nullptr;
    HGDIOBJ hOldBmp = nullptr;
    uint8_t* dibBits = nullptr;
    LARGE_INTEGER qpcFreq{};
    LARGE_INTEGER qpcStart{};
    bool active = false;
} g_splash;

inline float Clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }
inline float Smoothstep(float e0, float e1, float x) {
    float t = Clamp01((x - e0) / (e1 - e0));
    return t * t * (3.0f - 2.0f * t);
}
inline float EaseInOutCubic(float t) {
    t = Clamp01(t);
    return t < 0.5f ? (4.0f * t * t * t) : (1.0f - std::pow(-2.0f * t + 2.0f, 3.0f) * 0.5f);
}

void BoxBlurSeparable(const std::vector<float>& in, std::vector<float>& out, int w, int h, int radius) {
    std::vector<float> tmp(static_cast<size_t>(w) * h, 0.0f);
    out.assign(static_cast<size_t>(w) * h, 0.0f);
    float inv = 1.0f / static_cast<float>(radius * 2 + 1);
    for (int y = 0; y < h; ++y) {
        const float* row = in.data() + static_cast<size_t>(y) * w;
        float* dst = tmp.data() + static_cast<size_t>(y) * w;
        float sum = 0.0f;
        for (int k = -radius; k <= radius; ++k) {
            int cx = std::clamp(k, 0, w - 1);
            sum += row[cx];
        }
        for (int x = 0; x < w; ++x) {
            dst[x] = sum * inv;
            int rem = std::clamp(x - radius, 0, w - 1);
            int add = std::clamp(x + radius + 1, 0, w - 1);
            sum += row[add] - row[rem];
        }
    }
    for (int x = 0; x < w; ++x) {
        float sum = 0.0f;
        for (int k = -radius; k <= radius; ++k) {
            int cy = std::clamp(k, 0, h - 1);
            sum += tmp[static_cast<size_t>(cy) * w + x];
        }
        for (int y = 0; y < h; ++y) {
            out[static_cast<size_t>(y) * w + x] = sum * inv;
            int rem = std::clamp(y - radius, 0, h - 1);
            int add = std::clamp(y + radius + 1, 0, h - 1);
            sum += tmp[static_cast<size_t>(add) * w + x] - tmp[static_cast<size_t>(rem) * w + x];
        }
    }
}

bool DecodeWordmarkFromResourceOrFile(HINSTANCE hInst, const std::wstring& wsRoot, int screenW,
                                      int& outW, int& outH, std::vector<uint8_t>& outBgra) {
    std::vector<uint8_t> pngBuf;
    HRSRC hRes = FindResourceW(hInst, MAKEINTRESOURCEW(102), RT_RCDATA);
    if (hRes) {
        HGLOBAL hMem = LoadResource(hInst, hRes);
        const void* ptr = hMem ? LockResource(hMem) : nullptr;
        DWORD sz = SizeofResource(hInst, hRes);
        if (ptr && sz > 16) {
            pngBuf.assign(static_cast<const uint8_t*>(ptr), static_cast<const uint8_t*>(ptr) + sz);
        }
    }
    if (pngBuf.empty()) {
        std::wstring fileP = wsRoot + L"\\ui\\web\\assets\\stratum_wordmark.png";
        HANDLE h = CreateFileW(fileP.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            LARGE_INTEGER sz{};
            if (GetFileSizeEx(h, &sz) && sz.QuadPart > 16 && sz.QuadPart < 10 * 1024 * 1024) {
                pngBuf.resize(static_cast<size_t>(sz.QuadPart));
                DWORD rd = 0;
                ReadFile(h, pngBuf.data(), static_cast<DWORD>(pngBuf.size()), &rd, nullptr);
                pngBuf.resize(rd);
            }
            CloseHandle(h);
        }
    }
    if (pngBuf.empty()) return false;

    IWICImagingFactory* factory = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) || !factory) {
        return false;
    }

    bool ok = false;
    IWICStream* stream = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICBitmapSource* source = nullptr;
    IWICBitmapScaler* scaler = nullptr;
    IWICFormatConverter* conv = nullptr;

    if (SUCCEEDED(factory->CreateStream(&stream)) && stream &&
        SUCCEEDED(stream->InitializeFromMemory(pngBuf.data(), static_cast<DWORD>(pngBuf.size()))) &&
        SUCCEEDED(factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) && decoder &&
        SUCCEEDED(decoder->GetFrame(0, &frame)) && frame) {

        UINT rawW = 0, rawH = 0;
        if (SUCCEEDED(frame->GetSize(&rawW, &rawH)) && rawW > 0 && rawH > 0) {
            int targetW = std::clamp((screenW * 38) / 100, 520, 920);
            int targetH = std::max(40, static_cast<int>(std::lround(static_cast<double>(rawH) * targetW / rawW)));

            source = frame;
            if (static_cast<int>(rawW) != targetW &&
                SUCCEEDED(factory->CreateBitmapScaler(&scaler)) && scaler &&
                SUCCEEDED(scaler->Initialize(frame, static_cast<UINT>(targetW), static_cast<UINT>(targetH), WICBitmapInterpolationModeFant))) {
                source = scaler;
            } else {
                targetW = static_cast<int>(rawW);
                targetH = static_cast<int>(rawH);
            }

            if (SUCCEEDED(factory->CreateFormatConverter(&conv)) && conv &&
                SUCCEEDED(conv->Initialize(source, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
                outW = targetW;
                outH = targetH;
                UINT stride = static_cast<UINT>(targetW * 4);
                outBgra.resize(static_cast<size_t>(stride) * targetH);
                if (SUCCEEDED(conv->CopyPixels(nullptr, stride, static_cast<UINT>(outBgra.size()), outBgra.data()))) {
                    ok = true;
                }
            }
        }
    }

    if (conv)    conv->Release();
    if (scaler)  scaler->Release();
    if (frame)   frame->Release();
    if (decoder) decoder->Release();
    if (stream)  stream->Release();
    factory->Release();
    return ok;
}

void CleanupDesktopSplash() {
    g_splash.active = false;
    if (g_splashHwnd) {
        KillTimer(g_splashHwnd, kSplashTimerId);
        DestroyWindow(g_splashHwnd);
        g_splashHwnd = nullptr;
    }
    if (g_splash.hdcMem) {
        if (g_splash.hOldBmp) SelectObject(g_splash.hdcMem, g_splash.hOldBmp);
        if (g_splash.hBmp)    DeleteObject(g_splash.hBmp);
        DeleteDC(g_splash.hdcMem);
        g_splash.hdcMem = nullptr;
        g_splash.hBmp = nullptr;
        g_splash.hOldBmp = nullptr;
        g_splash.dibBits = nullptr;
    }
    g_splash.srcBgra.clear();
    g_splash.srcBgra.shrink_to_fit();
    g_splash.shadowA.clear();
    g_splash.shadowA.shrink_to_fit();
    g_splash.haloA.clear();
    g_splash.haloA.shrink_to_fit();
}

void ResizeWebView();

void RevealMainWindowNow() {
    if (g_mainRevealed) return;
    g_mainRevealed = true;
    CleanupDesktopSplash();
    if (g_hwnd) {
        ShowWindow(g_hwnd, g_cmdShow ? g_cmdShow : SW_SHOW);
        UpdateWindow(g_hwnd);
        ResizeWebView();
        if (g_controller) g_controller->put_IsVisible(TRUE);
        SetForegroundWindow(g_hwnd);
    }
}

void RenderDesktopSplashFrame(float tSec) {
    if (!g_splash.active || !g_splashHwnd || !g_splash.dibBits) return;

    const int W = g_splash.W;
    const int H = g_splash.H;
    const int pad = g_splash.pad;
    const float invImgW = 1.0f / static_cast<float>(std::max(1, g_splash.imgW));
    const float invImgH = 1.0f / static_cast<float>(std::max(1, g_splash.imgH));

    // Snappy cinematic fade-in (0.0 -> 0.24s) and crisp dissolve (1.32 -> 1.60s)
    const float fadeIn  = Smoothstep(0.0f, 0.24f, tSec);
    const float fadeOut = 1.0f - Smoothstep(1.32f, kSplashDurationSec, tSec);
    const float env     = fadeIn * fadeOut;

    // Pass 1: brilliant diagonal sunlight sweeping S -> T -> R -> A -> T -> U -> M (0.10s -> 0.85s)
    float p1Prog = (tSec - 0.10f) / 0.75f;
    float p1Amp  = (p1Prog > 0.0f && p1Prog < 1.0f) ? (std::sin(p1Prog * 3.14159265f)) : 0.0f;
    float p1Pos  = -0.22f + 1.44f * EaseInOutCubic(p1Prog);

    // Pass 2: warm molten champagne-gold reflection sweeping back M -> S (0.58s -> 1.24s)
    float p2Prog = (tSec - 0.58f) / 0.66f;
    float p2Amp  = (p2Prog > 0.0f && p2Prog < 1.0f) ? (std::sin(p2Prog * 3.14159265f)) : 0.0f;
    float p2Pos  = 1.22f - 1.44f * EaseInOutCubic(p2Prog);

    // Pass 3: crisp finishing silver-gold glint S -> M (0.95s -> 1.48s)
    float p3Prog = (tSec - 0.95f) / 0.53f;
    float p3Amp  = (p3Prog > 0.0f && p3Prog < 1.0f) ? (std::sin(p3Prog * 3.14159265f)) : 0.0f;
    float p3Pos  = -0.20f + 1.40f * EaseInOutCubic(p3Prog);

    // Travelling optical star-glint along the top & lower bevel edges during Pass 1 & Pass 3
    float flareX = -10.0f, flareY = 0.0f, flareAmp = 0.0f;
    if (p1Amp > 0.05f) {
        flareX = p1Pos;
        flareY = 0.14f;
        flareAmp = p1Amp * 0.85f;
    } else if (p3Amp > 0.05f) {
        flareX = p3Pos;
        flareY = 0.80f;
        flareAmp = p3Amp * 0.78f;
    }

    const float invSig1Sq = 1.0f / (2.0f * 0.068f * 0.068f);
    const float invSig2Sq = 1.0f / (2.0f * 0.095f * 0.095f);
    const float invSig3Sq = 1.0f / (2.0f * 0.048f * 0.048f);

    const uint8_t* src = g_splash.srcBgra.data();
    const float* shA   = g_splash.shadowA.data();
    const float* hlA   = g_splash.haloA.data();
    uint8_t* dst       = g_splash.dibBits;

    for (int y = 0; y < H; ++y) {
        const float ny = (static_cast<float>(y - pad)) * invImgH;
        const float tilt1 = (ny - 0.5f) * 0.24f;
        const float tilt2 = (ny - 0.5f) * 0.20f;
        const float dyFlare = ny - flareY;

        for (int x = 0; x < W; ++x) {
            const size_t idx = static_cast<size_t>(y) * W + x;
            const size_t p4  = idx * 4;
            const uint8_t a8 = src[p4 + 3];
            const float sa   = shA[idx];
            const float ha   = hlA[idx];

            if (a8 == 0 && sa < 0.002f && ha < 0.002f) {
                dst[p4 + 0] = 0;
                dst[p4 + 1] = 0;
                dst[p4 + 2] = 0;
                dst[p4 + 3] = 0;
                continue;
            }

            const float nx = (static_cast<float>(x - pad)) * invImgW;

            // Compute volumetric light beams at this pixel
            float b1 = 0.0f, b1Cool = 0.0f;
            if (p1Amp > 0.001f) {
                float d1 = (nx - tilt1) - p1Pos;
                b1 = p1Amp * std::exp(-(d1 * d1) * invSig1Sq);
                float dc = d1 - 0.055f;
                b1Cool = p1Amp * std::exp(-(dc * dc) * (invSig1Sq * 1.6f));
            }
            float b2 = 0.0f;
            if (p2Amp > 0.001f) {
                float d2 = (nx + tilt2) - p2Pos;
                b2 = p2Amp * std::exp(-(d2 * d2) * invSig2Sq);
            }
            float b3 = 0.0f;
            if (p3Amp > 0.001f) {
                float d3 = (nx - tilt1) - p3Pos;
                b3 = p3Amp * std::exp(-(d3 * d3) * invSig3Sq);
            }

            const float totalBeam = b1 + b2 * 0.72f + b3;

            // Soft obsidian shadow + warm golden rim halo strictly hugging the letters
            float outA = sa * 0.56f;
            float outR = 0.0f;
            float outG = 0.0f;
            float outB = 0.0f;

            if (ha > 0.002f) {
                float glowAlpha = ha * (0.14f + 0.34f * std::min(1.2f, totalBeam));
                float nr = 244.0f + 11.0f * b1;
                float ng = 205.0f + 26.0f * b1;
                float nb = 128.0f + 58.0f * b1Cool;
                // Porter-Duff source-over onto shadow
                float invG = 1.0f - glowAlpha;
                outR = nr * glowAlpha + outR * invG;
                outG = ng * glowAlpha + outG * invG;
                outB = nb * glowAlpha + outB * invG;
                outA = glowAlpha + outA * invG;
            }

            // Composite the real metallic bevelled STRATUM letter pixel with living specular highlights!
            if (a8 > 0) {
                const float fa = static_cast<float>(a8) * (1.0f / 255.0f);
                float sb = static_cast<float>(src[p4 + 0]);
                float sg = static_cast<float>(src[p4 + 1]);
                float sr = static_cast<float>(src[p4 + 2]);

                // Bevel luminance weighting: raised metallic highlights catch bright specular glare!
                const float luma = (0.299f * sr + 0.587f * sg + 0.114f * sb) * (1.0f / 255.0f);
                const float bevelBoost = 0.52f + 0.88f * luma * luma;

                // Living micro-shimmer ripple playing continuously across the machined gold
                const float shimmer = 0.5f + 0.5f * std::sin(nx * 14.0f - tSec * 3.6f + ny * 3.2f);
                const float micro   = shimmer * luma * 22.0f;

                sr += bevelBoost * (b1 * 172.0f + b2 * 112.0f + b3 * 165.0f) + micro;
                sg += bevelBoost * (b1 * 158.0f + b2 *  86.0f + b3 * 156.0f) + b1Cool * 26.0f + micro * 0.88f;
                sb += bevelBoost * (b1 * 124.0f + b2 *  34.0f + b3 * 142.0f) + b1Cool * 52.0f + micro * 0.60f;

                if (sr > 255.0f) sr = 255.0f;
                if (sg > 255.0f) sg = 255.0f;
                if (sb > 255.0f) sb = 255.0f;

                // Source-over onto premultiplied shadow+halo background
                const float invFa = 1.0f - fa;
                outR = sr * fa + outR * invFa;
                outG = sg * fa + outG * invFa;
                outB = sb * fa + outB * invFa;
                outA = fa + outA * invFa;
            }

            // Delicate anamorphic lens flare glint riding the active letter bevel
            if (flareAmp > 0.01f && (a8 > 24 || ha > 0.12f)) {
                float dxF = nx - flareX;
                float streak = std::exp(-(dxF * dxF * 95.0f + dyFlare * dyFlare * 190.0f));
                float core   = std::exp(-(dxF * dxF * 900.0f + dyFlare * dyFlare * 520.0f));
                float fl = flareAmp * (core * 0.92f + streak * 0.42f);
                if (fl > 0.01f) {
                    float flA = std::min(1.0f, fl);
                    outR = std::min(255.0f, outR + 255.0f * flA);
                    outG = std::min(255.0f, outG + 246.0f * flA);
                    outB = std::min(255.0f, outB + 215.0f * flA);
                    outA = std::min(1.0f, std::max(outA, flA * 0.85f));
                }
            }

            // Apply smooth global fade envelope & write premultiplied BGRA for DWM ULW_ALPHA
            const float finalA = Clamp01(outA * env);
            const uint8_t fa8  = static_cast<uint8_t>(finalA * 255.0f + 0.5f);
            const float scaleC = (outA > 0.0001f) ? (finalA / outA) : 0.0f;
            auto toPre = [&](float cPre) -> uint8_t {
                float v = cPre * scaleC;
                if (v < 0.0f) v = 0.0f;
                if (v > static_cast<float>(fa8)) v = static_cast<float>(fa8);
                return static_cast<uint8_t>(v + 0.5f);
            };
            dst[p4 + 0] = toPre(outB);
            dst[p4 + 1] = toPre(outG);
            dst[p4 + 2] = toPre(outR);
            dst[p4 + 3] = fa8;
        }
    }

    HDC hdcScreen = GetDC(nullptr);
    POINT ptDst{ g_splash.posX, g_splash.posY };
    SIZE  sz{ W, H };
    POINT ptSrc{ 0, 0 };
    BLENDFUNCTION bf{};
    bf.BlendOp = AC_SRC_OVER;
    bf.BlendFlags = 0;
    bf.SourceConstantAlpha = 255;
    bf.AlphaFormat = AC_SRC_ALPHA;
    UpdateLayeredWindow(g_splashHwnd, hdcScreen, &ptDst, &sz, g_splash.hdcMem, &ptSrc, 0, &bf, ULW_ALPHA);
    ReleaseDC(nullptr, hdcScreen);
}

LRESULT CALLBACK SplashWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_TIMER:
            if (wp == kSplashTimerId && g_splash.active) {
                LARGE_INTEGER now{};
                QueryPerformanceCounter(&now);
                float tSec = static_cast<float>(now.QuadPart - g_splash.qpcStart.QuadPart) /
                             static_cast<float>(g_splash.qpcFreq.QuadPart);
                if (tSec >= kSplashDurationSec) {
                    RevealMainWindowNow();
                } else {
                    RenderDesktopSplashFrame(tSec);
                }
                return 0;
            }
            break;
        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN:
            RevealMainWindowNow();
            return 0;
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE || wp == VK_SPACE || wp == VK_RETURN) {
                RevealMainWindowNow();
                return 0;
            }
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool StartFloatingDesktopSplash(HINSTANCE hInst, const std::wstring& wsRoot, int screenW, int screenH) {
    int imgW = 0, imgH = 0;
    std::vector<uint8_t> rawBgra;
    if (!DecodeWordmarkFromResourceOrFile(hInst, wsRoot, screenW, imgW, imgH, rawBgra)) {
        return false;
    }

    const int pad = 44;
    const int W = imgW + pad * 2;
    const int H = imgH + pad * 2;

    g_splash.imgW = imgW;
    g_splash.imgH = imgH;
    g_splash.pad  = pad;
    g_splash.W    = W;
    g_splash.H    = H;
    g_splash.posX = (screenW - W) / 2;
    g_splash.posY = (screenH - H) / 2;
    g_splash.srcBgra.assign(static_cast<size_t>(W) * H * 4, 0);

    std::vector<float> alphaRaw(static_cast<size_t>(W) * H, 0.0f);
    std::vector<float> shadowSrc(static_cast<size_t>(W) * H, 0.0f);

    for (int y = 0; y < imgH; ++y) {
        for (int x = 0; x < imgW; ++x) {
            const size_t s4 = (static_cast<size_t>(y) * imgW + x) * 4;
            const size_t dIdx = static_cast<size_t>(y + pad) * W + (x + pad);
            const size_t d4 = dIdx * 4;
            g_splash.srcBgra[d4 + 0] = rawBgra[s4 + 0];
            g_splash.srcBgra[d4 + 1] = rawBgra[s4 + 1];
            g_splash.srcBgra[d4 + 2] = rawBgra[s4 + 2];
            g_splash.srcBgra[d4 + 3] = rawBgra[s4 + 3];
            float fa = static_cast<float>(rawBgra[s4 + 3]) * (1.0f / 255.0f);
            alphaRaw[dIdx] = fa;
            int sy = y + pad + 5;
            if (sy < H) shadowSrc[static_cast<size_t>(sy) * W + (x + pad)] = fa;
        }
    }

    // Two fast separable box blurs yield silky Gaussian-like floating shadow & golden rim halo
    std::vector<float> tmpSh, tmpHl;
    BoxBlurSeparable(shadowSrc, tmpSh, W, H, 8);
    BoxBlurSeparable(tmpSh, g_splash.shadowA, W, H, 6);
    BoxBlurSeparable(alphaRaw, tmpHl, W, H, 10);
    BoxBlurSeparable(tmpHl, g_splash.haloA, W, H, 7);

    // Create 32-bit top-down DIBSection for zero-copy UpdateLayeredWindow blits
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = W;
    bmi.bmiHeader.biHeight      = -H; // top-down
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    HDC hdcScreen = GetDC(nullptr);
    g_splash.hdcMem = CreateCompatibleDC(hdcScreen);
    void* bits = nullptr;
    g_splash.hBmp = CreateDIBSection(hdcScreen, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, hdcScreen);
    if (!g_splash.hdcMem || !g_splash.hBmp || !bits) {
        CleanupDesktopSplash();
        return false;
    }
    g_splash.hOldBmp = SelectObject(g_splash.hdcMem, g_splash.hBmp);
    g_splash.dibBits = static_cast<uint8_t*>(bits);

    WNDCLASSEXW swc{};
    swc.cbSize = sizeof(swc);
    swc.lpfnWndProc = SplashWndProc;
    swc.hInstance = hInst;
    swc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    swc.lpszClassName = L"StratumFloatingSplash";
    RegisterClassExW(&swc);

    g_splashHwnd = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        swc.lpszClassName,
        L"STRATUM",
        WS_POPUP,
        g_splash.posX, g_splash.posY, W, H,
        nullptr, nullptr, hInst, nullptr);

    if (!g_splashHwnd) {
        CleanupDesktopSplash();
        return false;
    }

    QueryPerformanceFrequency(&g_splash.qpcFreq);
    QueryPerformanceCounter(&g_splash.qpcStart);
    g_splash.active = true;

    ShowWindow(g_splashHwnd, SW_SHOWNOACTIVATE);
    RenderDesktopSplashFrame(0.0f);
    SetTimer(g_splashHwnd, kSplashTimerId, 16, nullptr);
    return true;
}

using FnCreateWebView2Env = HRESULT (STDAPICALLTYPE*)(
    PCWSTR browserExecutableFolder,
    PCWSTR userDataFolder,
    ICoreWebView2EnvironmentOptions* environmentOptions,
    ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler* environmentCreatedHandler);

UINT GetWindowDpiSafe(HWND hwnd) {
    UINT dpi = 96;
    HMODULE hUser = GetModuleHandleW(L"user32.dll");
    if (hUser) {
        if (hwnd) {
            using FnDpiWin = UINT (WINAPI*)(HWND);
            if (auto fn = reinterpret_cast<FnDpiWin>(GetProcAddress(hUser, "GetDpiForWindow"))) {
                UINT v = fn(hwnd);
                if (v >= 96) dpi = v;
            }
        } else {
            using FnDpiSys = UINT (WINAPI*)();
            if (auto fn = reinterpret_cast<FnDpiSys>(GetProcAddress(hUser, "GetDpiForSystem"))) {
                UINT v = fn();
                if (v >= 96) dpi = v;
            }
        }
    }
    return dpi;
}

void ResizeWebView() {
    if (!g_controller || !g_hwnd) return;
    RECT rc{};
    GetClientRect(g_hwnd, &rc);
    g_controller->put_Bounds(rc);

    // High-DPI / 4K TV (e.g. 3840x2160 @ 300% -> 1280x720 logical DIPs) smart auto-fit:
    // keeps 1.0x native sharpness on 1080p/1440p/4K@150-200%, and gently fits 1480x880 UI
    // into smaller logical viewports (300% TV / 720p laptops) with razor-sharp native pixels!
    double scale = static_cast<double>(GetWindowDpiSafe(g_hwnd)) / 96.0;
    double logW  = static_cast<double>(rc.right - rc.left) / scale;
    double logH  = static_cast<double>(rc.bottom - rc.top) / scale;
    double zoom  = 1.0;
    if (logW > 100.0 && logH > 100.0 && (logW < 1360.0 || logH < 780.0)) {
        double zw = logW / 1380.0;
        double zh = logH / 790.0;
        zoom = std::clamp(std::min(zw, zh), 0.72, 1.0);
    }
    g_controller->put_ZoomFactor(zoom);
}

class ControllerCompletedHandler final : public ICoreWebView2CreateCoreWebView2ControllerCompletedHandler {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler) {
            *ppv = static_cast<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override  { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --ref_;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE Invoke(HRESULT result, ICoreWebView2Controller* controller) override {
        if (FAILED(result) || !controller) return S_OK;
        g_controller = controller;
        g_controller->AddRef();

        // Set dark Basalt background immediately (zero white flash!)
        ICoreWebView2Controller2* ctrl2 = nullptr;
        if (SUCCEEDED(g_controller->QueryInterface(IID_ICoreWebView2Controller2, reinterpret_cast<void**>(&ctrl2))) && ctrl2) {
            COREWEBVIEW2_COLOR bg{ 255, 11, 14, 20 };
            ctrl2->put_DefaultBackgroundColor(bg);
            ctrl2->Release();
        }

        if (SUCCEEDED(g_controller->get_CoreWebView2(&g_webview)) && g_webview) {
            ICoreWebView2Settings* settings = nullptr;
            if (SUCCEEDED(g_webview->get_Settings(&settings)) && settings) {
                settings->put_AreDefaultContextMenusEnabled(FALSE);
                settings->put_IsStatusBarEnabled(FALSE);
                settings->put_IsZoomControlEnabled(FALSE);
                settings->put_AreDevToolsEnabled(TRUE);
                settings->Release();
            }
            ResizeWebView();
            g_webview->Navigate(g_targetUrl.c_str());
        }
        return S_OK;
    }
private:
    std::atomic<ULONG> ref_{1};
};

class EnvCompletedHandler final : public ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler) {
            *ppv = static_cast<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override  { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --ref_;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE Invoke(HRESULT result, ICoreWebView2Environment* env) override {
        if (FAILED(result) || !env || !g_hwnd) return S_OK;
        auto* handler = new ControllerCompletedHandler();
        env->CreateCoreWebView2Controller(g_hwnd, handler);
        handler->Release();
        return S_OK;
    }
private:
    std::atomic<ULONG> ref_{1};
};

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_NCCALCSIZE:
            if (wp == TRUE) return 0; // true borderless client area
            break;
        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
            int dpi = static_cast<int>(GetWindowDpiSafe(hwnd));
            RECT work{};
            SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
            int workW = std::max(640, static_cast<int>(work.right - work.left));
            int workH = std::max(480, static_cast<int>(work.bottom - work.top));
            mmi->ptMinTrackSize.x = std::min(MulDiv(980, dpi, 96), workW - 24);
            mmi->ptMinTrackSize.y = std::min(MulDiv(620, dpi, 96), workH - 24);
            return 0;
        }
        case 0x02E0 /*WM_DPICHANGED*/: {
            const RECT* sug = reinterpret_cast<const RECT*>(lp);
            if (sug) {
                SetWindowPos(hwnd, nullptr, sug->left, sug->top,
                             sug->right - sug->left, sug->bottom - sug->top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
            }
            ResizeWebView();
            return 0;
        }
        case WM_NCHITTEST: {
            POINT pt{ static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp)) };
            RECT rc{};
            GetWindowRect(hwnd, &rc);
            constexpr int b = 6;
            bool left   = pt.x < rc.left + b;
            bool right  = pt.x >= rc.right - b;
            bool top    = pt.y < rc.top + b;
            bool bottom = pt.y >= rc.bottom - b;
            if (top && left)     return HTTOPLEFT;
            if (top && right)    return HTTOPRIGHT;
            if (bottom && left)  return HTBOTTOMLEFT;
            if (bottom && right) return HTBOTTOMRIGHT;
            if (left)            return HTLEFT;
            if (right)           return HTRIGHT;
            if (top)             return HTTOP;
            if (bottom)          return HTBOTTOM;
            return HTCLIENT;
        }
        case WM_SIZE:
            ResizeWebView();
            return 0;
        case WM_APP_MINIMIZE:
            ShowWindow(hwnd, SW_MINIMIZE);
            return 0;
        case WM_APP_MAXIMIZE:
            ShowWindow(hwnd, IsZoomed(hwnd) ? SW_RESTORE : SW_MAXIMIZE);
            return 0;
        case WM_APP_CLOSE:
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
            return 0;
        case WM_APP_START_DRAG:
            ReleaseCapture();
            SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
            return 0;
        case WM_APP_BROWSER_OPEN:
            stratum::ui::HandleBrowserOpenOnUiThread();
            return 0;
        case WM_APP_BROWSER_NAV:
            stratum::ui::HandleBrowserNavOnUiThread(static_cast<int>(wp));
            return 0;
        case WM_APP_BROWSER_CLOSE:
            stratum::ui::HandleBrowserCloseOnUiThread();
            return 0;
        case WM_APP_BROWSER_HUD:
            stratum::ui::HandleBrowserHudUpdateOnUiThread();
            return 0;
        case WM_APP_BROWSER_DL_CMD:
            stratum::ui::HandleBrowserDlActionOnUiThread(static_cast<uint32_t>(wp), static_cast<int>(lp));
            return 0;
        case WM_ERASEBKGND: {
            RECT rc{};
            GetClientRect(hwnd, &rc);
            HBRUSH br = CreateSolidBrush(RGB(11, 14, 20));
            FillRect(reinterpret_cast<HDC>(wp), &rc, br);
            DeleteObject(br);
            return 1;
        }
        case WM_DESTROY:
            stratum::ui::ShutdownDownloadBrowserOnUiThread();
            if (g_webview) { g_webview->Release(); g_webview = nullptr; }
            if (g_controller) { g_controller->Close(); g_controller->Release(); g_controller = nullptr; }
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

std::wstring DetectWorkspaceRoot() {
    wchar_t exePath[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::wstring exeDir = stratum::pack::ParentDirW(exePath);
    // 1. Standalone portable release root (StratumUI.exe next to ui\web\index.html)
    if (GetFileAttributesW((exeDir + L"\\ui\\web\\index.html").c_str()) != INVALID_FILE_ATTRIBUTES) {
        return exeDir;
    }
    // 2. Development workspace (StratumUI.exe inside D:\StratumWorkspace\build\)
    std::wstring parent = stratum::pack::ParentDirW(exeDir);
    if (GetFileAttributesW((parent + L"\\ui\\web\\index.html").c_str()) != INVALID_FILE_ATTRIBUTES) {
        return parent;
    }
    return exeDir;
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR lpCmdLine, int nCmdShow) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    std::wstring wsRoot = DetectWorkspaceRoot();
    std::wstring cmdLineStr = lpCmdLine ? lpCmdLine : L"";
    bool serverOnly = (cmdLineStr.find(L"--server-only") != std::wstring::npos);

    // Handle nxm:// link activation: forward cleanly to running StratumUI window if active!
    std::string pendingNxmUrl;
    {
        size_t p = cmdLineStr.find(L"--nxm");
        if (p != std::wstring::npos) {
            std::wstring rest = cmdLineStr.substr(p + 5);
            while (!rest.empty() && (rest.front() == L' ' || rest.front() == L'\t' || rest.front() == L'"')) rest.erase(rest.begin());
            while (!rest.empty() && (rest.back() == L' ' || rest.back() == L'\t' || rest.back() == L'"')) rest.pop_back();
            pendingNxmUrl = stratum::pack::WideToUtf8(rest);
            if (!pendingNxmUrl.empty() && stratum::nexus::ForwardNxmToRunningInstance(wsRoot, pendingNxmUrl)) {
                CoUninitialize();
                return 0;
            }
        }
    }

    stratum::ui::WindowActions actions;
    actions.onMinimize                 = []() { if (g_hwnd) PostMessageW(g_hwnd, WM_APP_MINIMIZE, 0, 0); };
    actions.onToggleMaximize           = []() { if (g_hwnd) PostMessageW(g_hwnd, WM_APP_MAXIMIZE, 0, 0); };
    actions.onClose                    = []() { if (g_hwnd) PostMessageW(g_hwnd, WM_APP_CLOSE, 0, 0); };
    actions.onStartDrag                = []() { if (g_hwnd) PostMessageW(g_hwnd, WM_APP_START_DRAG, 0, 0); };
    actions.onOpenDownloadBrowser      = [](const stratum::ui::BrowserSessionRequest& r) { return stratum::ui::RequestOpenDownloadBrowser(r); };
    actions.onNavigateDownloadBrowser  = [](int idx) { stratum::ui::RequestNavigateDownloadBrowser(idx); };
    actions.onCloseDownloadBrowser     = []() { stratum::ui::RequestCloseDownloadBrowser(); };
    actions.onGetDownloadBrowserStatus = []() { return stratum::ui::GetDownloadBrowserStatus(); };

    stratum::ui::StratumBackend backend(wsRoot, actions);
    if (!backend.Start()) {
        MessageBoxW(nullptr, L"STRATUM UI backend failed to bind local socket.", L"STRATUM", MB_ICONERROR);
        CoUninitialize();
        return 1;
    }
    g_targetUrl = backend.BaseUrl();

    if (serverOnly) {
        // Headless test mode: writes live localhost URL to ui\server_url.txt and serves until stopped (max 60s)
        std::wstring urlFile = wsRoot + L"\\ui\\server_url.txt";
        stratum::pack::WriteUtf8File(urlFile, stratum::pack::WideToUtf8(g_targetUrl));
        Sleep(60000);
        DeleteFileW(urlFile.c_str());
        backend.Stop();
        CoUninitialize();
        return 0;
    }

    // Publish active session metadata so future nxm:// browser clicks forward straight into this window!
    std::wstring sessFile = wsRoot + L"\\ui\\active_session.json";
    {
        stratum::pack::JsonValue::Object so;
        so["port"]  = static_cast<uint64_t>(backend.Port());
        so["token"] = backend.AuthToken();
        stratum::pack::EnsureDirectoriesW(wsRoot + L"\\ui");
        stratum::pack::WriteUtf8File(sessFile, stratum::pack::SerializeJson(so, 0));
    }
    if (!pendingNxmUrl.empty()) {
        std::thread([wsRoot, pendingNxmUrl]() {
            Sleep(400);
            stratum::nexus::ForwardNxmToRunningInstance(wsRoot, pendingNxmUrl);
        }).detach();
    }

    constexpr WORD kAppIconId = 101;
    HICON hIconBig = static_cast<HICON>(LoadImageW(
        hInst, MAKEINTRESOURCEW(kAppIconId), IMAGE_ICON,
        GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR));
    HICON hIconSmall = static_cast<HICON>(LoadImageW(
        hInst, MAKEINTRESOURCEW(kAppIconId), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hIcon = hIconBig;
    wc.hIconSm = hIconSmall;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"StratumMonolithWindow";
    RegisterClassExW(&wc);

    int screenW = GetSystemMetrics(SM_CXSCREEN);
    int screenH = GetSystemMetrics(SM_CYSCREEN);
    RECT workRc{ 0, 0, screenW, screenH };
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &workRc, 0);
    int workW = std::max(640, static_cast<int>(workRc.right - workRc.left));
    int workH = std::max(480, static_cast<int>(workRc.bottom - workRc.top));
    int sysDpi = static_cast<int>(GetWindowDpiSafe(nullptr));
    int marginPx = MulDiv(28, sysDpi, 96);
    int winW = std::min(MulDiv(1480, sysDpi, 96), std::max(640, workW - marginPx));
    int winH = std::min(MulDiv(880,  sysDpi, 96), std::max(480, workH - marginPx));
    int posX = workRc.left + (workW - winW) / 2;
    int posY = workRc.top  + (workH - winH) / 2;

    g_hwnd = CreateWindowExW(
        WS_EX_APPWINDOW,
        wc.lpszClassName,
        L"STRATUM",
        WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU,
        posX, posY, winW, winH,
        nullptr, nullptr, hInst, nullptr);

    if (!g_hwnd) {
        backend.Stop();
        CoUninitialize();
        return 2;
    }

    if (hIconBig)   SendMessageW(g_hwnd, WM_SETICON, ICON_BIG,   reinterpret_cast<LPARAM>(hIconBig));
    if (hIconSmall) SendMessageW(g_hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(hIconSmall));

    // Native Windows 11 rounded corners + dark drop shadow
    DWORD dark = 1;
    DwmSetWindowAttribute(g_hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof(dark));
    DWORD cornerPref = 2 /*DWMWCP_ROUND*/;
    DwmSetWindowAttribute(g_hwnd, 33 /*DWMWA_WINDOW_CORNER_PREFERENCE*/, &cornerPref, sizeof(cornerPref));
    MARGINS margins{ 1, 1, 1, 1 };
    DwmExtendFrameIntoClientArea(g_hwnd, &margins);

    g_cmdShow = nCmdShow ? nCmdShow : SW_SHOW;
    bool skipSplash = (cmdLineStr.find(L"--no-splash") != std::wstring::npos);
    if (!skipSplash) {
        std::string cfgRaw;
        if (stratum::pack::ReadUtf8File(wsRoot + L"\\stratum.settings.json", cfgRaw)) {
            stratum::pack::JsonValue cj;
            std::string cerr;
            if (stratum::pack::ParseJson(cfgRaw, cj, cerr) && cj.isObject()) {
                if (auto* fs = cj.get("fastStart"); fs && fs->asBool()) skipSplash = true;
                if (auto* an = cj.get("animations"); an && an->asString() == "off") skipSplash = true;
            }
        }
    }
    bool splashRunning = !skipSplash && StartFloatingDesktopSplash(hInst, wsRoot, screenW, screenH);
    if (!splashRunning) {
        g_mainRevealed = true;
        ShowWindow(g_hwnd, g_cmdShow);
        UpdateWindow(g_hwnd);
    }

    // Load WebView2Loader.dll next to StratumUI.exe (or from tools\webview2)
    wchar_t exePath[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::wstring loaderPath = stratum::pack::ParentDirW(exePath) + L"\\WebView2Loader.dll";
    HMODULE hWv = LoadLibraryW(loaderPath.c_str());
    if (!hWv) {
        loaderPath = wsRoot + L"\\tools\\webview2\\build\\native\\x64\\WebView2Loader.dll";
        hWv = LoadLibraryW(loaderPath.c_str());
    }

    bool webviewStarted = false;
    if (hWv) {
        stratum::ui::InitDownloadBrowserHost(hInst, g_hwnd, wsRoot, hWv);
        auto fnCreate = reinterpret_cast<FnCreateWebView2Env>(GetProcAddress(hWv, "CreateCoreWebView2EnvironmentWithOptions"));
        if (fnCreate) {
            std::wstring cacheDir = wsRoot + L"\\ui\\webview_cache";
            stratum::pack::EnsureDirectoriesW(cacheDir);
            auto* envHandler = new EnvCompletedHandler();
            if (SUCCEEDED(fnCreate(nullptr, cacheDir.c_str(), nullptr, envHandler))) {
                webviewStarted = true;
            }
            envHandler->Release();
        }
    }

    if (!webviewStarted) {
        // Graceful fallback if WebView2Loader couldn't initialize
        ShellExecuteW(nullptr, L"open", g_targetUrl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    CleanupDesktopSplash();
    DeleteFileW(sessFile.c_str());
    backend.Stop();
    CoUninitialize();
    return 0;
}
