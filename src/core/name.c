/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/name.h"
#include "core/os.h"

#include <stdio.h>
#include <string.h>

#define FAIL(...) return snprintf(err, errn, __VA_ARGS__), -1
#define PART 81 /* so that a long title leaves room for the date */
#define NO_GAME "Trophy Clip"
#define LINGER 30 /* seconds; a clip of the desktop after a game should not be called after it */

static const struct
{
    const char *token, *time;
} tokens[] = {
    { "date", "%Y-%m-%d" },
    { "time", "%H-%M-%S" },
    { "year", "%Y" },
    { "month", "%m" },
    { "day", "%d" },
    { "hour", "%H" },
    { "minute", "%M" },
    { "second", "%S" },
    { "app", NULL },
    { "title", NULL },
};
#define N_TOKENS (int)(sizeof tokens / sizeof *tokens)

/* The token at s, which points at a brace, or -1. */
static int token_at(const char *s, size_t *len)
{
    size_t n = strcspn(s, "}");
    for (int i = 0; s[n] && i < N_TOKENS; i++)
        if (strlen(tokens[i].token) == n - 1 && !strncmp(s + 1, tokens[i].token, n - 1))
        {
            *len = n + 1;
            return i;
        }
    return -1;
}

int cb_name_check(const char *pattern, char *err, size_t errn)
{
    size_t len;
    if (!*pattern)
        FAIL("the file name is empty");
    for (const char *s = pattern; *s; s++)
    {
        if (*s == '/' || *s == '\\')
            FAIL("a file name cannot contain %c", *s);
        if (*s != '{')
            continue;
        if (token_at(s, &len) < 0)
            FAIL("'%.*s' is not one of {date} {time} {year} {month} {day} {hour} {minute} "
                 "{second} {app} {title}",
                 (int)strcspn(s, "}") + 1, s);
        s += len - 1;
    }
    return 0;
}

bool cb_name_wants_focus(const char *pattern)
{
    return strstr(pattern, "{app}") || strstr(pattern, "{title}");
}

/* Bytes of the character at s, or 0 if it is not valid UTF-8. */
static int utf8(const char *text)
{
    const unsigned char *s = (const unsigned char *)text;
    int n = *s < 0x80 ? 1 : *s >= 0xc2 && *s < 0xe0 ? 2
                      : *s >= 0xe0 && *s < 0xf0     ? 3
                      : *s >= 0xf0 && *s < 0xf5     ? 4
                                                    : 0;
    for (int i = 1; i < n; i++)
        if ((s[i] & 0xc0) != 0x80)
            return 0;
    if ((*s == 0xe0 && s[1] < 0xa0) || (*s == 0xed && s[1] > 0x9f) || /* also surrogates */
        (*s == 0xf0 && s[1] < 0x90) || (*s == 0xf4 && s[1] > 0x8f))
        return 0;
    return n;
}

void cb_name_clean(const char *text, char *out, size_t n)
{
    static const char *const devices[] = { "CON", "PRN", "AUX", "NUL", "COM", "LPT" };
    size_t k = 0;
    while (*text)
    {
        int len = utf8(text);
        /* What Windows forbids; clips travel. A run of it becomes one space. */
        if (!len || (unsigned char)*text < 0x20 || *text == 0x7f || strchr("<>:\"/\\|?* ", *text))
        {
            if (k && out[k - 1] != ' ' && k + 1 < n)
                out[k++] = ' ';
            text += len ? len : 1;
            continue;
        }
        if (k + len >= n)
            break;
        if (k || *text != '.')
        { /* or it would be hidden, or a folder above */
            memcpy(out + k, text, len);
            k += len;
        }
        text += len;
    }
    while (k && (out[k - 1] == ' ' || out[k - 1] == '.'))
        k--;
    out[k] = 0;
    /* Windows keeps these for devices, whatever follows a dot. */
    size_t stem = strcspn(out, ".");
    for (int i = 0; i < 6; i++)
        if (!strncasecmp(out, devices[i], 3) &&
            (i < 4 ? stem == 3 : stem == 4 && out[3] >= '0' && out[3] <= '9') && k + 1 < n)
        {
            memmove(out + 1, out, k + 1);
            out[0] = '_';
            break;
        }
}

void cb_name_expand(const char *pattern, const struct tm *t, const cb_focus *f, char *out, size_t n)
{
    char all[1024], part[PART];
    size_t k = 0, len;
    for (const char *s = pattern; *s && k + sizeof part < sizeof all;)
    {
        int i = *s == '{' ? token_at(s, &len) : -1;
        if (i < 0)
        {
            all[k++] = *s++;
            continue;
        }
        s += len;
        if (tokens[i].time)
        {
            strftime(part, sizeof part, tokens[i].time, t);
        }
        else
        {
            cb_name_clean(!strcmp(tokens[i].token, "app") ? f->app : f->game, part, sizeof part);
            if (!*part)
                strcpy(part, NO_GAME);
        }
        len = strlen(part);
        memcpy(all + k, part, len);
        k += len;
    }
    all[k] = 0;
    cb_name_clean(all, out, n);
    if (!*out)
        snprintf(out, n, NO_GAME);
}

static void without_exe(char *out, size_t n, const char *name)
{
    snprintf(out, n, "%s", name);
    size_t k = strlen(out);
    if (k > 4 && !strcasecmp(out + k - 4, ".exe"))
        out[k - 4] = 0;
}

