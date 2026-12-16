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

// --- OLED 0.96" (SSD1306, U8x8 zero-RAM mode) ---
// AlphaBot2-Ar: D8 = D/C (SA0), D9 = REST (Reset), A4 = SDA, A5 = SCL
#define OLED_SA0   8
#define OLED_RESET 9
U8X8_SSD1306_128X64_NONAME_HW_I2C u8x8(OLED_RESET);

// --- PCF8574 I/O Expander (Buzzer on P5) ---
#define PCF8574_ADDR 0x20

// --- Settings ---
int motorSpeed = 65;
int obstacleDist = 20;

// --- Free-Run LED Animation Variables ---
unsigned long lastLedTime = 0;
int ledStep = 0;
uint16_t freeHue = 10000; // 10000-54000 range skips Red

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

  // Buzzer off initially
  beepOff();

  // RGB LEDs init
  rgb.begin();
  rgb.setBrightness(80);
  setAllLeds(0, 0, 0);

  // AlphaBot2-Ar OLED SA0 (D8) & RESET (D9) have no onboard pull-ups/pull-downs
  pinMode(OLED_SA0, OUTPUT);
  digitalWrite(OLED_SA0, LOW); // LOW -> 0x3C, HIGH -> 0x3D

  // Hardware reset pulse before probing I2C
  pinMode(OLED_RESET, OUTPUT);
  digitalWrite(OLED_RESET, HIGH);
  delay(5);
  digitalWrite(OLED_RESET, LOW);
  delay(20);
  digitalWrite(OLED_RESET, HIGH);
  delay(20);

  // Keep shared I2C bus (OLED + PCF8574) at 100 kHz
  Wire.setClock(100000UL);
  u8x8.setBusClock(100000UL);

  // OLED I2C address detect (0x3C when D8=LOW, fallback to 0x3D)
  uint8_t oledAddr = 0x3C;
  bool oledFound = false;

  Wire.beginTransmission(0x3C);
  if (Wire.endTransmission() == 0) {
    oledAddr = 0x3C;
    oledFound = true;
  } else {
    Wire.beginTransmission(0x3D);
    if (Wire.endTransmission() == 0) {
      oledAddr = 0x3D;
      oledFound = true;
    }
  }

  if (oledFound) {
    Serial.print(F("OLED detected at 0x"));
    Serial.println(oledAddr, HEX);
  } else {
    Serial.println(F("OLED NOT detected! Check Control JMP jumpers: D/C<->D8 and REST<->D9."));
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
  bool obstacle = (distance > 0 && distance <= obstacleDist);

  updateOLED(distance, obstacle);

  if (obstacle) {
    stopMotors();
    ledStep = 0;           // Free-run LED sequence reset
    obstacleAlertEffect(); // 3x beep + Red left-to-right LED

    moveBackward(motorSpeed);
    delay(300);

    turnRight(motorSpeed);
    delay(500);

    stopMotors();
    delay(100);
  } else {
    moveForward(motorSpeed);
    updateFreeLeds();      // Non-blocking multicolor (no Red) LED sequence
  }

  delay(40);
}

// --- Free-Run Left-to-Right Multicolor Effect (No Red, Non-blocking) ---
void updateFreeLeds() {
  unsigned long now = millis();
  unsigned long interval = (ledStep == NUM_LEDS) ? 140 : 90;

  if (now - lastLedTime < interval) {
    return;
  }
  lastLedTime = now;

  if (ledStep < NUM_LEDS) {
    uint32_t color = rgb.gamma32(rgb.ColorHSV(freeHue, 255, 255));
    rgb.setPixelColor(ledStep, color);
    rgb.show();
    ledStep++;
  } else {
    setAllLeds(0, 0, 0);
    ledStep = 0;

    freeHue += 4500;
    if (freeHue > 54000 || freeHue < 10000) {
      freeHue = 10000; // Skip Red (0-9999 & 54001-65535)
    }
  }
}

// --- Obstacle: 3 Beeps + Red Left-to-Right Cumulative LED ---
void obstacleAlertEffect() {
  for (int b = 0; b < 3; b++) {
    setAllLeds(0, 0, 0);
    beepOn();

    for (int i = 0; i < NUM_LEDS; i++) {
      rgb.setPixelColor(i, rgb.Color(255, 0, 0));
      rgb.show();
      delay(80);
    }

    beepOff();
    setAllLeds(0, 0, 0);
    delay(150);
  }
}

// --- OLED Display Function (Redraws only changed lines to save I2C time) ---
void updateOLED(int dist, bool obstacle) {
  static int8_t lastObstacle = -1;
  static unsigned long lastSec = 0xFFFFFFFFUL;
  static int lastDist = -1;

  if ((int8_t)obstacle != lastObstacle) {
    lastObstacle = (int8_t)obstacle;
    u8x8.drawString(0, 0, obstacle ? "Status: OBSTACLE" : "Status: RUNNING ");
  }

  unsigned long totalSec = millis() / 1000;
  if (totalSec != lastSec) {
    lastSec = totalSec;
    unsigned int mins = totalSec / 60;
    unsigned int secs = totalSec % 60;
    char timeBuf[12];
    sprintf(timeBuf, "T:%02u:%02u", mins, secs);
    u8x8.draw2x2String(1, 3, timeBuf);
  }

  if (dist != lastDist) {
    lastDist = dist;
    if (dist == 999) {
      u8x8.drawString(0, 6, "Dist: Clear     ");
    } else {
      char distBuf[18];
      sprintf(distBuf, "Dist: %-4d cm   ", dist);
      u8x8.drawString(0, 6, distBuf);
    }
  }
}

// --- Buzzer Functions (PCF8574 P5 active LOW; other pins are inputs -> keep 1) ---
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

void stopMotors() {
  analogWrite(PWMA, 0);
  analogWrite(PWMB, 0);
  digitalWrite(AIN1, LOW);
  digitalWrite(AIN2, LOW);
  digitalWrite(BIN1, LOW);
  digitalWrite(BIN2, LOW);
}
