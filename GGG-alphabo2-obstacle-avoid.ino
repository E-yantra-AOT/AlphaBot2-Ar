#include <Wire.h>
#include <U8x8lib.h>
#include <Adafruit_NeoPixel.h>

// --- Motor Driver Pins (AlphaBot2-Ar TB6612FNG) ---
#define PWMA 6
#define AIN1 A0
#define AIN2 A1

#define PWMB 5
#define BIN1 A3
#define BIN2 A2

// --- Ultrasonic Sensor Pins ---
#define ECHO_PIN 2
#define TRIG_PIN 3

// --- WS2812B RGB LEDs (Bottom 4 LEDs) ---
#define LED_PIN 7
#define NUM_LEDS 4
Adafruit_NeoPixel rgb(NUM_LEDS, LED_PIN, NEO_GRB + NEO_KHZ800);

// --- TLC1543 ADC Pins (5-ch Bottom IR Cliff Sensors) ---
#define ADC_CLK  13
#define ADC_ADDR 12
#define ADC_DOUT 11
#define ADC_CS   10

// --- OLED 0.96" (SSD1306, U8x8 zero-RAM mode) ---
#define OLED_SA0   8
#define OLED_RESET 9
U8X8_SSD1306_128X64_NONAME_HW_I2C u8x8(OLED_RESET);

// --- PCF8574 I/O Expander (P4=JoyCenter, P5=Buzzer) ---
#define PCF8574_ADDR 0x20

// --- Settings ---
int motorSpeed = 65;
int obstacleDist = 20;
int cliffThreshold = 880; // Dark floor hole 950 koro

// --- State & Counters ---
unsigned long lastLedTime = 0;
int ledStep = 0;
bool ledForward = true;
uint16_t freeHue = 10000;

unsigned int obstacleCount = 0;
bool turnRightNext = true;
int consecutiveObs = 0;
bool isPaused = false;

// OLED Status Modes
#define MODE_RUNNING  0
#define MODE_OBSTACLE 1
#define MODE_EDGE     2
#define MODE_PAUSED   3

void setup() {
  Serial.begin(115200);
  Wire.begin();

  // Motor pins
  pinMode(PWMA, OUTPUT);
  pinMode(AIN1, OUTPUT);
  pinMode(AIN2, OUTPUT);
  pinMode(PWMB, OUTPUT);
  pinMode(BIN1, OUTPUT);
  pinMode(BIN2, OUTPUT);

  // Ultrasonic pins
  pinMode(TRIG_PIN, OUTPUT);
  pinMode(ECHO_PIN, INPUT);

  // TLC1543 ADC pins
  pinMode(ADC_CLK, OUTPUT);
  pinMode(ADC_ADDR, OUTPUT);
  pinMode(ADC_DOUT, INPUT);
  pinMode(ADC_CS, OUTPUT);
  digitalWrite(ADC_CS, HIGH);
  digitalWrite(ADC_CLK, LOW);

  beepOff();

  // RGB LEDs init
  rgb.begin();
  rgb.setBrightness(80);
  setAllLeds(0, 0, 0);

  // AlphaBot2-Ar OLED SA0 (D8) & RESET (D9) init
  pinMode(OLED_SA0, OUTPUT);
  digitalWrite(OLED_SA0, LOW);

  pinMode(OLED_RESET, OUTPUT);
  digitalWrite(OLED_RESET, HIGH);
  delay(5);
  digitalWrite(OLED_RESET, LOW);
  delay(20);
  digitalWrite(OLED_RESET, HIGH);
  delay(20);

  Wire.setClock(100000UL);
  u8x8.setBusClock(100000UL);

  uint8_t oledAddr = 0x3C;
  Wire.beginTransmission(0x3C);
  if (Wire.endTransmission() != 0) {
    Wire.beginTransmission(0x3D);
    if (Wire.endTransmission() == 0) oledAddr = 0x3D;
  }

  u8x8.setI2CAddress(oledAddr << 1);
  u8x8.begin();
  u8x8.setPowerSave(0);
  u8x8.setFont(u8x8_font_chroma48medium8_r);
  u8x8.draw2x2String(0, 2, "AlphaBot");

  stopMotors();
  delay(1000);
  u8x8.clearDisplay();
}

