# Plan: Direct3D 11 for 32-bit games (BioShock Legacy)

## Why this is needed

BioShock Remastered has only a Direct3D 11 renderer. The only render device compiled into `BioshockHD.exe` is
`UD3DRenderDevice11`; `Default.ini` still names the old `D3DDrv.D3DRenderDevice`, but that class isn't in the
executable. So the win32 runtime's current behaviour, answering `d3d11`/`dxgi` as missing so a game falls back to
D3D9 (`win32/runtime/misc.c`, `kernel32.c`), would leave BioShock with nothing to draw with.

What the game asks for (from its import table):

| DLL | Functions | How it's linked |
|---|---|---|
| `d3d11.dll` | `D3D11CreateDevice` (the game also has a WARP path, `DeviceD3D11_Warp`) | import table |
| `dxgi.dll` | `CreateDXGIFactory`, `CreateDXGIFactory1` | delay-loaded |
| `D3DCOMPILER_43.dll` | `D3DReflect`, `D3DCompile`, `D3DPreprocess` | import table |
| `d3d9.dll` | `Direct3DCreate9` (probably adapter enumeration or PIX markers) | import table: the existing D3D9 bridge covers it |
| `amd_ags_x86.dll` | `agsInit`, `agsDeInit` | import table: failing `agsInit` is enough |

`ShaderCache.pcs11` (100 MB) holds about 23,000 compiled DXBC shaders, so `D3DCompile` probably runs only on a
cache miss. `D3DReflect` will run for every shader.

## The design: the D3D9 bridge's model, with DXMT as the backend

The 64-bit Direct3D 11 bridge (`win64/runtime/optional/d3d11_dxmt.c`) can't be reused as it is. It hands the game
DXMT's own objects and passes arguments through unchanged, which works only because guest and host are both 64-bit:
the same pointers, structures and vtables. A 32-bit guest has none of that. Its pointers are 32-bit offsets into the
4 GiB guest window, and every structure that holds a pointer, `SIZE_T` or handle has a different layout.

The 32-bit D3D9 bridge (`win32/runtime/d3d9_bridge.cpp`) already solves this problem for D3D9, and D3D11 should
work the same way:

- Every interface the game gets is a **com32 wrapper** in guest memory (`com32.h`). The wrapper's guest vtable calls
  trampolines that find the host DXMT object, convert the arguments and call DXMT's arm64 method.
- Most methods are **forwarded generically** from a signature string (`u`, `p`, `I`, `O?`...). Only the few that
  can't be described that way are written by hand.
- **Mapped memory** goes through guest staging memory at first, as D3D9 locks do. A later step makes it direct.

This is generic framework work: it belongs in Recomp-Framework, not in this repository, and it must be opt-in
(`D3D11_BACKEND = dxmt` in a win32 game's Makefile, default `none`, which keeps today's fallback for every other game).

## The alternative: convert at the Metal boundary, as CrossOver does

