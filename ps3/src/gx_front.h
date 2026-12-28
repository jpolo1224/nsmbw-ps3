#pragma once
#include <cstdint>
struct CpuContext;
void ps3_drain_fifo();
void ps3_report_costs(double pictures);
void ps3_record(double pictures);
namespace gx {
void start();                                 // after the game's memory is there
void feed(const uint8_t* bytes, uint32_t n);  // graphics commands from the game
void flush();
bool owns(uint32_t address);                  // registers of the graphics hardware
uint32_t read(uint32_t address, uint32_t size);
void write(uint32_t address, uint32_t value, uint32_t size);
void service(CpuContext*);                    // runs the game's functions for what the graphics thread has finished
}
