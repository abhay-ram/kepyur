// kp_view: the live window for kepyur's frames on stdin: rgb0 pictures (720x480 unless --size says otherwise), or
// with --slices the parts kp_live --frames --slices N writes (kp_slice.h: each field in N parts as it is drawn).
//
// ffplay reads ahead: it queues up to 15 MB of packets and 15 MB of decoded frames, which at 720x480 is ~15 frames
// of delay (measured 252 ms on this PC; 343 ms at 320x240, 102 ms at 1440x960 - it is the byte budget, and no
// flag takes it away: -fflags nobuffer, -sync video, -avioflags direct and -framedrop all measured the same).
// This window keeps one picture instead: the reader writes what arrives into it, and it goes to the screen at once.
//
// Drawing: Direct3D 11 into a flip-model swap chain, presented the moment new rows are in, tearing allowed. A
// window the compositor composes shows it at its next refresh; a fullscreen one (f) can be flipped straight to
// the screen by Windows (independent flip), tearing where the new rows meet the old as a CRT or goggles would.
// The earlier GDI drawing (an offscreen bitmap, one BitBlt, then DwmFlush to wait for the compositor) is the
// fallback when Direct3D does not come up, or with --gdi.
//
//   kp_live --frames ... | kp_view [--size 720x480] [--title kepyur] [--topmost] [--fullscreen] [--stats] [--vsync]
//   kp_live --frames --slices 4 ... | kp_view --slices [--stats] ...
//
// --stats: once a second on stderr, what came in and how late: the radio's estimate of the rows' age as they left
// the decoder, the pipe, from in to presented, and from presented to on the screen (DXGI frame statistics).
// --vsync: present on the refresh (no tearing; up to a refresh later). --gdi: the GDI drawing.
//
// Esc or q closes the window (which ends the pipeline). A resize keeps the aspect ratio; f toggles fullscreen.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dwmapi.h>
#include <dxgi1_5.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <io.h>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "kp_slice.h"

namespace {

constexpr UINT kFrameMsg = WM_APP + 1;
constexpr UINT kFullscreenMsg = WM_APP + 2;
std::atomic<bool> g_fullscreen_pending{false};

// The picture (rgb0, g_w x g_h) and which of its rows are new since the last draw.
std::mutex g_m;
std::vector<uint8_t> g_pic;
int g_w = 720, g_h = 480;
int g_d0 = 0, g_d1 = 0;      // dirty rows [g_d0, g_d1)
bool g_size_changed = false;  // g_w / g_h changed (NTSC <-> PAL): the texture goes with them
HANDLE g_wake = nullptr;      // new rows, a resize, or the end

HWND g_hwnd = nullptr;
std::atomic<bool> g_stop{false};
std::atomic<bool> g_resize{false};
std::atomic<bool> g_redraw{true};  // WM_PAINT: draw again even with no new rows
bool g_stats = false, g_vsync = false, g_slices = false, g_gdi = false;
std::wstring g_title = L"kepyur";
double g_qpf = 1;  // QueryPerformanceFrequency, ticks a ms

int64_t qpc() {
  LARGE_INTEGER q;
  QueryPerformanceCounter(&q);
  return q.QuadPart;
}

// --stats, summed over a second (under g_m)
struct Stats {
  uint64_t parts = 0, fields = 0, presents = 0, shown = 0;
  double age = 0, pipe = 0, to_present = 0, to_screen = 0;
  uint64_t n_age = 0, n_present = 0;
} g_st;
int64_t g_oldest_in = 0;  // when the oldest of the dirty rows came in (qpc)

// ---- Direct3D ----

ID3D11Device *g_dev = nullptr;
ID3D11DeviceContext *g_ctx = nullptr;
IDXGISwapChain1 *g_sc = nullptr;
ID3D11RenderTargetView *g_rtv = nullptr;
ID3D11Texture2D *g_tex = nullptr;
ID3D11ShaderResourceView *g_srv = nullptr;
ID3D11VertexShader *g_vs = nullptr;
ID3D11PixelShader *g_ps = nullptr;
ID3D11SamplerState *g_smp = nullptr;
bool g_tearing = false;
UINT g_sc_flags = 0;
int g_tex_w = 0, g_tex_h = 0;

const char kShader[] = R"(
Texture2D t : register(t0);
SamplerState s : register(s0);
struct V { float4 p : SV_Position; float2 uv : TEXCOORD0; };
V vs(uint id : SV_VertexID) {
  V o;
  float2 uv = float2((id << 1) & 2, id & 2);
  o.uv = uv;
  o.p = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
  return o;
}
float4 ps(V i) : SV_Target { return float4(t.Sample(s, i.uv).rgb, 1); }
)";

