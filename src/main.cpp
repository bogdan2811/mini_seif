#include <Arduino.h>
#include <Wire.h>
#include <SPI.h>
#include <MFRC522.h>
#include <Keypad.h>
#include <LiquidCrystal_I2C.h>
#include <TimerOne.h>
#include <string.h>

const uint8_t SERVO_PIN = 6; // PD6
const uint8_t LED_RED_PIN = 4; // PD4
const uint8_t LED_GREEN_PIN = 5; // PD5
const uint8_t LED_BLUE_PIN = 8; // PB0
const uint8_t BUZZER_PIN = 9; // PB1
const uint8_t RFID_SS_PIN = 10; // PB2
const uint8_t RFID_RST_PIN = A0; // PC0

const uint8_t LCD_ADDRESS = 0x27;
const uint8_t LCD_COLUMNS = 16;
const uint8_t LCD_ROWS = 2;

const bool RGB_LED_COMMON_ANODE = false;

const unsigned long APP_TIMER_TICK_US = 1000;
const unsigned long OPEN_WINDOW_MS = 10000;
const unsigned long LOCKOUT_MS = 30000;
const unsigned long PASSWORD_OK_MS = 2000;
const unsigned long RFID_OK_MS = 2000;
const unsigned long LOCK_MESSAGE_MS = 1500;
const unsigned long UNLOCK_MESSAGE_MS = 1500;
const unsigned long ERROR_FEEDBACK_MS = 1200;
const unsigned long SUCCESS_FEEDBACK_MS = 650;
const unsigned long OPEN_RFID_COOLDOWN_MS = 1200;
const unsigned long SERVO_MOVE_HOLD_MS = 700;

const unsigned int SERVO_MIN_US = 1000; // -90 grade
const unsigned int SERVO_CENTER_US = 1500;
const unsigned int SERVO_MAX_US = 2000; // +90 grade
const unsigned int SERVO_PERIOD_US = 20000;
const unsigned int SERVO_DEGREES_RANGE = 180;
const unsigned int SERVO_STEP_DEGREES = 145;
const bool SERVO_CLOCKWISE_INCREASES_PULSE = true;

const uint8_t PASSWORD_LENGTH = 6;
const uint8_t MAX_FAILED_ATTEMPTS = 3;
const byte MAX_UID_SIZE = 10;

const byte KEYPAD_ROWS = 4;
const byte KEYPAD_COLUMNS = 4;

char keypadKeys[KEYPAD_ROWS][KEYPAD_COLUMNS] = {
  {'1', '4', '7', '*'},
  {'2', '5', '8', '0'},
  {'3', '6', '9', '#'},
  {'A', 'B', 'C', 'D'}
};

byte keypadRowPins[KEYPAD_ROWS] = {0, 1, 2, 3}; // PD0, PD1, PD2, PD3
byte keypadColumnPins[KEYPAD_COLUMNS] = {A1, A2, A3, 7}; // PC1, PC2, PC3, PD7

MFRC522 rfid(RFID_SS_PIN, RFID_RST_PIN);
Keypad keypad = Keypad(makeKeymap(keypadKeys), keypadRowPins, keypadColumnPins,
                       KEYPAD_ROWS, KEYPAD_COLUMNS);
LiquidCrystal_I2C lcd(LCD_ADDRESS, LCD_COLUMNS, LCD_ROWS);

enum AuthMode : uint8_t {
  AUTH_NONE,
  AUTH_PASSWORD,
  AUTH_RFID,
  AUTH_PASSWORD_OR_RFID
};

enum AppState : uint8_t {
  STATE_IDLE,
  STATE_CONFIG_MENU,
  STATE_CONFIG_PASSWORD,
  STATE_CONFIG_RFID,
  STATE_OPEN_ENTRY,
  STATE_TIMED_MESSAGE,
  STATE_ERROR_FEEDBACK,
  STATE_LOCKOUT
};

enum LedColor : uint8_t {
  LED_COLOR_OFF,
  LED_COLOR_RED,
  LED_COLOR_GREEN,
  LED_COLOR_YELLOW
};

