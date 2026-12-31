// This read-only probe runs outside the Qt event loop. Exit codes are the
// observed overlay state. Missing or unfamiliar SteamOS telemetry is Unknown.
#include <xcb/res.h>
#include <xcb/xcb.h>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <string_view>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

enum State { Off, On, Unknown };
using Connection = std::unique_ptr<xcb_connection_t, decltype(&xcb_disconnect)>;

static uint32_t number(const char* value)
{
    if (!value || !*value || strspn(value, "0123456789") != strlen(value)) return 0;
    const auto n = strtoull(value, nullptr, 10);
    return n <= std::numeric_limits<uint32_t>::max() ? static_cast<uint32_t>(n) : 0;
}

static bool environmentIs(const char* key, const char* value)
{
    const char* actual = getenv(key);
    return actual && strcmp(actual, value) == 0;
}

static std::string property(xcb_connection_t* x, xcb_window_t w, const char* atomName,
                            xcb_atom_t type, uint8_t format, uint32_t maxWords)
{
    const auto atomRequest = xcb_intern_atom(x, true, strlen(atomName), atomName);
    std::unique_ptr<xcb_intern_atom_reply_t, decltype(&free)> atom(
        xcb_intern_atom_reply(x, atomRequest, nullptr), free);
    if (!atom || !atom->atom) return {};
    const auto request = xcb_get_property(x, false, w, atom->atom, type, 0, maxWords);
    std::unique_ptr<xcb_get_property_reply_t, decltype(&free)> reply(
        xcb_get_property_reply(x, request, nullptr), free);
    if (!reply || reply->type != type || reply->format != format || reply->bytes_after) return {};
    return {static_cast<const char*>(xcb_get_property_value(reply.get())),
            static_cast<size_t>(xcb_get_property_value_length(reply.get()))};
}

static uint32_t cardinal(xcb_connection_t* x, xcb_window_t w, const char* name,
                         uint32_t missing = 0)
{
    const auto data = property(x, w, name, XCB_ATOM_CARDINAL, 32, 1);
    uint32_t result;
    if (data.size() != sizeof(result)) return missing;
    memcpy(&result, data.data(), sizeof(result));
    return result;
}

static bool focusDisplayMatches(xcb_connection_t* x, xcb_window_t root, const char* name,
                                std::string_view display)
{
    // Gamescope 3.17 publishes the display string as 32-bit CARDINALs. For
    // single-digit local displays only the first CARDINAL has defined bytes.
    const auto data = property(x, root, name, XCB_ATOM_CARDINAL, 32, 3);
    return data.size() == 12 && data.compare(0, 2, display) == 0 && data[2] == '\0';
}

static bool focused(xcb_connection_t* x, xcb_window_t root, std::string_view display,
                    uint32_t app, xcb_window_t window)
{
    return cardinal(x, root, "GAMESCOPE_FOCUSED_APP") == app &&
           cardinal(x, root, "GAMESCOPE_FOCUSED_APP_GFX") == app &&
           cardinal(x, root, "GAMESCOPE_FOCUSED_WINDOW") == window &&
           focusDisplayMatches(x, root, "GAMESCOPE_FOCUS_DISPLAY", display) &&
           focusDisplayMatches(x, root, "GAMESCOPE_KEYBOARD_FOCUS_DISPLAY", display) &&
           focusDisplayMatches(x, root, "GAMESCOPE_MOUSE_FOCUS_DISPLAY", display);
}

static uint32_t windowOwner(xcb_connection_t* x, xcb_window_t window)
{
    const auto* extension = xcb_get_extension_data(x, &xcb_res_id);
    if (!extension || !extension->present) return 0;
    const xcb_res_client_id_spec_t wanted{window, XCB_RES_CLIENT_ID_MASK_LOCAL_CLIENT_PID};
    const auto request = xcb_res_query_client_ids(x, 1, &wanted);
    std::unique_ptr<xcb_res_query_client_ids_reply_t, decltype(&free)> reply(
        xcb_res_query_client_ids_reply(x, request, nullptr), free);
    if (!reply || reply->num_ids != 1) return 0;
    const auto id = xcb_res_query_client_ids_ids_iterator(reply.get()).data;
    if (id->spec.mask != wanted.mask || xcb_res_client_id_value_value_length(id) != 1) return 0;
    return *xcb_res_client_id_value_value(id);
}

