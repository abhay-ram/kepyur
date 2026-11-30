// kp_view: the live window for kepyur's frames (rgb0, 720x480 unless --size says otherwise, on stdin).
//
// ffplay reads ahead: it queues up to 15 MB of packets and 15 MB of decoded frames, which at 720x480 is ~15 frames
// of delay (measured 252 ms on this PC; 343 ms at 320x240, 102 ms at 1440x960 - it is the byte budget, and no
// flag takes it away: -fflags nobuffer, -sync video, -avioflags direct and -framedrop all measured the same).
// This window keeps one frame instead: the reader overwrites the picture the moment the next one is off the pipe,
// and the window draws whatever is there. So what is dropped when drawing cannot keep up are frames, not time.
//
// It paints the way a window is meant to: composed off screen, one BitBlt in WM_PAINT, then DwmFlush, so the rest
// of a frame's time is spent waiting for the compositor rather than drawing again over a surface it may be
// reading. Drawing straight into the window DC (black fill, then the picture, sixty times a second) let the
// compositor catch the surface in between and the window flashed. --no-vsync draws whenever a frame arrives.
//
//   kp_live --frames ... | kp_view [--size 720x480] [--title kepyur] [--topmost] [--fullscreen] [--stats] [--no-vsync]
//
// Esc or q closes the window (which ends the pipeline). A resize keeps the aspect ratio; f toggles fullscreen.
#include <windows.h>
#include <dwmapi.h>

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

namespace {

constexpr UINT kFrameMsg = WM_APP + 1;

std::mutex g_m;  // the picture
BITMAPINFO g_bmi{};
void *g_bits = nullptr;  // BGRX, top-down, g_w x g_h
int g_w = 720, g_h = 480;
HWND g_hwnd = nullptr;
std::atomic<bool> g_stop{false};
std::atomic<uint64_t> g_in{0}, g_drawn{0};
bool g_stats = false;
bool g_vsync = true;  // pace the drawing to the compositor (DwmFlush); --no-vsync turns it off
std::wstring g_title = L"kepyur";
// The window is composed off screen and then copied in one BitBlt: drawing straight to the window DC (a black fill
// then the picture, sixty times a second) lets the compositor take the surface in between and the window flashes
// black - that was the flicker.
HDC g_mem = nullptr;
HBITMAP g_mem_bmp = nullptr;
int g_mem_w = 0, g_mem_h = 0;

void drop_surface() {
  if (g_mem_bmp) DeleteObject(g_mem_bmp);
  if (g_mem) DeleteDC(g_mem);
  g_mem = nullptr;
  g_mem_bmp = nullptr;
  g_mem_w = g_mem_h = 0;
}

// Everything into the offscreen surface, then one BitBlt: the window never shows a half-drawn picture.
void paint(HDC wdc) {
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
  const double s = std::min(static_cast<double>(cw) / g_w, static_cast<double>(ch) / g_h);
  const int w = std::max(1, static_cast<int>(g_w * s)), h = std::max(1, static_cast<int>(g_h * s));
  FillRect(g_mem, &rc, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
  {
    std::lock_guard<std::mutex> l(g_m);
    SetStretchBltMode(g_mem, COLORONCOLOR);
    StretchDIBits(g_mem, (cw - w) / 2, (ch - h) / 2, w, h, 0, 0, g_w, g_h, g_bits, &g_bmi, DIB_RGB_COLORS, SRCCOPY);
    g_drawn++;
  }
  BitBlt(wdc, 0, 0, cw, ch, g_mem, 0, 0, SRCCOPY);
  if (g_vsync) DwmFlush();  // the rest of the frame's time is spent waiting for the compositor, not drawing again
}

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
    // painting happens in WM_PAINT, where the compositor expects it: the window is invalidated, not drawn into
    InvalidateRect(hwnd, nullptr, FALSE);
    UpdateWindow(hwnd);
    return 0;
  case WM_PAINT: {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    if (!IsIconic(hwnd)) paint(dc);
    EndPaint(hwnd, &ps);
    return 0;
  }
  case WM_SIZE:
    InvalidateRect(hwnd, nullptr, FALSE);
    return 0;
  case WM_ERASEBKGND:
    return 1;  // the whole client is painted from the offscreen surface: no flicker
  case WM_KEYDOWN:
    if (wp == VK_ESCAPE || wp == 'Q') PostMessage(hwnd, WM_CLOSE, 0, 0);
    else if (wp == 'F') toggle_fullscreen(hwnd);
    return 0;
  case WM_CLOSE:
    DestroyWindow(hwnd);
    return 0;
  case WM_DESTROY:
    g_stop = true;
    PostQuitMessage(0);
    return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

// stdin -> the picture, as fast as the pipe gives it. Nothing is queued, so the frame on screen is always the
// newest one that arrived, however far behind the drawing is.
void reader() {
  const size_t px = static_cast<size_t>(g_w) * g_h, bytes = px * 4;
  std::vector<uint8_t> in(bytes);
  while (!g_stop) {
    size_t got = 0;
    while (got < bytes) {
      const size_t n = std::fread(in.data() + got, 1, bytes - got, stdin);
      if (n == 0) {  // kp_live closed the pipe (it stopped, or the window went away)
        g_stop = true;
        PostMessage(g_hwnd, WM_CLOSE, 0, 0);
        return;
      }
      got += n;
    }
    {
      std::lock_guard<std::mutex> l(g_m);
      const uint8_t *s = in.data();
      uint8_t *d = static_cast<uint8_t *>(g_bits);
      for (size_t i = 0; i < px; i++) {  // rgb0 -> the DIB's BGRX
        d[4 * i] = s[4 * i + 2];
        d[4 * i + 1] = s[4 * i + 1];
        d[4 * i + 2] = s[4 * i];
        d[4 * i + 3] = 255;
      }
      g_in++;
    }
    PostMessage(g_hwnd, kFrameMsg, 0, 0);
  }
}

void stats_loop() {
  uint64_t in0 = 0, drawn0 = 0;
  while (!g_stop) {
    Sleep(1000);
    const uint64_t in = g_in, drawn = g_drawn;
    std::fprintf(stderr, "kp_view: %llu frames in, %llu drawn\n", static_cast<unsigned long long>(in - in0),
                 static_cast<unsigned long long>(drawn - drawn0));
    in0 = in;
    drawn0 = drawn;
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
               "usage: kp_view [--size 720x480] [--title TEXT] [--topmost] [--fullscreen] [--stats] [--no-vsync]\n"
               "  Shows rgb0 frames from stdin (as kp_live --frames writes them), the newest one only.\n");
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
    } else if (k == "--no-vsync") {
      g_vsync = false;
    } else if (k == "-h" || k == "--help") {
      usage();
      return 0;
    } else {
      usage();
      return 2;
    }
  }
  _setmode(_fileno(stdin), _O_BINARY);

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

