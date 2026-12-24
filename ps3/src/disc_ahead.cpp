// The disc's files, read. The game's music comes a piece at a time, about twice a second, and the game itself waited for
// each: on a PS3's drive that takes longer than a picture may. So a thread reads the pieces that come next, and those a song
// goes back to at its end, before they are asked for. All other files are read as they are asked for.
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <pthread.h>
#include <sys/thread.h>
#include <unistd.h>
#include "ps3_runtime.h"

namespace {
constexpr uint32_t PIECE = 64 << 10;
constexpr int FILES = 4, PIECES = 16;
struct Song { char path[256]; FILE* in; uint32_t size, last, used; int32_t loop; bool known; } s_song[FILES];
struct Piece { int song; uint32_t at, stamp; bool there; } s_piece[PIECES];
uint8_t s_data[PIECES][PIECE] __attribute__((aligned(128)));
struct Want { int song; uint32_t at; } s_want[8]; int s_wants;
pthread_mutex_t s_state = PTHREAD_MUTEX_INITIALIZER, s_drive = PTHREAD_MUTEX_INITIALIZER;  // where both are taken, s_drive first
struct Hold { pthread_mutex_t& m; explicit Hold(pthread_mutex_t& x) : m(x) { pthread_mutex_lock(&m); } ~Hold() { pthread_mutex_unlock(&m); } };
uint32_t s_stamp, s_asked, s_waited; uint64_t s_longest; bool s_started; unsigned s_slow;
uint64_t now() { uint64_t t; do __asm__ volatile("mftb %0" : "=r"(t)); while (!(t & 0xFFFFFFFFu)); return t; }

int find(int song, uint32_t at) { for (int i = 0; i < PIECES; i++) if (s_piece[i].there && s_piece[i].song == song && s_piece[i].at == at) return i; return -1; }
bool stays(const Piece& p) {
    if (!p.there) return false;
    const Song& f = s_song[p.song]; return s_stamp - f.used < 64 && f.loop >= 0 && p.at >= uint32_t(f.loop) && p.at < uint32_t(f.loop) + 2 * PIECE;
}
uint32_t be(const uint8_t* p) { return uint32_t(p[0]) << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
void where_it_loops(Song& f, const uint8_t* d) {     // from the song's own head
    f.known = true; f.loop = -1; if (std::memcmp(d, "RSTM", 4)) return;
    const uint32_t head = be(d + 0x10); if (head > PIECE - 64) return;
    const uint64_t info = uint64_t(head) + 8 + be(d + head + 12); if (info > PIECE - 64) return;
    const uint8_t* i = d + info; const uint32_t each = be(i + 0x1C); if (!i[1] || !each) return;
    const uint64_t at = be(i + 0x10) + uint64_t(be(i + 8) / each) * be(i + 0x18) * i[2];
    if (at < f.size) f.loop = int32_t(at / PIECE * PIECE);
}
// s_drive is held
bool load(int song, uint32_t at) {
    int k = -1;
    {
        Hold h(s_state); if (find(song, at) >= 0) return true;
        for (int pass = 0; pass < 2 && k < 0; pass++) for (int i = 0; i < PIECES; i++) {
            if (!s_piece[i].there) { k = i; break; }
            if ((pass || !stays(s_piece[i])) && (k < 0 || s_stamp - s_piece[i].stamp > s_stamp - s_piece[k].stamp)) k = i;
        }
        s_piece[k].there = false;
    }
    Song& f = s_song[song]; const uint32_t n = f.size - at < PIECE ? f.size - at : PIECE;
    if (s_slow) usleep(s_slow * 1000);
    if (std::fseek(f.in, long(at), SEEK_SET) || std::fread(s_data[k], 1, n, f.in) != n) return false;
    Hold h(s_state); if (!at && !f.known) where_it_loops(f, s_data[k]);
    s_piece[k] = {song, at, s_stamp, true}; return true;
}
void* ahead(void*) {
    sys_ppu_thread_t me; sysThreadGetId(&me); sysThreadSetPriority(me, 900);     // it hardly runs, and what it does cannot wait
    for (;;) {
        Want w; bool any = false;
        { Hold d(s_drive); { Hold h(s_state); if (s_wants) { any = true; w = s_want[0]; std::memmove(s_want, s_want + 1, --s_wants * sizeof *s_want); } } if (any && s_song[w.song].in && w.at < s_song[w.song].size) load(w.song, w.at); }
        if (!any) usleep(4000);
    }
    return nullptr;
}
void want(int song, uint32_t at) {      // s_state is held
    if (at >= s_song[song].size || find(song, at) >= 0 || s_wants == 8) return;
    for (int i = 0; i < s_wants; i++) if (s_want[i].song == song && s_want[i].at == at) return;
    s_want[s_wants++] = {song, at};
}
int open_song(const char* path) {
    for (int i = 0; i < FILES; i++) if (s_song[i].in && !std::strcmp(s_song[i].path, path)) return i;
    Hold d(s_drive); int k = 0;
    { Hold h(s_state); for (int i = 0; i < FILES; i++) { if (!s_song[i].in) { k = i; break; } if (s_stamp - s_song[i].used > s_stamp - s_song[k].used) k = i; }
      for (Piece& p : s_piece) if (p.song == k) p.there = false;
      int n = 0; for (int i = 0; i < s_wants; i++) if (s_want[i].song != k) s_want[n++] = s_want[i]; s_wants = n; }
    Song& f = s_song[k]; if (f.in) std::fclose(f.in);
    f.in = std::fopen(path, "rb"); if (!f.in) return -1;
    std::setvbuf(f.in, nullptr, _IONBF, 0); std::fseek(f.in, 0, SEEK_END); f.size = uint32_t(std::ftell(f.in)); f.last = 0; f.loop = -1; f.known = false; f.used = s_stamp; std::strcpy(f.path, path); return k;
}
void start() {
    s_started = true;
    if (FILE* t = std::fopen("/dev_hdd0/game/NSMBPS301/USRDIR/debug/slow_disc.txt", "r")) {     // to try a slow drive out where everything is fast
        if (std::fscanf(t, "%u", &s_slow) != 1 || s_slow > 1000) s_slow = 0; std::fclose(t); ps3_log("[disc] every read takes %u ms longer, as asked\n", s_slow);
        if (FILE* o = std::fopen("/dev_hdd0/game/NSMBPS301/USRDIR/debug/not_ahead.txt", "r")) { std::fclose(o); ps3_log("[disc] nothing is read ahead, as asked\n"); s_started = true; return; }
    }
    pthread_t t; pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setstacksize(&a, 64 << 10);
    if (pthread_create(&t, &a, ahead, nullptr)) ps3_log("[disc] no thread to read ahead\n"); else pthread_detach(t);
}
bool song_name(const char* p) { const size_t n = std::strlen(p); return n > 6 && n < 255 && !std::strcmp(p + n - 6, ".brstm"); }
int plain(const char* path, uint64_t offset, uint32_t length, uint8_t* to) {
    if (s_slow) usleep(s_slow * 1000);
    FILE* in = std::fopen(path, "rb"); if (!in) return 1;
    std::fseek(in, 0, SEEK_END); const long size = std::ftell(in); int r = 0;
    if (size < 0 || offset >= uint64_t(size)) r = 2;
    else if (length > uint64_t(size) - offset) r = 3;
    else if (std::fseek(in, long(offset), SEEK_SET) || std::fread(to, 1, length, in) != length) r = 3;
    std::fclose(in); return r;
}
int song(const char* path, uint64_t offset, uint32_t length, uint8_t* to) {
    const int k = open_song(path); if (k < 0) return 1;
    Song& f = s_song[k]; if (offset >= f.size) return 2; if (length > f.size - offset) return 3;
    const uint32_t from = uint32_t(offset), end = from + length;
    for (uint32_t at = from / PIECE * PIECE; at < end; at += PIECE) for (;;) {
        {
            Hold h(s_state); const int i = find(k, at);
            if (i >= 0) { const uint32_t a = at > from ? at : from, b = at + PIECE < end ? at + PIECE : end; std::memcpy(to + (a - from), s_data[i] + (a - at), b - a); s_piece[i].stamp = s_stamp; break; }
        }
        Hold d(s_drive); if (!load(k, at)) return 3;
    }
    Hold h(s_state); f.used = ++s_stamp; f.last = end;
    const uint32_t next = (end - 1) / PIECE * PIECE + PIECE; want(k, next); want(k, next + PIECE);
    if (f.loop >= 0) { want(k, uint32_t(f.loop)); want(k, uint32_t(f.loop) + PIECE); }
    return 0;
}
}

// 0 done, 1 no such file, 2 begins past its end, 3 not that much there. Only the game's own thread asks
int ps3_disc_read(const char* path, uint64_t offset, uint32_t length, uint8_t* to) {
    if (!s_started) start();
    static int without = -1; if (without < 0) { FILE* o = std::fopen("/dev_hdd0/game/NSMBPS301/USRDIR/debug/not_ahead.txt", "r"); without = o != nullptr; if (o) std::fclose(o); }
    const uint64_t t = now(); const int r = length && !without && song_name(path) ? song(path, offset, length, to) : plain(path, offset, length, to);
    const uint64_t took = now() - t; s_asked++; if (took > 79800u * 2) s_waited++; if (took > s_longest) s_longest = took; return r;
}
void ps3_disc_report() {
    if (s_asked) ps3_log("[disc] %u reads, the game waited more than 2 ms for %u of them, %.1f ms at most\n", s_asked, s_waited, double(s_longest) / 79800.0);
    s_asked = s_waited = 0; s_longest = 0;
}
