# BioShock Legacy on Recomp-Framework (framework/, target win32): a 32-bit Windows game recompiled to native arm64 macOS.
#   make modules       build DXMT's 32-bit DLLs and link the DLLs translated with the game into MODULE_DIR
#   make gen           translate orig.exe and those DLLs -> gen/*.c, modgen/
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
# DLLs translated with the game, dependencies first, linked into MODULE_DIR by `make modules`:
# - Wine's msvcp140.dll (LGPL, from the Wine toolchain in build/toolchains/wine), for the C++ library the game imports
#   (iostreams, locales, mutexes) and doesn't ship; rebased to 0x6c000000 (its own base is inside the game's image)
# - DXMT's 32-bit Windows DLLs (docs/d3d11-win32-plan.md), at their own image bases, built out of tree into
#   build/dxmt-win32
# - the game's own FMOD Ex and Bink 2 DLLs (linked from the game's folder), rebased off the 0x10000000 they share
#   with the game's image
APP_MODULES  = msvcp140.dll@0x6c000000 \
               winemetal.dll@0x6b700000 dxgi.dll@0x6f400000 d3d11.dll@0x6a540000
GAME_MODULES = fmodex.dll@0x6d000000 bink2w32.dll@0x6d400000
MODULES    = $(APP_MODULES) $(GAME_MODULES)
MODULE_DIR = build/dxmt-win32-modules
# their Metal layer: DXMT's native winemetal.dylib, reached through the runtime's unix-call dispatcher (winemetal32.c)
D3D11_BACKEND = dxmt
# d3dcompiler_43 (D3DCompile for a few built-in shaders at startup, D3DPreprocess, D3DReflect for every shader in
# ShaderCache.pcs11) is the framework's own, on native vkd3d-shader 1.19 (LGPL), built from WineHQ's release in
# build/vkd3d-build (Wine 8's bundled 1.9 rejects the game's built-in shaders: it checks the pixel shader's Sample when
# compiling the vertex shader from the same source). The compiles hlsl_precompile.txt lists happen when the app is
# built, not when the game runs.
HLSL_COMPILER = vkd3d
HLSL_PRECOMPILE = hlsl_precompile.txt
# the app carries the ones the game doesn't ship in its Resources, where the runtime looks for a startup DLL that
# isn't in the game's folder
APP_RESOURCES = $(foreach m,$(APP_MODULES),$(MODULE_DIR)/$(firstword $(subst @, ,$(m))))
# dxvk: the game's Direct3D 9 calls run on DXVK, for getting the game going; none: the project renders natively
D3D9_BACKEND = dxvk
# function starts the translator's discovery misses
FUNCS = funcs.txt
# the game throws and catches C++ exceptions during startup (MSVC EH through setjmp frames; game.c sets RT_F_CXX_EH)
CXX_EH = 1
# MinGW-built DLLs can hoist a switch's bound check above the prologue: first needed for Wine's wined3d (no longer
# translated), kept on for the other MinGW DLLs (msvcp140, DXMT's) until a build without it shows they don't need it
TABLE_MEMORY_BOUNDS = 1
# Bink 2 (the menu's background movie) checks for CPUID by flipping EFLAGS' ID bit: without it, it finds no SSE2 and
# decodes nothing
EFLAGS_ID = 1
include $(FW)/win32/win32.mk

build: boot
package: app
.PHONY: build package

# The game's folder with its DLLs (Build/Final): BIOSHOCKLEGACY_GAME_DIR, as the game takes it, else a copy of the
# Windows game in game-windows/ (git ignores it), else Steam's library. Quoted wherever it's used: the folder names
# have spaces.
GAME_COPY     = $(CURDIR)/game-windows/BioShock Remastered/Build/Final
GAME_DLL_DIR ?= $(or $(BIOSHOCKLEGACY_GAME_DIR),$(if $(wildcard $(subst $(space),\$(space),$(GAME_COPY))/bink2w32.dll),$(GAME_COPY)),$(HOME)/Library/Application Support/Steam/steamapps/common/BioShock Remastered/Build/Final)
modules: dxmt-win32
	@for d in fmodex.dll bink2w32.dll; do test -f "$(GAME_DLL_DIR)/$$d" || \
	    { echo "error: no $$d in $(GAME_DLL_DIR): set BIOSHOCKLEGACY_GAME_DIR to the game's Build/Final folder" >&2; exit 1; }; done
	mkdir -p $(MODULE_DIR)
	ln -sf "$$(cd $(DXMT_WINE) && pwd -P)/lib/wine/i386-windows/msvcp140.dll" $(MODULE_DIR)/msvcp140.dll
	for d in d3d11 dxgi winemetal; do ln -sf "$$(cd $(DXMT_WIN32_BUILD) && pwd -P)/src/$$d/$$d.dll" $(MODULE_DIR)/$$d.dll; done
	for d in fmodex.dll bink2w32.dll; do ln -sf "$(GAME_DLL_DIR)/$$d" $(MODULE_DIR)/$$d; done
.PHONY: modules
