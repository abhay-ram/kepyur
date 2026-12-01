#!/usr/bin/env bash
# One-shot Windows setup + build for kepyur's desktop tools (run inside MSYS2 with MSYSTEM=UCRT64).
# Prints each step as it goes. Safe to re-run: finished steps are skipped.
set -euo pipefail
# The build breaks on paths with spaces ("Abhay Ram"), so it runs through a junction inside MSYS2's own folder.
SRC="$(cd "$(dirname "$0")" && pwd)"
REPO="/tmp/$(basename "$SRC")-src"  # one per checkout (a worktree builds through its own)
if [ ! -e "$REPO" ]; then cmd //c mklink //J "$(cygpath -w "$REPO")" "$(cygpath -w "$SRC")" >/dev/null; fi
step() { printf '\n\033[1;36m==== [%s] %s ====\033[0m\n' "$(date +%H:%M:%S)" "$*"; }

step "1/5 Waiting for any running pacman to finish"
while [ -e /var/lib/pacman/db.lck ]; do printf '.'; sleep 3; done; echo " ok"

step "2/5 Updating MSYS2 (core, then the rest)"
pacman -Syu --noconfirm || true
pacman -Syu --noconfirm

step "3/5 Installing compiler packages"
pacman -S --needed --noconfirm mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,libusb,pkgconf} vim make texinfo bison flex tar xz curl
gcc --version | head -1; cmake --version | head -1

step "4/5 mipsel binutils (assembles the adapter's on-chip streamer)"
if [ -x /opt/mipsel/bin/mipsel-linux-gnu-as.exe ]; then
  echo "already built, skipping"
else
  mkdir -p /tmp/binutils && cd /tmp/binutils
  [ -f binutils-2.44.tar.xz ] || curl -L --progress-bar -O https://ftp.gnu.org/gnu/binutils/binutils-2.44.tar.xz
  [ -d binutils-2.44 ] || { echo "extracting..."; tar xf binutils-2.44.tar.xz; }
  rm -rf b && mkdir b && cd b
  echo "configuring..."
  ../binutils-2.44/configure --target=mipsel-linux-gnu --prefix=/opt/mipsel \
    --disable-nls --disable-werror --disable-gdb --disable-gprof --disable-gprofng --disable-sim >/dev/null
  echo "compiling (this is the slow part, ~5-15 min)..."
  make -j"$(nproc)" 2>&1 | grep -E --line-buffered '^(make|libtool: link)' | grep -E --line-buffered 'Entering|link' || true
  make install >/dev/null
  /opt/mipsel/bin/mipsel-linux-gnu-as --version | head -1
fi

step "5/5 Building kp_live, kp_replay, kp_sim"
cd "$REPO"
bash scripts/build-windows.sh

step "DONE"
ls -la "$REPO/build/windows/"*.exe
