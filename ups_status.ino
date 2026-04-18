#include <WiFi.h>
#include <PubSubClient.h>
#include <Wire.h>
#include <Adafruit_INA219.h>
#include <ArduinoJson.h>
#include <DHT.h>
#include <LiquidCrystal_I2C.h>

/************ DEVICE CONFIGURATION ************/ 

#define DEVICE_ID "UPS-01"
#define LOCATION  "SERVER_ROOM"

const char* WIFI_SSID = "COFE_Link";
const char* WIFI_PASS = "Cofe@123";

const char* MQTT_SERVER = "103.211.202.131";
const int   MQTT_PORT = 1883;
const char* MQTT_USER = "root";
const char* MQTT_PASS = "AcceptIt@123";

/************ HARDWARE PINS ************/

#define MOSFET_PIN 27
#define TEMP_PIN 4
#define DHTTYPE DHT11
#define BUZZER_PIN 25
#define AC_DETECT_PIN 26

/************ GLOBAL OBJECTS ************/

WiFiClient espClient;
PubSubClient mqttClient(espClient);

Adafruit_INA219 ina219;
LiquidCrystal_I2C lcd(0x27, 16, 2);
DHT dht(TEMP_PIN, DHTTYPE);

String batteryType = "UNKNOWN";
float batteryMin = 10.5;
float batteryMax = 13.0;

bool acPower = false;
bool charging = false;

float loadVoltage = 0;
unsigned long lastSwitch = 0;
int screen = 0;

int acCounter = 0;
bool stableAC = false;

float currentFiltered = 0;
float voltageFiltered = 0;
float currentOffset = 0;

/************ UPS PARAMETERS ************/

float batteryCapacity = 7.0;   // 7Ah battery

float voltage = 0;
float current = 0;
float temperature = 0;
float batteryPercent = 0;
float backupTime = 0;

/************ WIFI CONNECTION ************/

void connectWiFi()
{
  Serial.println("Connecting WiFi...");

  WiFi.begin(WIFI_SSID, WIFI_PASS);

  while (WiFi.status() != WL_CONNECTED)
  {
    delay(500);
    Serial.print(".");
  }

  Serial.println("\nWiFi Connected");
}

/************ MQTT CONNECTION ************/

void connectMQTT()
{
  while (!mqttClient.connected())
  {
    Serial.println("Connecting MQTT...");

    if (mqttClient.connect(DEVICE_ID, MQTT_USER, MQTT_PASS))
    {
      Serial.println("MQTT Connected");
    }
    else
    {
      Serial.print("MQTT Failed, rc=");
      Serial.print(mqttClient.state());
      Serial.println(" retry in 3 seconds");

      delay(3000);
    }
  }
}

// BATTERY PERCENT CALCULATION 

float calculateBatteryPercent(float v)
{
  if (v >= 4.0) return 100;
  else if (v >= 3.8) return 90;
  else if (v >= 3.6) return 80;
  else if (v >= 3.4) return 70;
  else if (v >= 3.2) return 60;
  else if (v >= 3.0)  return 50;
  else if (v >= 2.8)  return 40;
  else if (v >= 2.6)  return 30;
  else if (v >= 2.5)  return 20;
  else if (v >= 2.4)  return 10;
  else return 0;
}


/************ BACKUP TIME CALCULATION  ************/

float calculateBackupTime(float batteryPercent)
{
  float fullBackup = 60.0; // 60 minutes at 100%

  float backup = (batteryPercent / 100.0) * fullBackup;

  return backup;
}

void detectBatteryType(float v)
{
  if (v >= 1.5 && v <= 3.0)
  {
    batteryType = "2V";
    batteryMin = 1.8;
    batteryMax = 2.3;
  }
  else if (v > 3.0 && v <= 7.5)
  {
    batteryType = "6V";
    batteryMin = 5.5;
    batteryMax = 7.2;
  }
  else if (v > 7.5 && v <= 10.0)
  {
    batteryType = "9V";
    batteryMin = 7.0;
    batteryMax = 9.5;0
  }
  else if (v > 10.0 && v <= 14.5)
  {
    batteryType = "12V";
    batteryMin = 10.5;
    batteryMax = 13.0;
  }
  else
  {
    batteryType = "UNKNOWN";
  }
}

float calculateBatteryPercentAuto(float v)
{
  if (batteryType == "UNKNOWN") return 0;

  float percent = ((v - batteryMin) / (batteryMax - batteryMin)) * 100.0;

  if (percent > 100) percent = 100;
  if (percent < 0) percent = 0;

  return percent;
}
/************ SENSOR READ ************/

