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
#include <map>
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
void alive();  // below: the picture goes on while files are looked for
Kind kind(const std::string& dir) {
    unsigned char b[8];
    FILE* f = fopen((dir + "/sys/boot.bin").c_str(), "rb");
    if (!f) return NONE;
    const bool ok = fread(b, sizeof b, 1, f) == 1; fclose(f);
    if (!ok || memcmp(b, "SMN", 3)) return NONE;
    if (memcmp(b, "SMNE01", 6) || b[7] != 2) return OTHER;
    return sizeOf(dir + "/sys/main.dol") > 0 && isFolder(dir + "/files/Stage") ? GOOD : NONE;
}
// ---- the system's own windows, over a black picture
void event(u64 status, u64, void*) { if (status == SYSUTIL_EXIT_GAME) ps3_quit("while there is no game yet"); }
bool screen() {
    static int up = -1;
    if (up < 0) { up = rsx_video_init() == 0; if (up) sysUtilRegisterCallback(SYSUTIL_EVENT_SLOT0, event, nullptr); }
    return up == 1;
}
void show() { rsx_frame_begin(); rsx_clear(0xFF000000u); rsx_efb_to_display(); rsx_frame_end(); sysUtilCheckCallback(); }
void settle() { for (int i = 0; i < 20; i++) show(); }  // a window fades
// The system refuses a window while the one before it is still closing: tried for two seconds
bool window(msgType type, const char* text, msgDialogCallback answer) {
    s32 e = 0;
    for (int i = 0; i < 120; i++) { if (!(e = msgDialogOpen2(type, text, answer, nullptr, nullptr))) return true; show(); }
    ps3_log("[import] no window: %x\n", unsigned(e)); return false;
}
volatile int s_answer;
void answered(msgButton b, void*) { s_answer = b == MSG_DIALOG_BTN_YES ? 1 : 2; }
bool ask(const char* text, bool question) {
    if (!screen()) return false;
    s_answer = 0;
    show();
    if (!window(msgType(MSG_DIALOG_NORMAL | (question ? MSG_DIALOG_BTN_TYPE_YESNO : MSG_DIALOG_BTN_TYPE_OK)), text, answered)) return false;
    while (!s_answer) show();
    settle();
    return s_answer == 1;
}

