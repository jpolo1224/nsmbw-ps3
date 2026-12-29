// The player's own files, found on a USB drive and copied to the console: the folder Dolphin makes when it extracts the
// disc (sys and files; a whole disc image does not fit on a FAT32 drive), and HD texture packs.
#include "import.h"
#include "ps3_runtime.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <malloc.h>
#include <string>
#include <strings.h>
#include <sys/stat.h>
#include <ppu-lv2.h>
#include <sysutil/msg.h>
#include <sysutil/sysutil.h>
#include <unistd.h>
#include <vector>

extern "C" { int rsx_video_init(void); void rsx_frame_begin(void); void rsx_clear(uint32_t); void rsx_efb_to_display(void); void rsx_frame_end(void); }

namespace {
struct File { std::string path; uint64_t size; };
enum Kind { NONE, GOOD, OTHER };  // OTHER: the game, from another region or revision

bool ends(const std::string& s, const char* with) { const size_t n = strlen(with); return s.size() > n && !strcasecmp(s.c_str() + s.size() - n, with); }
bool isFolder(const std::string& p) { struct stat st; return !stat(p.c_str(), &st) && S_ISDIR(st.st_mode); }
int64_t sizeOf(const std::string& p) { struct stat st; return stat(p.c_str(), &st) || S_ISDIR(st.st_mode) ? -1 : int64_t(st.st_size); }
std::vector<std::string> names(const std::string& dir) {
    std::vector<std::string> out;
    if (DIR* d = opendir(dir.c_str())) { while (dirent* e = readdir(d)) if (e->d_name[0] != '.') out.push_back(e->d_name); closedir(d); }
    std::sort(out.begin(), out.end());
    return out;
}
Kind kind(const std::string& dir) {
    unsigned char b[8];
    FILE* f = fopen((dir + "/sys/boot.bin").c_str(), "rb");
    if (!f) return NONE;
    const bool ok = fread(b, sizeof b, 1, f) == 1; fclose(f);
    if (!ok || memcmp(b, "SMN", 3)) return NONE;
    if (memcmp(b, "SMNE01", 6) || b[7] != 2) return OTHER;
    return sizeOf(dir + "/sys/main.dol") > 0 && isFolder(dir + "/files/Stage") ? GOOD : NONE;
}
// Down to a few folders deep, as Dolphin puts the game into one named DATA and players have their own order
Kind search(const std::string& dir, int depth, int& left, std::string* found, bool* image) {
    Kind best = kind(dir);
    if (best == GOOD) { *found = dir; return GOOD; }
    if (left-- <= 0) return best;
    for (const std::string& n : names(dir)) {
        const std::string p = dir + "/" + n;
        if (ends(n, ".rvz") || ends(n, ".wbfs") || ends(n, ".iso") || ends(n, ".wia") || ends(n, ".ciso")) { *image = true; continue; }
        if (depth <= 0 || left <= 0 || !isFolder(p)) continue;
        const Kind k = search(p, depth - 1, left, found, image);
        if (k == GOOD) return k;
        if (k != NONE) best = k;
    }
    return best;
}
std::vector<std::string> drives() {
    std::vector<std::string> out;
    for (int i = 0; i < 8; i++) { char d[32]; snprintf(d, sizeof d, "/dev_usb%03d", i); if (isFolder(d)) out.push_back(d); }
    return out;
}

// ---- the system's own windows, over a black picture
void event(u64 status, u64, void*) { if (status == SYSUTIL_EXIT_GAME) _exit(0); }
bool screen() {
    static int up = -1;
    if (up < 0) { up = rsx_video_init() == 0; if (up) sysUtilRegisterCallback(SYSUTIL_EVENT_SLOT0, event, nullptr); }
    return up == 1;
}
void show() { rsx_frame_begin(); rsx_clear(0xFF000000u); rsx_efb_to_display(); rsx_frame_end(); sysUtilCheckCallback(); }
void settle() { for (int i = 0; i < 20; i++) show(); }  // a window fades
volatile int s_answer;
void answered(msgButton b, void*) { s_answer = b == MSG_DIALOG_BTN_YES ? 1 : 2; }
bool ask(const char* text, bool question) {
    if (!screen()) return false;
    s_answer = 0;
    show();
    if (msgDialogOpen2(msgType(MSG_DIALOG_NORMAL | (question ? MSG_DIALOG_BTN_TYPE_YESNO : MSG_DIALOG_BTN_TYPE_OK)), text, answered, nullptr, nullptr)) return false;
    while (!s_answer) show();
    settle();
    return s_answer == 1;
}

constexpr uint64_t TICKS = 79800000;
uint64_t ticks() { uint64_t t; __asm__ volatile("mftb %0" : "=r"(t)); return t; }
struct Bar {
    bool open; int at = 0; uint64_t all, done = 0, last = 0;
    Bar(const char* text, uint64_t bytes) : all(bytes ? bytes : 1) {
        open = false; if (!screen()) return;  // the first thing the player sees may be this
        show(); open = !msgDialogOpen2(msgType(MSG_DIALOG_MUTE_ON | MSG_DIALOG_SINGLE_PROGRESSBAR | MSG_DIALOG_DISABLE_CANCEL_ON), text, nullptr, nullptr, nullptr);
    }
    void add(uint64_t n) {
        done += n; const int percent = int(std::min<uint64_t>(done * 100 / all, 100));
        if (open && percent > at) { msgDialogProgressBarInc(MSG_PROGRESSBAR_INDEX0, percent - at); at = percent; }
        if (screen() && ticks() - last > TICKS / 20) { show(); last = ticks(); }  // a picture waits for the screen: not one for each small file
    }
    ~Bar() { if (open) msgDialogAbort(); if (screen()) settle(); }
};
uint64_t room() {
    u64 all = 0, ours = 0;
    lv2syscall3(840, (u64)(uintptr_t)"/dev_hdd0", (u64)(uintptr_t)&all, (u64)(uintptr_t)&ours);
    return p1 ? 0 : ours;
}
bool fits(uint64_t bytes) { return room() >= bytes + (64ull << 20); }
bool tooLittle(uint64_t bytes) {
    char say[160]; snprintf(say, sizeof say, "There is not enough free space on the console. This needs %u MB.", unsigned((bytes >> 20) + 64));
    ask(say, false);
    return false;
}
bool enough(uint64_t bytes) { return fits(bytes) || tooLittle(bytes); }
constexpr size_t PIECE = 1 << 20;
bool copy(const File& from, const std::string& to, char* piece, Bar& bar) {
    FILE *in = fopen(from.path.c_str(), "rb"), *out = fopen(to.c_str(), "wb");
    if (in) setvbuf(in, nullptr, _IONBF, 0);
    if (out) setvbuf(out, nullptr, _IONBF, 0);
    bool ok = in && out;
    for (uint64_t left = from.size; ok && left;) {
        const size_t n = size_t(std::min<uint64_t>(PIECE, left));
        ok = fread(piece, 1, n, in) == n && fwrite(piece, 1, n, out) == n;
        left -= n; bar.add(n);
    }
    if (in) fclose(in);
    if (out && fclose(out)) ok = false;
    return ok && sizeOf(to) == int64_t(from.size);
}
const char* const FAILED = "The files could not be copied. Check the USB drive and try again.";

// ---- the game
#define DISC PS3_USRDIR "/disc"
void list(const std::string& root, const std::string& at, std::vector<std::string>& folders, std::vector<File>& files, uint64_t& bytes) {
    folders.push_back(at);
    for (const std::string& n : names(root + at)) {
        const std::string p = at + "/" + n;
        if (isFolder(root + p)) { list(root, p, folders, files, bytes); continue; }
        const int64_t size = sizeOf(root + p);
        if (size >= 0) { files.push_back({p, uint64_t(size)}); bytes += uint64_t(size); }
    }
}
bool copyGame(const std::string& from) {
    std::vector<std::string> folders; std::vector<File> files; uint64_t bytes = 0;
    list(from, "/sys", folders, files, bytes); list(from, "/files", folders, files, bytes);
    ps3_log("[import] the game's files are on USB: %u, %u MB\n", unsigned(files.size()), unsigned(bytes >> 20));
    const std::string to = DISC ".part";  // takes its name when all of it is there
    char* piece = static_cast<char*>(memalign(128, PIECE));
    bool ok = piece != nullptr, space = true;
    {
        // The bar comes first: how much room there is can take long to find out.
        Bar bar("Copying the game to the console. This is only done once.\nLeave the USB drive plugged in.", bytes);
        if (screen()) settle();
        space = fits(bytes); ok = ok && space;
        if (space) { mkdir(to.c_str(), 0777); for (const std::string& f : folders) mkdir((to + f).c_str(), 0777); }
        if (ok) for (const File& f : files) if (!(ok = copy({from + f.path, f.size}, to + f.path, piece, bar))) { ps3_log("[import] stopped at %s\n", f.path.c_str()); break; }
    }
    free(piece);
    if (!space) return tooLittle(bytes);
    if (ok && isFolder(DISC)) rename(DISC, (DISC ".old" + std::to_string(unsigned(room() >> 20))).c_str());  // not a game that can be played
    ok = ok && !rename(to.c_str(), DISC);
    ps3_log("[import] the game %s\n", ok ? "was copied" : "could not be copied");
    if (!ok) ask(FAILED, false);
    return ok;
}

// ---- HD textures: .zip files in a folder named nsmbw on the drive, asked about once each
void packs() {
    const char* const list = PS3_USRDIR "/textures/asked.txt";
    std::string asked;
    if (FILE* f = fopen(list, "rb")) { std::vector<char> b(8192); asked.assign(b.data(), fread(b.data(), 1, b.size(), f)); fclose(f); }
    for (const std::string& d : drives()) for (const std::string& n : names(d)) {
        if (strcasecmp(n.c_str(), "nsmbw") || !isFolder(d + "/" + n)) continue;
        for (const std::string& name : names(d + "/" + n)) {
            const bool zip = ends(name, ".zip");
            if (!zip && !ends(name, ".7z") && !ends(name, ".rar")) continue;
            const File f{d + "/" + n + "/" + name, uint64_t(std::max<int64_t>(sizeOf(d + "/" + n + "/" + name), 0))};
            const std::string to = PS3_USRDIR "/textures/" + name, line = name + " " + std::to_string(f.size) + "\n";
            if (!f.size || sizeOf(to) >= 0 || asked.find(line) != std::string::npos) continue;
            mkdir(PS3_USRDIR "/textures", 0777);
            char say[400]; bool yes = false;
            if (zip) {
                snprintf(say, sizeof say, "HD textures found on the USB drive:\n%.100s (%u MB)\n\nCopy them to the console?", name.c_str(), unsigned((f.size + (1 << 20) - 1) >> 20));
                yes = ask(say, true);
            } else {
                snprintf(say, sizeof say, "%.100s can not be read as it is.\n\nFor HD textures, unpack it on a computer and pack the files as a .zip.", name.c_str());
                ask(say, false);
            }
            if (!yes) { if (FILE* o = fopen(list, "ab")) { fputs(line.c_str(), o); fclose(o); } continue; }
            if (!enough(f.size)) continue;
            char* piece = static_cast<char*>(memalign(128, PIECE)); bool ok = false;
            if (piece) { Bar bar("Copying the HD textures. Leave the USB drive plugged in.", f.size); ok = copy(f, to + ".part", piece, bar); }
            free(piece);
            ok = ok && !rename((to + ".part").c_str(), to.c_str());
            ps3_log("[import] HD textures %s\n", ok ? "copied" : "could not be copied");
            if (!ok) { remove((to + ".part").c_str()); ask(FAILED, false); }
        }
    }
}
}  // namespace