template <class T> void release(T *&p) {
  if (p) p->Release();
  p = nullptr;
}

bool compile(const char *entry, const char *target, ID3DBlob **out) {
  using Fn = HRESULT(WINAPI *)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO *, ID3DInclude *, LPCSTR, LPCSTR, UINT,
                               UINT, ID3DBlob **, ID3DBlob **);
  static Fn fn = nullptr;
  if (!fn) {
    HMODULE m = LoadLibraryW(L"d3dcompiler_47.dll");
    if (m) fn = reinterpret_cast<Fn>(reinterpret_cast<void *>(GetProcAddress(m, "D3DCompile")));
    if (!fn) return false;
  }
  ID3DBlob *err = nullptr;
  const HRESULT hr = fn(kShader, sizeof kShader - 1, "kp_view", nullptr, nullptr, entry, target,
                        D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, out, &err);
  if (err) {
    std::fprintf(stderr, "kp_view: shader: %s\n", static_cast<const char *>(err->GetBufferPointer()));
    err->Release();
  }
  return SUCCEEDED(hr);
}

bool make_rtv() {
  ID3D11Texture2D *bb = nullptr;
  if (FAILED(g_sc->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void **>(&bb)))) return false;
  const HRESULT hr = g_dev->CreateRenderTargetView(bb, nullptr, &g_rtv);
  bb->Release();
  return SUCCEEDED(hr);
}

bool make_texture(int w, int h) {
  release(g_srv);
  release(g_tex);
  D3D11_TEXTURE2D_DESC td{};
  td.Width = static_cast<UINT>(w);
  td.Height = static_cast<UINT>(h);
  td.MipLevels = 1;
  td.ArraySize = 1;
  td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;  // rgb0 as it comes
  td.SampleDesc.Count = 1;
  td.Usage = D3D11_USAGE_DEFAULT;
  td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  if (FAILED(g_dev->CreateTexture2D(&td, nullptr, &g_tex))) return false;
  if (FAILED(g_dev->CreateShaderResourceView(g_tex, nullptr, &g_srv))) return false;
  g_tex_w = w;
  g_tex_h = h;
  return true;
}

bool d3d_init() {
  const D3D_FEATURE_LEVEL want[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
  if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, want, 2,
                               D3D11_SDK_VERSION, &g_dev, nullptr, &g_ctx))) {
    std::fprintf(stderr, "kp_view: no Direct3D 11 device\n");
    return false;
  }
  IDXGIDevice1 *dxdev = nullptr;
  IDXGIAdapter *adapter = nullptr;
  IDXGIFactory2 *factory = nullptr;
  if (FAILED(g_dev->QueryInterface(__uuidof(IDXGIDevice1), reinterpret_cast<void **>(&dxdev))) ||
      FAILED(dxdev->GetAdapter(&adapter)) ||
      FAILED(adapter->GetParent(__uuidof(IDXGIFactory2), reinterpret_cast<void **>(&factory)))) {
    std::fprintf(stderr, "kp_view: no DXGI 1.2 factory\n");
    return false;
  }
  dxdev->SetMaximumFrameLatency(1);  // never a queue of presents
  IDXGIFactory5 *f5 = nullptr;
  if (SUCCEEDED(factory->QueryInterface(__uuidof(IDXGIFactory5), reinterpret_cast<void **>(&f5)))) {
    BOOL allow = FALSE;
    if (SUCCEEDED(f5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow, sizeof allow)))
      g_tearing = allow != FALSE;
    f5->Release();
  }
  DXGI_SWAP_CHAIN_DESC1 sd{};
  sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  sd.SampleDesc.Count = 1;
  sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  sd.BufferCount = 3;
  sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
  sd.Scaling = DXGI_SCALING_NONE;
  sd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
  g_sc_flags = g_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
  sd.Flags = g_sc_flags;
  const HRESULT hr = factory->CreateSwapChainForHwnd(g_dev, g_hwnd, &sd, nullptr, nullptr, &g_sc);
  if (SUCCEEDED(hr)) factory->MakeWindowAssociation(g_hwnd, DXGI_MWA_NO_ALT_ENTER);
  factory->Release();
  adapter->Release();
  dxdev->Release();
  if (FAILED(hr)) {
    std::fprintf(stderr, "kp_view: no flip-model swap chain (0x%08lx)\n", static_cast<unsigned long>(hr));
    return false;
  }
  ID3DBlob *vsb = nullptr, *psb = nullptr;
  if (!compile("vs", "vs_4_0", &vsb) || !compile("ps", "ps_4_0", &psb)) {
    std::fprintf(stderr, "kp_view: no shader compiler (d3dcompiler_47.dll)\n");
    return false;
  }
  g_dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &g_vs);
  g_dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &g_ps);
  vsb->Release();
  psb->Release();
  D3D11_SAMPLER_DESC smp{};
  smp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
  smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  smp.MaxLOD = D3D11_FLOAT32_MAX;
  g_dev->CreateSamplerState(&smp, &g_smp);
  return g_vs && g_ps && g_smp && make_rtv();
}

