#include <Arduino.h>
#include <Wire.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <math.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

// ============================================================================
// OLED HARDWARE CONFIGURATION (0.96" SSD1306 128x64 I2C)
// Classic ESP32 default I2C pins: SDA = GPIO 21, SCL = GPIO 22
// ============================================================================
#define SCREEN_WIDTH   128
#define SCREEN_HEIGHT  64
#define OLED_RESET     -1
#define OLED_I2C_ADDR  0x3C
#define I2C_SDA_PIN    21
#define I2C_SCL_PIN    22

// ============================================================================
// ESP-NOW & RSSI CALIBRATION SETTINGS
// ============================================================================
static const uint8_t ESPNOW_CHANNEL = 1;      // Must match esp32-scanner
static const float   RSSI_AT_1M     = -59.0f; // Measure RSSI at 1.0 m apart to calibrate
static const float   PATH_LOSS_N    = 2.5f;   // 2.0 = open outdoor, 2.5-3.5 = indoor walls
static const float   EMA_ALPHA      = 0.25f;  // Smoothing factor (0.05 - 1.0)
static const uint32_t SIGNAL_TIMEOUT_MS = 3000;

Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET);
static bool oledReady = false;

// Shared packet format between Scanner and Beacon
typedef struct __attribute__((packed)) {
  uint8_t  type;       // 1 = PING (Scanner -> Beacon), 2 = PONG (Beacon -> Scanner)
  uint32_t seq;        // Sequence number
  uint32_t lastRttUs;  // Last round-trip delay measured by Scanner (us)
} RangingPacket;

// Shared runtime state updated from callbacks
static volatile bool     hasSignal     = false;
static volatile int8_t   latestRawRssi = -70;
static volatile uint32_t latestSeq     = 0;
static volatile uint32_t latestRttUs   = 0;
static volatile uint32_t lastRxMs      = 0;
static uint8_t           scannerMac[6] = {0};
static volatile bool     hasScannerMac = false;

static float smoothedRssi = 0.0f;
static bool  emaInitialized = false;

// ----------------------------------------------------------------------------
// Promiscuous RSSI capture (needed for Arduino-ESP32 v2.x / ESP-IDF 4.4)
// ----------------------------------------------------------------------------
#if !defined(ESP_ARDUINO_VERSION_MAJOR) || (ESP_ARDUINO_VERSION_MAJOR < 3)
typedef struct {
  unsigned frame_ctrl : 16;
  unsigned duration_id : 16;
  uint8_t addr1[6];  // Receiver address
  uint8_t addr2[6];  // Sender (Scanner) address
  uint8_t addr3[6];  // Filtering address
  unsigned sequence_ctrl : 16;
} wifi_ieee80211_mac_hdr_t;

void IRAM_ATTR promiscuousRxCb(void* buf, wifi_promiscuous_pkt_type_t type) {
  if (type != WIFI_PKT_MGMT) return;
  const wifi_promiscuous_pkt_t* ppkt = reinterpret_cast<const wifi_promiscuous_pkt_t*>(buf);
  const wifi_ieee80211_mac_hdr_t* hdr = reinterpret_cast<const wifi_ieee80211_mac_hdr_t*>(ppkt->payload);

  if (!hasScannerMac || memcmp(hdr->addr2, scannerMac, 6) == 0) {
    latestRawRssi = static_cast<int8_t>(ppkt->rx_ctrl.rssi);
  }
}
#endif

void ensurePeerRegistered(const uint8_t* mac) {
  if (esp_now_is_peer_exist(mac)) return;

  esp_now_peer_info_t peerInfo = {};
  memcpy(peerInfo.peer_addr, mac, 6);
  peerInfo.channel = ESPNOW_CHANNEL;
  peerInfo.encrypt = false;
  esp_now_add_peer(&peerInfo);
}

void handleIncomingPing(const uint8_t* srcMac, const uint8_t* data, int len) {
  if (len != sizeof(RangingPacket)) return;

  RangingPacket rxPkt;
  memcpy(&rxPkt, data, sizeof(RangingPacket));
  if (rxPkt.type != 1) return;  // Only respond to PING frames

  if (!hasScannerMac) {
    memcpy(scannerMac, srcMac, 6);
    hasScannerMac = true;
  }

  latestSeq   = rxPkt.seq;
  latestRttUs = rxPkt.lastRttUs;
  lastRxMs    = millis();
  hasSignal   = true;

  // Echo PONG immediately so Scanner can measure RTT
  ensurePeerRegistered(srcMac);
  RangingPacket reply;
  reply.type      = 2;
  reply.seq       = rxPkt.seq;
  reply.lastRttUs = 0;
  esp_now_send(srcMac, reinterpret_cast<const uint8_t*>(&reply), sizeof(reply));
}

#if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
void onDataRecv(const esp_now_recv_info_t* info, const uint8_t* data, int len) {
  latestRawRssi = static_cast<int8_t>(info->rx_ctrl->rssi);
  handleIncomingPing(info->src_addr, data, len);
}
#else
void onDataRecv(const uint8_t* mac, const uint8_t* data, int len) {
  handleIncomingPing(mac, data, len);
}
#endif