constexpr uint64_t TICKS = 79800000;
uint64_t ticks() { uint64_t t; __asm__ volatile("mftb %0" : "=r"(t)); return t; }
uint64_t s_shown;
void alive() { if (ticks() - s_shown > TICKS / 20 && screen()) { show(); s_shown = ticks(); } }  // a picture waits for the screen: not one for each file
// Up before the first slow thing: on a console, thousands of files on a USB drive take long, and a black screen looks like a hang
struct Wait {
    bool open;
    explicit Wait(const char* text) { open = false; if (!screen()) return; show(); open = window(msgType(MSG_DIALOG_NORMAL | MSG_DIALOG_MUTE_ON | MSG_DIALOG_DISABLE_CANCEL_ON), text, nullptr); settle(); }
    ~Wait() { if (open) msgDialogAbort(); if (screen()) settle(); }
};
struct Bar {
    bool open; int at = 0; uint64_t all, done = 0;
    Bar(const char* text, uint64_t bytes) : all(bytes ? bytes : 1) {
        open = false; if (!screen()) return;  // the first thing the player sees may be this
        show(); open = window(msgType(MSG_DIALOG_MUTE_ON | MSG_DIALOG_SINGLE_PROGRESSBAR | MSG_DIALOG_DISABLE_CANCEL_ON), text, nullptr);
    }
    void add(uint64_t n) {
        done += n; const int percent = int(std::min<uint64_t>(done * 100 / all, 100));
        if (open && percent > at) { msgDialogProgressBarInc(MSG_PROGRESSBAR_INDEX0, percent - at); at = percent; }
        alive();
    }
    ~Bar() { if (open) msgDialogAbort(); if (screen()) settle(); }
};
#include "disc_sums.inc"
// A file's check number, a piece at a time; a piece has a multiple of 8 bytes, but for the last one (tools/disc_sums.py has the same)
struct Sum {
    uint64_t h = 0xCBF29CE484222325ull;
    void add(char* p, size_t n) { while (n & 7) p[n++] = 0; const uint64_t* w = reinterpret_cast<const uint64_t*>(p); for (size_t i = 0; i < n / 8; i++) h = (h ^ w[i]) * 0x100000001B3ull; }
    uint32_t value() const { return uint32_t(h >> 32) ^ uint32_t(h); }
};
// By name and not by place: a disc image that was rebuilt may list its files in another order
bool known(const std::string& file, uint32_t* sum) {
    uint32_t h = 2166136261u; for (const char c : file) h = (h ^ uint8_t(c)) * 16777619u;
    const auto end = std::end(SUMS); const auto at = std::lower_bound(std::begin(SUMS), end, h, [](const uint32_t (&a)[2], uint32_t v) { return a[0] < v; });
    if (at == end || (*at)[0] != h) return false;
    *sum = (*at)[1]; return true;
}
typedef std::map<std::string, uint32_t> Wanted;  // a file of the game and its check number
struct Content { std::vector<std::string> folders; std::vector<File> files; uint64_t bytes = 0; };
// Is every file there that the disc's own list has? A folder can be extracted or copied in part. The ones of another size are
// named in odd: files that the player changed are some too, and they work.
bool whole(const std::string& dir, Wanted* wanted, Content* content, std::vector<std::string>& odd) {
    std::vector<unsigned char> l(size_t(std::max<int64_t>(sizeOf(dir + "/sys/fst.bin"), 0)));
    FILE* f = l.size() < 12 ? nullptr : fopen((dir + "/sys/fst.bin").c_str(), "rb"); if (!f) return false;
    const bool ok = fread(l.data(), 1, l.size(), f) == l.size(); fclose(f);
    auto w = [&](size_t at) { return uint32_t(l[at]) << 24 | l[at + 1] << 16 | l[at + 2] << 8 | l[at + 3]; };
    const size_t n = w(8), names = 12 * n; if (!ok || !n || n > l.size() / 12 || names >= l.size() || l.back()) return false;
    uint32_t sum; if (wanted && known("/sys/main.dol", &sum)) (*wanted)["/sys/main.dol"] = sum;
    std::vector<std::pair<size_t, std::string>> in{{n, dir + "/files"}};
    if (content) content->folders.push_back("/files");
    Bar bar("Looking at the game's files.", n);
    for (size_t i = 1; i < n; i++) {
        bar.add(1);
        while (in.size() > 1 && i >= in.back().first) in.pop_back();
        const size_t name = names + (w(12 * i) & 0xFFFFFF); if (name >= l.size()) return false;
        const std::string p = in.back().second + "/" + reinterpret_cast<const char*>(&l[name]);
        if (l[12 * i]) { in.push_back({w(12 * i + 8), p}); if (content) content->folders.push_back(p.substr(dir.size())); continue; }
        const int64_t size = sizeOf(p); const bool same = size == int64_t(w(12 * i + 8));
        if (!same) { ps3_log("[import] %s: %s\n", size < 0 ? "missing" : "of another size", p.c_str()); if (size < 0 && content) return false; odd.push_back(p.substr(dir.size())); }
        if (same && wanted && known(p.substr(dir.size()), &sum)) (*wanted)[p.substr(dir.size())] = sum;
        if (content) { content->files.push_back({p.substr(dir.size()), uint64_t(size)}); content->bytes += uint64_t(size); }
    }
    return true;
}
// Down to a few folders deep, as Dolphin puts the game into one named DATA and players have their own order
Kind search(const std::string& dir, int depth, int& left, std::string* found, bool* image) {
    Kind best = kind(dir);
    if (best == GOOD) { *found = dir; return GOOD; }
    if (left-- <= 0) return best;
    for (const std::string& n : names(dir)) {
        alive();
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

uint64_t room() {
    u64 all = 0, ours = 0;
    lv2syscall3(840, (u64)(uintptr_t)"/dev_hdd0", (u64)(uintptr_t)&all, (u64)(uintptr_t)&ours);
    return p1 ? 0 : ours;
}
constexpr uint64_t SPARE = 64ull << 20;
bool enough(uint64_t bytes) {
    if (room() >= bytes + SPARE) return true;
    char say[160]; snprintf(say, sizeof say, "There is not enough free space on the console. This needs %u MB.", unsigned((bytes >> 20) + 64));
    ask(say, false);
    return false;
}
constexpr size_t PIECE = 1 << 20;
bool copy(const File& from, const std::string& to, char* piece, Bar& bar, Sum& sum) {
    FILE *in = fopen(from.path.c_str(), "rb"), *out = fopen(to.c_str(), "wb");
    if (in) setvbuf(in, nullptr, _IONBF, 0);
    if (out) setvbuf(out, nullptr, _IONBF, 0);
    bool ok = in && out;
    for (uint64_t left = from.size; ok && left;) {
        const size_t n = size_t(std::min<uint64_t>(PIECE, left));
        ok = fread(piece, 1, n, in) == n && fwrite(piece, 1, n, out) == n;
        if (ok) sum.add(piece, n);
        left -= n; bar.add(n);
    }
    if (in) fclose(in);
    if (out && fclose(out)) ok = false;
    return ok && sizeOf(to) == int64_t(from.size);
}
const char* const FAILED = "The files could not be copied. Check the USB drive and try again.";

// ---- the game
#define DISC PS3_USRDIR "/disc"
const char* const CHECKED = "/checked.txt";  // in the game's folder: all of it was looked at once
void mark(const std::string& dir) { if (FILE* f = fopen((dir + CHECKED).c_str(), "w")) fclose(f); }
// Files that are not what the disc has. A damaged one can end the game without a word, so it is said now.
bool playAnyway(const std::vector<std::string>& bad) {
    std::string say = bad.size() == 1 ? "This file is not the same as on the original disc:\n" : std::to_string(unsigned(bad.size())) + " files are not the same as on the original disc:\n";
    for (size_t i = 0; i < bad.size() && i < 4; i++) say += "\n" + bad[i].substr(0, 60);
    if (bad.size() > 4) say += "\n...";
    say += "\n\nA damaged file can stop the game. Extract the disc again with Dolphin and copy the whole folder. If you changed the game's files yourself, you can go on.\n\nPlay anyway?";
    return ask(say.c_str(), true);
}
void list(const std::string& root, const std::string& at, std::vector<std::string>& folders, std::vector<File>& files, uint64_t& bytes) {
    folders.push_back(at);
    for (const std::string& n : names(root + at)) {
        const std::string p = at + "/" + n;
        if (isFolder(root + p)) { list(root, p, folders, files, bytes); continue; }
        const int64_t size = sizeOf(root + p);
        if (size >= 0) { files.push_back({p, uint64_t(size)}); bytes += uint64_t(size); }
    }
}
// A game's folder that was put on the console by other means: is all of it there and whole? Looked at once.
enum Found { FINE, DAMAGED, PARTLY };
Found look(const std::string& dir) {
    if (sizeOf(dir + CHECKED) >= 0) return FINE;
    Wanted wanted; std::vector<std::string> bad; if (!whole(dir, &wanted, nullptr, bad)) return PARTLY;
    uint64_t bytes = 0; for (auto& w : wanted) bytes += uint64_t(std::max<int64_t>(sizeOf(dir + w.first), 0));
    char* piece = static_cast<char*>(memalign(128, PIECE));
    if (piece) {
        Bar bar("Checking the game's files. This is only done once.", bytes);
        for (auto& w : wanted) {
            Sum sum; FILE* f = fopen((dir + w.first).c_str(), "rb"); if (f) setvbuf(f, nullptr, _IONBF, 0);
            for (size_t n; f && (n = fread(piece, 1, PIECE, f)) > 0;) { sum.add(piece, n); bar.add(n); }
            if (f) fclose(f);
            if (!f || sum.value() != w.second) { ps3_log("[import] not as on the disc: %s\n", w.first.c_str()); bad.push_back(w.first); }
        }
    }
    free(piece);
    if (!bad.empty() && !playAnyway(bad)) return DAMAGED;
    mark(dir); return FINE;
}
bool copyGame(const std::string& from, const Wanted& wanted, Content& content) {
    std::vector<std::string>& folders = content.folders; std::vector<File>& files = content.files; uint64_t& bytes = content.bytes;
    list(from, "/sys", folders, files, bytes);  // the rest is known already: asking for each file again takes long on a USB drive
    ps3_log("[import] the game's files are on USB: %u, %u MB\n", unsigned(files.size()), unsigned(bytes >> 20));
    const std::string to = DISC ".part";  // takes its name when all of it is there
    char* piece = static_cast<char*>(memalign(128, PIECE));
    uint64_t part = 0; bool ok = piece != nullptr, fits; std::vector<std::string> bad;
    {
        Bar bar("Copying the game to the console. This is only done once.\nLeave the USB drive plugged in.", bytes);
        settle();  // the window is there before the slow part: a full disk takes long to say how much is free
        for (const File& f : files) part += uint64_t(std::max<int64_t>(sizeOf(to + f.path), 0));  // left by a copy that was cut off: written over
        fits = room() + part >= bytes + SPARE;
        if (fits) { mkdir(to.c_str(), 0777); for (const std::string& f : folders) { mkdir((to + f).c_str(), 0777); show(); } }
        if (fits) for (const File& f : files) {
            Sum sum; if (!(ok = ok && copy({from + f.path, f.size}, to + f.path, piece, bar, sum))) { ps3_log("[import] stopped at %s\n", f.path.c_str()); break; }
            const auto w = wanted.find(f.path); if (w != wanted.end() && w->second != sum.value()) { ps3_log("[import] not as on the disc: %s\n", f.path.c_str()); bad.push_back(f.path); }
        }
    }
    free(piece);
    if (!fits) { enough(bytes - std::min(part, bytes)); return false; }
    if (ok && !bad.empty() && !playAnyway(bad)) return false;
    if (ok) mark(to);
    const std::string old = DISC ".old" + std::to_string(unsigned(ticks() / TICKS)); const bool damaged = kind(DISC) == GOOD;
    if (ok && isFolder(DISC)) rename(DISC, old.c_str());  // not a game that can be played
    ok = ok && !rename(to.c_str(), DISC);
    ps3_log("[import] the game %s\n", ok ? "was copied" : "could not be copied");
    if (ok && damaged) {  // the damaged one, which this copy replaces: only the disc's own files, and the folders that are empty then
        for (const File& f : files) remove((old + f.path).c_str());
        remove((old + CHECKED).c_str()); for (size_t i = folders.size(); i--;) rmdir((old + folders[i]).c_str()); rmdir(old.c_str());
    }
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
            if (piece) { Bar bar("Copying the HD textures. Leave the USB drive plugged in.", f.size); Sum sum; ok = copy(f, to + ".part", piece, bar, sum); }
            free(piece);
            ok = ok && !rename((to + ".part").c_str(), to.c_str());
            ps3_log("[import] HD textures %s\n", ok ? "copied" : "could not be copied");
            if (!ok) { remove((to + ".part").c_str()); ask(FAILED, false); }
        }
    }
}
}  // namespace