  g_bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  g_bmi.bmiHeader.biWidth = g_w;
  g_bmi.bmiHeader.biHeight = -g_h;  // top-down
  g_bmi.bmiHeader.biPlanes = 1;
  g_bmi.bmiHeader.biBitCount = 32;
  g_bmi.bmiHeader.biCompression = BI_RGB;
  HDC screen = GetDC(nullptr);
  HBITMAP dib = CreateDIBSection(screen, &g_bmi, DIB_RGB_COLORS, &g_bits, nullptr, 0);
  ReleaseDC(nullptr, screen);
  if (!dib || !g_bits) {
    std::fprintf(stderr, "kp_view: CreateDIBSection failed\n");
    return 1;
  }
  std::memset(g_bits, 0, static_cast<size_t>(g_w) * g_h * 4);

  RECT rc{0, 0, g_w, g_h};
  AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
  g_hwnd = CreateWindowExW(topmost ? WS_EX_TOPMOST : 0, wc.lpszClassName, g_title.c_str(), WS_OVERLAPPEDWINDOW,
                           CW_USEDEFAULT, CW_USEDEFAULT, rc.right - rc.left, rc.bottom - rc.top, nullptr, nullptr,
                           inst, nullptr);
  if (!g_hwnd) {
    std::fprintf(stderr, "kp_view: CreateWindow failed (%lu)\n", GetLastError());
    return 1;
  }
  ShowWindow(g_hwnd, fullscreen ? SW_SHOWMAXIMIZED : SW_SHOW);
  SetForegroundWindow(g_hwnd);  // a viewer comes to the front (ffplay does), so the keys reach it
  UpdateWindow(g_hwnd);
  std::thread(reader).detach();
  if (g_stats) std::thread(stats_loop).detach();

  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
    if (g_stop) break;
  }
  return 0;
}