void readSensors()
{
  float busVoltage = ina219.getBusVoltage_V();
  float shuntVoltage = ina219.getShuntVoltage_mV() / 1000.0;

 float rawVoltage = busVoltage + shuntVoltage;

// voltage filter (VERY IMPORTANT)
voltageFiltered = (voltageFiltered * 0.8) + (rawVoltage * 0.2);
voltage = voltageFiltered;

// current filter
float rawCurrent = (ina219.getCurrent_mA() / 1000.0) - currentOffset;
currentFiltered = (currentFiltered * 0.8) + (rawCurrent * 0.2);
current = currentFiltered;

loadVoltage = busVoltage;

// noise remove
if (abs(current) < 0.05)
{
  current = 0;
}

if (voltage < 1.0)
{
  batteryType = "NO BAT";
  batteryPercent = 0;
  backupTime = 0;
  return;
}

  // Temperature
  float t = dht.readTemperature();
  if (!isnan(t))
    temperature = t;

  // Battery %
  detectBatteryType(voltage);
batteryPercent = calculateBatteryPercentAuto(voltage);

  backupTime = calculateBackupTime(batteryPercent);

  // AC detect (stable logic)
  static int acCount = 0;

  if (digitalRead(AC_DETECT_PIN))
    acCount++;
  else
    acCount--;

  acCount = constrain(acCount, 0, 10);

  if (acCount > 7)
    acPower = true;
  else if (acCount < 3)
    acPower = false;

  // Charging logic (industrial)
  if (acPower && current < -0.05)
    charging = true;
  else
    charging = false;
}
/************ ALERT SYSTEM ************/

void checkAlerts()
{
  if (batteryPercent < 20)
  {
    digitalWrite(BUZZER_PIN, HIGH);
  }
  else
  {
    digitalWrite(BUZZER_PIN, LOW);
  }
}

/************ MQTT DATA SEND ************/

void sendMQTT()
{
  StaticJsonDocument<256> doc;

  doc["device"] = DEVICE_ID;
  doc["location"] = LOCATION;

  doc["voltage"] = voltage;
  doc["current"] = current;
  doc["temperature"] = temperature;
  doc["battery_percent"] = batteryPercent;
  doc["backup_time"] = backupTime;
  doc["ac_power"] = acPower;
  doc["charging"] = charging;

  doc["wifi_rssi"] = WiFi.RSSI();

  char buffer[256];
  serializeJson(doc, buffer);

  String topic = "ups/" + String(DEVICE_ID) + "/data";

  mqttClient.publish(topic.c_str(), buffer);

  Serial.println(buffer);
}

//CALIBRATION FUNCTION

void calibrateCurrent()
{
  float sum = 0;

  for (int i = 0; i < 100; i++)
  {
    sum += ina219.getCurrent_mA() / 1000.0;
    delay(10);
  }

  currentOffset = sum / 100.0;

  Serial.print("Offset: ");
  Serial.println(currentOffset);
}

/************ SETUP ************/

void setup()
{
  Serial.begin(115200);

  pinMode(BUZZER_PIN, OUTPUT);
  pinMode(AC_DETECT_PIN, INPUT);
  pinMode(MOSFET_PIN, OUTPUT);
  digitalWrite(MOSFET_PIN, HIGH);

  Wire.begin(21, 22);
  lcd.init();
  lcd.backlight();
  lcd.clear();

  ina219.begin();
calibrateCurrent();   



  dht.begin();

  connectWiFi();

  mqttClient.setServer(MQTT_SERVER, MQTT_PORT);

}

/************ LOOP ************/

void loop()
{
  if (!mqttClient.connected())
  {
    connectMQTT();
  }

  mqttClient.loop();

  readSensors();
  if (millis() - lastSwitch > 5000)
{
  screen++;
  if (screen > 1) screen = 0;
  lastSwitch = millis();
}

  checkAlerts();

  sendMQTT();

// ===== SCREEN 1 =====
if (screen == 0)
{
  lcd.setCursor(0,0);
  lcd.print(batteryType);
  lcd.print(" ");
  lcd.print(voltage,1);
  lcd.print("V ");

  lcd.print((int)batteryPercent);
  lcd.print("%   ");

  lcd.setCursor(0,1);
  lcd.print("T:");
  lcd.print(temperature,0);
  lcd.print("C ");

  lcd.print("B:");
  lcd.print((int)backupTime);
  lcd.print("m   ");
}

// ===== SCREEN 2 =====

else if (screen == 1)
{
  lcd.setCursor(0,0);

  if (charging)
  {
    lcd.print("CHARGING       ");
  }
  else if (abs(current) > 0.03)
  {
    lcd.print("LOAD ACTIVE    ");
  }
  else
  {
    lcd.print("NO LOAD        ");                                                                    
  }

  lcd.setCursor(0,1);

  if (abs(current) < 0.03)
  {
    lcd.print("0.00A 0.0V     ");                                                                          
  }
  else
  {
    lcd.print(abs(current),2);
    lcd.print("A ");
    lcd.print(loadVoltage,2);
    lcd.print("V   ");
  }
}

//MOSFET

if(acPower)
{
  digitalWrite(MOSFET_PIN, HIGH);  // battery off
}
else
{
  digitalWrite(MOSFET_PIN, LOW);   // battery ON
}

  delay(500);  // send every 10 seconds
}