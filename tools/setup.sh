#!/bin/bash
# setup.sh ["PATH TO YOUR PS3_GAME FOLDER"]: builds the game from your own disc copy. Run it in Git Bash.
# It downloads only the compiler, SDL3, the Vulkan headers and Dear ImGui. You can run it again, it skips what is done.
cd "$(dirname "$0")/.." || exit 1
stop() { echo; echo "Stopped: $1"; shift; for l; do echo "  $l"; done; exit 1; }
sum() { sha256sum "$1" | cut -d' ' -f1; }
step() { echo; echo "== $1"; }

step "Programs"
missing=
for t in cmake ninja python curl unzip tar; do command -v $t > /dev/null || missing="$missing $t"; done
[ -z "$missing" ] || stop "these programs are missing:$missing" \
  "winget install Kitware.CMake Ninja-build.Ninja Python.Python.3.12" "Then open a new Git Bash window. curl, unzip and tar come with Git for Windows."
echo "ok"

step "Your disc copy"
[ -f local.env ] && . ./local.env
game=${1:-$SLY4_GAME}; game=${game//\\//}; game=${game%/}
[ -d "$game/PS3_GAME" ] && game="$game/PS3_GAME"
[ -f "$game/PARAM.SFO" ] || stop "no disc copy found." 'Start it with the folder: tools/setup.sh "D:/games/your copy/PS3_GAME"'
grep -aq BCUS98247 "$game/PARAM.SFO" || stop "this is not the USA disc version, BCUS98247. Other versions are not supported yet."
[ -f "$game/USRDIR/Sly4.psarc" ] || stop "USRDIR/Sly4.psarc is not in this copy. Is the copy complete?"
echo "ok: $game"

step "Your decrypted program files"
mkdir -p work/firmware
[ -f work/EBOOT.elf ] || cp "$game/USRDIR/EBOOT.elf" work/ 2> /dev/null
[ -f work/EBOOT.elf ] || stop "work/EBOOT.elf is missing." "It is USRDIR/EBOOT.BIN from your disc copy, decrypted. The README says how to get it."
[ "$(sum work/EBOOT.elf)" = f1f92f0c0fb1edd33087dfadd769ce1186cb85eac56539db196729d36d3f5479 ] || stop "work/EBOOT.elf is not the program of this disc version." "Decrypt USRDIR/EBOOT.BIN from the disc copy itself, without a game update."
[ -f work/firmware/libsre.prx ] || stop "work/firmware/libsre.prx is missing." "It is libsre.sprx from your PS3 system software, decrypted. The README says how to get it."
[ "$(sum work/firmware/libsre.prx)" = 9e7ee6edc99b1d372686cf927b883b18f19ed4d32d1faf35e214cca4ae0737b6 ] || echo "note: this libsre.prx is from another system software version than the tested one"
echo "ok"

fetch() {  # URL SHA256 FILE
  [ -f "deps/$3" ] && [ "$(sum "deps/$3")" = "$2" ] && return
  echo "downloading $3"; curl -fL --progress-bar -o "deps/$3" "$1" || stop "the download of $3 failed."
  [ "$(sum "deps/$3")" = "$2" ] || stop "deps/$3 is damaged or has changed. Delete it and try again."
}
source_code() {  # FOLDER URL TAG COMMIT
  [ -d "deps/$1" ] || git clone -q --depth 1 --branch "$3" "$2" "deps/$1" 2> /dev/null
  [ "$(git -C "deps/$1" rev-parse HEAD)" = "$4" ] || stop "deps/$1 is not the expected version. Delete the folder and try again."
}
step "Compiler and libraries"
mkdir -p deps
if [ -z "$SLY4_LLVM_MINGW" ] || [ ! -d "$SLY4_LLVM_MINGW" ]; then
  v=llvm-mingw-20260616-ucrt-x86_64
  if [ ! -d deps/$v ]; then
    fetch https://github.com/mstorsjo/llvm-mingw/releases/download/20260616/$v.zip b9b68a4d276e16fa25802aaba458e4638f64b3884c290aaccdc2d87083b6ca35 $v.zip
    unzip -q deps/$v.zip -d deps || stop "deps/$v.zip could not be unpacked."
  fi
  SLY4_LLVM_MINGW=$(cygpath -m "$PWD/deps/$v")
fi
export SLY4_LLVM_MINGW
if [ ! -f local.env ]; then
  printf '# Paths of this PC, git ignores this file.\nSLY4_GAME="%s"\nSLY4_LLVM_MINGW="%s"\n' "$game" "$SLY4_LLVM_MINGW" > local.env
fi
if [ ! -f deps/sysroot/lib/libSDL3.a ]; then
  fetch https://github.com/libsdl-org/SDL/releases/download/release-3.2.28/SDL3-3.2.28.tar.gz 1330671214d146f8aeb1ed399fc3e081873cdb38b5189d1f8bb6ab15bbc04211 SDL3-3.2.28.tar.gz
  tar xf deps/SDL3-3.2.28.tar.gz -C deps
  { cmake -S deps/SDL3-3.2.28 -B deps/sdl-build -G Ninja -DCMAKE_TOOLCHAIN_FILE="$PWD/cmake/llvm-mingw.cmake" -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_INSTALL_PREFIX="$PWD/deps/sysroot" -DSDL_SHARED=OFF -DSDL_STATIC=ON -DSDL_TEST_LIBRARY=OFF -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF &&
    cmake --build deps/sdl-build && cmake --install deps/sdl-build; } > deps/sdl.log 2>&1 || stop "SDL3 did not build, see deps/sdl.log"
fi
if [ ! -f deps/sysroot/include/vulkan/vulkan.h ]; then
  source_code Vulkan-Headers https://github.com/KhronosGroup/Vulkan-Headers.git v1.4.321 2cd90f9d20df57eac214c148f3aed885372ddcfe
  cp -r deps/Vulkan-Headers/include/vulkan deps/Vulkan-Headers/include/vk_video deps/sysroot/include/
fi
source_code imgui https://github.com/ocornut/imgui.git v1.93.1 1ddd7ee13d12cf2663ca175141e38398fab39711
echo "ok"

step "Translator"
if [ ! -f build/rel/sly4_recomp.exe ]; then tools/build.sh conf; else (. tools/env.sh; ninja -C build/rel sly4_recomp) > out/build.txt 2>&1; fi || stop "the build failed, see out/build.txt"
echo "ok"

step "Translate the game code"
R=build/rel/sly4_recomp.exe
version=$(cat recomp/analysis/* recomp/emit/* recomp/ppu/* recomp/spu/* recomp/tools/sly4_recomp.cpp | sum -)
if [ "$(cat generated/.done 2> /dev/null)" != "$version" ]; then
  mkdir -p generated out
  { $R emit --eboot work/EBOOT.elf --out-dir generated/ppu && $R emit --prx work/firmware/libsre.prx --base 0x0F000000 --name libsre --out-dir generated/fw_libsre &&
    python tools/spu_extract.py --elf work/EBOOT.elf --out work/spu && { [ -f work/spu_all.bin ] || python tools/spu_blocks.py read; } && tools/play/spu_emit.sh; } > out/translate.txt 2>&1 ||
    stop "the translation failed, see out/translate.txt"
  echo "$version" > generated/.done
fi
echo "ok"

step "Build the game (this takes a while)"
tools/build.sh conf || stop "the build failed, see out/build.txt"
build/rel/sly4_tests.exe > out/tests.txt 2>&1 || stop "a test failed, see out/tests.txt"
python tools/effects.py setup --psarc "$game/USRDIR/Sly4.psarc" --eboot work/EBOOT.elf > out/effects.txt || stop "the picture effects could not be prepared"
w=$(cygpath -w "$PWD"); W=$(cygpath -w "$game")
printf '@echo off\r\ncd /d "%s"\r\nbuild\\rel\\sly4.exe --game "%s" --eboot work\\EBOOT.elf --firmware work\\firmware --data data %%*\r\nif errorlevel 1 pause\r\n' "$w" "$W" > "Play Sly 4.cmd"
[ -d .git/hooks ] && [ ! -f .git/hooks/pre-commit ] && cp tools/hooks/pre-commit .git/hooks/
echo; echo "Done. Start the game with \"Play Sly 4.cmd\"."
