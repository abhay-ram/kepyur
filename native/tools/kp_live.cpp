// kp_live: kepyur's radio (scan / watch / stream test) on the desktop with the adapter plugged in.
//   kp_live --scan [--frames]               scan, then watch the strongest pilot
//   kp_live --watch 5769 [--frames]         watch one frequency (MHz)
//   ... --hdz                              the watch is HDZero (digital), not analog
//   ... --system analog|hdz|both           what --scan looks for (default analog; both: HDZero's R1..R8 first)
//   ... --comb                             NTSC chroma comb (fewer rainbows on fine detail and OSD text)
//   ... --luma standard|soft|smooth        the luma filter (dsp/video.h DecoderOpts::luma): soft and smooth ring
//                                          less beside OSD text (standard: the sharpest)
//   ... --gain auto | DB | chip            auto (the default: 15 dB, 0 dB while the stream clips, analog_gain.h),
//                                          one fixed gain in dB (0..~49), or the chip's own AGC (white sparkles
//                                          at close range); written while streaming
//   ... --antennas 1|2|best                the adapter's two antennas: 1 = antenna A (default), 2 = combined,
//                                          best = the cleaner one at a time (also --diversity one|combine|best)
//   ... --record SECONDS PREFIX             save the first SECONDS of the watch as PREFIX.cs16 + .json
//   ... --frames --slices N                 each field in N parts as it is drawn, each with a header (kp_slice.h):
//                                           for kp_view --slices (lower latency: the picture's top need not
//                                           wait for its bottom). Not rawvideo: ffplay cannot read it.
//   kp_live --test 1 60                     stream test: rate_sel (1 = 40 MS/s, 2 = 20 MS/s), seconds
//   ... --frames | ffplay -f rawvideo -pixel_format rgb0 -video_size 720x480 -framerate 60 -fflags nobuffer -i -
//   kp_live --ctl --frames                  open the adapter and then take commands on stdin, one per line:
//                                             watch <mhz> [hdz] | scan [analog|hdz|both] | stop | gain <auto|db|chip> | comb <0|1> |
//                                             luma <standard|soft|smooth> |
//                                             rate <1|2> | antennas <1|2|best> | quit   (end of stdin is quit too)
//                                           This is what the launcher uses: the bring-up costs ~5 s, so it happens
//                                           once at launch and a watch after that is a tune.
// Env: KP_APP_GAIN=0 or KP_CHIP_GAIN=1 (debug) hands --gain auto back to the chip's own AGC, to see its steps.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>

#include <libusb.h>

#include "log.h"
#include "radio.h"
#include "receiver.h"
#include "usbmode.h"
#include "kp_slice.h"

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#include <timeapi.h>
#else
#include <unistd.h>
#endif

using namespace kp;
static std::atomic<bool> g_stop{false};

// A cold-plugged 8812BU enumerates at USB 2 (on Linux rtw88 switches it at probe; Windows has no such
// driver once WinUSB is bound). Ask it for USB 3 and wait for it to come back, as the Android app does.
static void try_usb3() {
  libusb_context *ctx = nullptr;
  if (libusb_init(&ctx) != 0) return;
  libusb_device **list = nullptr;
  int bus = -1;
  std::string port;
  for (ssize_t i = 0, n = libusb_get_device_list(ctx, &list); i < n; i++) {
    libusb_device_descriptor dd{};
    if (libusb_get_device_descriptor(list[i], &dd) != 0 || wsdr::realtek_pid(dd.idVendor, dd.idProduct) != wsdr::kPid8812bu)
      continue;
    uint8_t p[8];
    const int np = libusb_get_port_numbers(list[i], p, sizeof p);
    for (int j = 0; j < np; j++) port += (j ? "." : "") + std::to_string(p[j]);
    bus = libusb_get_bus_number(list[i]);
    break;
  }
  if (list) libusb_free_device_list(list, 1);
  libusb_exit(ctx);
  if (bus < 0) return;  // no 8812BU: let open() report it
  std::string detail;
  const auto r = wsdr::request_usb3(wsdr::kPid8812bu, bus, port, &detail);
  std::fprintf(stderr, "usb3 switch: %s%s%s\n", wsdr::usb3_switch_name(r), detail.empty() ? "" : ": ", detail.c_str());
  if (r == wsdr::Usb3Switch::Requested) std::this_thread::sleep_for(std::chrono::seconds(4));  // re-enumeration
}