float estimateDistanceMeters(float rssi) {
  float exponent = (RSSI_AT_1M - rssi) / (10.0f * PATH_LOSS_N);
  float dist = powf(10.0f, exponent);
  if (dist < 0.1f) dist = 0.1f;
  if (dist > 99.9f) dist = 99.9f;
  return dist;
}

const char* getZoneLabel(float distM) {
  if (distM < 1.5f)  return "IMMEDIATE";
  if (distM < 5.0f)  return "NEAR";
  if (distM < 15.0f) return "MID";
  return "FAR";
}

void drawOledWaiting() {
  if (!oledReady) return;
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);

  display.setTextSize(1);
  display.setCursor(0, 0);
  display.print("ESP32 BEACON   [WAIT]");
  display.drawFastHLine(0, 11, 128, SSD1306_WHITE);

  display.setCursor(10, 26);
  display.print("Waiting for Scanner");

  display.setCursor(22, 44);
  display.printf("ESP-NOW Ch: %u", ESPNOW_CHANNEL);

  display.display();
}

void drawOledLive(float distM, float rssiSmooth, uint32_t rttUs) {
  if (!oledReady) return;
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);

  // Header bar
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.print("ESP32 RANGE");
  display.setCursor(74, 0);
  display.print(getZoneLabel(distM));
  display.drawFastHLine(0, 10, 128, SSD1306_WHITE);

  // Big distance readout
  display.setTextSize(2);
  display.setCursor(0, 16);
  display.printf("%.2f m", distM);

  // Signal strength bar (maps -95..-35 dBm to 0..124 px)
  int barW = static_cast<int>(((rssiSmooth - (-95.0f)) / 60.0f) * 124.0f);
  if (barW < 2) barW = 2;
  if (barW > 124) barW = 124;
  display.drawRect(0, 39, 128, 9, SSD1306_WHITE);
  display.fillRect(2, 41, barW, 5, SSD1306_WHITE);

  // Footer metrics
  display.setTextSize(1);
  display.setCursor(0, 54);
  display.printf("RSSI:%d", static_cast<int>(roundf(rssiSmooth)));
  display.setCursor(62, 54);
  display.printf("RTT:%luus", static_cast<unsigned long>(rttUs));

  display.display();
}

void setup() {
  Serial.begin(115200);
  delay(600);

  // Initialize I2C OLED
  Wire.begin(I2C_SDA_PIN, I2C_SCL_PIN);
  if (display.begin(SSD1306_SWITCHCAPVCC, OLED_I2C_ADDR)) {
    oledReady = true;
    drawOledWaiting();
    Serial.println("SSD1306 OLED initialized.");
  } else {
    Serial.println("WARNING: SSD1306 OLED not found at 0x3C (check SDA=21, SCL=22).");
  }

  // Configure standalone Wi-Fi STA on fixed ESP-NOW channel
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  esp_wifi_set_promiscuous(true);
  esp_wifi_set_channel(ESPNOW_CHANNEL, WIFI_SECOND_CHAN_NONE);

#if !defined(ESP_ARDUINO_VERSION_MAJOR) || (ESP_ARDUINO_VERSION_MAJOR < 3)
  esp_wifi_set_promiscuous_rx_cb(&promiscuousRxCb);
#else
  esp_wifi_set_promiscuous(false);
#endif

  if (esp_now_init() != ESP_OK) {
    Serial.println("ERROR: Failed to initialize ESP-NOW! Rebooting...");
    delay(2000);
    ESP.restart();
  }

  esp_now_register_recv_cb(onDataRecv);
  Serial.printf("ESP32 Beacon + OLED ready on ESP-NOW channel %u.\n", ESPNOW_CHANNEL);
}

void loop() {
  static uint32_t lastRefreshMs = 0;
  if (millis() - lastRefreshMs < 200) {
    delay(10);
    return;
  }
  lastRefreshMs = millis();

  if (!hasSignal || (millis() - lastRxMs > SIGNAL_TIMEOUT_MS)) {
    emaInitialized = false;
    drawOledWaiting();
    return;
  }

  float raw = static_cast<float>(latestRawRssi);
  if (!emaInitialized) {
    smoothedRssi = raw;
    emaInitialized = true;
  } else {
    smoothedRssi = EMA_ALPHA * raw + (1.0f - EMA_ALPHA) * smoothedRssi;
  }

  float distM = estimateDistanceMeters(smoothedRssi);
  uint32_t rttUs = latestRttUs;

  drawOledLive(distM, smoothedRssi, rttUs);

  Serial.printf("[#%lu] Dist=%.2f m | RSSI=%.1f dBm (raw %d) | RTT=%lu us\n",
                static_cast<unsigned long>(latestSeq),
                distM,
                smoothedRssi,
                static_cast<int>(latestRawRssi),
                static_cast<unsigned long>(rttUs));
}
