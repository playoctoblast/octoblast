// E6 shim: the subset of ndsrecomp's runtime_arm.h that layer A/C use,
// implemented over the melonDS core by e6/src/adapter.cpp. Not the
// recompiler ABI: there are no generated banks in the 2.0 tree.
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#define CPSR_N_BIT 0x80000000u
#define CPSR_Z_BIT 0x40000000u
#define CPSR_C_BIT 0x20000000u
#define CPSR_V_BIT 0x10000000u
#define CPSR_T_BIT 0x00000020u

#ifdef __cplusplus
extern "C" {
#endif
typedef enum NdsCpu { NDS_ARM9 = 0, NDS_ARM7 = 1 } NdsCpu;
extern NdsCpu g_nds_active;

// The ARM9 register view a layer-C handler works on: copied from the
// melonDS ARMv5 at the H1 trap and written back after the handler.
typedef struct ArmCpuState { uint32_t R[16]; uint32_t cpsr; } ArmCpuState;
extern ArmCpuState g_cpu;

// guest memory, ARM9 view (TCM-aware) for reads, main RAM for writes
uint8_t  bus_read_u8(uint32_t addr);
uint16_t bus_read_u16(uint32_t addr);
uint32_t bus_read_u32(uint32_t addr);
void bus_write_u8_slow(uint32_t addr, uint8_t val);
void bus_write_u16_slow(uint32_t addr, uint16_t val);
void bus_write_u32_slow(uint32_t addr, uint32_t val);
static inline void bus_write_u32(uint32_t a, uint32_t v) { bus_write_u32_slow(a, v); }

void runtime_tick(uint32_t cycles);
static inline bool runtime_unwinding(void) { return false; }
#ifdef __cplusplus
}
#endif