CrossOver runs 32-bit games in a 64-bit process (Wine's 32-on-64 mode). It loads 32-bit Windows builds of the
graphics DLLs (wined3d, DXVK or DXMT), so Direct3D 11 stays 32-bit on both sides and nothing is converted there. The
conversion happens lower down: Wine's Vulkan layer converts Vulkan's structures for DXVK, and DXMT's small Metal layer
(`winemetal`) does it for DXMT.

The framework could do the same: translate a 32-bit Windows build of DXMT's `d3d11.dll`/`dxgi.dll` along with the
game (`MODULES`), and bridge only the `winemetal` calls to the native Metal layer.

| | Bridge at Direct3D 11 (the design above) | Bridge at Metal (the CrossOver way) |
|---|---|---|
| Where DXMT's Direct3D 11 code runs | Native arm64: faster | Translated from x86, like the game |
| What needs converting | Every Direct3D 11/DXGI method (about 2,000, mostly generated) | DXMT's Metal layer: a much smaller C interface |
| Mapped buffers | Staging copies, then a DXMT patch | Already in the game's memory: no copies |
| Build needs | DXMT's native build, which exists | A 32-bit Windows build of DXMT, and a `winemetal` bridge |
| Risk | Getting every structure converter right | How mature DXMT's 32-bit Windows build is (unknown) |

**Decide before step 1** (step 0 below). Direct3D 11 calls run every draw, so native code is the better default.
But if DXMT already builds and runs as a 32-bit Windows DLL, the Metal-boundary design means far less code and
no-copy mapped buffers from the first day, and it may be the better trade.

## Goal: no first-play hitches

This is the project's top priority. A recomp has an advantage CrossOver doesn't: every shader the game will use is in
`ShaderCache.pcs11` (about 23,000 DXBC shaders), and the build already reads the player's copy of the game.

**Where hitches come from today in DXMT** (read from its source):
- **Converting a shader** from DXBC to Metal (`airconv`, LLVM). DXMT keeps converted shaders in an on-disk cache
  (`src/winemetal/unix/cache.c`, SQLite in macOS's per-user cache folder), so this happens once per shader, but the
  first time it happens during play.
- **Compiling a pipeline**: Metal turns the shaders plus the render state (vertex layout, formats, blending) into GPU
  code. DXMT does this on a thread pool, but a draw that needs the pipeline waits for it
  (`ready_.wait` in `d3d11/d3d11_pipeline.cpp`). That wait is the hitch.
- DXMT's Metal layer exposes `MTLBinaryArchive` (Metal's on-disk store of compiled pipelines), but its Direct3D 11
  code doesn't use it. So compiled pipelines rely only on Metal's own system cache.

**The plan, in layers:**
1. **Measure first.** Log every draw that waited for a shader or pipeline, with how long it waited, and show the
   count in a frame-pacing overlay like the BioShock Infinite port's. Also count other first-time stalls (texture
   uploads, buffer allocations, audio), so shader fixes aren't credited for what they don't cover. The target: no
   wait longer than one frame on a first playthrough.
2. **Convert every shader at build time.** A build step reads `ShaderCache.pcs11` and converts all of it with
   `airconv` on every core, filling DXMT's cache before the game first starts. This removes the conversion cost
   completely. It needs the cache's keys to match what DXMT computes at run time; check that first.
3. **Compile pipelines ahead of time.** Record the pipeline descriptions the game asks for (shader hashes and render
   state: no game data) during playthroughs, keep that list in this repository, and compile it into an
   `MTLBinaryArchive` at build or install time, with progress shown. That needs a DXMT patch so its Direct3D 11 code
   loads pipelines from the archive, off by default. KosmicKrisp's patches 0004 and 0005, which add on-disk shader
   and pipeline caches for Vulkan games, are the framework's precedent.
4. **Warm up during the intro and menus.** Compile any pipeline not in the archive on background threads while the
   logos and menus play.
5. **Last resort, opt-in:** don't wait. A draw whose pipeline isn't ready is skipped for that frame, as DXVK's async
   option does. It trades a hitch for a frame of missing geometry, so it stays off by default.

Layers 2 and 3 do most of the work, and both follow from the recomp knowing the game's shaders up front.

### What DXMT's shader cache keys on (checked 2026-12-13)

From `d3d11/d3d11_pipeline_cache.cpp`, `d3d11/d3d11_shader.cpp/.hpp` and `dxmt/dxmt_shader_cache.cpp`:

- **The file:** a SQLite database, `shaders_<Metal version>.db`, in `$DXMT_SHADER_CACHE_PATH` if that's an absolute
  path, else in `dxmt/<exe name>/` under macOS's per-user cache folder. It's versioned with `AIRCONV_VERSION`, so a
  different converter build ignores it. `DXMT_SHADER_CACHE=0` turns it off.