/* The pool overrules this. */
bool cb_name_no_game(const char *program)
{
    char app[CB_APP_NAME];
    without_exe(app, sizeof app, program ? program : "");
    /* clang-format off */
    static const char *const others[] = {
        "firefox", "chrome", "chromium", "brave", "msedge", "opera", "vivaldi", "librewolf",
        "waterfox", "zen", "floorp", "thorium", "helium", "epiphany", "falkon", "konqueror",
        "qutebrowser", "iexplore", "vlc", "mpv", "mpvnet", "mplayer", "smplayer", "celluloid",
        "haruna", "totem", "showtime", "kodi", "plex", "jellyfin", "stremio", "mpc-hc", "mpc-be",
        "potplayer", "wmplayer", "discord", "vesktop", "slack", "teams", "ms-teams", "zoom",
        "telegram-desktop", "spotify", "obs", "gwenview", "eog", "loupe", "okular", "evince",
        "soffice", "powerpnt", "winword", "excel", "acrobat", "code", "codium", "konsole",
        "kitty", "alacritty", "foot", "ghostty", "wezterm-gui", "gnome-terminal-server",
        "windowsterminal", "explorer", "plasmashell", "gnome-shell", "lockapp", "searchhost",
        "applicationframehost", "mstsc", "virt-manager", "steam", "steamwebhelper", "krita",
        "gimp", "blender", "photoshop", "video.ui", "microsoft.media.player", "vencorddesktop", "webcord",
        "legcord", "discordcanary", "discordptb", "webrtc voiceengine", "mumble", "teamspeak", "teamspeak3",
        "ts3client_win64", "ts3client_linux_amd64", "ts3client_linux", "signal", "element", "skype", "whatsapp",
        "tidal", "tidal-hifi", "deezer", "itunes", "applemusic", "foobar2000", "musicbee", "aimp", "winamp",
        "audacious", "rhythmbox", "elisa", "strawberry", "amberol", "youtube music", "cider", "svchost",
        "spectacle", "flameshot", "ksnip", "gnome-screenshot", "snippingtool", "screenclippinghost", "screensketch",
        "sharex", "greenshot", "lightshot",
    };
    /* clang-format on */
    for (size_t i = 0; i < sizeof others / sizeof *others; i++)
    {
        size_t k = strlen(others[i]);
        /* also "firefox-bin", "obs64", "mpc-hc64", "gimp-3.0" */
        if (!strncasecmp(app, others[i], k) &&
            (!app[k] || !strcasecmp(app + k, "64") || !strcasecmp(app + k, "-bin") ||
             (app[k] == '-' && app[k + 1] >= '0' && app[k + 1] <= '9')))
            return true;
    }
    return false;
}

/* Takes off what changes from one time to the next: "Team Fortress 2 - Direct3D 9
 * - 64 Bit", "Minecraft 1.21.4 - Singleplayer". */
static void steady_title(char *t)
{
    /* clang-format off */
    static const char *const tails[] = {
        " - Direct3D", " - DirectX", " - D3D", " - DX1", " - OpenGL", " - Vulkan", " - 64 Bit",
        " - 64-bit", " - 32 Bit", " - 32-bit", " (64-bit", " (32-bit", " (Direct3D", " (DirectX",
        " (D3D", " (DX1", " (OpenGL", " (Vulkan",
    };
    /* clang-format on */
    for (size_t i = 0; i < sizeof tails / sizeof *tails; i++)
    {
        char *end = (char *)cb_strcasestr(t, tails[i]);
        if (end && end > t)
            *end = 0;
    }
    if (!strncmp(t, "Minecraft", 9) && (t[9] == '*' || (t[9] == ' ' && t[10] >= '0' && t[10] <= '9')))
        t[9] = 0;
    /* A version, and what follows it: "v1.2", "1.2.3", "CLIENT 1.31.RETAIL.239135 241448"; but
     * "Counter-Strike 1.6" is a name. */
    for (char *w = t; (w = strchr(w, ' ')); w++)
    {
        const bool marked = w[1] == 'v' || w[1] == 'V';
        const char *s = w + 1 + marked;
        int dots = 0;
        if (w == t || *s < '0' || *s > '9')
            continue;
        for (; *s && *s != ' '; s++)
            dots += *s == '.';
        if (dots < (marked ? 1 : 2))
            continue;
        *w = 0;
        char *last = strrchr(t, ' ');
        if (last && last > t && (!strcasecmp(last, " client") || !strcasecmp(last, " version")))
            *last = 0;
        return;
    }
}

void cb_focus_set(cb_focus *f, const cb_pool *games, const char *const *names, int n,
                  const char *title, bool fullscreen)
{
    bool game = false;
    memset(f, 0, sizeof *f);
    for (int i = 0; i < n; i++)
    {
        if (!*f->app)
            without_exe(f->app, sizeof f->app, names[i]);
        game |= cb_pool_has(games, names[i]);
    }
    if (!game && !(fullscreen && *f->app && !cb_name_no_game(f->app)))
    {
        f->app[0] = 0;
        return;
    }
    char whole[512];
    snprintf(whole, sizeof whole, "%s", title);
    steady_title(whole);
    cb_name_clean(whole, f->game, sizeof f->game);
    if (!*f->game)
        cb_name_clean(f->app, f->game, sizeof f->game);
}

void cb_focus_tell(cb_focus *told, const cb_focus *f)
{
    if (!strcmp(told->app, f->app) && !*told->game == !*f->game)
        return;
    /* Not the title: what fills the screen may be a film. */
    if (*f->game)
        LOGN("in front now: a game, %s", f->app);
    else
        LOGN("in front now: no game any more");
    *told = *f;
}

bool cb_focus_linger(cb_focus *f, const cb_focus *last, int64_t ago, int seconds)
{
    if (*f->game || !*last->game || ago > LINGER * CB_NS || ago >= seconds * CB_NS)
        return false;
    *f = *last;
    return true;
}
