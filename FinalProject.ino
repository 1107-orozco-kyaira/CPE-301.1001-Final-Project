// CPE 301 Final Project: Collar-Selective Pet Feeding System
// Kyaira Orozco & Perry Perry

#include <avr/io.h>
#include <Servo.h>
#include <Wire.h>
#include <RTClib.h>
#include <LiquidCrystal.h>

const int STATE_OFF = 0; // Blue LED/Lid Closed
const int STATE_IDLE = 1; // Red LED/Lid Closed, waiting for cat
const int STATE_ACTIVE_1 = 2; // Green LED/Lid Open, cat eating
const int STATE_ACTIVE_2 = 3; // Orange LED/Lid Closing (4sec no motion)

volatile int currentState = STATE_OFF;
volatile bool startPressed = false;

Servo lidServo;
bool lidIsOpen = false;
bool catNear = false;

LiquidCrystal lcd(12, 11, 7, 6, 5, 4);

RTC_DS1307 rtc;
bool rtcReady = false;

const int IR_DETECT_HIGH = 380; // Must rise above to detect cat/motion
const int IR_DETECT_LOW = 330;// Must drop below to be clear
const unsigned long CLOSE_WAIT = 4000;
const unsigned long PRINT_RATE = 1000;
const unsigned long LCD_RATE = 60000;

unsigned long closingTimer = 0;
unsigned long lastPrintTime = 0;
unsigned long lastLcdTime = 0;

//UART
void uartInit() {
  UBRR0 = 103;                          
  UCSR0A = 0x00;
  UCSR0B = (1 << TXEN0);               
  UCSR0C = (1 << UCSZ01) | (1 << UCSZ00); 
}

void uartChar(char c) {
  while (!(UCSR0A & (1 << UDRE0)));
  UDR0 = c;
}

void uartPrint(const char* text) {
  while (*text) {
    uartChar(*text++);
  }
}

void uartPrintNum(int num) {
  if (num == 0) {
    uartChar('0');
    return;
  }
  char digits[6];
  int i = 0;
  while (num > 0) {
    digits[i++] = (num % 10) + '0';
    num /= 10;
  }
  while (i > 0) {
    uartChar(digits[--i]);
  }
}

void uartPrint2Digits(int num) {
  if (num < 10) {
    uartChar('0');
  }
  uartPrintNum(num);
}

//[YYYY/MM/DD HH:MM:SS]
void uartPrintTimestamp() {
  if (!rtcReady) {
    uartPrint("[NO RTC] ");
    return;
  }
  DateTime now = rtc.now();
  uartChar('[');
  uartPrintNum(now.year());
  uartChar('/');
  uartPrint2Digits(now.month());
  uartChar('/');
  uartPrint2Digits(now.day());
  uartChar(' ');
  uartPrint2Digits(now.hour());
  uartChar(':');
  uartPrint2Digits(now.minute());
  uartChar(':');
  uartPrint2Digits(now.second());
  uartPrint("] ");
}

//ADC
void adcInit() {
  ADMUX = (1 << REFS0);                                             
  ADCSRA = (1 << ADEN) | (1 << ADPS2) | (1 << ADPS1) | (1 << ADPS0); 
}

int readIRSensor() {
  long total = 0;
  for (int i = 0; i < 10; i++) {
    ADMUX = (ADMUX & 0xF8); 
    ADCSRB &= ~(1 << MUX5);
    ADCSRA |= (1 << ADSC); 
    while (ADCSRA & (1 << ADSC)); 
    total += ADC;
  }
  return total / 10;
}

//GPIO
void gpioInit() {
  //LEDs(PA0-PA3)
  DDRA |= (1 << PA0) | (1 << PA1) | (1 << PA2) | (1 << PA3);

  //Off (PA4) and Reset (PA5) = INPUTS (0) with Pull-Up (1)
  DDRA &= ~((1 << PA4) | (1 << PA5) | (1 << PA6));
  PORTA |=  ((1 << PA4) | (1 << PA5) | (1 << PA6));

  //Start Button on Pin 2 (PE4) = INPUT (0) with Pull-Up (1)
  DDRE &= ~(1 << PE4);
  PORTE |=  (1 << PE4);
}

bool isOffPressed(){ return !(PINA & (1 << PA4));} 
bool isResetPressed(){ return !(PINA & (1 << PA5));} 

void updateLEDs(int state) {
  //Turn all 4 LEDs off first
  PORTA &= ~((1 << PA0) | (1 << PA1) | (1 << PA2) | (1 << PA3));

  //Turn on the 1 LED for the current state
  if (state == STATE_IDLE) PORTA |= (1 << PA0); // Red
  if (state == STATE_ACTIVE_1) PORTA |= (1 << PA1); // Green
  if (state == STATE_ACTIVE_2) PORTA |= (1 << PA2); // Orange
  if (state == STATE_OFF) PORTA |= (1 << PA3); // Blue
}

//RFID
bool isRFIDAuthorized() {
  return !(PINA & (1 << PA6));
}