enum AfterMessageAction : uint8_t {
  AFTER_MESSAGE_IDLE,
  AFTER_MESSAGE_CONFIG_RFID
};

enum FailureReturn : uint8_t {
  FAILURE_RETURN_IDLE,
  FAILURE_RETURN_OPEN_ENTRY,
  FAILURE_RETURN_LOCKOUT
};

enum BuzzerPattern : uint8_t {
  BUZZER_PATTERN_NONE,
  BUZZER_PATTERN_ERROR,
  BUZZER_PATTERN_SUCCESS
};

AuthMode authMode = AUTH_NONE;
AuthMode pendingAuthMode = AUTH_NONE;
AppState appState = STATE_IDLE;
AfterMessageAction afterMessageAction = AFTER_MESSAGE_IDLE;
FailureReturn failureReturn = FAILURE_RETURN_IDLE;
BuzzerPattern buzzerPattern = BUZZER_PATTERN_NONE;

char configuredPassword[PASSWORD_LENGTH + 1] = {0};
char pendingPassword[PASSWORD_LENGTH + 1] = {0};
char enteredPassword[PASSWORD_LENGTH + 1] = {0};
uint8_t enteredPasswordLength = 0;

byte configuredUid[MAX_UID_SIZE] = {0};
byte configuredUidSize = 0;
bool passwordConfigured = false;
bool rfidConfigured = false;

uint8_t failedAttempts = 0;
uint8_t lastDisplayedOpenSeconds = 255;
uint8_t lastDisplayedLockoutSeconds = 255;

unsigned int activeServoPulseUs = SERVO_CENTER_US;
unsigned long lastServoPulseUs = 0;
unsigned long servoPulseUntilMs = 0;
unsigned long openDeadlineMs = 0;
unsigned long lockoutUntilMs = 0;
unsigned long timedMessageUntilMs = 0;
unsigned long errorFeedbackUntilMs = 0;
unsigned long lastOpenRfidAttemptMs = 0;
unsigned long buzzerStartedMs = 0;
unsigned long lastBuzzerToggleUs = 0;
volatile unsigned long appTimerMs = 0;
bool buzzerState = false;

void onAppTimerTick() {
  appTimerMs++;
}

unsigned long appMillis() {
  noInterrupts();
  const unsigned long value = appTimerMs;
  interrupts();
  return value;
}

bool timeReached(const unsigned long deadlineMs) {
  return (long)(appMillis() - deadlineMs) >= 0;
}

uint8_t remainingSecondsUntil(const unsigned long deadlineMs) {
  const long remainingMs = (long)(deadlineMs - appMillis());
  if (remainingMs <= 0) {
    return 0;
  }

  return (uint8_t)((remainingMs + 999L) / 1000L);
}

bool isDigitKey(const char key) {
  return key >= '0' && key <= '9';
}

void setRgbPin(const uint8_t pin, const bool on) {
  const uint8_t activeLevel = RGB_LED_COMMON_ANODE ? LOW : HIGH;
  const uint8_t inactiveLevel = RGB_LED_COMMON_ANODE ? HIGH : LOW;
  digitalWrite(pin, on ? activeLevel : inactiveLevel);
}

void setStatusLed(const LedColor color) {
  setRgbPin(LED_RED_PIN, color == LED_COLOR_RED || color == LED_COLOR_YELLOW);
  setRgbPin(LED_GREEN_PIN, color == LED_COLOR_GREEN || color == LED_COLOR_YELLOW);
  setRgbPin(LED_BLUE_PIN, false);
}

void showTwoLineMessage(const __FlashStringHelper *line1,
                        const __FlashStringHelper *line2) {
  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print(line1);
  lcd.setCursor(0, 1);
  lcd.print(line2);
}

void resetPasswordEntry() {
  enteredPasswordLength = 0;
  memset(enteredPassword, 0, sizeof(enteredPassword));
}