bool import_files() {
    while (kind(DISC) != GOOD) {
        std::string from; bool image = false; Kind k = kind(DISC);
        const std::vector<std::string> all = drives();
        // near the top of the drive first: it may hold whole PS3 games too, with more folders than are looked into
        for (int depth = 0; depth <= 4 && k != GOOD; depth++) for (const std::string& d : all) { int left = 1500; const Kind n = search(d, depth, left, &from, &image); if (n != NONE) k = n; if (n == GOOD) break; }
        if (k == GOOD) { if (copyGame(from)) continue; }
        else ps3_log("[import] no game (%d%s)\n", int(k), image ? ", but a disc image" : "");
        const char* const why = k == GOOD ? "Try to copy the game again?"
            : k == OTHER ? "This is another version of New Super Mario Bros. Wii. The game needs the US version, revision 2.\n\nLook again?"
            : image ? "This disc image has to be extracted first.\n\nIn Dolphin on a computer: right-click the game, Properties, Filesystem, then right-click the disc and extract all of it. Copy that folder to the USB drive.\n\nLook again?"
            : all.empty() ? "No USB drive was found.\n\nThe PS3 only reads drives formatted as FAT32. Copy the folder with your own New Super Mario Bros. Wii disc (US version, revision 2, extracted with Dolphin) to one and plug it in.\n\nLook again?"
            : "The game's files were not found.\n\nExtract your own New Super Mario Bros. Wii disc (US version, revision 2) with Dolphin on a computer, copy that folder to a USB drive and plug it in.\n\nLook again?";
        if (!ask(why, true)) return false;
    }
    packs();
    return true;
}