static xcb_window_t findMangoApp(xcb_connection_t* x, xcb_window_t root)
{
    const auto request = xcb_query_tree(x, root);
    std::unique_ptr<xcb_query_tree_reply_t, decltype(&free)> tree(
        xcb_query_tree_reply(x, request, nullptr), free);
    if (!tree || tree->children_len > 128) return XCB_WINDOW_NONE;
    constexpr char mangoClass[] = "mangoapp overlay window\0mangoapp overlay window";
    xcb_window_t mango = XCB_WINDOW_NONE;
    const auto children = xcb_query_tree_children(tree.get());
    for (unsigned i = 0; i < tree->children_len; ++i) {
        const auto w = children[i];
        if (property(x, w, "WM_CLASS", XCB_ATOM_STRING, 8, 16) !=
                std::string_view(mangoClass, sizeof(mangoClass))) continue;
        if (mango != XCB_WINDOW_NONE) return XCB_WINDOW_NONE;
        mango = w;
    }
    if (!mango || cardinal(x, mango, "GAMESCOPE_NO_FOCUS") != 1) return XCB_WINDOW_NONE;

    // The X server supplies the live connection owner, independently of the
    // window's self-reported PID. A matching title alone is insufficient.
    const auto owner = windowOwner(x, mango);
    if (!owner || cardinal(x, mango, "_NET_WM_PID") != owner) return XCB_WINDOW_NONE;

    return mango;
}

static bool mangoStateMatches(xcb_connection_t* x, xcb_window_t mango, State state)
{
    const auto role = cardinal(x, mango, "GAMESCOPE_EXTERNAL_OVERLAY", UINT32_MAX);
    if (role != (state == Off ? 0 : 1)) return false;

    const auto request = xcb_get_window_attributes(x, mango);
    std::unique_ptr<xcb_get_window_attributes_reply_t, decltype(&free)> attrs(
        xcb_get_window_attributes_reply(x, request, nullptr), free);
    // SteamOS can unmap MangoApp entirely when the overlay is off.
    return attrs && (attrs->map_state == XCB_MAP_STATE_VIEWABLE ||
                     (state == Off && attrs->map_state == XCB_MAP_STATE_UNMAPPED));
}

static bool sameFile(const struct stat& a, const struct stat& b)
{
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_size == b.st_size &&
           a.st_nlink == 1 && b.st_nlink == 1 &&
           a.st_mtim.tv_sec == b.st_mtim.tv_sec && a.st_mtim.tv_nsec == b.st_mtim.tv_nsec &&
           a.st_ctim.tv_sec == b.st_ctim.tv_sec && a.st_ctim.tv_nsec == b.st_ctim.tv_nsec;
}

static std::string readConfig(const std::string& path, struct stat& info)
{
    char buffer[4096];
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0) return {};
    struct stat before{}, after{};
    const bool readable = fstat(fd, &before) == 0 && S_ISREG(before.st_mode) &&
                          before.st_uid == getuid() && before.st_size > 0 &&
                          before.st_size < static_cast<off_t>(sizeof(buffer));
    const auto size = readable ? read(fd, buffer, sizeof(buffer)) : -1;
    const bool stable = size == before.st_size && fstat(fd, &after) == 0 &&
                        sameFile(before, after) && !memchr(buffer, '\0', size);
    close(fd);
    if (!stable) return {};
    info = after;
    return {buffer, static_cast<size_t>(size)};
}

static State configState(std::string_view config)
{
    std::string_view visibility, preset;
    bool seenVisibility = false, seenPreset = false;
    while (!config.empty()) {
        const auto end = config.find('\n');
        auto line = config.substr(0, end);
        config.remove_prefix(end == config.npos ? config.size() : end + 1);
        auto trim = [](std::string_view value) -> std::string_view {
            const auto first = value.find_first_not_of(" \t\r");
            if (first == value.npos) return {};
            return value.substr(first, value.find_last_not_of(" \t\r") - first + 1);
        };
        line = trim(line.substr(0, line.find('#')));
        const auto equals = line.find('=');
        const auto key = trim(line.substr(0, equals));
        if (key == "no_display") {
            if (seenVisibility) return Unknown;
            seenVisibility = true;
            visibility = equals == line.npos ? "1" : trim(line.substr(equals + 1));
        } else if (key == "preset") {
            if (seenPreset || equals == line.npos) return Unknown;
            seenPreset = true;
            preset = trim(line.substr(equals + 1));
        }
    }

    if (visibility == "1" && !seenPreset) return Off;
    if ((!seenVisibility || visibility == "0") && preset.size() == 1 &&
            preset[0] >= '1' && preset[0] <= '4') return On;
    return Unknown;
}