void loop() {
  int distance = getDistance();
  bool usObstacle = (distance > 0 && distance <= obstacleDist);

  // Joystick Center press korle Pause/Resume toggle hobe
  bool joyCenter = isJoyCenterPressed();
  static bool lastJoy = false;
  if (joyCenter && !lastJoy) {
    isPaused = !isPaused;
    stopMotors();
    setAllLeds(0, 0, 0);
    beepOn();
    delay(60);
    beepOff();
  }
  lastJoy = joyCenter;

  if (isPaused) {
    stopMotors();
    updateOLED(distance, MODE_PAUSED);
    delay(40);
    return;
  }

  // Bottom 5-ch IR Cliff/Edge sensor check
  bool edgeDetected = isCliffDetected();

  if (edgeDetected) {
    stopMotors();
    ledStep = 0;
    ledForward = true;
    obstacleCount++;
    consecutiveObs++;

    updateOLED(distance, MODE_EDGE);
    obstacleAlertEffect(distance, MODE_EDGE);

    moveBackward(motorSpeed);
    waitWithOLED(350, distance, MODE_EDGE);

    smartTurn(distance, MODE_EDGE);

    stopMotors();
    waitWithOLED(100, distance, MODE_EDGE);
  }
  else if (usObstacle) {
    // Only Ultrasonic obstacle detection in front
    stopMotors();
    ledStep = 0;
    ledForward = true;
    obstacleCount++;
    consecutiveObs++;

    updateOLED(distance, MODE_OBSTACLE);
    obstacleAlertEffect(distance, MODE_OBSTACLE);

    moveBackward(motorSpeed);
    waitWithOLED(300, distance, MODE_OBSTACLE);

    smartTurn(distance, MODE_OBSTACLE);

    stopMotors();
    waitWithOLED(100, distance, MODE_OBSTACLE);
  }
  else {
    consecutiveObs = 0;
    updateOLED(distance, MODE_RUNNING);
    moveForward(motorSpeed);
    updateFreeLeds();
  }

  delay(35);
}

// --- Smart Turn (Alternating L/R + 180° Corner-Trap Escape) ---
void smartTurn(int dist, byte mode) {
  int turnDuration = (consecutiveObs >= 3) ? 850 : 500;

  if (turnRightNext) turnRight(motorSpeed);
  else turnLeft(motorSpeed);
  turnRightNext = !turnRightNext;

  waitWithOLED(turnDuration, dist, mode);
  if (consecutiveObs >= 3) consecutiveObs = 0;
}

// --- PCF8574 Read (Joystick Center only; Front IR ignored) ---
bool isJoyCenterPressed() {
  Wire.requestFrom(PCF8574_ADDR, 1);
  if (Wire.available()) {
    byte val = Wire.read();
    return !(val & 0x10); // P4
  }
  return false;
}

// --- Table-Edge / Cliff Detection (TLC1543 5-ch Bottom IR) ---
unsigned int readTLC1543(byte ch) {
  unsigned int value = 0;
  digitalWrite(ADC_CS, LOW);
  for (int i = 0; i < 10; i++) {
    digitalWrite(ADC_ADDR, (i < 4) ? ((ch >> (3 - i)) & 0x01) : LOW);
    digitalWrite(ADC_CLK, HIGH);
    value <<= 1;
    if (digitalRead(ADC_DOUT)) value |= 0x01;
    digitalWrite(ADC_CLK, LOW);
  }
  digitalWrite(ADC_CS, HIGH);
  delayMicroseconds(25);
  return value;
}

