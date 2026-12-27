// E6 shim of runner/src/io.h (only what layer A uses).
#pragma once
#include <cstdint>
struct NdsEventCounts {
    uint64_t vblank9;
    uint64_t vblank7;
    uint64_t ipcsync_w;
    uint64_t fifo9to7;
    uint64_t fifo7to9;
    uint64_t dma_done;
    uint64_t timer_ovf;
    uint64_t spi_w;
    uint64_t irq9;
    uint64_t irq7;
    uint64_t soundbias_w;
    uint32_t soundbias_first;
    uint32_t soundbias_last;
};
const NdsEventCounts& nds_event_counts();
bool     nds_ipc_wm_fifo7to9_ready();
bool     nds_ipc_wm_inject7to9(uint32_t word);