static State probe(uint32_t window, uint32_t clientPid)
{
    if (!environmentIs("SteamOS", "1") || !environmentIs("XDG_CURRENT_DESKTOP", "gamescope") ||
        !environmentIs("XDG_SESSION_DESKTOP", "gamescope") ||
        !environmentIs("GAMESCOPE_WAYLAND_DISPLAY", "gamescope-0") ||
        !environmentIs("STEAM_USE_MANGOAPP", "1") ||
        !environmentIs("STEAM_DISABLE_MANGOAPP_ATOM_WORKAROUND", "1")) return Unknown;

    const char* displayEnv = getenv("DISPLAY");
    const char* runtime = getenv("XDG_RUNTIME_DIR");
    const char* inheritedConfig = getenv("MANGOHUD_CONFIGFILE");
    const uint32_t app = number(getenv("SteamAppId"));
    if (!displayEnv || !runtime || !inheritedConfig || !app || app == 769) return Unknown;
    const std::string_view display(displayEnv);
    // The standard Steam Deck shortcut runs on a secondary Gamescope Xwayland
    // server. Anything outside this observed layout is left Unknown.
    if (display.size() != 2 || display[0] != ':' || display[1] < '1' || display[1] > '9') {
        return Unknown;
    }

    const std::string configPath = std::string(runtime) + "/gamescope-stats/mangohud.config";
    std::unique_ptr<char, decltype(&free)> configFile(realpath(configPath.c_str(), nullptr), free);
    if (!configFile || strcmp(configFile.get(), inheritedConfig) != 0) return Unknown;
    struct stat socketInfo{};
    if (stat((std::string(runtime) + "/gamescope-0").c_str(), &socketInfo) != 0 ||
        !S_ISSOCK(socketInfo.st_mode)) return Unknown;

    Connection steam(xcb_connect(":0", nullptr), xcb_disconnect);
    Connection game(xcb_connect(displayEnv, nullptr), xcb_disconnect);
    if (xcb_connection_has_error(steam.get()) || xcb_connection_has_error(game.get())) return Unknown;
    const auto steamRoot = xcb_setup_roots_iterator(xcb_get_setup(steam.get())).data->root;
    const auto gameRoot = xcb_setup_roots_iterator(xcb_get_setup(game.get())).data->root;
    const auto gamescopePid = cardinal(steam.get(), steamRoot, "GAMESCOPE_PID");
    if (!gamescopePid || cardinal(game.get(), gameRoot, "GAMESCOPE_PID") != gamescopePid ||
        cardinal(steam.get(), steamRoot, "GAMESCOPE_XWAYLAND_SERVER_ID", UINT32_MAX) != 0 ||
        cardinal(game.get(), gameRoot, "GAMESCOPE_XWAYLAND_SERVER_ID") == 0 ||
        cardinal(game.get(), window, "_NET_WM_PID") != clientPid ||
        !focused(steam.get(), steamRoot, display, app, window)) return Unknown;

    const auto mango = findMangoApp(steam.get(), steamRoot);
    if (!mango) return Unknown;
    struct stat before{}, after{};
    const auto config = readConfig(configFile.get(), before);
    const auto state = configState(config);
    if (state == Unknown) return Unknown;
    if (!mangoStateMatches(steam.get(), mango, state) ||
        findMangoApp(steam.get(), steamRoot) != mango ||
        readConfig(configFile.get(), after) != config || !sameFile(before, after) ||
        !mangoStateMatches(steam.get(), mango, state) ||
        !focused(steam.get(), steamRoot, display, app, window)) return Unknown;
    return state;
}

int main(int argc, char** argv)
{
    // A wedged X11 server must never leave a background probe hanging around.
    alarm(1);
    if (argc != 3) return Unknown;
    const auto window = number(argv[1]);
    const auto clientPid = number(argv[2]);
    if (!window || !clientPid) return Unknown;

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(225);
    do {
        const auto state = probe(window, clientPid);
        if (state != Unknown) return state;
        usleep(25000);
    } while (std::chrono::steady_clock::now() < deadline);
    return Unknown;
}