- **An entry:** key = (SHA-1 of the shader's DXBC, *variant digest*); value = the converted Metal IR (AIR bitcode).
- **The variant digest** is a SHA-1 of DXMT's global shader flags (`d3d11.sampleNaNToZero`, `d3d11.defuseFma`
  config options) plus the render state the shader is used with:

  | Stage | State in the digest | Known from the shader alone? |
  |---|---|---|
  | Compute | flags only | **Yes** |
  | Pixel | sample mask, which outputs go to UNORM targets, dual-source blending, depth output disabled | Partly: the common case is guessable, but the UNORM mask depends on render-target formats |
  | Vertex | the input layout's SHA-1 (the game's vertex format), GS passthrough, rasterization disabled | **No**: the input layout comes from the game's `CreateInputLayout`, not the shader |
  | Hull, domain, geometry | the other stages' shader SHA-1s, index format, topology, tessellation factor | No |

- **When conversion happens:** `CreateVertexShader`/`CreatePixelShader` only parse the shader (`SM50Initialize`,
  at load time). Conversion to Metal happens per variant, the first time a draw needs it (`get_shader` →
  `CreateVariantShader`), on DXMT's thread pool, and the draw waits for it. So today's conversion hitches land
  mid-game, at the first draw.
- **What a cache hit still costs:** `newLibrary` from the cached IR, then Metal's compile to GPU code when the
  pipeline is built. DXMT points Metal's own system shader cache at its folder too (`WMTSetMetalShaderCachePath`),
  which helps on later runs only.

**So: converting `ShaderCache.pcs11` alone can't fill the cache with matching keys.** A pixel or vertex shader's
key needs render state the shader file doesn't hold. Converting each shader with guessed state would hit only for
compute shaders and the common pixel-shader case.

**Revised layer 2: record, then convert exactly what was recorded.** This merges with layer 3:
1. A recording build logs each variant the game asks for: the shader's SHA-1 and the variant's state, with input
   layouts written out in full (their elements), not only their hash. That's a small manifest of hashes and render
   state, with no game data, kept in this repository and grown over full playthroughs.
2. The player's build step looks up each recorded shader by SHA-1 in their own `ShaderCache.pcs11`, converts it
   with the recorded state using the same `airconv` the app ships, and writes DXMT's database with the keys DXMT
   will compute. It runs on the player's Mac, which also settles the Metal version and the converter version.
3. The same manifest drives layer 3: building those pipelines into an `MTLBinaryArchive`, so Metal's compile to
   GPU code is also paid at build time.

Things to keep identical between the build step and the app: the DXMT commit (converter version), the two shader
flags, and the cache path (set `DXMT_SHADER_CACHE_PATH` to a folder the app owns, so the build step knows where to
write). A shader the manifest missed still converts the old way and lands in the cache, so the worst case is
today's behaviour.

## Steps

### 0. Check DXMT's 32-bit Windows build (an hour or two)
- Does DXMT build for i686 Windows (its meson cross files, CI, release notes), and do CrossOver or Wine users run
  32-bit Direct3D 11 games on it?
- How big is `winemetal`'s interface (its unix calls), and do any of its structures hold pointers?
- Write the answer here, with the design chosen and why.

**Result (2026-12-13), from DXMT's source at the framework's submodule commit (`v0.81-rc.0-2-g0060b56`):**
- **DXMT builds for 32-bit Windows.** It has an i686 MinGW cross file (`build-win32.txt`) and a WoW64 job in its CI
  (`.github/workflows/ci.yml`, "Build WoW64"). Its source has `__i386__` paths in the buffer, texture, staging,
  query and DXGI code. That's evidence of a maintained build. I haven't seen it run a game yet.
- **Its Metal layer is small and already 32/64-bit neutral.** `winemetal` has 133 unix calls
  (`src/winemetal/unix/winemetal_unix.c`, about 3,500 lines). The WoW64 call table lists the same functions as the
  64-bit one, because every parameter is laid out the same for both: objects are `obj_handle_t` (`uint64_t`), and
  every memory pointer has its own 8-byte type, `WMTMemoryPointer`/`WMTConstMemoryPointer` (79 uses in
  `winemetal.h`). A bridge knows exactly which fields are guest addresses, and converting one means adding the
  guest window's base (`GUEST_BASE`, `win32/runtime/rt32.c`).
