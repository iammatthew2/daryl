#include <Arduino.h>
#include <WiFi.h>
#include <driver/gpio.h>
#include <esp_now.h>
#include <esp_sleep.h>

#include <cstring>

// Broadcast destination MAC for ESP-NOW.
static uint8_t BROADCAST_MAC[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

constexpr size_t BUTTON_COUNT = 5;
constexpr uint8_t BUTTON_PINS[BUTTON_COUNT] = {2, 21, 22, 23, 16};
// 3-pin encoder wiring: LEFT (A/CLK)=GPIO19, RIGHT (B/DT)=GPIO20,
// MIDDLE (COMMON)=GND.
constexpr uint8_t ENCODER_LEFT_PIN = 19;
constexpr uint8_t ENCODER_RIGHT_PIN = 20;
// Encoder push switch is disabled in this build.
constexpr int8_t ENCODER_SW_PIN = -1;
constexpr int8_t ENCODER_DIRECTION_SIGN = 1;
constexpr int8_t ENCODER_TRANSITIONS_PER_DETENT = 4;

constexpr uint32_t SEND_HEARTBEAT_MS = 1000;
constexpr uint32_t BUTTON_DEBOUNCE_MS = 20;
constexpr uint32_t DEEP_SLEEP_IDLE_MS = 60000;
constexpr uint32_t SLEEP_WARNING_MS = 55000;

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
uint32_t gLastActivityMs = 0;
bool gSleepWarningSent = false;
uint8_t gStableButtonState[BUTTON_COUNT] = {1, 1, 1, 1, 1};
uint8_t gLastRawButtonState[BUTTON_COUNT] = {1, 1, 1, 1, 1};
uint32_t gLastButtonChangeMs[BUTTON_COUNT] = {0};
uint8_t gPrevEncoderAB = 0;
int32_t gEncoderPosition = 0;
int16_t gPendingEncoderDelta = 0;
int8_t gEncoderTransitionAccum = 0;

static const int8_t ENCODER_TRANSITION_TABLE[16] = {0,  -1, 1, 0, 1, 0, 0,  -1,
                                                    -1, 0,  0, 1, 0, 1, -1, 0};

static uint8_t readEncoderPressed() {
  if (ENCODER_SW_PIN < 0) {
    return 0;
  }

  return static_cast<uint8_t>(
      digitalRead(static_cast<uint8_t>(ENCODER_SW_PIN)) == LOW);
}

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
  memcpy(peerInfo.peer_addr, BROADCAST_MAC, sizeof(BROADCAST_MAC));
  peerInfo.channel = 0;
  peerInfo.encrypt = false;

  if (!esp_now_is_peer_exist(BROADCAST_MAC)) {
    if (esp_now_add_peer(&peerInfo) != ESP_OK) {
      Serial.println("Failed to add peer");
      return false;
    }
  }

  Serial.print("ESP-NOW ready. Destination MAC: ");
  printMac(BROADCAST_MAC);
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

  pinMode(ENCODER_LEFT_PIN, INPUT_PULLUP);
  pinMode(ENCODER_RIGHT_PIN, INPUT_PULLUP);
  if (ENCODER_SW_PIN >= 0) {
    pinMode(static_cast<uint8_t>(ENCODER_SW_PIN), INPUT_PULLUP);
  }

  uint8_t a = static_cast<uint8_t>(digitalRead(ENCODER_LEFT_PIN));
  uint8_t b = static_cast<uint8_t>(digitalRead(ENCODER_RIGHT_PIN));
  gPrevEncoderAB = static_cast<uint8_t>((a << 1) | b);

  Serial.print("Encoder pins L/R=");
  Serial.print(ENCODER_LEFT_PIN);
  Serial.print("/");
  Serial.print(ENCODER_RIGHT_PIN);
  Serial.print(" initialAB=");
  Serial.println(gPrevEncoderAB, BIN);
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

  uint8_t a = static_cast<uint8_t>(digitalRead(ENCODER_LEFT_PIN));
  uint8_t b = static_cast<uint8_t>(digitalRead(ENCODER_RIGHT_PIN));
  uint8_t currentAB = static_cast<uint8_t>((a << 1) | b);
  uint8_t index = static_cast<uint8_t>((gPrevEncoderAB << 2) | currentAB);
  int8_t step = ENCODER_TRANSITION_TABLE[index];

  if (step != 0) {
    Serial.print("enc ab ");
    Serial.print(gPrevEncoderAB, BIN);
    Serial.print("->");
    Serial.print(currentAB, BIN);
    Serial.print(" step=");
    Serial.println(step);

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
  msg.encoderPressed = readEncoderPressed();

  esp_err_t result = esp_now_send(
      BROADCAST_MAC, reinterpret_cast<uint8_t*>(&msg), sizeof(msg));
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

static void sendSleepWarning() {
  EspNowMessage msg = {};
  msg.seq = ++gSeq;
  msg.uptimeMs = millis();
  msg.encoderPosition = gEncoderPosition;
  msg.encoderDelta = 0;
  msg.buttonsMask = (1u << 5);  // bit 5 = sleep warning virtual button
  msg.encoderPressed = 0;

  esp_now_send(BROADCAST_MAC, reinterpret_cast<uint8_t*>(&msg), sizeof(msg));
  Serial.println("tx sleep warning (buttons bit 5)");
}

static void enterDeepSleep() {
  Serial.println("entering deep sleep (wake with GPIO 2 button)");
  Serial.flush();
  esp_deep_sleep_enable_gpio_wakeup(1ULL << GPIO_NUM_2,
                                    ESP_GPIO_WAKEUP_GPIO_LOW);
  esp_deep_sleep_start();
}

static void printWakeupReason() {
  esp_sleep_wakeup_cause_t reason = esp_sleep_get_wakeup_cause();
  switch (reason) {
    case ESP_SLEEP_WAKEUP_GPIO:
      Serial.println("Wake reason: GPIO");
      break;
    case ESP_SLEEP_WAKEUP_TIMER:
      Serial.println("Wake reason: timer");
      break;
    default:
      Serial.print("Wake reason: ");
      Serial.println(static_cast<int>(reason));
      break;
  }
}

void setup() {
  Serial.begin(115200);
  delay(800);

  Serial.println();
  printWakeupReason();
  Serial.println("ESP-NOW remote booting...");
  if (!initEspNow()) {
    Serial.println("Setup failed. Rebooting in 3 seconds...");
    delay(3000);
    ESP.restart();
  }

  initInputs();
  gLastActivityMs = millis();
  Serial.println("Role: TX-only remote");
}

void loop() {
  bool stateChanged = updateButtonsAndEncoder();
  uint32_t now = millis();

  if (stateChanged) {
    gLastActivityMs = now;
    gSleepWarningSent = false;
  }

  if (stateChanged || (now - gLastSendMs) >= SEND_HEARTBEAT_MS) {
    sendRemoteState();
  }

  uint32_t idleMs = now - gLastActivityMs;
  if (idleMs >= DEEP_SLEEP_IDLE_MS) {
    enterDeepSleep();
  } else if (!gSleepWarningSent && idleMs >= SLEEP_WARNING_MS) {
    sendSleepWarning();
    gSleepWarningSent = true;
  }

  delay(2);
}
