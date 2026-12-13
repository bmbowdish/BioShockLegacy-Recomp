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
# DXMT's 32-bit Windows DLLs (docs/d3d11-win32-plan.md), translated with the game at their own image bases, dependencies
# first. Built out of tree into build/dxmt-win32 for now and linked into MODULE_DIR.
MODULES    = winemetal.dll@0x6b700000 dxgi.dll@0x6f400000 d3d11.dll@0x6a540000
MODULE_DIR = build/dxmt-win32-modules
# the app carries them in its Resources, where the runtime looks for a startup DLL that isn't in the game's folder
APP_RESOURCES = $(foreach m,$(MODULES),$(MODULE_DIR)/$(firstword $(subst @, ,$(m))))
# dxvk: the game's Direct3D 9 calls run on DXVK, for getting the game going; none: the project renders natively
D3D9_BACKEND = dxvk
include $(FW)/win32/win32.mk

build: boot
package: app
.PHONY: build package
