#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>

#include <cstring>

// Charles receiver MAC.
static uint8_t PEER_MAC[6] = {0xB4, 0x3A, 0x45, 0x80, 0xAA, 0x5C};

constexpr size_t BUTTON_COUNT = 6;
constexpr uint8_t BUTTON_PINS[BUTTON_COUNT] = {2, 3, 4, 5, 6, 7};
constexpr uint8_t ENCODER_A_PIN = 8;
constexpr uint8_t ENCODER_B_PIN = 9;
constexpr uint8_t ENCODER_SW_PIN = 10;
constexpr int8_t ENCODER_DIRECTION_SIGN = 1;
constexpr int8_t ENCODER_TRANSITIONS_PER_DETENT = 4;

constexpr uint32_t SEND_HEARTBEAT_MS = 150;
constexpr uint32_t BUTTON_DEBOUNCE_MS = 20;

struct __attribute__((packed)) EspNowMessage {
  uint32_t seq;
  uint32_t uptimeMs;
  int32_t encoderPosition;
  int16_t encoderDelta;
  uint8_t buttonsMask;
  uint8_t encoderPressed;
};

uint32_t gSeq = 0;
uint32_t gLastSendMs = 0;
uint8_t gStableButtonState[BUTTON_COUNT] = {1, 1, 1, 1, 1, 1};
uint8_t gLastRawButtonState[BUTTON_COUNT] = {1, 1, 1, 1, 1, 1};
uint32_t gLastButtonChangeMs[BUTTON_COUNT] = {0};
uint8_t gPrevEncoderAB = 0;
int32_t gEncoderPosition = 0;
int16_t gPendingEncoderDelta = 0;
int8_t gEncoderTransitionAccum = 0;

static const int8_t ENCODER_TRANSITION_TABLE[16] = {0,  -1, 1, 0, 1, 0, 0,  -1,
                                                    -1, 0,  0, 1, 0, 1, -1, 0};

static void printMac(const uint8_t* mac) {
  char macStr[18];
  snprintf(macStr, sizeof(macStr), "%02X:%02X:%02X:%02X:%02X:%02X", mac[0],
           mac[1], mac[2], mac[3], mac[4], mac[5]);
  Serial.print(macStr);
}

static void onDataSent(const esp_now_send_info_t* txInfo,
                       esp_now_send_status_t status) {
  Serial.print("Send to ");
  if (txInfo && txInfo->des_addr) {
    printMac(txInfo->des_addr);
  } else {
    Serial.print("unknown");
  }
  Serial.print(" -> ");
  Serial.println(status == ESP_NOW_SEND_SUCCESS ? "ok" : "failed");
}

static bool initEspNow() {
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();

  if (esp_now_init() != ESP_OK) {
    Serial.println("ESP-NOW init failed");
    return false;
  }

  Serial.print("Local MAC: ");
  Serial.println(WiFi.macAddress());

  esp_now_register_send_cb(onDataSent);

  esp_now_peer_info_t peerInfo = {};
  memcpy(peerInfo.peer_addr, PEER_MAC, sizeof(PEER_MAC));
  peerInfo.channel = 0;
  peerInfo.encrypt = false;

  if (!esp_now_is_peer_exist(PEER_MAC)) {
    if (esp_now_add_peer(&peerInfo) != ESP_OK) {
      Serial.println("Failed to add peer");
      return false;
    }
  }

  Serial.print("ESP-NOW ready. Peer MAC: ");
  printMac(PEER_MAC);
  Serial.println();
  return true;
}

static void initInputs() {
  for (size_t i = 0; i < BUTTON_COUNT; ++i) {
    pinMode(BUTTON_PINS[i], INPUT_PULLUP);
    uint8_t raw = static_cast<uint8_t>(digitalRead(BUTTON_PINS[i]));
    gStableButtonState[i] = raw;
    gLastRawButtonState[i] = raw;
    gLastButtonChangeMs[i] = millis();
  }

  pinMode(ENCODER_A_PIN, INPUT_PULLUP);
  pinMode(ENCODER_B_PIN, INPUT_PULLUP);
  pinMode(ENCODER_SW_PIN, INPUT_PULLUP);

  uint8_t a = static_cast<uint8_t>(digitalRead(ENCODER_A_PIN));
  uint8_t b = static_cast<uint8_t>(digitalRead(ENCODER_B_PIN));
  gPrevEncoderAB = static_cast<uint8_t>((a << 1) | b);
}

