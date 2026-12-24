#pragma once
#include <cstdint>
#define PS3_USRDIR "/dev_hdd0/game/NSMBPS301/USRDIR"
void ps3_log(const char* format, ...);
void ps3_disc_report();
[[noreturn]] void ps3_fatal(const char* format, ...);
bool ps3_map_memory();
void ps3_start_runtime();
void ps3_start_shared_block();
void ps3_fill_places(uint32_t from, uint32_t to);