int main(int argc, char **argv) {
  std::string mode = "scan";
  double mhz = 5769, secs = 60;
  int rate = 1;
  int watch_rate = 1;  // 40 MS/s (--watch-rate 2: 20 MS/s)
  int slices = 0;      // --slices N: parts with headers (kp_slice.h)
  int systems = kAnalog;  // --hdz / --system: what a watch decodes and a scan looks for (kAnalog, kHdz, kBoth)
  int luma = 0;        // --luma
  bool frames = false, usb3 = true, comb = false, ctl = false;
  double gain = Radio::kGainAuto;  // auto: the radio picks it (analog_gain.h); else fixed in dB; < 0 the chip's AGC
  Diversity diversity = Diversity::One;
  double rec_secs = 0;
  std::string rec_prefix;
  const auto parse_luma = [](const std::string &v) { return v == "soft" || v == "1" ? 1 : v == "smooth" || v == "2" ? 2 : 0; };
  const auto parse_gain = [](const std::string &g) {
    return g == "auto" || g == "app" ? Radio::kGainAuto : g == "chip" ? -1.0 : std::atof(g.c_str());
  };
  const auto parse_div = [](const std::string &v) {
    return v == "best" ? Diversity::Best : v == "2" || v == "combine" ? Diversity::Combine : Diversity::One;
  };
  for (int i = 1; i < argc; i++) {
    const std::string k = argv[i];
    if (k == "--scan") mode = "scan";
    else if (k == "--watch" && i + 1 < argc) { mode = "watch"; mhz = std::atof(argv[++i]); }
    else if (k == "--test" && i + 2 < argc) { mode = "test"; rate = std::atoi(argv[++i]); secs = std::atof(argv[++i]); }
    else if (k == "--frames") frames = true;
    else if (k == "--slices" && i + 1 < argc) slices = std::max(1, std::atoi(argv[++i]));
    else if (k == "--comb") comb = true;
    else if (k == "--luma" && i + 1 < argc) luma = parse_luma(argv[++i]);
    else if (k == "--ctl") ctl = true;
    // --gain auto (the default) or a fixed gain in dB (0..~49), AGC off either way
    else if (k == "--gain" && i + 1 < argc) gain = parse_gain(argv[++i]);
    else if ((k == "--antennas" || k == "--diversity") && i + 1 < argc) diversity = parse_div(argv[++i]);
    else if (k == "--record" && i + 2 < argc) { rec_secs = std::atof(argv[++i]); rec_prefix = argv[++i]; }
    else if (k == "--no-usb3") usb3 = false;
    else if (k == "--watch-rate" && i + 1 < argc) watch_rate = std::atoi(argv[++i]);
    else if (k == "--hdz") systems = kHdz;
    else if (k == "--system" && i + 1 < argc) {
      const std::string v = argv[++i];
      systems = v == "hdz" || v == "hdzero" ? kHdz : v == "both" ? kBoth : kAnalog;
    }
    else if (k == "-v") set_log_debug(true);
    else { std::fprintf(stderr, "usage: kp_live [--scan | --watch MHZ | --test RATE_SEL SECONDS | --ctl] [--hdz | --system analog|hdz|both] [--frames [--slices N]] [--comb] [--luma standard|soft|smooth] [--gain auto|DB|chip] [--antennas 1|2|best] [--record SECONDS PREFIX] [--watch-rate 1|2] [--no-usb3] [-v]\n"); return 2; }
  }
  std::signal(SIGINT, [](int) { g_stop = true; });
  std::signal(SIGTERM, [](int) { g_stop = true; });
#ifdef _WIN32
  timeBeginPeriod(1);  // 1 ms timer: keeps the CPUs out of their deepest idle states (USB interrupt latency)
  _setmode(_fileno(stdout), _O_BINARY);  // raw frames: no CRLF translation
#else
  std::signal(SIGPIPE, [](int) { g_stop = true; });
#endif
  int64_t first_frame_ms = -1;
  int64_t open_done_ms = 0;
  Radio radio([&](const Frame &f) {
    if (frames && !g_stop && !slices && !f.last) return;  // (only a sliced decoder sends parts)
    if (frames && !g_stop) {
      const size_t rowb = static_cast<size_t>(f.width) * 4;
      const int row0 = f.rows > 0 ? f.row0 : 0, rows = f.rows > 0 ? f.rows : f.height;
      const size_t n = rowb * rows;
      bool ok = true;
      if (slices) {
        SliceHeader h;
        h.width = static_cast<uint16_t>(f.width), h.height = static_cast<uint16_t>(f.height);
        h.row0 = static_cast<uint16_t>(row0), h.rows = static_cast<uint16_t>(rows);
        h.flags = f.last ? 1 : 0;
        h.age_ms = f.age_ms;
#ifdef _WIN32
        LARGE_INTEGER q;
        QueryPerformanceCounter(&q);
        h.sent = q.QuadPart;
#endif
        ok = std::fwrite(&h, sizeof h, 1, stdout) == 1;
      }
      if (!ok || std::fwrite(f.data + rowb * row0, 1, n, stdout) != n || std::fflush(stdout) != 0) {
        g_stop = true;  // the viewer went away: end, as before (a --ctl session keeps its adapter, see below)
      }
      if (first_frame_ms < 0) {
        first_frame_ms = now_ms();
        KP_LOGI("startup: first frame %lld ms after the adapter came up", (long long)(first_frame_ms - open_done_ms));
      }
    }
  });
  const int64_t t_usb3 = now_ms();
  if (usb3 && !std::getenv("KP_SIM_FILE")) try_usb3();
  if (usb3 && !std::getenv("KP_SIM_FILE")) KP_LOGI("startup: usb 3 check %lld ms", (long long)(now_ms() - t_usb3));
  try {
    radio.open(-1);
  } catch (const std::exception &e) {
    std::fprintf(stderr, "open failed: %s\n", e.what());
    return 1;
  }
  radio.set_watch_rate(watch_rate);
  radio.set_comb(comb);
  radio.set_luma(luma);
  radio.set_slices(slices);
  if (const char *e = std::getenv("KP_APP_GAIN"); e && *e == '0' && gain >= Radio::kGainAuto) gain = -1;  // debug
  radio.set_gain(gain);
  radio.set_diversity(diversity);
  if (rec_secs > 0) radio.record(rec_secs, rec_prefix);
  open_done_ms = now_ms();
  KP_LOGI("startup: adapter up %lld ms after the process started", (long long)(open_done_ms - t_usb3));

  double watching_hz = 0;  // the last watch, so comb/rate can be applied to it without a new command
  Kind watching_kind = Kind::Analog;  // and what it decodes (watch <mhz> hdz)
  // the status line: once a second (four times in --ctl, for a responsive window), and right after a command
  const auto print_status = [&radio] { std::fprintf(stderr, "%s\n", radio.status_json().c_str()); };
  if (ctl) {
    // commands on stdin, one per line (the launcher's job above; see the header)
    std::thread([&] {
      std::string line;
      while (std::getline(std::cin, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) line.pop_back();
        const size_t sp = line.find(' ');
        const std::string cmd = line.substr(0, sp), arg = sp == std::string::npos ? "" : line.substr(sp + 1);
        if (cmd == "watch" && !arg.empty()) {
          watching_hz = std::atof(arg.c_str()) * 1e6;
          watching_kind = arg.find("hdz") != std::string::npos ? Kind::Hdz : Kind::Analog;
          radio.watch(watching_hz, watching_kind);
          KP_LOGI("ctl: watch %.3f MHz (%s)", watching_hz / 1e6, watching_kind == Kind::Hdz ? "HDZero" : "analog");
        } else if (cmd == "scan") {
          const int sys = arg == "both" ? kBoth : arg == "hdz" ? kHdz : arg == "analog" ? kAnalog : systems;
          radio.scan(sys, watching_hz, watching_kind);
          KP_LOGI("ctl: scan (%s)", sys == kBoth ? "both" : sys == kHdz ? "HDZero" : "analog");
        } else if (cmd == "stop") {
          radio.idle();
          KP_LOGI("ctl: stop");
        } else if (cmd == "gain" && !arg.empty()) {
          radio.set_gain(parse_gain(arg));
          if (watching_hz > 0) radio.watch(watching_hz, watching_kind);  // take it now, not at the next watch
          KP_LOGI("ctl: gain %s", arg.c_str());
        } else if (cmd == "comb" && !arg.empty()) {
          radio.set_comb(arg != "0");
          if (watching_hz > 0) radio.watch(watching_hz, watching_kind);  // a new decoder takes the comb
          KP_LOGI("ctl: comb %d", arg != "0" ? 1 : 0);
        } else if (cmd == "luma" && !arg.empty()) {
          radio.set_luma(parse_luma(arg));
          if (watching_hz > 0 && watching_kind == Kind::Analog) radio.watch(watching_hz, watching_kind);  // a new decoder takes it
          KP_LOGI("ctl: luma %s", arg.c_str());
        } else if (cmd == "rate" && !arg.empty()) {
          radio.set_watch_rate(std::atoi(arg.c_str()));
          if (watching_hz > 0) radio.watch(watching_hz, watching_kind);
          KP_LOGI("ctl: rate %s", arg.c_str());
        } else if (cmd == "antennas" && !arg.empty()) {
          radio.set_diversity(parse_div(arg));
          if (watching_hz > 0) radio.watch(watching_hz, watching_kind);  // from the next watch on
          KP_LOGI("ctl: antennas %s", arg.c_str());
        } else if (cmd == "quit" || cmd.empty()) {
          break;
        }
        print_status();  // don't make the window wait for the next one
      }
      g_stop = true;  // stdin ended (the launcher went away)
    }).detach();
  } else if (mode == "scan") {
    radio.scan(systems);
  } else if (mode == "watch") {
    radio.watch(mhz * 1e6, systems == kHdz ? Kind::Hdz : Kind::Analog);
  } else {
    radio.stream_test(rate, secs);
  }
  const auto t0 = std::chrono::steady_clock::now();
  while (!g_stop) {
    std::this_thread::sleep_for(std::chrono::milliseconds(ctl ? 250 : 1000));
    const std::string st = radio.status_json();
    std::fprintf(stderr, "%s\n", st.c_str());
    if (!ctl && mode == "test" && st.find("\"done\":true") != std::string::npos) break;
    if (!ctl && mode == "test" && std::chrono::steady_clock::now() - t0 > std::chrono::duration<double>(secs + 30))
      break;
  }
  radio.close();
  return 0;
}