bool isCliffDetected() {
  for (byte ch = 0; ch < 5; ch++) {
    readTLC1543(ch);
    unsigned int val = readTLC1543(ch);
    if (val > (unsigned int)cliffThreshold) {
      return true;
    }
  }
  return false;
}

// --- Delay Helper that keeps OLED Timer ticking live ---
void waitWithOLED(unsigned long ms, int dist, byte mode) {
  unsigned long start = millis();
  while (millis() - start < ms) {
    updateOLED(dist, mode);
    delay(20);
  }
}

// --- Free-Run Ping-Pong Cumulative LED Effect (No Red, Non-blocking) ---
void updateFreeLeds() {
  unsigned long now = millis();
  unsigned long interval = (ledStep == NUM_LEDS) ? 140 : 90;

  if (now - lastLedTime < interval) {
    return;
  }
  lastLedTime = now;

  if (ledStep < NUM_LEDS) {
    int idx = ledForward ? ledStep : (NUM_LEDS - 1 - ledStep);
    uint32_t color = rgb.gamma32(rgb.ColorHSV(freeHue, 255, 255));
    rgb.setPixelColor(idx, color);
    rgb.show();
    ledStep++;
  } else {
    setAllLeds(0, 0, 0);
    ledStep = 0;
    ledForward = !ledForward;

    freeHue += 4500;
    if (freeHue > 54000 || freeHue < 10000) {
      freeHue = 10000;
    }
  }
}

// --- Obstacle/Edge: Sci-Fi Radar Alert Pattern + Red Ping-Pong LEDs ---
void obstacleAlertEffect(int dist, byte mode) {
  setAllLeds(0, 0, 0);

  // Stage 1: Quick Double-Chirp + Left-to-Right Red
  for (int i = 0; i < NUM_LEDS; i++) {
    if (i == 0 || i == 2) beepOn();
    rgb.setPixelColor(i, rgb.Color(255, 0, 0));
    rgb.show();
    waitWithOLED(60, dist, mode);
    if (i == 0 || i == 2) beepOff();
    waitWithOLED(30, dist, mode);
  }
  setAllLeds(0, 0, 0);
  waitWithOLED(100, dist, mode);

  // Stage 2: Rapid Triple-Pulse + Right-to-Left Red
  for (int i = 0; i < NUM_LEDS; i++) {
    int idx = NUM_LEDS - 1 - i;
    if (i < 3) beepOn();
    rgb.setPixelColor(idx, rgb.Color(255, 0, 0));
    rgb.show();
    waitWithOLED(45, dist, mode);
    beepOff();
    waitWithOLED(45, dist, mode);
  }
  setAllLeds(0, 0, 0);
  waitWithOLED(100, dist, mode);

  // Stage 3: Long Lock-On Tone + Left-to-Right Red
  beepOn();
  for (int i = 0; i < NUM_LEDS; i++) {
    rgb.setPixelColor(i, rgb.Color(255, 0, 0));
    rgb.show();
    waitWithOLED(70, dist, mode);
  }
  beepOff();
  setAllLeds(0, 0, 0);
  waitWithOLED(80, dist, mode);
}

