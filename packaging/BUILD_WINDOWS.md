# Building Metroid Fusion PC for Windows x64

The Windows x64 build uses MinGW-w64, CMake, Ninja and SDL2. It builds the
launcher and interpreter from the GBARecomp and recomp-ui checkouts. The
player's game ROM is loaded at runtime.

### Toolchain (no root)

```bash
mkdir -p /tmp/opencode/toolchain/{pkg,root}
cd /tmp/opencode/toolchain/pkg

# Arch 'extra' packages (any Arch mirror works)
base=https://mirror.rackspace.com/archlinux/extra/os/x86_64
for f in \
    mingw-w64-binutils-2.47-1-x86_64.pkg.tar.zst \
    mingw-w64-crt-14.0.0-1-any.pkg.tar.zst \
    mingw-w64-headers-14.0.0-1-any.pkg.tar.zst \
    mingw-w64-winpthreads-14.0.0-1-any.pkg.tar.zst \
    mingw-w64-gcc-16.2.0-2-x86_64.pkg.tar.zst ; do
    curl -sSfLO "$base/$f"
done

cd /tmp/opencode/toolchain
for f in pkg/*.zst; do
    bsdtar -xf "$f" -C root \
        --exclude=.BUILDINFO --exclude=.PKGINFO --exclude=.MTREE
done

# SDL2 MinGW development package (headers + import lib + SDL2.dll)
curl -sSfLO https://github.com/libsdl-org/SDL/releases/download/release-2.32.10/SDL2-devel-2.32.10-mingw.tar.gz
tar xzf SDL2-devel-2.32.10-mingw.tar.gz
```

With root instead, the equivalent is:

```bash
sudo pacman -S --needed --noconfirm mingw-w64-gcc mingw-w64-binutils \
    mingw-w64-crt mingw-w64-headers mingw-w64-winpthreads
# SDL2 MinGW package is AUR-only on Arch; use the libsdl.org tarball above.
```

Sanity check:

```bash
/tmp/opencode/toolchain/root/usr/bin/x86_64-w64-mingw32-gcc --version
/tmp/opencode/toolchain/SDL2-2.32.10/x86_64-w64-mingw32/bin/SDL2.dll
```

### Build and stage

From the project root with the framework, launcher and toml++ checkouts
available, run:

```bash
./tools/build_windows.sh
python3 tools/make_release.py
```

The script uses the private toolchain paths above by default.
Set `TOOLCHAIN_ROOT` and `SDL2_ROOT` for a different installation.
The open BIOS file at `bios/open_gba_bios.bin` is copied into the package.
The build writes `build/windows-rom/MetroidFusionRecomp.exe` and stages the
Windows package in `dist/windows/`. The second command creates the versioned
ZIP and updater manifest in `dist/release/<version>/`.
