// BioShock Legacy on Recomp-Framework's win32 target: the game's settings and main() (see framework/win32/runtime/rt32.h).
//
// usage: BioShockLegacy [game folder | BioshockHD.exe] [--image orig.exe]
//   game folder: the folder with BioshockHD.exe (or BioshockHD.exe in it, as Steam passes it through NightSight Recomp). Default:
//                BIOSHOCKLEGACY_GAME_DIR, else the project's copy of the Windows game (game-windows/BioShock
//                Remastered/Build/Final, when this binary was built in the project), else the Steam library's
//                steamapps/common/BioShock Remastered
//   --image:     the executable to load; by default orig.exe in the app's Resources or next to this binary
#include "rt32.h"
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <mach-o/dyld.h>
#include <unistd.h>

void rt_init(const char *image_path);
void rt_run(void);
extern char rt_cmdline[1024];

// ---- Space skips a cutscene ----
// The game has no skip for its movies. It plays one by calling bink2w32's BinkNextFrame and BinkDoFrame until the
// frame number reaches the frame count (the Bink struct's dwords at +0xc and +8; 0x10f17098), then ends it. The
// exe's BinkOpen and BinkNextFrame imports go through the functions below: when space goes down during a cutscene,
// BinkGoto takes the movie to its last frame and the game ends it as if it had played through. Only the movies the
// game plays once, full screen, are cutscenes: the backgrounds of menus and screens (where space selects) are not.
uint32_t rt_host_fn(gfn function, const char *name);   // rt32.c
const RtModule *rt_module_find(const char *name);
uint32_t rt_module_export(const RtModule *m, const char *name, uint32_t ord);
extern uint8_t rt_keys[256];   // user32.c: keys down, by virtual-key code
enum { IAT_BINK_OPEN = 0x117d2d0c, IAT_BINK_NEXT_FRAME = 0x117d2d10, VK_SPACE = 0x20, CUTSCENES_MAX = 16 };
static uint32_t bink_open, bink_next_frame, bink_goto;   // the bink2w32 functions
static uint32_t cutscenes[CUTSCENES_MAX];                 // Bink handles of the cutscenes open
static int space_was_down;

static int is_cutscene(const char *path) {
    static const char *prefixes[] = {"Intro_", "2KG_logo", "PlaneSequence", "WouldYouKindly", "Harvest",
                                     "SavedGatherers", 0};
    const char *name = strrchr(path, '\\');
    name = name ? name + 1 : path;
    for (int i = 0; prefixes[i]; i++)
        if (!strncasecmp(name, prefixes[i], strlen(prefixes[i])))
            return 1;
    return 0;
}
static void remember(uint32_t bink, int cutscene) {   // a handle may be reused by a later movie
    for (int i = 0; i < CUTSCENES_MAX; i++)
        if (cutscenes[i] == bink)
            cutscenes[i] = 0;
    for (int i = 0; cutscene && i < CUTSCENES_MAX; i++)
        if (!cutscenes[i]) {
            cutscenes[i] = bink;
            break;
        }
}
static int cutscene_open(uint32_t bink) {
    for (int i = 0; bink && i < CUTSCENES_MAX; i++)
        if (cutscenes[i] == bink)
            return 1;
    return 0;
}
// HBINK __stdcall BinkOpen(const char *name, uint32_t flags)
static void skippable_bink_open(CPU *c) {
    uint32_t args[2] = {ARG(0), ARG(1)};
    uint32_t bink = guest_call(c, bink_open, 2, args);
    if (bink)
        remember(bink, args[0] && is_cutscene(STR(0)));
    c->eax = bink;
    c->esp += 8;
}
// void __stdcall BinkNextFrame(HBINK bink)
static void skippable_bink_next_frame(CPU *c) {
    uint32_t bink = ARG(0);
    int down = rt_keys[VK_SPACE] != 0, pressed = down && !space_was_down;
    space_was_down = down;
    if (pressed && cutscene_open(bink)) {
        uint32_t args[3] = {bink, rd32(bink + 8), 0};   // BinkGoto(bink, last frame, 0)
        guest_call(c, bink_goto, 3, args);
    } else {
        uint32_t args[1] = {bink};
        guest_call(c, bink_next_frame, 1, args);
    }
    c->esp += 4;
}
static void hook_movies(void) {
    const RtModule *bink = rt_module_find("bink2w32.dll");
    bink_goto = bink ? rt_module_export(bink, "_BinkGoto@12", 0) : 0;
    bink_open = rd32(IAT_BINK_OPEN);
    bink_next_frame = rd32(IAT_BINK_NEXT_FRAME);
    if (!bink_goto || !bink_open || !bink_next_frame) {
        rt_log("[game] no movie skipping: bink2w32's BinkGoto, BinkOpen or BinkNextFrame not found");
        return;
    }
    wr32(IAT_BINK_OPEN, rt_host_fn(skippable_bink_open, "BinkOpen (cutscene skipping)"));
    wr32(IAT_BINK_NEXT_FRAME, rt_host_fn(skippable_bink_next_frame, "BinkNextFrame (cutscene skipping)"));
}