// --- OLED Display (Status + Timer + Distance + Live Bar + Obs) ---
void updateOLED(int dist, byte mode) {
  static byte lastMode = 255;
  static unsigned long lastSec = 0xFFFFFFFFUL;
  static int lastDist = -1;
  static unsigned int lastObs = 0xFFFF;

  if (mode != lastMode) {
    lastMode = mode;
    if (mode == MODE_RUNNING)       u8x8.drawString(0, 0, "Status: RUNNING ");
    else if (mode == MODE_OBSTACLE) u8x8.drawString(0, 0, "Status: OBSTACLE");
    else if (mode == MODE_EDGE)     u8x8.drawString(0, 0, "Status: EDGE!   ");
    else                            u8x8.drawString(0, 0, "Status: PAUSED  ");
  }

  unsigned long totalSec = millis() / 1000;
  if (totalSec != lastSec) {
    lastSec = totalSec;
    unsigned int mins = totalSec / 60;
    unsigned int secs = totalSec % 60;
    char timeBuf[16];
    sprintf(timeBuf, "T:%02u:%02u", mins, secs);
    u8x8.draw2x2String(1, 2, timeBuf);
  }

  if (dist != lastDist) {
    lastDist = dist;

    if (dist == 999) {
      u8x8.drawString(0, 5, "Dist: Clear     ");
    } else {
      char distBuf[18];
      sprintf(distBuf, "Dist: %-4d cm   ", dist);
      u8x8.drawString(0, 5, distBuf);
    }

    int bars = 0;
    if (dist != 999) {
      bars = map(constrain(dist, 5, 100), 5, 100, 14, 0);
    }
    char barBuf[17];
    barBuf[0] = '[';
    for (int i = 0; i < 14; i++) {
      barBuf[i + 1] = (i < bars) ? '#' : '-';
    }
    barBuf[15] = ']';
    barBuf[16] = '\0';
    u8x8.drawString(0, 6, barBuf);
  }

  if (obstacleCount != lastObs) {
    lastObs = obstacleCount;
    char obsBuf[18];
    sprintf(obsBuf, "Obs: %-5u      ", obstacleCount);
    u8x8.drawString(0, 7, obsBuf);
  }
}

// --- Buzzer Functions (PCF8574 P5 active LOW) ---
void PCF8574Write(byte data) {
  Wire.beginTransmission(PCF8574_ADDR);
  Wire.write(data);
  Wire.endTransmission();
}

void beepOn() {
  PCF8574Write(0xDF);
}

void beepOff() {
  PCF8574Write(0xFF);
}

// --- RGB LED Helper ---
void setAllLeds(uint8_t r, uint8_t g, uint8_t b) {
  for (int i = 0; i < NUM_LEDS; i++) {
    rgb.setPixelColor(i, rgb.Color(r, g, b));
  }
  rgb.show();
}

// --- Ultrasonic Function ---
int getDistance() {
  digitalWrite(TRIG_PIN, LOW);
  delayMicroseconds(2);
  digitalWrite(TRIG_PIN, HIGH);
  delayMicroseconds(10);
  digitalWrite(TRIG_PIN, LOW);

  long duration = pulseIn(ECHO_PIN, HIGH, 30000);
  if (duration == 0) {
    return 999;
  }
  int cm = (int)(duration * 0.034 / 2);
  return (cm == 0) ? 1 : cm;
}

// --- Motor Functions ---
void moveForward(int speed) {
  analogWrite(PWMA, speed);
  analogWrite(PWMB, speed);
  digitalWrite(AIN1, HIGH);
  digitalWrite(AIN2, LOW);
  digitalWrite(BIN1, HIGH);
  digitalWrite(BIN2, LOW);
}

void moveBackward(int speed) {
  analogWrite(PWMA, speed);
  analogWrite(PWMB, speed);
  digitalWrite(AIN1, LOW);
  digitalWrite(AIN2, HIGH);
  digitalWrite(BIN1, LOW);
  digitalWrite(BIN2, HIGH);
}

void turnRight(int speed) {
  analogWrite(PWMA, speed);
  analogWrite(PWMB, speed);
  digitalWrite(AIN1, HIGH);
  digitalWrite(AIN2, LOW);
  digitalWrite(BIN1, LOW);
  digitalWrite(BIN2, HIGH);
}

void turnLeft(int speed) {
  analogWrite(PWMA, speed);
  analogWrite(PWMB, speed);
  digitalWrite(AIN1, LOW);
  digitalWrite(AIN2, HIGH);
  digitalWrite(BIN1, HIGH);
  digitalWrite(BIN2, LOW);
}

void stopMotors() {
  analogWrite(PWMA, 0);
  analogWrite(PWMB, 0);
  digitalWrite(AIN1, LOW);
  digitalWrite(AIN2, LOW);
  digitalWrite(BIN1, LOW);
  digitalWrite(BIN2, LOW);
}
