#include <Arduino.h>
#include <WiFi.h>
#include <atomic>
#include <lwip/sockets.h>
#include <errno.h>
#include "wp_wifi.h"
#include "fw_log.h"
#include "ble_bridge.h"
#include "media_store.h"

// BLE supplies two independent random 32-character hex strings: WPA2 key and TCP token.
#include <esp_wifi.h>
#include <esp_heap_caps.h>
#include "battery_data.h"
// Loop owns connection lifetime and flash. Only the reader consumes TCP body data.
namespace {
enum Phase { Idle, Requested, Waiting, Header, Body, Verify, Finish };
std::atomic<Phase> phase{Idle};
std::atomic<bool> cancelPending{false};
portMUX_TYPE guard = portMUX_INITIALIZER_UNLOCKED;
char secret[65];
WiFiServer server(47321);
WiFiClient peer;
wifi_mode_t previous;
uint32_t started, last, total, used, transferStart;
alignas(4) uint8_t page[4096];
uint32_t written, reportAt, reportBytes, flashMs;
constexpr uint32_t idleLimit = 45000;
constexpr uint32_t ringSize = 256u*1024u;
uint8_t *ring=nullptr;
std::atomic<uint32_t> rxEnd{0}, consumed{0}, rxTime{0};
std::atomic<bool> stopRx{false}, doneRx{true};
std::atomic<int> rxError{0};
int bodyFd;
bool oldReconnect;
uint32_t lastReportRx;

// Single producer/single consumer. Absolute file offsets avoid wrap ambiguity.
void readBody(void *) {
    uint32_t pos=32;
    while (pos<total && !stopRx.load()) {
        uint32_t freeBytes=ringSize-(pos-consumed.load());
        if (!freeBytes) { vTaskDelay(1); continue; }
        uint32_t idx=pos%ringSize;
        uint32_t len=min(freeBytes,min(ringSize-idx,total-pos));
        int n=::recv(bodyFd,ring+idx,len,MSG_DONTWAIT);
        if (n>0) {
            pos+=n; rxTime=millis(); rxEnd=pos;
        } else if (n<0 && (errno==EAGAIN || errno==EWOULDBLOCK || errno==EINTR)) {
            vTaskDelay(1);
        } else { rxError=n==0 ? -1 : errno; break; }
    }
    doneRx=true;
    vTaskDelete(nullptr);
}
void releaseRing() {
    stopRx=true;
    while (!doneRx.load()) delay(1);
    if (ring) heap_caps_free(ring);
    ring=nullptr;
}
void startReader() {
    lastReportRx=32;
    ring=(uint8_t*)heap_caps_malloc(ringSize,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if (!ring) return;
    memcpy(ring,page,32);
    rxEnd=32; consumed=0; rxTime=millis(); rxError=0;
    bodyFd=peer.fd(); stopRx=false; doneRx=false;
    if (xTaskCreatePinnedToCore(readBody,"wp_rx",4096,nullptr,3,nullptr,0)!=pdPASS) {
        doneRx=true; releaseRing();
    }
}
uint32_t receivedBytes() { return ring ? rxEnd.load() : written+used; }

void report(uint32_t now) {
    uint32_t dt=now-reportAt;
    if (dt<3000) return;
    wifi_sta_list_t stations{};
    int signalDbm=(esp_wifi_ap_get_sta_list(&stations)==ESP_OK && stations.num) ? stations.sta[0].rssi : 0;
    uint32_t rx=receivedBytes();
    uint32_t stamp=ring ? rxTime.load() : last;
    LOGI("[wpwifi] rx=%lu written=%lu/%lu speed=%lu KiB/s net=%lu KiB/s queue=%lu flash=%lu/%lu ms idle=%lu ms rssi=%d\n",
         (unsigned long)rx,(unsigned long)written,(unsigned long)total,
         (unsigned long)(uint64_t(written-reportBytes)*1000/dt/1024),
         (unsigned long)(uint64_t(rx-lastReportRx)*1000/dt/1024),(unsigned long)(rx-written),
         (unsigned long)flashMs,(unsigned long)dt,(unsigned long)(millis()-stamp),signalDbm);
    lastReportRx=rx;
    reportAt=now; reportBytes=written; flashMs=0;
}

void shutdownAp() {
    if ((phase == Body || phase == Verify) && media_store_upload_active())
        media_store_upload_abort("wifi interrupted");
    LOGI("[wpwifi] closing phase=%u received=%lu written=%lu cancel=%d\n", (unsigned)phase.load(),
         (unsigned long)(phase>=Body ? receivedBytes() : 0), (unsigned long)(phase>=Body ? written : 0), int(cancelPending.load()));
    releaseRing();
    peer.stop(); server.end();
    WiFi.softAPdisconnect(true);
    WiFi.mode(previous);
    WiFi.setAutoReconnect(oldReconnect);
    if (previous==WIFI_STA || previous==WIFI_AP_STA) battery_data_resume_sta();
    portENTER_CRITICAL(&guard);
    memset(secret,0,sizeof(secret));
    phase = Idle;
    portEXIT_CRITICAL(&guard);
}
uint16_t le16(const uint8_t *p) { return p[0] | (uint16_t(p[1])<<8); }
// Short reads and erase backpressure leave the partial page intact.
bool receive(uint32_t goal) {
    if (used == goal) return true;
    // Use the same unbuffered receive path for header and payload.
    while (used < goal) {
        int got = ::recv(peer.fd(), page+used, goal-used, MSG_DONTWAIT);
        if (got > 0) { used += got; last = millis(); continue; }
        if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return false;
        LOGI("[wpwifi] socket closed ret=%d errno=%d\n",got,got<0 ? errno : 0);
        shutdownAp(); return false;
    }
    return used == goal;
}
}

bool wp_wifi_active() { return phase != Idle; }
bool wp_wifi_request(const char *key) {
    if (!key || strlen(key)!=64 || strspn(key,"0123456789abcdef")!=64 || media_store_upload_active()) return false;
    portENTER_CRITICAL(&guard);
    bool ok = phase == Idle;
    if (ok) {
        memcpy(secret,key,65); cancelPending=false; phase=Requested;
    }
    portEXIT_CRITICAL(&guard);
    return ok;
}
void wp_wifi_cancel(const char *token) {
    portENTER_CRITICAL(&guard);
    if (phase!=Idle && !strcmp(secret+32,token)) cancelPending=true;
    portEXIT_CRITICAL(&guard);
}
void wp_wifi_tick() {
    if (phase==Idle) return;
    if (phase==Requested) {
        previous=WiFi.getMode();
        char ssid[24], pass[33];
        snprintf(ssid,sizeof(ssid),"XiaoE-%06lX",(unsigned long)(ESP.getEfuseMac()>>24)&0xffffffUL);
        memcpy(pass,secret,32);pass[32]=0;
        WiFi.persistent(false);
        oldReconnect=WiFi.getAutoReconnect();
        WiFi.setAutoReconnect(false);
        // Avoid background station scans and channel changes while serving the phone.
        if (cancelPending || !WiFi.mode(WIFI_AP) || !WiFi.softAP(ssid,pass,6,0,1)) {
            ble_bridge_send_ack("wp_ready",false,"ap failed"); shutdownAp(); return;
        }
        server.begin();
        if (!server) {ble_bridge_send_ack("wp_ready",false,"listen failed");shutdownAp();return;}
        started=last=millis(); phase=Waiting;
        char msg[64];
        snprintf(msg,sizeof(msg),"%.8s:%s:%s",secret+32,ssid,WiFi.softAPIP().toString().c_str());
        LOGI("[wpwifi] ready ssid=%s\n",ssid);
        ble_bridge_send_ack("wp_ready",true,msg);
        return;
    }
    const uint32_t now=millis();
    if (phase==Finish) {
        if (now-last>1200 || cancelPending || !peer.connected()) shutdownAp();
        return;
    }
    if (phase==Body) {
        if (ring) {
            int err=rxError.load();
            if (err) { LOGI("[wpwifi] reader stopped err=%d\n",err); shutdownAp(); return; }
            uint32_t stamp=rxTime.load();
            if (int32_t(stamp-last)>0 && int32_t(now-stamp)>=0) last=stamp;
        }
        report(now);
    }
    if (cancelPending || now-started>600000 || (phase!=Verify && now-last>(phase==Waiting ? 75000u : phase==Body ? idleLimit : 15000u))) {
        LOGI("[wpwifi] stop age=%lu idle=%lu ms cancel=%d\n",(unsigned long)(now-started),(unsigned long)(now-last),int(cancelPending.load()));
        shutdownAp();return;
    }
    if (phase==Waiting) {
        peer=server.accept();
        if (!peer) return;
        if (peer.localIP()!=WiFi.softAPIP()) { peer.stop();return; }
        peer.setNoDelay(true); used=0; last=now; phase=Header;
    }
    if (phase==Verify) {
        if (media_store_upload_active()) return;
        const auto *clip=media_store_clip();
        bool ok=clip && clip->valid && clip->total==total && media_store_upload_got()==total;
        uint32_t elapsed=millis()-transferStart;
        peer.write(uint8_t(ok?2:0)); last=millis(); phase=Finish;
        LOGI("[wpwifi] ok=%d bytes=%lu elapsed=%lu ms speed=%lu KiB/s\n",int(ok),(unsigned long)total,(unsigned long)elapsed,
             (unsigned long)(elapsed ? uint64_t(total)*1000/elapsed/1024 : 0));
        return;
    }
    if (phase==Header) {
        if (!receive(64)) return;
        const uint8_t *h=page+32;
        uint32_t payload=le16(h+16) | (uint32_t(le16(h+18))<<16);
        if (memcmp(page,secret+32,32) || memcmp(h,"WPAK",4) || h[4]!=2 || h[5]>1 || h[6]<1 || h[6]>MEDIA_FMT_RAW565 ||
            le16(h+8)!=172 || le16(h+10)!=320 || !le16(h+14) || le16(h+14)>MEDIA_VIDEO_FRAMES ||
            payload<64 || payload>media_store_capacity() || payload+32>media_store_capacity()) { shutdownAp();return; }
        if (h[6]==MEDIA_FMT_RAW565 && (h[5]!=MEDIA_KIND_ANIM || !le16(h+12) || le16(h+12)>30 ||
            payload!=le16(h+14)*(172u*320u*2u+4u))) { shutdownAp(); return; }
        total=payload+32;transferStart=millis();
        LOGI("[wpwifi] receiving %lu bytes\n",(unsigned long)total);
        char why[40];
        if (media_store_upload_active() || !media_store_upload_begin(total,why,sizeof(why),true)) {shutdownAp();return;}
        written=reportBytes=flashMs=0;reportAt=transferStart;
        memmove(page,h,32);used=32;phase=Body;last=millis();
        startReader();
        LOGI("[wpwifi] AP-only prev=%d buffer=%lu KiB\n",int(previous),(unsigned long)(ring ? ringSize/1024 : 0));
        if (peer.write(uint8_t(1))!=1) shutdownAp();
        return;
    }
    if (!media_store_upload_active()) {shutdownAp();return;}
    for (int i=0;i<4;i++) {
        uint32_t goal=min(uint32_t(4096),total-media_store_upload_got());
        if (ring) {
            if (rxEnd.load()-written<goal) return;
            // Ring size is a multiple of the flash page; only the final page can be short.
            memcpy(page,ring+(written%ringSize),goal);
        } else if (!receive(goal)) return;
        const uint32_t before=millis();
        int r=media_store_write_page(page,goal);
        flashMs+=millis()-before;
        if (r<0) {LOGELN("[wpwifi] flash write failed");shutdownAp();return;}
        if (!r) return;
        written+=goal;used=0;last=millis();
        if (ring) consumed=written;
        if (media_store_upload_got()==total) {phase=Verify;return;}
    }
}