bool import_files() {
    for (;;) {
        const Found here = kind(DISC) == GOOD ? look(DISC) : PARTLY; if (here == FINE) break;
        std::string from; bool image = false, part = false; Kind k = kind(DISC); const bool there = k == GOOD; if (there) k = NONE;
        std::vector<std::string> all;
        {
        Wait wait("Looking for the game on the USB drive.");
        ps3_log("[import] looking for the game on USB (screen %d)\n", int(screen())); all = drives();
        // near the top of the drive first: it may hold whole PS3 games too, with more folders than are looked into
        for (int depth = 0; depth <= 4 && k != GOOD; depth++) for (const std::string& d : all) { int left = 1500; const Kind n = search(d, depth, left, &from, &image); if (n != NONE) k = n; if (n == GOOD) break; }
        }
        if (k == GOOD) {
            ps3_log("[import] the game is at %s\n", from.c_str());
            Wanted wanted; Content content; std::vector<std::string> odd; part = !whole(from, &wanted, &content, odd) || (!odd.empty() && !playAnyway(odd)); if (!part && copyGame(from, wanted, content)) continue;
        }
        else ps3_log("[import] no game (%d%s)\n", int(k), image ? ", but a disc image" : "");
        const char* const why = part ? "Some of the game's files on the USB drive are missing or not complete.\n\nExtract the disc again with Dolphin and copy the whole folder.\n\nLook again?"
            : k == GOOD ? "Try to copy the game again?"
            : there && k == NONE ? "Some of the game's files on the console are missing or damaged.\n\nExtract your own disc again with Dolphin on a computer, copy the whole folder to a USB drive and plug it in.\n\nLook again?"
            : k == OTHER ? "This is another version of New Super Mario Bros. Wii. The game needs the US version, revision 2.\n\nLook again?"
            : image ? "This disc image has to be extracted first.\n\nIn Dolphin on a computer: right-click the game, Properties, Filesystem, then right-click the disc and extract all of it. Copy that folder to the USB drive.\n\nLook again?"
            : all.empty() ? "No USB drive was found.\n\nThe PS3 only reads drives formatted as FAT32. Copy the folder with your own New Super Mario Bros. Wii disc (US version, revision 2, extracted with Dolphin) to one and plug it in.\n\nLook again?"
            : "The game's files were not found.\n\nExtract your own New Super Mario Bros. Wii disc (US version, revision 2) with Dolphin on a computer, copy that folder to a USB drive and plug it in.\n\nLook again?";
        if (!ask(why, true)) return false;
    }
    packs();
    return true;
}