- **The 32-bit build already maps buffers with no copy.** On `__i386__`, DXMT allocates CPU-visible buffers and
  staging memory itself (`BufferAllocationFlag::CpuPlaced`, `d3d11_buffer.cpp`, `dxmt_staging.cpp`), and the Metal
  layer wraps that memory with `newBufferWithBytesNoCopy` (`_MTLDevice_newBuffer`). In a recomp, that memory is in
  the guest window, which the runtime already maps read/write "so a GPU API can wrap it". This is step 3's planned
  DXMT patch, already written.
- **Shader conversion stays native.** DXBC → Metal goes through `airconv`'s unix calls (`airconv_thunks.c`), so the
  LLVM-based converter runs as native arm64 code, not translated code.
- **The native half already builds.** `dxmt/dxmt.mk` already stages `winemetal.dylib`, built from
  `src/nativemetal`.
- **Needed:** the MinGW i686 toolchain (`brew install mingw-w64`), which isn't installed on this Mac.

**Decision: bridge at the Metal boundary.** It converts 133 calls with known layouts instead of about 2,000
Direct3D 11/DXGI methods with hand-checked structures, and it gets no-copy mapped buffers from the start. The cost is that DXMT's Direct3D 11 code runs as translated x86 code. Measure that cost in
milestone 4; if it's too slow, the Direct3D 11-boundary design (steps 1–3 below) is still the way to move the hot
methods to native code.

**First 32-bit build (2026-12-13): it builds.** With Homebrew's `mingw-w64` (GCC 16.2) and DXMT's CI Wine toolchain
(`v8.16-3shain`, unpacked to `build/toolchains/wine`), configured out of tree:

    meson setup --cross-file framework/third_party/dxmt/build-win32.txt \
        -Dwine_install_path="$PWD/build/toolchains/wine" --buildtype release \
        build/dxmt-win32 framework/third_party/dxmt
    ninja -C build/dxmt-win32        # 104 steps, no errors (log: logs/dxmt-win32.log)

For x86, DXMT builds no Unix side (`src/winemetal/meson.build` builds `unix/` only for x86_64 and aarch64), and
airconv isn't built for Windows (`build_airconv_for_windows` is off). So LLVM isn't needed for this build.

| DLL (PE32 i386) | Size, unstripped | Imports |
|---|---|---|
| `d3d11.dll` | 20.5 MB | kernel32, user32, gdi32, the UCRT (`api-ms-win-crt-*`), `dxgi.dll`, `winemetal.dll` |
| `dxgi.dll` | 13.1 MB | kernel32, user32, gdi32, the UCRT, `winemetal.dll` |
| `d3d10core.dll` | 12.0 MB | kernel32, the UCRT, `d3d11.dll` (BioShock doesn't need it) |
| `winemetal.dll` | 0.2 MB | kernel32, the UCRT, `ntdll.dll` (`NtQueryVirtualMemory`, `strncpy`) |

**The bridge has one entry point.** `winemetal.dll` gets its unix-call handle from Wine's `NtQueryVirtualMemory`
(winecrt0 asks for the `MemoryWineUnixFuncs` information class) and calls through `__wine_unix_call_dispatcher`,
a data export of `ntdll`'s. So the runtime provides that one export, a function taking (handle, call number,
parameter block), and answers that `NtQueryVirtualMemory` query. Every Metal call then arrives at one function.