void copyEnteredPasswordTo(char *target) {
  memcpy(target, enteredPassword, PASSWORD_LENGTH);
  target[PASSWORD_LENGTH] = '\0';
}

void copyUidToConfigured(const byte *uid, const byte uidSize) {
  configuredUidSize = uidSize > MAX_UID_SIZE ? MAX_UID_SIZE : uidSize;
  memcpy(configuredUid, uid, configuredUidSize);
}

void clearConfiguredPassword() {
  memset(configuredPassword, 0, sizeof(configuredPassword));
  passwordConfigured = false;
}

void clearPendingPassword() {
  memset(pendingPassword, 0, sizeof(pendingPassword));
}

void clearConfiguredRfid() {
  memset(configuredUid, 0, sizeof(configuredUid));
  configuredUidSize = 0;
  rfidConfigured = false;
}

void appendPasswordDigit(const char digit) {
  if (enteredPasswordLength >= PASSWORD_LENGTH) {
    return;
  }

  enteredPassword[enteredPasswordLength] = digit;
  enteredPasswordLength++;
  enteredPassword[enteredPasswordLength] = '\0';
}

bool enteredPasswordMatchesConfigured() {
  if (!passwordConfigured || enteredPasswordLength != PASSWORD_LENGTH) {
    return false;
  }

  return memcmp(configuredPassword, enteredPassword, PASSWORD_LENGTH) == 0;
}

bool uidMatchesConfigured(const byte *uid, const byte uidSize) {
  if (!rfidConfigured || uidSize != configuredUidSize) {
    return false;
  }

  return memcmp(configuredUid, uid, uidSize) == 0;
}

bool authModeUsesPassword() {
  return authMode == AUTH_PASSWORD || authMode == AUTH_PASSWORD_OR_RFID;
}

bool authModeUsesRfid() {
  return authMode == AUTH_RFID || authMode == AUTH_PASSWORD_OR_RFID;
}

bool hasCompleteConfiguration() {
  if (authMode == AUTH_PASSWORD) {
    return passwordConfigured;
  }
  if (authMode == AUTH_RFID) {
    return rfidConfigured;
  }
  if (authMode == AUTH_PASSWORD_OR_RFID) {
    return passwordConfigured && rfidConfigured;
  }

  return false;
}

bool readRfidUid(byte *uidBuffer, byte &uidSize) {
  if (!rfid.PICC_IsNewCardPresent() || !rfid.PICC_ReadCardSerial()) {
    return false;
  }

  uidSize = rfid.uid.size > MAX_UID_SIZE ? MAX_UID_SIZE : rfid.uid.size;
  memcpy(uidBuffer, rfid.uid.uidByte, uidSize);

  rfid.PICC_HaltA();
  rfid.PCD_StopCrypto1();
  return true;
}

void sendServoPulse() {
  digitalWrite(SERVO_PIN, HIGH);
  delayMicroseconds(activeServoPulseUs);
  digitalWrite(SERVO_PIN, LOW);
}

void updateServo() {
  if (timeReached(servoPulseUntilMs)) {
    digitalWrite(SERVO_PIN, LOW);
    return;
  }

  const unsigned long nowUs = micros();
  if (lastServoPulseUs == 0 || nowUs - lastServoPulseUs >= SERVO_PERIOD_US) {
    lastServoPulseUs = nowUs;
    sendServoPulse();
  }
}

void moveServoTo(const unsigned int pulseUs) {
  activeServoPulseUs = pulseUs;
  servoPulseUntilMs = appMillis() + SERVO_MOVE_HOLD_MS;
  lastServoPulseUs = 0;
}

void moveServoByDegrees(const int degrees) {
  const long signedDegrees = SERVO_CLOCKWISE_INCREASES_PULSE ? degrees : -degrees;
  const long deltaUs = signedDegrees *
                       (long)(SERVO_MAX_US - SERVO_MIN_US) /
                       (long)SERVO_DEGREES_RANGE;
  const long targetPulseUs = (long)activeServoPulseUs + deltaUs;

  if (targetPulseUs < SERVO_MIN_US) {
    moveServoTo(SERVO_MIN_US);
  } else if (targetPulseUs > SERVO_MAX_US) {
    moveServoTo(SERVO_MAX_US);
  } else {
    moveServoTo((unsigned int)targetPulseUs);
  }
}