static bool updateButtonsAndEncoder() {
  bool changed = false;
  uint32_t now = millis();

  for (size_t i = 0; i < BUTTON_COUNT; ++i) {
    uint8_t raw = static_cast<uint8_t>(digitalRead(BUTTON_PINS[i]));
    if (raw != gLastRawButtonState[i]) {
      gLastRawButtonState[i] = raw;
      gLastButtonChangeMs[i] = now;
    }

    if ((now - gLastButtonChangeMs[i]) >= BUTTON_DEBOUNCE_MS &&
        gStableButtonState[i] != raw) {
      gStableButtonState[i] = raw;
      changed = true;
    }
  }

  uint8_t a = static_cast<uint8_t>(digitalRead(ENCODER_A_PIN));
  uint8_t b = static_cast<uint8_t>(digitalRead(ENCODER_B_PIN));
  uint8_t currentAB = static_cast<uint8_t>((a << 1) | b);
  uint8_t index = static_cast<uint8_t>((gPrevEncoderAB << 2) | currentAB);
  int8_t step = ENCODER_TRANSITION_TABLE[index];

  if (step != 0) {
    gEncoderTransitionAccum =
        static_cast<int8_t>(gEncoderTransitionAccum + step);

    while (gEncoderTransitionAccum >= ENCODER_TRANSITIONS_PER_DETENT) {
      gEncoderTransitionAccum = static_cast<int8_t>(
          gEncoderTransitionAccum - ENCODER_TRANSITIONS_PER_DETENT);
      gEncoderPosition += ENCODER_DIRECTION_SIGN;
      gPendingEncoderDelta += ENCODER_DIRECTION_SIGN;
      changed = true;
    }

    while (gEncoderTransitionAccum <= -ENCODER_TRANSITIONS_PER_DETENT) {
      gEncoderTransitionAccum = static_cast<int8_t>(
          gEncoderTransitionAccum + ENCODER_TRANSITIONS_PER_DETENT);
      gEncoderPosition -= ENCODER_DIRECTION_SIGN;
      gPendingEncoderDelta -= ENCODER_DIRECTION_SIGN;
      changed = true;
    }
  }

  gPrevEncoderAB = currentAB;
  return changed;
}

static uint8_t buildButtonsMask() {
  uint8_t mask = 0;
  for (size_t i = 0; i < BUTTON_COUNT; ++i) {
    bool pressed = (gStableButtonState[i] == LOW);
    if (pressed) {
      mask |= static_cast<uint8_t>(1u << i);
    }
  }
  return mask;
}

static void sendRemoteState() {
  EspNowMessage msg = {};
  msg.seq = ++gSeq;
  msg.uptimeMs = millis();
  msg.encoderPosition = gEncoderPosition;
  msg.encoderDelta = gPendingEncoderDelta;
  msg.buttonsMask = buildButtonsMask();
  msg.encoderPressed = static_cast<uint8_t>(digitalRead(ENCODER_SW_PIN) == LOW);

  esp_err_t result =
      esp_now_send(PEER_MAC, reinterpret_cast<uint8_t*>(&msg), sizeof(msg));
  if (result != ESP_OK) {
    Serial.print("esp_now_send error: ");
    Serial.println(result);
  }

  Serial.print("tx seq=");
  Serial.print(msg.seq);
  Serial.print(" buttons=0b");
  Serial.print(msg.buttonsMask, BIN);
  Serial.print(" encPos=");
  Serial.print(msg.encoderPosition);
  Serial.print(" encDelta=");
  Serial.print(msg.encoderDelta);
  Serial.print(" encBtn=");
  Serial.println(msg.encoderPressed);

  gPendingEncoderDelta = 0;
  gLastSendMs = millis();
}

void setup() {
  Serial.begin(115200);
  delay(800);

  Serial.println();
  Serial.println("ESP-NOW remote booting...");
  if (!initEspNow()) {
    Serial.println("Setup failed. Rebooting in 3 seconds...");
    delay(3000);
    ESP.restart();
  }

  initInputs();
  Serial.println("Role: TX-only remote");
}

void loop() {
  bool stateChanged = updateButtonsAndEncoder();
  uint32_t now = millis();
  if (stateChanged || (now - gLastSendMs) >= SEND_HEARTBEAT_MS) {
    sendRemoteState();
  }

  delay(2);
}