**What the runtime lacks** (a rough check: the imports' names searched in `win32/runtime`, so treat it as a list to
confirm, not a count):
- kernel32 (about 15): SRW locks and condition variables (`AcquireSRWLockExclusive`, `SleepConditionVariableSRW`,
  `WakeAllConditionVariable`...), `WaitForSingleObjectEx`, `DuplicateHandle`, `GetThreadContext`/`SetThreadContext`,
  `GetThreadPriority`, `CreateDirectoryW`, `ProcessIdToSessionId`. The locks map straight onto pthreads.
- user32 (5): `ChangeDisplaySettingsExW`, `EnumDisplaySettingsExW`, `EnumDisplayMonitors`, `MonitorFromPoint`,
  `MoveWindow`.
- gdi32 (21, all `D3DKMT*`): shared resources, keyed mutexes and sync objects between devices. BioShock shouldn't
  need any of them; they can fail with `STATUS_NOT_SUPPORTED` and log.

The UCRT the DLLs import is already in the runtime (`win32/runtime/crt.c`).

**First translation with the game (2026-12-13): it translates, compiles and links.** The three DLLs BioShock needs
are staged as links in `build/dxmt-win32-modules` and listed in the Makefile as
`MODULES = winemetal.dll@0x6b700000 dxgi.dll@0x6f400000 d3d11.dll@0x6a540000`, each at its own image base, so no
relocations are applied. Their bases don't overlap each other or the game's image (0x10900000–0x12494000).

| DLL | Functions | Exports | Imports | Instructions not translated |
|---|---|---|---|---|
| `winemetal.dll` | 185 | 145 | 28 | none |
| `dxgi.dll` | 8,128 | 5 | 168 | `rdseed` ×4, `rdrand` ×1, plus data read as code (`in`, `aam`, `outsd`, stray `push`/`pop`/`mov`) |
| `d3d11.dll` | 14,880 | 4 | 305 | `rdseed` ×4, `rdrand` ×1, `fnstenv` ×2, `fldenv` ×1, plus data read as code (`insb`, `in`, `les`, stray `push`) |

- `rdrand`/`rdseed` are probably the C++ library's `std::random_device`, which uses them only when CPUID reports
  them. Confirm the runtime doesn't report them.
- `fnstenv`/`fldenv` save and restore the x87 environment, probably MinGW's `fegetenv`/`fesetenv`, which could run.
  Find their callers; if they're reachable, add them to the translator.
- The game's executable translates as before (106,577 functions); it now references 732 of its 908 imports, its
  `d3d11.dll` import going to the translated DLL instead of the runtime.
- Generated C: about 330 MB (`modgen/`); `build/libmodules.a` is 600 MB, and the binary grew from 103 MB to 168 MB.
- **The app can't start with this build yet**: the runtime reads startup DLLs only from the game's folder
  (`load_module` in `win32/runtime/rt32.c`), and these aren't there. The next framework change is to look in the
  app's Resources too (the on-demand loader already does), and to bundle the DLLs there.
- On a fresh framework checkout, the first parallel build can fail before third-party submodules are fetched
  (`windows.h` from DXVK, `ir/ir.h` from dxbc-spirv). Fetching them first (`git submodule update --init --recursive
  third_party/dxbc-spirv`, `third_party/spirv-cross`) avoids it; worth fixing in the framework's rules.

### The steps for the chosen design (replacing steps 1–3 below)
1. **Build DXMT's 32-bit Windows DLLs** (framework, `dxmt/dxmt.mk`): a `dxmt-win32` target with
   `build-win32.txt`, staging `d3d11.dll`, `dxgi.dll`, `d3d10core.dll` and `winemetal.dll` (the PE side).
2. **Translate them with the game** (`MODULES`): the win32 target already translates DLLs a game ships. Here they
   come from the DXMT build, not the game folder. The Wine-specific imports they make (`ntdll`'s unix-call
   dispatcher and whatever else the PE side uses from Wine) need runtime entries.