void lockSafe() {
  moveServoByDegrees(SERVO_STEP_DEGREES);
}

void unlockSafe() {
  moveServoByDegrees(-SERVO_STEP_DEGREES);
}

void stopBuzzer() {
  buzzerPattern = BUZZER_PATTERN_NONE;
  buzzerState = false;
  lastBuzzerToggleUs = 0;
  digitalWrite(BUZZER_PIN, LOW);
}

void startErrorBuzzer() {
  buzzerPattern = BUZZER_PATTERN_ERROR;
  buzzerStartedMs = appMillis();
  lastBuzzerToggleUs = 0;
  buzzerState = false;
  digitalWrite(BUZZER_PIN, LOW);
}

void startSuccessBuzzer() {
  buzzerPattern = BUZZER_PATTERN_SUCCESS;
  buzzerStartedMs = appMillis();
  lastBuzzerToggleUs = 0;
  buzzerState = false;
  digitalWrite(BUZZER_PIN, LOW);
}

void updateBuzzer() {
  if (buzzerPattern == BUZZER_PATTERN_NONE) {
    return;
  }

  const unsigned long elapsedMs = appMillis() - buzzerStartedMs;
  const unsigned long durationMs = buzzerPattern == BUZZER_PATTERN_ERROR
                                     ? ERROR_FEEDBACK_MS
                                     : SUCCESS_FEEDBACK_MS;
  if (elapsedMs >= durationMs) {
    stopBuzzer();
    return;
  }

  bool sounding = false;
  unsigned int halfPeriodUs = 250;

  if (buzzerPattern == BUZZER_PATTERN_ERROR) {
    sounding = elapsedMs < 180 ||
               (elapsedMs >= 300 && elapsedMs < 480) ||
               (elapsedMs >= 620 && elapsedMs < 950);
    halfPeriodUs = elapsedMs < 620 ? 250 : 160;
  } else {
    sounding = elapsedMs < 140 ||
               (elapsedMs >= 190 && elapsedMs < 330) ||
               (elapsedMs >= 380 && elapsedMs < 600);
    halfPeriodUs = elapsedMs < 190 ? 420 : (elapsedMs < 380 ? 330 : 250);
  }

  if (!sounding) {
    buzzerState = false;
    lastBuzzerToggleUs = 0;
    digitalWrite(BUZZER_PIN, LOW);
    return;
  }

  const unsigned long nowUs = micros();
  if (lastBuzzerToggleUs == 0 || nowUs - lastBuzzerToggleUs >= halfPeriodUs) {
    lastBuzzerToggleUs = nowUs;
    buzzerState = !buzzerState;
    digitalWrite(BUZZER_PIN, buzzerState ? HIGH : LOW);
  }
}

void showIdleScreen() {
  showTwoLineMessage(F("* config"), F("# deschide"));
}

void enterIdle() {
  appState = STATE_IDLE;
  pendingAuthMode = AUTH_NONE;
  clearPendingPassword();
  resetPasswordEntry();
  setStatusLed(LED_COLOR_OFF);
  showIdleScreen();
}

void showConfigMenu() {
  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print(F("A-p,B-r,C-p+r"));
  lcd.setCursor(0, 1);
  lcd.print(F("D-bloc #-ies"));
}

void enterConfigMenu() {
  appState = STATE_CONFIG_MENU;
  pendingAuthMode = AUTH_NONE;
  resetPasswordEntry();
  setStatusLed(LED_COLOR_OFF);
  showConfigMenu();
}

void showConfigPasswordProgress() {
  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print(F("Parola noua"));
  lcd.setCursor(0, 1);
  for (uint8_t i = 0; i < enteredPasswordLength; i++) {
    lcd.print('*');
  }
}

