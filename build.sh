#!/bin/bash
# Builds build/tobdlss.addon64. Runs on Linux (made on Ubuntu 24.04) with:
#   sudo apt install clang lld llvm mingw-w64 git
# The three libraries are downloaded at fixed versions, so the same tools give the same file.
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p external build/empty
fetch() { # folder, repository, commit
	[ -d "external/$1/.git" ] && [ "$(git -C "external/$1" rev-parse HEAD)" = "$3" ] && return
	rm -rf "external/$1"; git init -q "external/$1"
	git -C "external/$1" remote add origin "$2"
	GIT_LFS_SKIP_SMUDGE=1 git -C "external/$1" fetch -q --depth 1 origin "$3"
	GIT_LFS_SKIP_SMUDGE=1 git -C "external/$1" checkout -q FETCH_HEAD
}
fetch reshade https://github.com/crosire/reshade 18deaa52de0c425a78b329e9cb3c497281cd00ec # 6.8.0
fetch imgui https://github.com/ocornut/imgui 3912b3d9a9c1b3f17431aebafd86d2f40ee6e59c # 1.92.5-docking
fetch dlss https://github.com/NVIDIA/DLSS 9981c6350dc58c0ce21f024fd65e31e851c31689 # 310.9.16

# ReShade's classes follow the Microsoft C++ convention, so the calls into them are compiled for it.
clang++ --target=x86_64-pc-windows-msvc -std=c++20 -O2 -fno-exceptions -fno-rtti -nostdinc++ -ffreestanding \
	-fms-compatibility-version=19.40 -Istub -Iexternal/reshade/include -c src/bridge.cpp -o build/bridge.o
# Everything else is ordinary MinGW code. -Wno-everything: the headers of all three libraries are noisy here.
for f in runtime loader core; do
	clang++ --target=x86_64-w64-mingw32 -fms-extensions -std=c++20 -O2 -D_WIN32_WINNT=0x0A00 -Wno-everything \
		-Icompat -Iexternal/reshade/include -Iexternal/imgui -Iexternal/dlss/include -Isrc -c "src/$f.cpp" -o "build/$f.o"
done
x86_64-w64-mingw32-windres src/version.rc build/version.o

# Import libraries for the two Microsoft runtime DLLs that NVIDIA's library uses, and empty stand-ins for
# the Visual C++ default libraries it names.
printf 'LIBRARY VCRUNTIME140.dll\nEXPORTS\n_CxxThrowException\n__CxxFrameHandler3\n' > build/vcruntime140.def
printf 'LIBRARY MSVCP140.dll\nEXPORTS\n?_Xbad_alloc@std@@YAXXZ\n?_Xlength_error@std@@YAXPEBD@Z\n' > build/msvcp140.def
for d in vcruntime140 msvcp140; do llvm-dlltool -m i386:x86-64 -d "build/$d.def" -l "build/lib$d.a"; done
for l in MSVCRT OLDNAMES msvcprt; do rm -f "build/empty/lib$l.a"; llvm-ar rcs "build/empty/lib$l.a"; done

clang++ --target=x86_64-w64-mingw32 -fuse-ld=lld -shared -static -s -Lbuild/empty -Wl,--exclude-all-symbols -Wl,--no-insert-timestamp \
	-o build/tobdlss.addon64 build/{loader,core,runtime,bridge,version}.o \
	external/dlss/lib/Windows_x86_64/x64/nvsdk_ngx_d.lib build/libvcruntime140.a build/libmsvcp140.a \
	-ld3d11 -ldxgi -ld3dcompiler_47 -lopengl32 -ladvapi32 -luser32 -lshell32 -lole32 -lucrt
sha256sum build/tobdlss.addon64