3. **The `winemetal` bridge** (framework, `win32/runtime`, opt-in `D3D11_BACKEND = dxmt`): the unix-call dispatcher
   takes a call number and a guest parameter block, converts each `WMTMemoryPointer` field from a guest address
   to a host pointer (and host pointers coming back, which on `__i386__` should only be `NULL` for private storage:
   verify), and calls the native function in `winemetal.dylib`. The conversions can be generated from the parameter
   structures in `winemetal.h`, since the pointer type marks every field that needs one.
4. **Swap chains and windows:** the PE side asks the Metal layer for a layer for its `HWND`. Give it the Cocoa
   window behind the guest's `HWND` (`cocoa32.m`), as the framework's DXMT patch does for win64.
5. Step 4 below (`D3DReflect`, `D3DCompile`) is unchanged: the game imports D3DCompiler itself.

### 1. Build plumbing (framework)
- `win32/win32.mk`: add `D3D11_BACKEND ?= none`. With `dxmt` it includes `dxmt/dxmt.mk` (already shared, staged in
  `$(BUILD)/dxmt`), bundles the dylibs and their LGPL licence, and compiles the new runtime files.
- With the backend on, `D3D11CreateDevice`, `CreateDXGIFactory` and `CreateDXGIFactory1` go to the bridge instead
  of the `DXGI_ERROR_UNSUPPORTED` shims in `misc.c`, and `kernel32.c` stops treating `dxgi`/`d3d11` as missing.
  Keep the existing behaviour byte for byte when it's off.
- DXMT's framework patch already lets the loading program be its window system, and the win64 bridge uses it. Reuse
  that for swap chains on win32's Cocoa windows (`cocoa32.m`).

### 2. A generator for 32-bit shims (framework)
`win64/tools/gen_d3d11.py` already reads DXMT's headers. Add a 32-bit mode, or a sibling
`win32/tools/gen_d3d11_32.py`, that writes a com32 `ComClass` table and a signature per method:
- stdcall stack slots: 4 bytes each, 8 for `UINT64`/`double`; floats come from the stack, so there are no special
  cases for xmm registers as on win64.
- `IThing *` in → unwrap; `IThing **` out → wrap (adopt by IID for `QueryInterface`/`GetBuffer`/`GetParent`).
- Arrays of interfaces in (`IASetVertexBuffers`, `*SetShaderResources`, `*SetConstantBuffers`, `*SetSamplers`,
  `OMSetRenderTargets`...) → unwrap each element into a host array.
- Structures whose 32-bit layout differs get **converters**, and any method that uses one is either generated with
  the converter or listed as manual. The generator should refuse to guess: a pointer, `SIZE_T`, handle or `WCHAR`
  field it doesn't know makes the method manual, with a log line. Known cases:
  - `D3D11_SUBRESOURCE_DATA` (`pSysMem`): `CreateBuffer`, `CreateTexture1D/2D/3D`
  - `D3D11_INPUT_ELEMENT_DESC` (`SemanticName`): `CreateInputLayout`
  - `D3D11_SO_DECLARATION_ENTRY`: `CreateGeometryShaderWithStreamOutput`
  - `D3D11_MAPPED_SUBRESOURCE` (`pData`): `Map` (step 3)
  - `DXGI_SWAP_CHAIN_DESC` (`OutputWindow` HWND): `CreateSwapChain`
  - `DXGI_ADAPTER_DESC*` (`SIZE_T` memory sizes, `WCHAR` description), `DXGI_OUTPUT_DESC` (`HMONITOR`, `WCHAR`)
  - `SIZE_T` arguments (`BytecodeLength` in `Create*Shader`, `CreateInputLayout`) are 4 bytes on the guest stack.
- Shader bytecode, constant data and `UpdateSubresource` source pointers are plain `p`: the host reads the guest
  window directly, with no copy.

### 3. Map/Unmap, the part that decides performance
BioShock streams dynamic vertex and index buffers every frame (`UD3DRenderDevice11::GetDynamicVertexBuffer`,
`GetDynamicIndexBuffer`) and constant buffers every draw.
- **First version:** staging, as D3D9 locks do. `Map` hands back guest memory; with `WRITE_DISCARD`/`NO_OVERWRITE`
  `Unmap` copies only what was written, and with `READ` `Map` copies in first.
