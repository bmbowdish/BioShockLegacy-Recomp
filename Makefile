# BioShock Legacy on Recomp-Framework (framework/, target win32): a 32-bit Windows game recompiled to native arm64 macOS.
#   make gen           translate orig.exe -> gen/*.c
#   make -j8 build     build build/BioShockLegacy
#   make package       build/BioShockLegacy.app
#   make runtime       compile the framework's runtime and src/ without the game (a quick check)
FW        = framework
BUILD     = build
GAME_EXE  = orig.exe
APP_NAME  = BioShockLegacy
APP_DISPLAY = BioShock Legacy
BUNDLE_ID = com.bmbowdish.bioshock-legacy
GAME_SRC  = src/game.c
NATIVE    = native.txt
PATCHES   = patches.txt
# DLLs translated with the game, dependencies first, linked into MODULE_DIR for now:
# - Wine's msvcp140.dll (LGPL, from the Wine toolchain in build/toolchains/wine), for the C++ library the game imports
#   (iostreams, locales, mutexes) and doesn't ship; rebased to 0x6c000000 (its own base is inside the game's image)
# - DXMT's 32-bit Windows DLLs (docs/d3d11-win32-plan.md), at their own image bases, built out of tree into
#   build/dxmt-win32
# - Wine's d3dcompiler_43.dll (LGPL), for D3DCompile (a few built-in shaders at startup), D3DPreprocess and
#   D3DReflect; the compiler it imports from wined3d.dll is native vkd3d-shader instead (HLSL_COMPILER below)
# - the game's own FMOD Ex and Bink 2 DLLs (linked from the game's folder), rebased off the 0x10000000 they share
#   with the game's image
APP_MODULES  = msvcp140.dll@0x6c000000 d3dcompiler_43.dll@0x6e400000 \
               winemetal.dll@0x6b700000 dxgi.dll@0x6f400000 d3d11.dll@0x6a540000
GAME_MODULES = fmodex.dll@0x6d000000 bink2w32.dll@0x6d400000
MODULES    = $(APP_MODULES) $(GAME_MODULES)
MODULE_DIR = build/dxmt-win32-modules
# their Metal layer: DXMT's native winemetal.dylib, reached through the runtime's unix-call dispatcher (winemetal32.c)
D3D11_BACKEND = dxmt
# native vkd3d-shader 1.19 (LGPL), built from WineHQ's release in build/vkd3d-build: Wine 8's bundled 1.9 rejects the
# game's built-in shaders (it checks the pixel shader's Sample when compiling the vertex shader from the same source)
HLSL_COMPILER = vkd3d
VKD3D_INCLUDE = build/vkd3d-src/vkd3d-1.19/include
VKD3D_LIB     = build/vkd3d-build/.libs/libvkd3d-shader.1.dylib
# the app carries the ones the game doesn't ship in its Resources, where the runtime looks for a startup DLL that
# isn't in the game's folder
APP_RESOURCES = $(foreach m,$(APP_MODULES),$(MODULE_DIR)/$(firstword $(subst @, ,$(m))))
# dxvk: the game's Direct3D 9 calls run on DXVK, for getting the game going; none: the project renders natively
D3D9_BACKEND = dxvk
# function starts the translator's discovery misses
FUNCS = funcs.txt
# the game throws and catches C++ exceptions during startup (MSVC EH through setjmp frames; game.c sets RT_F_CXX_EH)
CXX_EH = 1
# Wine's and DXMT's MinGW-built DLLs hoist a switch's bound check above the prologue (wined3d's HLSL compiler)
TABLE_MEMORY_BOUNDS = 1
include $(FW)/win32/win32.mk

build: boot
package: app
.PHONY: build package
