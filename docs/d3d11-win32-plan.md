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

**First test run (2026-12-13), with the framework's Resources loader (`dea4825`):** the three DLLs load from the
app's Resources at their bases, with no relocations. Then, in under a second:
1. `winemetal.dll`'s DllMain returns 0 (FALSE). The likely cause is winecrt0's setup failing: it asks
   `NtQueryVirtualMemory` for the `MemoryWineUnixFuncs` handle, which the runtime doesn't answer yet. Its CRT's
   `_execute_onexit_table` (UCRT) is also missing and falls through to a do-nothing stub.
2. `dxgi.dll` calls `DuplicateHandle`, which the runtime doesn't have, gets 0, and calls `abort()` (from
   `0x6f4375da`).

So the next work is the start of step 3: `DuplicateHandle` and `_execute_onexit_table` in the runtime, then the
unix-call setup (`NtQueryVirtualMemory` → a handle, and `__wine_unix_call_dispatcher`).

**The bridge (2026-12-13).** How it's built, and what each test run showed:

- **How winemetal.dll connects** (from its disassembly): `DllMain` calls winecrt0's `__wine_init_unix_call`, which
  does `GetModuleHandleW(L"ntdll.dll")`, then `GetProcAddress(ntdll, "__wine_unix_call_dispatcher")`. That is a
  *data* export: a cell holding the dispatcher's address, which it copies. Then it calls `NtQueryVirtualMemory(-1,
  image base, 1000 = MemoryWineUnixFuncs, &__wine_unixlib_handle, 8, NULL)`. Each call is then
  `dispatcher(handle as 2 dwords, code, params)`, stdcall with 4 stack slots. The Mac side never calls back.
- **Runtime side** (`win32/runtime/winemetal32.c`, compiled only with `D3D11_BACKEND = dxmt`): the dispatcher and
  `NtQueryVirtualMemory` shims; a data-export hook in `GetProcAddress` (`rt_data_export`, weak, so nothing for other
  games); and an optional-DLL hook (`rt_optional_dll`, weak) so `GetModuleHandle("ntdll.dll")` gets a handle in this
  build only. It loads `winemetal.dylib` from the app's Frameworks, sets its guest base, and indexes its 32-bit
  table. `win32.mk` builds the dylib (`dxmt/dxmt.mk`, LLVM 15 the first time) and bundles it.
- **Pointers need no conversion.** DXMT patch 0002 (`dxmt/patches/`) makes the upper half the 32-bit side writes into
  a `WMTMemoryPointer` a constant, `WMT_ACCESSIBLE_HIGH_PART` (0, as under Wine, by default). The 32-bit DLLs are
  built with `-DWMT_ACCESSIBLE_HIGH_PART=0x100` (= `GUEST_BASE >> 32`), so every pointer they pass is already the
  host address of the guest memory. Confirmed in the code: `MTLDevice_newBuffer` stores `$0x100`.
- **The shader compiler's 9 calls are the exception** (`SM50Initialize`, `SM50Compile`, the geometry and
  tessellation variants, `SM50GetArgumentsInfo`...): Wine's 32-bit table has `thunk32_` entries for them, which widen
  32-bit addresses, and the native build left that table out. Patch 0002 also builds `__wine_unix_call_wow64_funcs`
  natively, with `UInt32ToPtr` adding `__wine_unix_call_wow64_base` (set to `GUEST_BASE` by the runtime; 0 still maps
  to NULL). The other 124 entries are the same functions in both tables.
- **Not bridged yet: GPU-signaled Windows events.** The native build makes `MTLSharedEvent_setWin32EventAtValue` and
  the listener calls do nothing. DXMT only uses them for `ID3D11DeviceContext3::Flush1` with an event and
  `ID3D11Fence::SetEventOnCompletion` (D3D11.3/11.4). BioShock is a D3D11.0 game, so this can probably wait; if
  something waits forever on an event, look here first.
- Runtime additions on the way: `DuplicateHandle` (current-thread pseudo-handle only, for winpthreads'
  `pthread_self`; the duplicate is signaled when the thread ends), `GetThreadPriority`, and the UCRT's
  `_execute_onexit_table`, `__acrt_iob_func`, `mbrtowc`, `wcrtomb`, `wctype` and `iswctype` (C locale).

Test runs (20 seconds each, capped):
1. After `DuplicateHandle`: dxgi got past it, then hit `GetThreadPriority`. The lax stub doesn't pop stdcall
   arguments, so a register came back from the wrong stack slot and it jumped into dxgi's `.bss`. `winemetal.dll`'s
   `DllMain` still returned 0, because `ntdll` wasn't a DLL the runtime gives a handle for.
2. With those fixed: **`winemetal.dll`, `dxgi.dll` and `d3d11.dll` all initialize (`DllMain` → 1)**, so the
   unix-call setup works. Missing UCRT functions showed up (`__acrt_iob_func`, `wcrtomb`, `mbrtowc`, `wctype`; cdecl,
   so the lax stubs did no harm). Then the game's own startup jumped to `0x111c3e18`, which wasn't translated: a C
   initializer in the CRT's `__xi` table (`0x117f475c`) with only one `int3` before it. It's now in the project's
   `funcs.txt`. A scan of all 845,667 relocated pointers found no other untranslated function in that position.
3. The game's CRT fast-failed (`__fastfail(7)` at `0x111c3b93`): its thread-safe-statics setup gives up unless
   `GetModuleHandleW(L"kernel32.dll")` returns a handle. The runtime only gives one with `RT_F_SYSTEM_DLL_HANDLES`,
   now set in `src/game.c` for that reason. (The runtime's backtrace scan didn't reach past `__scrt_fastfail`'s
   0x320-byte CONTEXT record on the stack; lldb on `cpu_int`, reading the guest stack at `GUEST_BASE + ebp + 4`,
   found the caller.)
4. **The game's own code runs**: Steam initializes (Steam Cloud detected) and "Main Game Thread" starts. It stopped at
   the game's imports the runtime lacked. A comparison of every import against the runtime's real shims found 380:
   171 CRT (about 110 of them MSVCP140's iostream and locale classes), 65 FMOD Ex, 52 user32, 19 kernel32, 17 Bink,
   16 crypt32, 11 gdi32, and a few others.
   - **MSVCP140 is now translated as a module**: Wine's `msvcp140.dll` (LGPL, from the Wine toolchain already in
     `build/toolchains/wine`), at `0x6c000000` (its own base is inside the game's image). That follows the
     framework's MSVCP90 pattern for BLR Classic and swaps about 110 hand-written C++ methods for about 55 C-level
     imports. It translated cleanly: 1,546 functions, 1,483 exports, nothing unsupported.
   - Runtime batch 4: kernel32 (SRW locks and condition variables on one guest word each, `InitOnceExecuteOnce`,
     `CreateEventExW`, `WaitForSingleObjectEx`, the `Ex` file and locale functions...), user32 (registered messages,
     `EnumDisplayMonitors`, `GetKeyNameTextW`, `MoveWindow`; raw input fails, so the game falls back to messages or
     DirectInput), the CRT C functions (time, stdio, multibyte, math, `__std_exception_*`), advapi32 hashing and
     random bytes on CommonCrypto, UUIDs, AMD AGS (initializing fails: not an AMD driver), and correct-signature
     failing stand-ins for crypt32, D3DKMT and the WSA event functions. FMOD and Bink are still missing; the plan
     is still to translate the game's own DLLs.
5. Wine's msvcp140 writes the name of each `_Lockit` section into its `DebugInfo`. The runtime sets `DebugInfo` to -1
   (Windows 8+), so the write landed at `0x17`. **New opt-in flag `RT_F2_CS_DEBUG_INFO`** gives each section a
   zeroed debug block, as Windows 7 and Wine do; BioShock sets it, and no other game's behavior changes.
6. **DXMT creates the D3D11 device through the bridge.** Its log: `Maximum supported feature level:
   D3D_FEATURE_LEVEL_11_1`. Then `dispatch_data_create` crashed on `0x6a883040`, a guest address with no guest base:
   DXMT's built-in Metal library, embedded in `d3d11.dll`, passed to `newLibrary` as a plain `uint64_t`. My
   earlier check only covered the parameter structs. Five places on the 32-bit side pass guest memory as an integer
   (`MTLDevice::newLibrary`, `MakeDispatchData(void *)`, `NSString_getCString`, `MTLLibrary_newFunction`,
   `MTLCommandBuffer_renderCommandEncoder`); patch 0002 now widens them with `WMTAccessiblePointer`. The Windows
   event handle passed the same way (`MTLSharedEvent_setWin32EventAtValue`) is left as it is.
7. The game throws a C++ exception during startup, so the game is now translated with `CXX_EH = 1` and sets
   `RT_F_CXX_EH`. With `RT_TRACE_EH=1` the exception showed the next problem: `Can't find
   'ini:Engine.Engine.GameEngine' in configuration file`.
8. On first run the game writes `Bioshock.ini` (from `Default.ini`) into `Documents\BioshockHD\Bioshock`. It makes
   that folder one level at a time from `C:\Users`, and `C:\Users\Player` mapped to `/Users/Player` (permission
   denied), so it gave up. **New opt-in flag `RT_F2_FOLDERS_ABOVE_EXIST`**: `CreateDirectoryA/W` on a folder above
   the save or game folder fails with `ERROR_ALREADY_EXISTS`, as the CRT's `_wmkdir` already did. (Also new:
   `RT_TRACE_FILES` logs `CreateDirectory`.)
9. **FMOD Ex and Bink 2 are translated as modules** from the game's own folder (`fmodex.dll` at `0x6d000000`: 5,973
   functions; `bink2w32.dll` at `0x6d400000`: 609), with the waveOut, waveIn and ACM functions they import
   reporting no devices, so FMOD picks DirectSound. Audio now initializes (`[dsound]` buffers are created).
10. The game creates its 1920x1080 viewport window and calls `CreateSwapChain`. DXMT refused it as cross-process:
    `GetProcessId(GetCurrentProcess())` returned a fixed 1000 while the window's owner was `GetCurrentProcessId`'s
    `0x10`. **New opt-in flag `RT_F2_OWN_PROCESS_ID`** makes them agree.
11. The swap chain is created. The next stop: the game compiles a few HLSL shaders from source at startup
    (`D3DCompile`, `vs_4_0`), and the runtime's stub fails, which the game doesn't handle. **Wine's
    `d3dcompiler_43.dll` is now translated as a module**, with the `wined3d.dll` it takes vkd3d-shader from (there's
    no native vkd3d build here). For the hitch goal, these compiles are a candidate for a build-time cache keyed by
    the source's hash.
12. Wine 8's vkd3d-shader is 1.9, and it rejected the game's first shader: `Method 'Sample' is not defined on type
    'Texture2D<float4>'`. The source holds a vertex and a pixel shader, and 1.9 checks the pixel shader's `Sample`
    while compiling `VSMain` as `vs_4_0`. vkd3d 1.19 (WineHQ's current release, built natively in
    `build/vkd3d-build`; it needs Homebrew's bison 3) compiles all six of the game's built-in entry points
    (`VSMain`/`PSMain`, `...ColorFill`, `...BitmapFill`). **wined3d.dll is no longer translated**: the seven
    `vkd3d_shader_*` functions Wine's d3dcompiler imports from it now run on the native library
    (`framework/win32/runtime/vkd3d32.c`, opt-in with `HLSL_COMPILER = vkd3d`), converting the structures between
    the 32-bit and 64-bit layouts, include callbacks included. The game's other shaders come precompiled from
    `ShaderCache.pcs11`; it reflects them with `D3DReflect` (Wine's, translated).
    Also new: `--table-memory-bounds` (translator, opt-in): GCC hoists a switch's bound check above the prologue
    and compares memory, which the jump-table search didn't follow, leaving three cases of a vkd3d function as
    unknown jump targets. And `RT_GUEST_WINEDEBUG` hands `WINEDEBUG` to the Wine modules' debug channels.
13. DXMT's 32-bit `WMTMemoryPointer::set(NULL)` still wrote the high half, so the Mac side saw `0x10000000000`
    and Metal asserted (`storageModePrivate incompatible with ...WithBytes`). Patch 0002 now keeps NULL as NULL.
14. Bink 2's decoder takes its SSE3/SSSE3 path. The translator now handles `addsubps`, `addsubpd`, `pmaddubsw`, and
    the SSE4.1 `pmaxud`, `pmaxuw` and `pmovzxbd` the game's exe contains (fixed templates in `sse_packed.py`).
15. The game asked for `SteamUser020`, which has no slot table, and the runtime's version fallback picked
    `SteamUserStats013` (a prefix match), so `GetSteamID` ran the wrong method. The family match now needs the rest
    of the version to be digits; `SteamUser020` uses `SteamUser023`'s table (the same slots for every 020 method,
    except that 023's `GetAuthSessionTicket` takes one more argument). This changes what any game asking for an
    untabled `SteamUser` version gets: before, it was the wrong interface.
16. **The game no longer crashes**: after 40 seconds it is still running, with Bink, the renderer and its job
    threads alive. A thread dump (`RT_SHOT_DIR`/`threads.req`) shows DXMT's present thread waiting in
    `-[CAMetalLayer nextDrawable]`, with the Mac's screen locked at the time; that is expected without a live
    display. Next: a run with the screen unlocked, to see whether it renders (`RT_SHOT_AT` also needs Screen
    Recording permission for the app).
17. **No Wine d3dcompiler**: the framework answers `D3DCompile`, `D3DPreprocess` and `D3DReflect` itself
    (`win32/runtime/d3dcompiler32.c`, `HLSL_COMPILER = vkd3d`), on native vkd3d-shader. Reflection reads the
    shader's RDEF chunk and gets the signatures from vkd3d, with d3dcompiler_43's (June 2010) structure layouts; the
    STAT instruction counts are left 0, and methods the game doesn't call log once if one ever is. The game's six
    built-in shaders are compiled when the app is built (`hlsl_precompile.txt`, made with `RT_HLSL_RECORD`;
    `tools/hlsl_precompile.c` reads each source from `orig.exe`) into `Resources/hlsl_cache.bin`, so nothing compiles
    while the game runs (`RT_HLSL_TRACE=1` shows "compiled at build time"). Wine's `msvcp140.dll` is the only Wine
    code left. A 30-second run: no crash, 17 reflections, no unimplemented method called. `win32.mk` now links only
    the modules `MODULES` names (a dropped module's `modgen/` folder used to be linked as dead code).
18. **The setup is make targets now**: `make vkd3d` (framework `win32/vkd3d.mk`: downloads vkd3d 1.19, checks
    its SHA-256, builds only libvkd3d-shader with Homebrew's Bison, stages it with its licence and a
    THIRD_PARTY.txt), `make dxmt-win32` (framework `dxmt/dxmt-win32.mk`: the Wine toolchain, the patches, the cross
    build) and the project's `make modules` (builds `dxmt-win32`, links the six DLLs into `MODULE_DIR`).
    `make package` builds vkd3d itself. Each was tested in an empty build folder: vkd3d in 15 s, DXMT's 104 steps
    in 20 s (DLLs identical to the hand-built ones apart from their PE timestamps). The Wine
    toolchain's SHA-256 was pinned afterwards (the download matched the unpacked toolchain file for file).

### The steps for the chosen design (replacing steps 1–3 below)
1. **Build DXMT's 32-bit Windows DLLs** (framework, `dxmt/dxmt.mk`): a `dxmt-win32` target with
   `build-win32.txt`, staging `d3d11.dll`, `dxgi.dll`, `d3d10core.dll` and `winemetal.dll` (the PE side).
2. **Translate them with the game** (`MODULES`): the win32 target already translates DLLs a game ships. Here they
   come from the DXMT build, not the game folder. The Wine-specific imports they make (`ntdll`'s unix-call
   dispatcher and whatever else the PE side uses from Wine) need runtime entries.
3. **The `winemetal` bridge** (framework, `win32/runtime/winemetal32.c`, opt-in `D3D11_BACKEND = dxmt`): built.
   The unix-call dispatcher takes a call number and a guest parameter block and calls the matching native function
   in `winemetal.dylib`'s 32-bit table. With DXMT patch 0002, no field needs converting (see "The bridge" above).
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