- **Then:** a DXMT patch, opt-in, that allocates buffers' `MTLBuffer`s on page-aligned memory inside the guest window
  (`newBufferWithBytesNoCopy`), so `Map` returns a guest address and nothing is copied. `d3d9_metal.cpp` does the
  same thing for D3D9 locks. Textures can stay on staging longer: games map them less often.

### 4. D3DCompiler_43 (framework)
- `D3DReflect`: port `win64/runtime/optional/d3dcompiler_reflect.c` to win32. The DXBC reading is
  architecture-free; the reflection objects become com32 classes, and the descriptions it returns need their 32-bit
  layouts (`LPCSTR` names in `D3D11_SHADER_DESC`, `D3D11_SHADER_BUFFER_DESC`, `D3D11_SIGNATURE_PARAMETER_DESC`...).
- `D3DCompile`/`D3DPreprocess`: log and fail (`E_FAIL`) at first, then measure whether a run with the full shader
  cache ever calls them. If it does, the option is vkd3d-shader's HLSL compiler, built as a native library; that
  decision waits until it's needed.

### 5. The rest of the game's graphics path (this repository)
- `agsInit` fails, so the game takes its generic path.
- The WARP device type (`D3D_DRIVER_TYPE_WARP`) fails cleanly, so the game uses the hardware device.
- Exclusive fullscreen keeps a full-screen window, as on win64.

### 6. Tests
- A 32-bit counterpart of `tests/dxmt/bridge_test.c`, calling through com32 wrappers: device and swap chain creation,
  a cleared frame, a triangle, a mapped dynamic buffer, `D3DReflect` on a known blob.
- `tests/recomps/check.py` (every recomp still compiles) and `--launch` for the installed win32 games, to show the
  feature is off by default.

## Milestones in BioShock Legacy
1. The device and swap chain are created and `Present` shows a cleared window. The log lists every method the game
   calls that has no shim yet.
2. Logos, menus and the Bink movies (once Bink plays: see below) render.
3. Gameplay renders correctly in the first level.
4. No-copy `Map`, and frame times measured against the staging version.

## Not graphics, but also needed
- **FMOD Ex** (`fmodex.dll`, 65 C++ imports). The win32 runtime has no FMOD. The mac32 runtime has a replacement on
  CoreAudio (`mac32/runtime/fmod.c`, used by the BioShock Infinite port), but it covers only what earlier games
  needed: reverb, but no geometry occlusion (`createGeometry`, `addPolygon`, `setGeometrySettings`) and no custom DSP
  effects (`createDSP`, `addDSP`, `DSP::setParameter`). BioShock imports all of those. It also uses the Mac build's
  C++ calling conventions, not the Windows DLL's `__stdcall` methods.
  **Recommended:** translate the game's own `fmodex.dll` with `MODULES` (docs/win32.md): exact FMOD behaviour,
  effects included, with almost no new code. FMOD Ex plays sound through Windows audio APIs, and win32 already
  provides one of them (`dsound.c`).
  **Fallback**, if the translated DLL runs badly: extend the replacement, by sharing its sound engine between mac32
  and win32 (not by copying the file), with win32 entry points behind an opt-in switch. The BioShock Infinite port
  must behave the same afterwards.
- **Bink 2** (`bink2w32.dll`, 17 imports). The win32 Bink shims open no movie, and mac32's `bink.c` decodes Bink 1
  with FFmpeg, which has no Bink 2 decoder. **Recommended:** translate the game's `bink2w32.dll` with `MODULES`.
- **34 SSE4.1 instructions** the translator skipped (`pmaxud`, `pmovzxbd`, `pmaxuw`): check that the runtime reports
  no SSE4.1, so they don't run, or add them to the translator.
