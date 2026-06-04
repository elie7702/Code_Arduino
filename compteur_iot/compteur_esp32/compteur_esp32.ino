#include <PZEM004Tv30.h>
#include <LiquidCrystal_I2C.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <EEPROM.h>

// ============================================================
// CONFIGURATION
// ============================================================
#define WIFI_SSID       "VOTRE_WIFI"
#define WIFI_PASSWORD   "VOTRE_MOT_DE_PASSE"
#define FIREBASE_HOST   "compteur-iot-default-rtdb.firebaseio.com"
#define FIREBASE_SECRET "VOTRE_DATABASE_SECRET"

// ============================================================
// MATÉRIEL
// ============================================================
PZEM004Tv30 pzem(Serial2, 16, 17);
LiquidCrystal_I2C lcd(0x27, 16, 2);

#define PIN_RELAIS  26
#define SEUIL_W     2000.0f
#define EEPROM_SIZE 32

// ============================================================
// EEPROM
// ============================================================
struct Cache {
  float t, i, p, e, f, pf;
  bool  valide;
};

void eepromSave(float t, float i, float p, float e, float f, float pf) {
  Cache c = {t, i, p, e, f, pf, true};
  EEPROM.put(0, c);
  EEPROM.commit();
}

void eepromClear() {
  Cache c = {};
  c.valide = false;
  EEPROM.put(0, c);
  EEPROM.commit();
}

Cache eepromRead() {
  Cache c;
  EEPROM.get(0, c);
  return c;
}

// ============================================================
// FIREBASE — HTTP PUT natif (remplace Firebase_ESP_Client)
// Gain estimé : ~400KB de flash libérée
// ============================================================
bool fbSend(float t, float i, float p, float e, float f, float pf) {
  if (WiFi.status() != WL_CONNECTED) return false;

  String json = "{\"tension\":"          + String(t, 2)            +
                ",\"courant\":"          + String(i, 3)            +
                ",\"puissance\":"        + String(p / 1000.0f, 4)  +
                ",\"energie\":"          + String(e, 4)            +
                ",\"frequence\":"        + String(f, 1)            +
                ",\"facteur_puissance\":" + String(pf, 3)          +
                ",\"thd\":0"                                        +
                ",\"timestamp\":"        + String(millis())        + "}";

  String url = "https://" + String(FIREBASE_HOST) +
               "/data.json?auth=" + String(FIREBASE_SECRET);

  HTTPClient http;
  http.begin(url);
  http.addHeader("Content-Type", "application/json");
  int code = http.PUT(json);
  http.end();

  return (code == 200 || code == 204);
}

// ============================================================
// VARIABLES
// ============================================================
bool  relaisOuvert = false;
bool  wifiOk       = false;
int   pageLCD      = 0;

unsigned long tEnvoi = 0;
unsigned long tWifi  = 0;
unsigned long tPage  = 0;

// ============================================================
// WIFI
// ============================================================
void wifiConnect() {
  lcd.clear();
  lcd.print("WiFi...");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  int n = 0;
  while (WiFi.status() != WL_CONNECTED && n++ < 20) delay(500);
  wifiOk = (WiFi.status() == WL_CONNECTED);
  lcd.clear();
  lcd.print(wifiOk ? "WiFi OK" : "WiFi ECHEC");
  delay(1000);
}

// ============================================================
// LCD
// ============================================================
void lcdShow(float t, float i, float p, float e, float f, float pf, bool ok) {
  lcd.clear();
  if (!ok) { lcd.print("PZEM erreur!"); return; }
  switch (pageLCD) {
    case 0:
      lcd.print("U:"); lcd.print(t, 1); lcd.print("V");
      lcd.setCursor(8, 0); lcd.print(wifiOk ? "W:OK" : "W:XX");
      lcd.setCursor(0, 1);
      lcd.print("I:"); lcd.print(i, 2); lcd.print("A");
      break;
    case 1:
      lcd.print("P:"); lcd.print(p, 0); lcd.print("W");
      lcd.setCursor(0, 1);
      lcd.print("E:"); lcd.print(e, 3); lcd.print("kWh");
      break;
    case 2:
      lcd.print("F:"); lcd.print(f, 1); lcd.print("Hz");
      lcd.setCursor(0, 1);
      lcd.print("PF:"); lcd.print(pf, 2);
      break;
    case 3:
      lcd.print(relaisOuvert ? "SURCHARGE!" : "Relais: OK");
      lcd.setCursor(0, 1);
      lcd.print(wifiOk ? "Firebase:OK" : "HorsLigne");
      break;
  }
}