//LCD DISPLAY & SERIAL PRINTOUT
const char* getStateName(int state) {
  if (state == STATE_OFF)return "OFF";
  if (state == STATE_IDLE) return "IDLE";
  if (state == STATE_ACTIVE_1) return "OPEN";
  if (state == STATE_ACTIVE_2) return "CLOSING";
  return "UNKNOWN";
}

void updateLCD(int irVal, bool rfidOK) {
  //Show current state
  lcd.setCursor(0, 0);
  lcd.print("State:          ");
  lcd.setCursor(7, 0);
  lcd.print(getStateName(currentState));

  //Clear in OFF, show sensor data in all active states
  lcd.setCursor(0, 1);
  lcd.print("                ");
  if (currentState != STATE_OFF) {
    lcd.setCursor(0, 1);
    lcd.print("IR:");
    lcd.print(irVal);
    lcd.print(" RFID:");
    lcd.print(rfidOK ? "YES" : "NO");
  } else {
    lcd.setCursor(0, 1);
    lcd.print("Press Start...");
  }
}

void printStatus(int irVal, bool rfidOK) {
  uartPrintTimestamp();
  uartPrint("State: ");
  uartPrint(getStateName(currentState));

  uartPrint(" | IR: ");
  uartPrintNum(irVal);

  uartPrint(" | RFID: ");
  uartPrint(rfidOK ? "YES" : "NO ");

  uartPrint(" | Lid: ");
  uartPrint(lidIsOpen ? "OPEN\r\n" : "CLOSED\r\n");
}

//SERVO/STATE SWITCHING
void openLid() {
  lidServo.write(90);
  lidIsOpen = true;
}

void closeLid() {
  lidServo.write(0);
  lidIsOpen = false;
}

void setState(int newState) {
  currentState = newState;
  updateLEDs(newState);

  if (newState == STATE_OFF) {
    closeLid();
  } else if (newState == STATE_IDLE) {
    closeLid();
  } else if (newState == STATE_ACTIVE_1) {
    openLid();
  } else if (newState == STATE_ACTIVE_2) {
    closingTimer = millis();
  }

  uartPrintTimestamp();
  uartPrint("STATE CHANGED -> ");
  uartPrint(getStateName(newState));
  uartPrint("\r\n");

  updateLCD(readIRSensor(), isRFIDAuthorized());
  lastLcdTime = millis();
}

//Interrupt function for the Start Button
void startButtonISR() {
  if (currentState == STATE_OFF) {
    startPressed = true;
  }
}

//SETUP/MAIN LOOP
void setup() {
  uartInit();
  adcInit();
  gpioInit();

  lcd.begin(16, 2);

  Wire.begin();
  if (rtc.begin()) {
    rtcReady = true;
    if (!rtc.isrunning()) {
  rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));
    }
  } else {
    uartPrint("rtc failed\r\n");
  }

  lidServo.attach(9);
  attachInterrupt(digitalPinToInterrupt(2), startButtonISR, FALLING);

  setState(STATE_OFF);
}

void loop() {
  //Read analog sensor (with buffer)
  int irValue = readIRSensor();
  if (!catNear && irValue > IR_DETECT_HIGH) {
    catNear = true;
  } else if (catNear && irValue < IR_DETECT_LOW) {
    catNear = false;
  }

  bool rfidOK = isRFIDAuthorized();

  //Print live RTC time + status
  if (millis() - lastPrintTime >= PRINT_RATE) {
    lastPrintTime = millis();
    printStatus(irValue, rfidOK);
  }

  //LCD sensor data every 1 min
  if (currentState != STATE_OFF && (millis() - lastLcdTime >= LCD_RATE)) {
    lastLcdTime = millis();
    updateLCD(irValue, rfidOK);
  }

  //Handle Start button interrupt
  if (startPressed) {
    startPressed = false;
    setState(STATE_IDLE);
  }

  //Handle Off and Reset buttons
  if (currentState != STATE_OFF) {
    if (isOffPressed()) {
      setState(STATE_OFF);
      return;
    }
    if (isResetPressed() && currentState != STATE_IDLE) {
      setState(STATE_IDLE);
      return;
    }
  }

  //State Machine Behavior
  if (currentState == STATE_IDLE) {
    //Wait for authorized tag + cat in front of bowl
    if (rfidOK && catNear) {
      setState(STATE_ACTIVE_1);
    }
  }
  else if (currentState == STATE_ACTIVE_1) {
    //Cat walked away = start 4sec no-motion countdown (lid stays open)
    if (!catNear) {
      setState(STATE_ACTIVE_2);
    }
  }
  else if (currentState == STATE_ACTIVE_2) {
    //Motion detected within 4sec = cancel closing and stay open
    if (catNear) {
      setState(STATE_ACTIVE_1);
    }
    //No motion for a full 4sec = close the lid
    else if (millis() - closingTimer >= CLOSE_WAIT) {
      setState(STATE_IDLE);
    }
  }
}