// The render thread: new rows to the texture, the texture to the window, present. Waits for g_wake.
void render_loop() {
  int64_t pending_present[64] = {};  // qpc at each present, by present count
  UINT last_stat = 0;
  while (!g_stop) {
    // Only new rows, a resize or a repaint wake it: with no video coming in, nothing is drawn
    WaitForSingleObject(g_wake, INFINITE);
    if (g_stop) break;
    bool draw = g_redraw.exchange(false);
    if (g_resize.exchange(false)) {
      g_ctx->OMSetRenderTargets(0, nullptr, nullptr);
      release(g_rtv);
      g_sc->ResizeBuffers(0, 0, 0, DXGI_FORMAT_UNKNOWN, g_sc_flags);
      make_rtv();
      draw = true;
    }
    int64_t t_in = 0;
    {
      std::lock_guard<std::mutex> l(g_m);
      if (g_size_changed || !g_tex) {
        g_size_changed = false;
        make_texture(g_w, g_h);
        g_d0 = 0, g_d1 = g_h;
      }
      if (g_d1 > g_d0 && g_tex) {
        const D3D11_BOX box{0, static_cast<UINT>(g_d0), 0, static_cast<UINT>(g_w), static_cast<UINT>(g_d1), 1};
        g_ctx->UpdateSubresource(g_tex, 0, &box, g_pic.data() + static_cast<size_t>(g_d0) * g_w * 4, g_w * 4, 0);
        t_in = g_oldest_in;
        draw = true;
      }
      g_d0 = g_d1 = 0;
    }
    if (!draw || !g_rtv || !g_tex) continue;
    DXGI_SWAP_CHAIN_DESC1 sd{};
    g_sc->GetDesc1(&sd);
    const int cw = std::max<int>(1, sd.Width), ch = std::max<int>(1, sd.Height);
    const double s = std::min(static_cast<double>(cw) / g_tex_w, static_cast<double>(ch) / g_tex_h);
    const float w = static_cast<float>(g_tex_w * s), h = static_cast<float>(g_tex_h * s);
    const float black[4] = {0, 0, 0, 1};
    g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
    g_ctx->ClearRenderTargetView(g_rtv, black);
    const D3D11_VIEWPORT vp{(cw - w) / 2, (ch - h) / 2, w, h, 0, 1};
    g_ctx->RSSetViewports(1, &vp);
    g_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g_ctx->IASetInputLayout(nullptr);
    g_ctx->VSSetShader(g_vs, nullptr, 0);
    g_ctx->PSSetShader(g_ps, nullptr, 0);
    g_ctx->PSSetShaderResources(0, 1, &g_srv);
    g_ctx->PSSetSamplers(0, 1, &g_smp);
    g_ctx->Draw(3, 0);
    const bool tear = !g_vsync && g_tearing;
    g_sc->Present(g_vsync ? 1 : 0, tear ? DXGI_PRESENT_ALLOW_TEARING : 0);
    const int64_t t_p = qpc();
    UINT pc = 0;
    if (SUCCEEDED(g_sc->GetLastPresentCount(&pc))) pending_present[pc % 64] = t_p;
    // when the presents before this one reached the screen
    DXGI_FRAME_STATISTICS fs{};
    double to_screen = -1;
    if (SUCCEEDED(g_sc->GetFrameStatistics(&fs)) && fs.PresentCount != last_stat && fs.PresentCount + 64 > pc) {
      last_stat = fs.PresentCount;
      const int64_t tp = pending_present[fs.PresentCount % 64];
      if (tp && fs.SyncQPCTime.QuadPart >= tp) to_screen = (fs.SyncQPCTime.QuadPart - tp) / g_qpf;
    }
    if (g_stats) {
      std::lock_guard<std::mutex> l(g_m);
      g_st.presents++;
      if (t_in) {
        g_st.to_present += (t_p - t_in) / g_qpf;
        g_st.n_present++;
      }
      if (to_screen >= 0 && to_screen < 200) g_st.to_screen += to_screen, g_st.shown++;
    }
  }
}

