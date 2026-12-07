// Radio worker (DESIGN.md section 3): unassociated STA on core 0 that runs an async passive scan every 4 s
// (start-to-start) and hands each finished scan to the consumer as one complete ws::ScanGeneration.
//
// Seam for a later producer (DESIGN "Step 2"): the consumer only sees poll(ScanGeneration&). A channel-hopping or
// promiscuous producer can own the radio instead of this worker and feed the same scene through the same call, or a
// separate observation stream alongside it, without touching the scene or the audio side.
#pragma once
#include <stdint.h>
#include "SceneTypes.h"

namespace radio {

constexpr uint32_t kScanPeriodMs = 4000;  // start-to-start
constexpr uint32_t kDwellMs = 120;        // passive dwell per channel
constexpr uint32_t kTimeoutMs = 8000;     // a scan still running after this is stopped and reported as failed

struct Stats {
    uint32_t started, completed, failed, timeouts, resets;  // resets: driver restarted after an unclosed scan
    uint32_t lastDurationMs, maxDurationMs;
    uint16_t lastFound;      // records the driver returned in the last completed scan
    uint16_t lastKept;       // copied into the generation (strongest kMaxAps)
    uint32_t lastDoneMs;     // millis() of the last generation (ok or failed)
    uint32_t heapAtDone;     // free heap while the driver's scan records were allocated (the pressure point)
    uint32_t minLargestAtDone;  // smallest "largest free block" seen at that point since boot
    uint16_t chanMask;       // bit c set = an AP was found on channel c (since boot)
    char country[4];         // configured country code as read back from the driver
    uint8_t schan, nchan;    // configured channel range
    uint32_t stackFree;      // worker stack high-water margin, bytes
};

bool begin();                          // WiFi STA (not associated), country EU 1-13, starts the worker task
bool poll(ws::ScanGeneration& out);    // non-blocking; true when a new generation was copied into out
void getStats(Stats& s);
// Debug: 'T' makes the next scan time out (300 ms), 'F' makes its record retrieval fail. Exercises the ok=false paths.
void debugInject(char what);

}  // namespace radio