void enterConfigPassword(const AuthMode modeToConfigure) {
  appState = STATE_CONFIG_PASSWORD;
  pendingAuthMode = modeToConfigure;
  resetPasswordEntry();
  setStatusLed(LED_COLOR_OFF);
  showConfigPasswordProgress();
}

void enterConfigRfid() {
  appState = STATE_CONFIG_RFID;
  resetPasswordEntry();
  setStatusLed(LED_COLOR_YELLOW);
  showTwoLineMessage(F("Apropie card"), F("RFID"));
}

void enterTimedMessage(const __FlashStringHelper *line1,
                       const __FlashStringHelper *line2,
                       const unsigned long durationMs,
                       const LedColor ledColor,
                       const AfterMessageAction action) {
  appState = STATE_TIMED_MESSAGE;
  afterMessageAction = action;
  timedMessageUntilMs = appMillis() + durationMs;
  setStatusLed(ledColor);
  showTwoLineMessage(line1, line2);
}

void showOpenEntryProgress() {
  const uint8_t remainingSeconds = remainingSecondsUntil(openDeadlineMs);
  lastDisplayedOpenSeconds = remainingSeconds;

  lcd.clear();
  lcd.setCursor(0, 0);
  if (authMode == AUTH_PASSWORD) {
    lcd.print(F("Parola seif"));
  } else if (authMode == AUTH_RFID) {
    lcd.print(F("Apropie card"));
  } else {
    lcd.print(F("Parola sau card"));
  }

  lcd.setCursor(0, 1);
  if (authModeUsesPassword()) {
    for (uint8_t i = 0; i < enteredPasswordLength; i++) {
      lcd.print('*');
    }
  }

  lcd.setCursor(10, 1);
  lcd.print(F("T:"));
  if (remainingSeconds < 10) {
    lcd.print(' ');
  }
  lcd.print(remainingSeconds);
  lcd.print('s');
}

void enterOpenMode() {
  if (!hasCompleteConfiguration()) {
    enterTimedMessage(F("Config lipsa"), F("Apasa *"), PASSWORD_OK_MS,
                      LED_COLOR_OFF, AFTER_MESSAGE_IDLE);
    return;
  }

  appState = STATE_OPEN_ENTRY;
  openDeadlineMs = appMillis() + OPEN_WINDOW_MS;
  lastOpenRfidAttemptMs = appMillis() - OPEN_RFID_COOLDOWN_MS;
  lastDisplayedOpenSeconds = 255;
  resetPasswordEntry();
  setStatusLed(LED_COLOR_OFF);
  showOpenEntryProgress();
}

void enterLockout() {
  failedAttempts = 0;
  appState = STATE_LOCKOUT;
  lockoutUntilMs = appMillis() + LOCKOUT_MS;
  lastDisplayedLockoutSeconds = 255;
  stopBuzzer();
  setStatusLed(LED_COLOR_RED);
}

void showLockoutProgress() {
  const uint8_t remainingSeconds = remainingSecondsUntil(lockoutUntilMs);
  lastDisplayedLockoutSeconds = remainingSeconds;

  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print(F("Pauza siguranta"));
  lcd.setCursor(0, 1);
  lcd.print(F("Asteapta "));
  if (remainingSeconds < 10) {
    lcd.print(' ');
  }
  lcd.print(remainingSeconds);
  lcd.print('s');
}

void enterErrorFeedback(const FailureReturn target,
                        const __FlashStringHelper *reason) {
  appState = STATE_ERROR_FEEDBACK;
  failureReturn = target;
  errorFeedbackUntilMs = appMillis() + ERROR_FEEDBACK_MS;

  setStatusLed(LED_COLOR_RED);
  startErrorBuzzer();

  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print(reason);
  lcd.setCursor(0, 1);
  if (target == FAILURE_RETURN_LOCKOUT) {
    lcd.print(F("Blocare 30s"));
  } else {
    lcd.print(F("Incercari "));
    lcd.print(failedAttempts);
    lcd.print(F("/3"));
  }
}