// ---- GDI (the fallback) ----

HDC g_mem = nullptr;
HBITMAP g_mem_bmp = nullptr;
int g_mem_w = 0, g_mem_h = 0;
std::vector<uint8_t> g_bgrx;

void drop_surface() {
  if (g_mem_bmp) DeleteObject(g_mem_bmp);
  if (g_mem) DeleteDC(g_mem);
  g_mem = nullptr;
  g_mem_bmp = nullptr;
  g_mem_w = g_mem_h = 0;
}

// Everything into the offscreen surface, then one BitBlt: the window never shows a half-drawn picture.
void paint_gdi(HDC wdc) {
  RECT rc{};
  GetClientRect(g_hwnd, &rc);
  const int cw = static_cast<int>(std::max<long>(1, rc.right - rc.left));
  const int ch = static_cast<int>(std::max<long>(1, rc.bottom - rc.top));
  if (!g_mem || cw != g_mem_w || ch != g_mem_h) {
    drop_surface();
    g_mem = CreateCompatibleDC(wdc);
    g_mem_bmp = CreateCompatibleBitmap(wdc, cw, ch);
    if (!g_mem || !g_mem_bmp) {
      drop_surface();
      return;
    }
    SelectObject(g_mem, g_mem_bmp);
    g_mem_w = cw;
    g_mem_h = ch;
  }
  FillRect(g_mem, &rc, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
  {
    std::lock_guard<std::mutex> l(g_m);
    const double s = std::min(static_cast<double>(cw) / g_w, static_cast<double>(ch) / g_h);
    const int w = std::max(1, static_cast<int>(g_w * s)), h = std::max(1, static_cast<int>(g_h * s));
    const size_t px = static_cast<size_t>(g_w) * g_h;
    g_bgrx.resize(px * 4);
    const uint8_t *src = g_pic.data();
    uint8_t *d = g_bgrx.data();
    for (size_t i = 0; i < px; i++) {  // rgb0 -> the DIB's BGRX
      d[4 * i] = src[4 * i + 2];
      d[4 * i + 1] = src[4 * i + 1];
      d[4 * i + 2] = src[4 * i];
      d[4 * i + 3] = 255;
    }
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = g_w;
    bmi.bmiHeader.biHeight = -g_h;  // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    SetStretchBltMode(g_mem, COLORONCOLOR);
    StretchDIBits(g_mem, (cw - w) / 2, (ch - h) / 2, w, h, 0, 0, g_w, g_h, g_bgrx.data(), &bmi, DIB_RGB_COLORS,
                  SRCCOPY);
    g_d0 = g_d1 = 0;
    g_st.presents++;
  }
  BitBlt(wdc, 0, 0, cw, ch, g_mem, 0, 0, SRCCOPY);
  if (g_vsync) DwmFlush();
}

// ---- the window ----

void toggle_fullscreen(HWND hwnd) {
  static bool full = false;
  static LONG style = 0;
  static RECT saved{};
  full = !full;
  if (full) {
    style = GetWindowLong(hwnd, GWL_STYLE);
    GetWindowRect(hwnd, &saved);
    MONITORINFO mi{};
    mi.cbSize = sizeof mi;
    if (!GetMonitorInfo(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) return;
    SetWindowLong(hwnd, GWL_STYLE, style & ~(WS_CAPTION | WS_THICKFRAME));
    SetWindowPos(hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                 mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
  } else {
    SetWindowLong(hwnd, GWL_STYLE, style);
    SetWindowPos(hwnd, nullptr, saved.left, saved.top, saved.right - saved.left, saved.bottom - saved.top,
                 SWP_FRAMECHANGED | SWP_SHOWWINDOW);
  }
}

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
  case kFrameMsg:
    InvalidateRect(hwnd, nullptr, FALSE);
    UpdateWindow(hwnd);
    return 0;
  case kFullscreenMsg:  // --fullscreen: the first picture is in
    toggle_fullscreen(hwnd);
    SetForegroundWindow(hwnd);
    return 0;
  case WM_PAINT: {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    if (g_gdi && !IsIconic(hwnd)) paint_gdi(dc);
    EndPaint(hwnd, &ps);
    if (!g_gdi) g_redraw = true, SetEvent(g_wake);  // redraw (an expose, a resize) on the render thread
    return 0;
  }
  case WM_SIZE:
    g_resize = true;
    if (g_gdi) InvalidateRect(hwnd, nullptr, FALSE);
    else SetEvent(g_wake);
    return 0;
  case WM_ERASEBKGND:
    return 1;
  case WM_KEYDOWN:
    if (wp == VK_ESCAPE || wp == 'Q') PostMessage(hwnd, WM_CLOSE, 0, 0);
    else if (wp == 'F') toggle_fullscreen(hwnd);
    return 0;
  case WM_CLOSE:
    DestroyWindow(hwnd);
    return 0;
  case WM_DESTROY:
    g_stop = true;
    SetEvent(g_wake);
    PostQuitMessage(0);
    return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

bool read_all(void *dst, size_t bytes) {
  uint8_t *p = static_cast<uint8_t *>(dst);
  size_t got = 0;
  while (got < bytes) {
    const size_t n = std::fread(p + got, 1, bytes - got, stdin);
    if (n == 0) return false;
    got += n;
  }
  return true;
}

// stdin -> the picture, as fast as the pipe gives it. Nothing is queued: the screen gets the newest rows.
void reader() {
  std::vector<uint8_t> in;
  while (!g_stop) {
    kp::SliceHeader h;
    int w = g_w, hh = g_h, row0 = 0, rows = g_h;
    if (g_slices) {
      if (!read_all(&h, sizeof h)) break;
      if (h.magic != kp::kSliceMagic || h.width < 16 || h.height < 16 || h.row0 + h.rows > h.height) {
        std::fprintf(stderr, "kp_view: not kp_live --slices output (start kp_live with --slices N, or drop --slices)\n");
        break;
      }
      w = h.width, hh = h.height, row0 = h.row0, rows = h.rows;
    }
    in.resize(static_cast<size_t>(w) * rows * 4);
    if (!read_all(in.data(), in.size())) break;
    const int64_t t = qpc();
    {
      std::lock_guard<std::mutex> l(g_m);
      if (w != g_w || hh != g_h || g_pic.size() != static_cast<size_t>(w) * hh * 4) {
        g_w = w, g_h = hh;
        g_pic.assign(static_cast<size_t>(w) * hh * 4, 0);
        g_size_changed = true;
        g_d0 = g_d1 = 0;
      }
      std::memcpy(g_pic.data() + static_cast<size_t>(row0) * w * 4, in.data(), in.size());
      if (g_d1 <= g_d0) {
        g_d0 = row0, g_d1 = row0 + rows;
        g_oldest_in = t;
      } else {
        g_d0 = std::min(g_d0, row0), g_d1 = std::max(g_d1, row0 + rows);
      }
      g_st.parts++;
      if (!g_slices || (h.flags & 1)) g_st.fields++;
      if (g_slices) {
        g_st.age += h.age_ms;
        if (h.sent) g_st.pipe += (t - h.sent) / g_qpf;
        g_st.n_age++;
      }
    }
    if (g_fullscreen_pending.exchange(false)) PostMessage(g_hwnd, kFullscreenMsg, 0, 0);
    if (g_gdi) PostMessage(g_hwnd, kFrameMsg, 0, 0);
    else SetEvent(g_wake);
  }
  g_stop = true;  // kp_live closed the pipe (it stopped, or the window went away)
  SetEvent(g_wake);
  PostMessage(g_hwnd, WM_CLOSE, 0, 0);
}

void stats_loop() {
  while (!g_stop) {
    Sleep(1000);
    Stats s;
    {
      std::lock_guard<std::mutex> l(g_m);
      s = g_st;
      g_st = Stats{};
    }
    const auto avg = [](double v, uint64_t n) { return n ? v / n : 0.0; };
    const double age = avg(s.age, s.n_age), pipe = avg(s.pipe, s.n_age), pres = avg(s.to_present, s.n_present),
                 scr = avg(s.to_screen, s.shown);
    std::fprintf(stderr,
                 "kp_view: %llu fields (%llu parts) in, %llu presents%s | age at the decoder %.1f + pipe %.2f + to "
                 "present %.2f + to screen %s%.1f = %.1f ms\n",
                 static_cast<unsigned long long>(s.fields), static_cast<unsigned long long>(s.parts),
                 static_cast<unsigned long long>(s.presents), g_gdi ? " (gdi)" : g_tearing && !g_vsync ? " (tearing)" : "",
                 age, pipe, pres, s.shown ? "" : "?", scr, age + pipe + pres + scr);
    std::fflush(stderr);
  }
}

std::wstring widen(const std::string &s) {
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
  if (n <= 0) return L"";
  std::wstring w(static_cast<size_t>(n - 1), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
  return w;
}

void usage() {
  std::fprintf(stderr,
               "usage: kp_view [--size 720x480] [--slices] [--title TEXT] [--topmost] [--fullscreen] [--stats] "
               "[--vsync] [--gdi]\n"
               "  Shows rgb0 frames from stdin (as kp_live --frames writes them), or with --slices the parts\n"
               "  kp_live --frames --slices N writes; the newest rows only.\n");
}

}  // namespace

int main(int argc, char **argv) {
  bool topmost = false, fullscreen = false;
  for (int i = 1; i < argc; i++) {
    const std::string k = argv[i];
    if (k == "--size" && i + 1 < argc) {
      const char *s = argv[++i];
      const char *x = std::strchr(s, 'x');
      g_w = std::atoi(s);
      g_h = x ? std::atoi(x + 1) : 0;
      if (!x || g_w < 16 || g_h < 16 || g_w > 8192 || g_h > 8192) {
        std::fprintf(stderr, "kp_view: bad --size %s (want e.g. 720x480)\n", s);
        return 2;
      }
    } else if (k == "--title" && i + 1 < argc) {
      g_title = widen(argv[++i]);
    } else if (k == "--topmost") {
      topmost = true;
    } else if (k == "--fullscreen") {
      fullscreen = true;
    } else if (k == "--stats") {
      g_stats = true;
    } else if (k == "--vsync") {
      g_vsync = true;
    } else if (k == "--no-vsync") {
      g_vsync = false;  // (the default now; kept so older command lines still run)
    } else if (k == "--slices") {
      g_slices = true;
    } else if (k == "--gdi") {
      g_gdi = true;
    } else if (k == "-h" || k == "--help") {
      usage();
      return 0;
    } else {
      usage();
      return 2;
    }
  }
  _setmode(_fileno(stdin), _O_BINARY);
  LARGE_INTEGER f;
  QueryPerformanceFrequency(&f);
  g_qpf = f.QuadPart / 1000.0;
  g_pic.assign(static_cast<size_t>(g_w) * g_h * 4, 0);
  g_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);

  HINSTANCE inst = GetModuleHandleW(nullptr);
  WNDCLASSEXW wc{};
  wc.cbSize = sizeof wc;
  wc.style = CS_HREDRAW | CS_VREDRAW;
  wc.lpfnWndProc = wnd_proc;
  wc.hInstance = inst;
  wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));  // IDC_ARROW
  wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
  wc.lpszClassName = L"kepyur.view";
  if (!RegisterClassExW(&wc)) {
    std::fprintf(stderr, "kp_view: RegisterClass failed (%lu)\n", GetLastError());
    return 1;
  }
  RECT rc{0, 0, g_w, g_h};
  AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
  g_hwnd = CreateWindowExW(topmost ? WS_EX_TOPMOST : 0, wc.lpszClassName, g_title.c_str(), WS_OVERLAPPEDWINDOW,
                           CW_USEDEFAULT, CW_USEDEFAULT, rc.right - rc.left, rc.bottom - rc.top, nullptr, nullptr,
                           inst, nullptr);
  if (!g_hwnd) {
    std::fprintf(stderr, "kp_view: CreateWindow failed (%lu)\n", GetLastError());
    return 1;
  }
  if (!g_gdi && !d3d_init()) {
    std::fprintf(stderr, "kp_view: drawing with GDI instead\n");
    g_gdi = true;
  }
  ShowWindow(g_hwnd, SW_SHOW);
  // --fullscreen waits for the first picture: until then (the adapter's bring-up takes 5-20 s) a small black
  // window, not a black screen that looks broken
  g_fullscreen_pending = fullscreen;
  SetForegroundWindow(g_hwnd);  // a viewer comes to the front (ffplay does), so the keys reach it
  UpdateWindow(g_hwnd);
  std::thread rt;
  if (!g_gdi) rt = std::thread(render_loop);
  std::thread(reader).detach();
  if (g_stats) std::thread(stats_loop).detach();

  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
    if (g_stop) break;
  }
  g_stop = true;
  SetEvent(g_wake);
  if (rt.joinable()) rt.join();
  return 0;
}
