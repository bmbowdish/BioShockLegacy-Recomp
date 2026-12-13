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
# dxvk: the game's Direct3D 9 calls run on DXVK, for getting the game going; none: the project renders natively
D3D9_BACKEND = dxvk
include $(FW)/win32/win32.mk

build: boot
package: app
.PHONY: build package