void registerOpenFailure(const bool canReturnToOpen,
                         const __FlashStringHelper *reason) {
  failedAttempts++;

  if (failedAttempts >= MAX_FAILED_ATTEMPTS) {
    enterErrorFeedback(FAILURE_RETURN_LOCKOUT, reason);
    return;
  }

  enterErrorFeedback(canReturnToOpen ? FAILURE_RETURN_OPEN_ENTRY : FAILURE_RETURN_IDLE,
                     reason);
}

void handleOpenSuccess() {
  failedAttempts = 0;
  unlockSafe();
  startSuccessBuzzer();
  enterTimedMessage(F("Deblocat"), F(""), UNLOCK_MESSAGE_MS,
                    LED_COLOR_GREEN, AFTER_MESSAGE_IDLE);
}

void handleTimedMessage() {
  if (!timeReached(timedMessageUntilMs)) {
    return;
  }

  setStatusLed(LED_COLOR_OFF);

  if (afterMessageAction == AFTER_MESSAGE_CONFIG_RFID) {
    enterConfigRfid();
  } else {
    enterIdle();
  }
}

void handleConfigMenu(const char key) {
  if (key == NO_KEY) {
    return;
  }

  if (key == 'A') {
    enterConfigPassword(AUTH_PASSWORD);
  } else if (key == 'B') {
    pendingAuthMode = AUTH_RFID;
    enterConfigRfid();
  } else if (key == 'C') {
    enterConfigPassword(AUTH_PASSWORD_OR_RFID);
  } else if (key == 'D') {
    lockSafe();
    enterTimedMessage(F("Blocat"), F(""), LOCK_MESSAGE_MS,
                      LED_COLOR_OFF, AFTER_MESSAGE_IDLE);
  } else if (key == '#') {
    enterIdle();
  }
}

void handleConfigPassword(const char key) {
  if (key == NO_KEY) {
    return;
  }

  if (key == '#') {
    resetPasswordEntry();
    showConfigPasswordProgress();
    return;
  }

  if (key == '*') {
    enterIdle();
    return;
  }

  if (!isDigitKey(key)) {
    return;
  }

  appendPasswordDigit(key);
  showConfigPasswordProgress();

  if (enteredPasswordLength < PASSWORD_LENGTH) {
    return;
  }

  if (pendingAuthMode == AUTH_PASSWORD) {
    copyEnteredPasswordTo(configuredPassword);
    passwordConfigured = true;
    clearConfiguredRfid();
    authMode = AUTH_PASSWORD;
    enterTimedMessage(F("OK"), F(""), PASSWORD_OK_MS,
                      LED_COLOR_OFF, AFTER_MESSAGE_IDLE);
  } else {
    copyEnteredPasswordTo(pendingPassword);
    enterTimedMessage(F("OK"), F(""), PASSWORD_OK_MS,
                      LED_COLOR_OFF, AFTER_MESSAGE_CONFIG_RFID);
  }
}

void handleConfigRfid(const char key) {
  if (key == '*' || key == '#') {
    enterIdle();
    return;
  }

  byte uid[MAX_UID_SIZE] = {0};
  byte uidSize = 0;
  if (!readRfidUid(uid, uidSize)) {
    return;
  }

  copyUidToConfigured(uid, uidSize);
  rfidConfigured = true;

  if (pendingAuthMode == AUTH_PASSWORD_OR_RFID) {
    memcpy(configuredPassword, pendingPassword, sizeof(configuredPassword));
    passwordConfigured = true;
    authMode = AUTH_PASSWORD_OR_RFID;
  } else {
    clearConfiguredPassword();
    authMode = AUTH_RFID;
  }

  enterTimedMessage(F("OK"), F(""), RFID_OK_MS,
                    LED_COLOR_GREEN, AFTER_MESSAGE_IDLE);
}