static int is_file(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static int is_game_dir(const char *dir) {
    char exe[1200];
    snprintf(exe, sizeof exe, "%s/%s", dir, "BioshockHD.exe");
    return is_file(exe);
}

// A game folder from the command line: the folder itself, or the game's exe in it
static void take_game_dir_argument(const char *argument) {
    char dir[1024];
    snprintf(dir, sizeof dir, "%s", argument);
    size_t length = strlen(dir);
    if (length > 4 && !strcasecmp(dir + length - 4, ".exe")) {
        char *slash = strrchr(dir, '/');
        if (slash)
            *slash = 0;
    }
    if (is_game_dir(dir))
        snprintf(rt_game_dir, sizeof rt_game_dir, "%s", dir);
}

// The project's copy of the Windows game, kept because Steam's folder may hold the Mac version: game-windows/ in the
// project, found from this binary (build/BioShockLegacy, or build/BioShockLegacy.app/Contents/MacOS/BioShockLegacy)
static void find_project_copy(void) {
    char binary[1024];
    uint32_t size = sizeof binary;
    if (_NSGetExecutablePath(binary, &size))
        return;
    char *slash = strrchr(binary, '/');
    if (!slash)
        return;
    *slash = 0;   // the binary's folder
    const char *up[] = { "..", "../../../.." };   // from build/, or from the app's Contents/MacOS
    for (int k = 0; k < 2 && !rt_game_dir[0]; k++) {
        char dir[1200];
        snprintf(dir, sizeof dir, "%s/%s/game-windows/BioShock Remastered/Build/Final", binary, up[k]);
        if (is_game_dir(dir))
            snprintf(rt_game_dir, sizeof rt_game_dir, "%s", dir);
    }
}

// ---- Faster texture streaming ----
// The game streams textures like the consoles it came from: its streaming manager asks for the 5 best textures, then
// sleeps 100 ms, and its file thread sleeps 100 ms whenever its queue is empty (patches.txt). A Mac's SSD and memory
// do far more: more textures a pass and short sleeps make a view sharpen much sooner. BIOSHOCK_STREAMING=original
// restores the game's own numbers, to compare.
uint32_t streaming_textures_per_pass = 32;
uint32_t streaming_manager_sleep_ms = 16;
uint32_t streaming_file_idle_sleep_ms = 2;
static void choose_streaming(void) {
    const char *choice = getenv("BIOSHOCK_STREAMING");
    if (!choice || strcmp(choice, "original"))
        return;
    streaming_textures_per_pass = 5;
    streaming_manager_sleep_ms = 100;
    streaming_file_idle_sleep_ms = 100;
}

static void find_game_dir(const char *home) {
    const char *from_environment = getenv("BIOSHOCKLEGACY_GAME_DIR");
    if (!rt_game_dir[0] && from_environment)
        snprintf(rt_game_dir, sizeof rt_game_dir, "%s", from_environment);
    if (!rt_game_dir[0])
        find_project_copy();
    if (!rt_game_dir[0])
        snprintf(rt_game_dir, sizeof rt_game_dir, "%s/Library/Application Support/Steam/steamapps/common/%s", home,
                 "BioShock Remastered");
}

int main(int argc, char **argv) {
    const char *home = getenv("HOME");
    const char *image = NULL;
    rt_verbose = getenv("RT_VERBOSE") != NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--image") && i + 1 < argc)
            image = argv[++i];
        else if (argv[i][0] != '-' && !rt_game_dir[0])
            take_game_dir_argument(argv[i]);
    }
    rt_log_to_file("BioShockLegacy-recomp");   // started from Finder or Steam: ~/Library/Logs/BioShockLegacy-recomp.log
    find_game_dir(home);
    if (!is_game_dir(rt_game_dir)) {
        fprintf(stderr, "BioShockLegacy: BioshockHD.exe was not found in %s (pass the game's folder)\n", rt_game_dir);
        return 1;
    }

    // an --image relative to where we were started (we change to the game folder below)
    char absolute_image[1200];
    if (image && image[0] != '/') {
        char cwd[1024];
        getcwd(cwd, sizeof cwd);
        snprintf(absolute_image, sizeof absolute_image, "%s/%s", cwd, image);
        image = absolute_image;
    }

    snprintf(rt_data_dir, sizeof rt_data_dir, "%s/Library/Application Support/bioshock-legacy-recomp", home);
    mkdir(rt_data_dir, 0755);
    rt_game = (RtGame32){
        .name = "BioShock Legacy",
        .exe = "BioshockHD.exe",
        .win_dir = "C:\\Games\\BioShockLegacy",
        .docs_dir = "C:\\Users\\Player\\Documents",
        .image = "orig.exe",
        .steam_app_id = 409710,
        // RT_F_SYSTEM_DLL_HANDLES: the CRT's thread-safe statics setup fast-fails unless GetModuleHandleW(L"kernel32.dll")
        // gives a handle; RT_F_CXX_EH: it throws C++ exceptions during startup (CXX_EH = 1 in the Makefile)
        // RT_F_NO_DEACTIVATE: the game pauses (movies, menus, play) whenever it is told it lost focus, and a launch
        // that leaves another app in front froze it on the first intro; on the Mac it keeps running in the background;
        // RT_F_MOUSE_GRAB: it hides the cursor and draws its own (ClipCursor keeps the real one in its window on
        // Windows): the hidden cursor stays put, so the mouse can't wander onto another display
        .features = RT_F_SYSTEM_DLL_HANDLES | RT_F_CXX_EH | RT_F_NO_DEACTIVATE | RT_F_MOUSE_GRAB,
        // RT_F2_CS_DEBUG_INFO: Wine's msvcp140 (translated with the game) writes the names of its _Lockit sections
        // into their DebugInfo; RT_F2_FOLDERS_ABOVE_EXIST: it makes Documents\BioshockHD\Bioshock one folder at a
        // time from C:\Users, and stops at the first that fails for a reason other than already existing;
        // RT_F2_OWN_PROCESS_ID: DXMT's CreateSwapChain refuses a window it thinks another process owns;
        // RT_F2_NO_FOLDER_OPEN: an intro movie with no localized version opens its folder, and only falls back to the
        // plain movie when that fails; RT_F2_HIDDEN_WINDOWS: its two Unreal log windows are never shown on Windows,
        // and on the Mac they took the focus from the game (which then pauses) when it went fullscreen;
        // RT_F2_DSOUND_ENUMERATE: FMOD (all the game's sound but the movies') finds no DirectSound device without it;
        // RT_F2_SYSTEM_DLL_FILES: FMOD takes a missing d3d9.dll for DirectX 8 and then fails to start with the
        // game's surround speaker setting; RT_F2_DXMT_FULLSCREEN: its fullscreen setting gives a macOS fullscreen
        // window, not a window the size of the screen
        .features2 = RT_F2_CS_DEBUG_INFO | RT_F2_FOLDERS_ABOVE_EXIST | RT_F2_OWN_PROCESS_ID | RT_F2_NO_FOLDER_OPEN |
                     RT_F2_HIDDEN_WINDOWS | RT_F2_DSOUND_ENUMERATE | RT_F2_SYSTEM_DLL_FILES |
                     RT_F2_DXMT_FULLSCREEN,
    };
    snprintf(rt_cmdline, sizeof rt_cmdline, "\"%s\\%s\"", rt_game.win_dir, rt_game.exe);
    if (chdir(rt_game_dir)) {
        perror("chdir");
        return 1;
    }
    rt_init(image);
    hook_movies();
    choose_streaming();
    rt_run();
    return 0;
}
