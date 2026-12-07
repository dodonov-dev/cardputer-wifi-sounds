// Radio worker: core 0, priority 3. Owns the WiFi scan; nothing here touches audio, display or the scene.
//
// The scan uses ESP-IDF directly, not Arduino's WiFiScan: that class reports a failed scan (event status, record
// allocation or retrieval failure) as a successful empty one, and its completion handler runs in another task on the
// other core, racing a cancel/delete from here. Arduino's own WIFI_EVENT_SCAN_DONE handler ignores scans it did not
// start, so the driver's AP list belongs to this worker alone. Sequence per scan:
//   clear stale notifications -> esp_wifi_scan_start -> wait for our SCAN_DONE handler's notification (status) ->
//   read the records one by one (esp_wifi_scan_get_ap_record) -> publish.
// Timeout: esp_wifi_scan_stop, then wait for the matching SCAN_DONE before touching the list again; if it never comes,
// restart the WiFi driver (esp_wifi_stop/start) before the next scan.
#include "ScanRadio.h"
#include <WiFi.h>
#include <esp_event.h>
#include <esp_heap_caps.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <string.h>
#include <atomic>

namespace radio {
namespace {

constexpr int kCore = 0, kPrio = 3;
constexpr uint32_t kStopWaitMs = 1000;     // after esp_wifi_scan_stop, the SCAN_DONE that closes the old scan
constexpr uint32_t kBitDoneOk = 1u << 0;   // notification bits set by the SCAN_DONE handler
constexpr uint32_t kBitDoneFail = 1u << 1;

StaticTask_t gTcb;
StackType_t gStack[4096];
std::atomic<TaskHandle_t> gTask{nullptr};
QueueHandle_t gQ = nullptr;  // one-element overwrite queue: the latest generation wins
StaticQueue_t gQBuf;
uint8_t gQStore[sizeof(ws::ScanGeneration)];
ws::ScanGeneration gGen;  // worker-private build buffer

portMUX_TYPE gStatsMux = portMUX_INITIALIZER_UNLOCKED;
Stats gStats;
std::atomic<uint32_t> gDebugTimeoutMs{0};  // one-shot overrides (debugInject)
std::atomic<bool> gDebugFailRead{false};

// Default event loop task: only forwards the event status to the worker.
void onScanDone(void*, esp_event_base_t, int32_t, void* data) {
    auto* ev = static_cast<wifi_event_sta_scan_done_t*>(data);
    TaskHandle_t t = gTask.load();
    if (t) xTaskNotify(t, ev && ev->status == 0 ? kBitDoneOk : kBitDoneFail, eSetBits);
}

// Strongest first; equal RSSI by ascending BSSID, so the cut at kMaxAps is deterministic.
bool before(const wifi_ap_record_t& r, const ws::ApObs& o) {
    if (r.rssi != o.rssi) return r.rssi > o.rssi;
    return memcmp(r.bssid, o.bssid, 6) < 0;
}

// Drains the driver's AP list into gGen (strongest kMaxAps). false = a record could not be read.
bool collect(uint16_t& found, int& kept, uint16_t& chans) {
    found = 0;
    kept = 0;
    if (esp_wifi_scan_get_ap_num(&found) != ESP_OK) return false;
    if (gDebugFailRead.exchange(false)) {
        esp_wifi_clear_ap_list();
        return false;
    }
    wifi_ap_record_t r;
    for (uint16_t i = 0; i < found; i++) {
        if (esp_wifi_scan_get_ap_record(&r) != ESP_OK) {
            esp_wifi_clear_ap_list();
            return false;
        }
        if (r.primary < 16) chans |= 1u << r.primary;  // every AP heard, before truncation
        int pos = kept;
        while (pos > 0 && before(r, gGen.aps[pos - 1])) pos--;
        if (pos >= ws::kMaxAps) continue;
        int last = kept < ws::kMaxAps ? kept : ws::kMaxAps - 1;
        memmove(&gGen.aps[pos + 1], &gGen.aps[pos], (last - pos) * sizeof(ws::ApObs));
        ws::ApObs& o = gGen.aps[pos];
        memcpy(o.bssid, r.bssid, 6);
        memcpy(o.ssid, r.ssid, 32);
        o.ssid[32] = 0;
        o.rssi = r.rssi;
        o.channel = r.primary;
        o.auth = (uint8_t)r.authmode;
        if (kept < ws::kMaxAps) kept++;
    }
    return true;
}

void worker(void*) {
    gTask.store(xTaskGetCurrentTaskHandle());
    wifi_scan_config_t cfg{};
    cfg.channel = 0;  // all channels of the configured country
    cfg.show_hidden = true;
    cfg.scan_type = WIFI_SCAN_TYPE_PASSIVE;
    cfg.scan_time.passive = kDwellMs;

    TickType_t wake = xTaskGetTickCount();
    for (;;) {
        uint32_t t0 = millis();
        uint32_t timeoutMs = gDebugTimeoutMs.exchange(0);
        if (!timeoutMs) timeoutMs = kTimeoutMs;
        portENTER_CRITICAL(&gStatsMux);
        gStats.started++;
        portEXIT_CRITICAL(&gStatsMux);

        xTaskNotifyStateClear(nullptr);  // drop any late completion of an earlier scan
        ulTaskNotifyValueClear(nullptr, 0xFFFFFFFFu);
        bool ok = false, timedOut = false, reset = false;
        uint16_t found = 0, chans = 0;
        int kept = 0;
        uint32_t heap = 0, largest = 0;
        if (esp_wifi_scan_start(&cfg, false) == ESP_OK) {
            uint32_t bits = 0;
            if (xTaskNotifyWait(0, 0xFFFFFFFFu, &bits, pdMS_TO_TICKS(timeoutMs)) == pdTRUE) {
                if (bits & kBitDoneOk) {
                    heap = heap_caps_get_free_size(MALLOC_CAP_8BIT);  // the driver still holds the AP list here
                    largest = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
                    ok = collect(found, kept, chans);
                } else {
                    esp_wifi_clear_ap_list();
                }
            } else {  // timeout: stop, and wait for the SCAN_DONE that closes this scan before anything else
                timedOut = true;
                esp_wifi_scan_stop();
                if (xTaskNotifyWait(0, 0xFFFFFFFFu, &bits, pdMS_TO_TICKS(kStopWaitMs)) != pdTRUE) {
                    reset = true;  // the driver never closed the scan: restart it
                    esp_wifi_stop();
                    esp_wifi_start();
                }
                esp_wifi_clear_ap_list();
            }
        }
        uint32_t dur = millis() - t0;
        gGen.t_ms = millis();
        gGen.ok = ok;
        gGen.count = ok ? (uint16_t)kept : 0;
        xQueueOverwrite(gQ, &gGen);

        portENTER_CRITICAL(&gStatsMux);
        if (ok) {
            gStats.completed++;
            gStats.lastDurationMs = dur;
            if (dur > gStats.maxDurationMs) gStats.maxDurationMs = dur;
            gStats.lastFound = found;
            gStats.lastKept = (uint16_t)kept;
            gStats.heapAtDone = heap;
            if (!gStats.minLargestAtDone || largest < gStats.minLargestAtDone) gStats.minLargestAtDone = largest;
            gStats.chanMask |= chans;
        } else {
            gStats.failed++;
            if (timedOut) gStats.timeouts++;
            if (reset) gStats.resets++;
        }
        gStats.lastDoneMs = gGen.t_ms;
        portEXIT_CRITICAL(&gStatsMux);

        // Start-to-start period; a scan that overran starts the next one immediately.
        TickType_t period = pdMS_TO_TICKS(kScanPeriodMs);
        if (xTaskGetTickCount() - wake >= period) wake = xTaskGetTickCount();
        else xTaskDelayUntil(&wake, period);
    }
}

}  // namespace

bool begin() {
    gQ = xQueueCreateStatic(1, sizeof(ws::ScanGeneration), gQStore, &gQBuf);
    WiFi.mode(WIFI_STA);  // Arduino brings up netif, event loop and the driver
    WiFi.disconnect();    // never associate
    // EU: channels 1-13. Manual policy (802.11d off): the configured set stays fixed whatever beacons say.
    esp_wifi_set_country_code("EU", false);
    wifi_country_t c{};
    if (esp_wifi_get_country(&c) == ESP_OK) {
        memcpy(gStats.country, c.cc, 2);
        gStats.country[2] = 0;
        gStats.schan = c.schan;
        gStats.nchan = c.nchan;
    }
    if (esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_SCAN_DONE, onScanDone, nullptr) != ESP_OK) return false;
    return xTaskCreateStaticPinnedToCore(worker, "radio", sizeof gStack, nullptr, kPrio, gStack, &gTcb, kCore) !=
           nullptr;
}

bool poll(ws::ScanGeneration& out) { return gQ && xQueueReceive(gQ, &out, 0) == pdTRUE; }

void getStats(Stats& s) {
    portENTER_CRITICAL(&gStatsMux);
    s = gStats;
    portEXIT_CRITICAL(&gStatsMux);
    TaskHandle_t t = gTask.load();
    s.stackFree = t ? uxTaskGetStackHighWaterMark(t) : 0;
}

void debugInject(char what) {
    if (what == 'T') gDebugTimeoutMs.store(300);  // next scan times out (it needs ~1.6 s)
    if (what == 'F') gDebugFailRead.store(true);  // next scan's record retrieval fails
}

}  // namespace radio