void handleOpenEntry(const char key) {
  if (key == '*') {
    enterIdle();
    return;
  }

  if (timeReached(openDeadlineMs)) {
    registerOpenFailure(false, F("Timp expirat"));
    return;
  }

  if (authModeUsesPassword() && key == '#') {
    resetPasswordEntry();
    showOpenEntryProgress();
    return;
  }

  if (authModeUsesPassword() && isDigitKey(key)) {
    appendPasswordDigit(key);
    showOpenEntryProgress();

    if (enteredPasswordLength == PASSWORD_LENGTH) {
      if (enteredPasswordMatchesConfigured()) {
        handleOpenSuccess();
      } else {
        resetPasswordEntry();
        registerOpenFailure(false, F("Parola gresita"));
      }
    }
    return;
  }

  if (authModeUsesRfid() && appMillis() - lastOpenRfidAttemptMs >= OPEN_RFID_COOLDOWN_MS) {
    byte uid[MAX_UID_SIZE] = {0};
    byte uidSize = 0;
    if (readRfidUid(uid, uidSize)) {
      lastOpenRfidAttemptMs = appMillis();
      if (uidMatchesConfigured(uid, uidSize)) {
        handleOpenSuccess();
      } else {
        registerOpenFailure(true, F("Card gresit"));
      }
      return;
    }
  }

  const uint8_t remainingSeconds = remainingSecondsUntil(openDeadlineMs);
  if (remainingSeconds != lastDisplayedOpenSeconds) {
    showOpenEntryProgress();
  }
}

void handleErrorFeedback() {
  if (!timeReached(errorFeedbackUntilMs)) {
    return;
  }

  stopBuzzer();

  if (failureReturn == FAILURE_RETURN_LOCKOUT) {
    enterLockout();
    showLockoutProgress();
  } else if (failureReturn == FAILURE_RETURN_OPEN_ENTRY) {
    if (timeReached(openDeadlineMs)) {
      enterIdle();
    } else {
      appState = STATE_OPEN_ENTRY;
      resetPasswordEntry();
      setStatusLed(LED_COLOR_OFF);
      showOpenEntryProgress();
    }
  } else {
    enterIdle();
  }
}

void handleLockout() {
  if (timeReached(lockoutUntilMs)) {
    enterIdle();
    return;
  }

  const uint8_t remainingSeconds = remainingSecondsUntil(lockoutUntilMs);
  if (remainingSeconds != lastDisplayedLockoutSeconds) {
    showLockoutProgress();
  }
}

void updateAppState() {
  const char key = keypad.getKey();

  if (appState == STATE_IDLE) {
    if (key == '*') {
      enterConfigMenu();
    } else if (key == '#') {
      enterOpenMode();
    }
  } else if (appState == STATE_CONFIG_MENU) {
    handleConfigMenu(key);
  } else if (appState == STATE_CONFIG_PASSWORD) {
    handleConfigPassword(key);
  } else if (appState == STATE_CONFIG_RFID) {
    handleConfigRfid(key);
  } else if (appState == STATE_OPEN_ENTRY) {
    handleOpenEntry(key);
  } else if (appState == STATE_TIMED_MESSAGE) {
    handleTimedMessage();
  } else if (appState == STATE_ERROR_FEEDBACK) {
    handleErrorFeedback();
  } else if (appState == STATE_LOCKOUT) {
    handleLockout();
  }
}

void setup() {
  pinMode(SERVO_PIN, OUTPUT);
  pinMode(LED_RED_PIN, OUTPUT);
  pinMode(LED_GREEN_PIN, OUTPUT);
  pinMode(LED_BLUE_PIN, OUTPUT);
  pinMode(BUZZER_PIN, OUTPUT);

  digitalWrite(SERVO_PIN, LOW);
  digitalWrite(BUZZER_PIN, LOW);
  setStatusLed(LED_COLOR_OFF);

  Wire.begin();
  lcd.init();
  lcd.backlight();

  SPI.begin();
  rfid.PCD_Init();

  Timer1.initialize(APP_TIMER_TICK_US);
  Timer1.attachInterrupt(onAppTimerTick);

  lockSafe();
  enterIdle();
}

void loop() {
  updateServo();
  updateBuzzer();
  updateAppState();
}