// ============================================================
// SETUP
// ============================================================
void setup() {
  Serial.begin(115200);
  EEPROM.begin(EEPROM_SIZE);
  pinMode(PIN_RELAIS, OUTPUT);
  digitalWrite(PIN_RELAIS, LOW);

  lcd.init();
  lcd.backlight();
  lcd.print("Compteur Smart");
  lcd.setCursor(0, 1);
  lcd.print("Demarrage...");
  delay(1500);

  wifiConnect();

  // Renvoi données EEPROM si connexion disponible
  if (wifiOk) {
    Cache c = eepromRead();
    if (c.valide) {
      lcd.clear();
      lcd.print("Renvoi cache...");
      if (fbSend(c.t, c.i, c.p, c.e, c.f, c.pf)) {
        eepromClear();
        lcd.setCursor(0, 1);
        lcd.print("OK!");
      }
      delay(1000);
    }
  }
}

// ============================================================
// LOOP
// ============================================================
void loop() {
  unsigned long now = millis();

  // -- Vérif WiFi toutes les 15s --
  if (now - tWifi > 15000) {
    tWifi  = now;
    bool etait = wifiOk;
    wifiOk = (WiFi.status() == WL_CONNECTED);

    if (!etait && wifiOk) {
      // Vient de se reconnecter → renvoyer EEPROM
      Cache c = eepromRead();
      if (c.valide && fbSend(c.t, c.i, c.p, c.e, c.f, c.pf))
        eepromClear();
    }
    if (!wifiOk) WiFi.reconnect();
  }

  // -- Lecture capteur + envoi toutes les 2s --
  if (now - tEnvoi > 2000) {
    tEnvoi = now;

    float t  = pzem.voltage();
    float i  = pzem.current();
    float p  = pzem.power();
    float e  = pzem.energy();
    float f  = pzem.frequency();
    float pf = pzem.pf();
    bool  ok = !isnan(t) && !isnan(i);

    // Relais
    if (ok && p > SEUIL_W && !relaisOuvert) {
      digitalWrite(PIN_RELAIS, HIGH);
      relaisOuvert = true;
      Serial.println("!!! SURCHARGE - Relais OUVERT !!!");
    }
    if (ok && p < (SEUIL_W - 200) && relaisOuvert) {
      digitalWrite(PIN_RELAIS, LOW);
      relaisOuvert = false;
      Serial.println(">>> Relais RETABLI");
    }

    // Envoi Firebase ou sauvegarde EEPROM
    if (ok) {
      if (wifiOk && fbSend(t, i, p, e, f, pf)) {
        Serial.println("[FB] Envoi OK");
      } else {
        eepromSave(t, i, p, e, f, pf);
        Serial.println("[EEPROM] Sauvegarde hors ligne");
      }
    }

    Serial.printf("U:%.1fV I:%.2fA P:%.1fW E:%.3fkWh F:%.1fHz PF:%.2f\n",
                  t, i, p, e, f, pf);
  }

  // -- Rotation LCD toutes les 3s --
  if (now - tPage > 3000) {
    tPage = now;
    lcdShow(pzem.voltage(), pzem.current(), pzem.power(),
            pzem.energy(), pzem.frequency(), pzem.pf(),
            !isnan(pzem.voltage()));
    pageLCD = (pageLCD + 1) % 4;
  }
}
