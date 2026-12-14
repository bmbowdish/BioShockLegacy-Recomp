// BioShock Legacy on Recomp-Framework's win32 target: the game's settings and main() (see framework/win32/runtime/rt32.h).
//
// usage: BioShockLegacy [game folder | BioshockHD.exe] [--image orig.exe]
//   game folder: the folder with BioshockHD.exe (or BioshockHD.exe in it, as Steam passes it through NightSight Recomp). Default:
//                BIOSHOCKLEGACY_GAME_DIR, else the project's copy of the Windows game (game-windows/BioShock
//                Remastered/Build/Final, when this binary was built in the project), else the Steam library's
//                steamapps/common/BioShock Remastered
//   --image:     the executable to load; by default orig.exe in the app's Resources or next to this binary
#include "rt32.h"
#include <strings.h>
#include <sys/stat.h>
#include <mach-o/dyld.h>
#include <unistd.h>

void rt_init(const char *image_path);
void rt_run(void);
extern char rt_cmdline[1024];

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
        .features = RT_F_SYSTEM_DLL_HANDLES | RT_F_CXX_EH,
        // RT_F2_CS_DEBUG_INFO: Wine's msvcp140 (translated with the game) writes the names of its _Lockit sections
        // into their DebugInfo; RT_F2_FOLDERS_ABOVE_EXIST: it makes Documents\BioshockHD\Bioshock one folder at a
        // time from C:\Users, and stops at the first that fails for a reason other than already existing;
        // RT_F2_OWN_PROCESS_ID: DXMT's CreateSwapChain refuses a window it thinks another process owns;
        // RT_F2_NO_FOLDER_OPEN: an intro movie with no localized version opens its folder, and only falls back to the
        // plain movie when that fails
        .features2 = RT_F2_CS_DEBUG_INFO | RT_F2_FOLDERS_ABOVE_EXIST | RT_F2_OWN_PROCESS_ID | RT_F2_NO_FOLDER_OPEN,
    };
    snprintf(rt_cmdline, sizeof rt_cmdline, "\"%s\\%s\"", rt_game.win_dir, rt_game.exe);
    if (chdir(rt_game_dir)) {
        perror("chdir");
        return 1;
    }
    rt_init(image);
    rt_run();
    return 0;
}
