#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_timer.h>
#include <esp_wifi.h>

// ============================================================================
// STANDALONE ESP-NOW SCANNER (No Wi-Fi router or web app needed)
// Broadcasts PING frames on channel 1 to the OLED Beacon every 300 ms.
// ============================================================================
static const uint8_t  ESPNOW_CHANNEL   = 1;    // Must match esp32-beacon
static const uint32_t PING_INTERVAL_MS = 300;
static const uint32_t PONG_TIMEOUT_MS  = 120;

static const uint8_t BROADCAST_MAC[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

// Shared packet format between Scanner and Beacon
typedef struct __attribute__((packed)) {
  uint8_t  type;       // 1 = PING (Scanner -> Beacon), 2 = PONG (Beacon -> Scanner)
  uint32_t seq;        // Sequence number
  uint32_t lastRttUs;  // Last measured round-trip delay (us)
} RangingPacket;

static volatile bool     pongReceived = false;
static volatile uint32_t pendingSeq   = 0;
static volatile int64_t  pongRxTimeUs = 0;

static uint32_t seqCounter    = 0;
static uint32_t lastValidRtt  = 0;

void handlePong(const uint8_t* data, int len) {
  if (len != sizeof(RangingPacket)) return;

  RangingPacket pkt;
  memcpy(&pkt, data, sizeof(RangingPacket));
  if (pkt.type == 2 && pkt.seq == pendingSeq) {
    pongRxTimeUs = esp_timer_get_time();
    pongReceived = true;
  }
}

#if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
void onDataRecv(const esp_now_recv_info_t* info, const uint8_t* data, int len) {
  (void)info;
  handlePong(data, len);
}
#else
void onDataRecv(const uint8_t* mac, const uint8_t* data, int len) {
  (void)mac;
  handlePong(data, len);
}
#endif

void setup() {
  Serial.begin(115200);
  delay(600);

  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  esp_wifi_set_promiscuous(true);
  esp_wifi_set_channel(ESPNOW_CHANNEL, WIFI_SECOND_CHAN_NONE);
  esp_wifi_set_promiscuous(false);

  if (esp_now_init() != ESP_OK) {
    Serial.println("ERROR: Failed to initialize ESP-NOW! Rebooting...");
    delay(2000);
    ESP.restart();
  }

  esp_now_register_recv_cb(onDataRecv);

  esp_now_peer_info_t peerInfo = {};
  memcpy(peerInfo.peer_addr, BROADCAST_MAC, 6);
  peerInfo.channel = ESPNOW_CHANNEL;
  peerInfo.encrypt = false;

  if (esp_now_add_peer(&peerInfo) != ESP_OK) {
    Serial.println("ERROR: Failed to add ESP-NOW broadcast peer!");
  } else {
    Serial.printf("Standalone ESP32 Scanner ready on channel %u.\n", ESPNOW_CHANNEL);
  }
}

void loop() {
  static uint32_t lastPingMs = 0;
  if (millis() - lastPingMs < PING_INTERVAL_MS) {
    delay(5);
    return;
  }
  lastPingMs = millis();

  seqCounter++;
  pendingSeq   = seqCounter;
  pongReceived = false;

  RangingPacket pingPkt;
  pingPkt.type      = 1;  // PING
  pingPkt.seq       = seqCounter;
  pingPkt.lastRttUs = lastValidRtt;

  int64_t txTimeUs = esp_timer_get_time();
  esp_err_t res = esp_now_send(BROADCAST_MAC, reinterpret_cast<const uint8_t*>(&pingPkt), sizeof(pingPkt));

  if (res == ESP_OK) {
    uint32_t startWait = millis();
    while (!pongReceived && (millis() - startWait < PONG_TIMEOUT_MS)) {
      delayMicroseconds(200);
    }
  }

  if (pongReceived) {
    lastValidRtt = static_cast<uint32_t>(pongRxTimeUs - txTimeUs);
    Serial.printf("[#%lu] PONG received | RTT=%lu us\n",
                  static_cast<unsigned long>(seqCounter),
                  static_cast<unsigned long>(lastValidRtt));
  } else {
    Serial.printf("[#%lu] PONG timeout (Beacon out of range)\n",
                  static_cast<unsigned long>(seqCounter));
  }
}
