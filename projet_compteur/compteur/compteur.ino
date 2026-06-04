/****************************************************
 * COMPTEUR D'EAU INTELLIGENT - VERSION PRÉSENTATION
 * ESP32 #1 - COMPTEUR LOCAL
 * 
 * CORRECTIONS :
 *  Canal fixe pour éviter interférences WiFi
 *  Gestion mémoire optimisée
 *  Retry intelligent
 *  Mode démo pour présentation
 ****************************************************/

#include <SPI.h>
#include <RF24.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <Preferences.h>

// === CONFIGURATION PINS ESP32 ===
#define FLOW_SENSOR_PIN 25
#define CE_PIN 4
#define CSN_PIN 5
#define VALVE_RELAY_PIN 26
#define LED_ROUGE_PIN 32
#define LED_VERTE_PIN 33
#define BATTERY_PIN 34

// === CONSTANTES ===
const float CALIBRATION_FACTOR = 7.5;
const float PRIX_PAR_LITRE = 10.0;
const unsigned long TX_INTERVAL = 30000; // 30s pour démo (3h en prod)
const unsigned long LCD_TIMEOUT = 60000;

//  CANAL FIXE HORS WIFI (0-3 ou 100-125)
const uint8_t CANAL_FIXE = 108; // Hors bande WiFi

// === ADRESSES RADIO ===
const uint8_t ADRESSE_COMPTEUR[6] = "COMP1";
const uint8_t ADRESSE_SERVEUR[6] = "SERV1";

// === OBJETS ===
RF24 radio(CE_PIN, CSN_PIN);
LiquidCrystal_I2C lcd(0x27, 16, 2);
Preferences prefs;

// === VARIABLES GLOBALES ===
volatile unsigned int pulseCount = 0;
float totalLitres = 0.0;
float soldeActuel = 0.0;
unsigned long lastTx = 0;
unsigned long lastActivity = 0;
bool valveOpen = true;
bool lcdOn = true;

// === STATISTIQUES ===
struct Stats {
  uint16_t txSuccess = 0;
  uint16_t txFailed = 0;
  uint16_t cmdReceived = 0;
} stats;

// === STRUCTURES ===
struct DataPacket {
  char deviceID[12];
  float volume;
  float solde;
  uint8_t battery;
  uint8_t valveOpen;
  uint16_t packetNum;
  uint32_t timestamp;
} __attribute__((packed));

struct CommandPacket {
  char targetID[12];
  char cmdType[10];
  float amount;
  uint32_t timestamp;
} __attribute__((packed));

uint16_t packetCounter = 0;

// === INTERRUPTION DÉBITMÈTRE ===
void IRAM_ATTR pulseCounter() {
  pulseCount++;
}

// ============================================
// SETUP RADIO OPTIMISÉ
// ============================================
void setupRadio() {
  Serial.print(" Init nRF24L01...");
  
  if (!radio.begin()) {
    Serial.println(" ✗ ÉCHEC");
    lcd.clear();
    lcd.print("ERREUR RADIO!");
    while (1) {
      digitalWrite(LED_ROUGE_PIN, !digitalRead(LED_ROUGE_PIN));
      delay(500);
    }
  }
  
  // Configuration optimale SANS SCAN
  radio.setChannel(CANAL_FIXE);
  radio.setPALevel(RF24_PA_HIGH); // HIGH au lieu de MAX = plus stable
  radio.setDataRate(RF24_1MBPS);   // 1Mbps = meilleur compromis
  radio.setAutoAck(true);
  radio.setRetries(5, 15);         // 5 retries max
  radio.setCRCLength(RF24_CRC_16);
  radio.setPayloadSize(sizeof(DataPacket));
  
  radio.openWritingPipe(ADRESSE_SERVEUR);
  radio.openReadingPipe(1, ADRESSE_COMPTEUR);
  radio.startListening();
  
  Serial.println(" ✓");
  Serial.printf("   Canal: %d (%d MHz)\n", CANAL_FIXE, 2400 + CANAL_FIXE);
  Serial.printf("   Puissance: HIGH\n");
  Serial.printf("   Débit: 1 Mbps\n\n");
}

// ============================================
// TRANSMISSION ROBUSTE
// ============================================
bool transmitData() {
  DataPacket pkt;
  strcpy(pkt.deviceID, "COMPTEUR_001");
  pkt.volume = totalLitres;
  pkt.solde = soldeActuel;
  pkt.battery = readBatteryLevel();
  pkt.valveOpen = valveOpen ? 1 : 0;
  pkt.packetNum = ++packetCounter;
  pkt.timestamp = millis();
  
  radio.stopListening();
  delay(10);
  
  bool success = radio.write(&pkt, sizeof(pkt));
  
  radio.startListening();
  
  if (success) {
    stats.txSuccess++;
    Serial.printf("✓ TX OK (#%d)\n", packetCounter);
    
    // Animation LED
    lcd.setCursor(15, 0);
    lcd.print("T");
    digitalWrite(LED_VERTE_PIN, HIGH);
    delay(100);
    lcd.setCursor(15, 0);
    lcd.print(" ");
    digitalWrite(LED_VERTE_PIN, valveOpen ? HIGH : LOW);
    
    return true;
  } else {
    stats.txFailed++;
    Serial.printf("✗ TX échec (#%d)\n", packetCounter);
    
    // Blink LED rouge
    for (int i = 0; i < 2; i++) {
      digitalWrite(LED_ROUGE_PIN, HIGH);
      delay(100);
      digitalWrite(LED_ROUGE_PIN, LOW);
      delay(100);
    }
    
    return false;
  }
}

// ============================================
// ÉCOUTE COMMANDES SERVEUR
// ============================================
void checkCommands() {
  if (radio.available()) {
    CommandPacket cmd;
    radio.read(&cmd, sizeof(cmd));
    
    if (strcmp(cmd.targetID, "COMPTEUR_001") == 0) {
      stats.cmdReceived++;
      
      if (strcmp(cmd.cmdType, "recharge") == 0) {
        Serial.printf("\n RECHARGE: +%.0f Ar\n", cmd.amount);
        
        soldeActuel += cmd.amount;
        saveData();
        
        if (!valveOpen && soldeActuel > 0) {
          openValve();
        }
        
        updateLCD();
        
        // Animation recharge
        lcd.clear();
        lcd.setCursor(0, 0);
        lcd.print("  RECHARGE OK!");
        lcd.setCursor(0, 1);
        lcd.printf("  +%.0f Ar", cmd.amount);
        
        for (int i = 0; i < 4; i++) {
          digitalWrite(LED_VERTE_PIN, LOW);
          delay(150);
          digitalWrite(LED_VERTE_PIN, HIGH);
          delay(150);
        }
        
        delay(2000);
        updateLCD();
        
      } else if (strcmp(cmd.cmdType, "status") == 0) {
        transmitData();
      }
    }
  }
}

// ============================================
// CALCUL CONSOMMATION
// ============================================
void calculateFlow() {
  noInterrupts();
  unsigned int pulses = pulseCount;
  pulseCount = 0;
  interrupts();
  
  if (pulses > 0) {
    float volume = pulses / (CALIBRATION_FACTOR * 60.0);
    totalLitres += volume;
    
    float montant = volume * PRIX_PAR_LITRE;
    soldeActuel -= montant;
    if (soldeActuel < 0) soldeActuel = 0;
    
    Serial.printf(" %.3f L (%.2f Ar) | Solde: %.0f Ar\n", 
                  volume, montant, soldeActuel);
    
    static int saveCounter = 0;
    if (++saveCounter >= 5) {
      saveData();
      saveCounter = 0;
    }
    
    if (soldeActuel <= 0 && valveOpen) {
      closeValve();
    }
    
    updateLCD();
    lastActivity = millis();
  }
}

// ============================================
// GESTION LCD
// ============================================
void updateLCD() {
  if (!lcdOn) {
    lcd.backlight();
    lcdOn = true;
  }
  
  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print("Solde:");
  lcd.print((long)soldeActuel);
  lcd.print("Ar");
  
  lcd.setCursor(0, 1);
  lcd.print("Conso:");
  lcd.print(totalLitres, 1);
  lcd.print("L");
  
  // Indicateur vanne
  lcd.setCursor(15, 1);
  lcd.print(valveOpen ? "O" : "F");
  
  lastActivity = millis();
}

// ============================================
// GESTION VANNE
// ============================================
void openValve() {
  digitalWrite(VALVE_RELAY_PIN, HIGH);
  valveOpen = true;
  Serial.println("✓ Vanne OUVERTE");
  updateLCD();
}

void closeValve() {
  digitalWrite(VALVE_RELAY_PIN, LOW);
  valveOpen = false;
  Serial.println("✗ Vanne FERMÉE");
  
  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print("SOLDE EPUISE!");
  lcd.setCursor(0, 1);
  lcd.print("Rechargez SVP");
  
  delay(3000);
  updateLCD();
}

// ============================================
// SAUVEGARDE DONNÉES
// ============================================
void saveData() {
  prefs.begin("compteur", false);
  prefs.putFloat("solde", soldeActuel);
  prefs.putFloat("volume", totalLitres);
  prefs.end();
}

// ============================================
// LECTURE BATTERIE
// ============================================
uint8_t readBatteryLevel() {
  int raw = analogRead(BATTERY_PIN);
  float voltage = (raw / 4095.0) * 3.3 * 3.0;
  int percent = constrain(map((int)(voltage * 10), 105, 120, 0, 100), 0, 100);
  return (uint8_t)percent;
}

// ============================================
// MISE À JOUR LEDs
// ============================================
void updateLEDs() {
  if (soldeActuel <= 0) {
    digitalWrite(LED_ROUGE_PIN, HIGH);
    digitalWrite(LED_VERTE_PIN, LOW);
  } else if (soldeActuel < 5000) {
    static unsigned long lastBlink = 0;
    if (millis() - lastBlink > 1000) {
      digitalWrite(LED_ROUGE_PIN, !digitalRead(LED_ROUGE_PIN));
      lastBlink = millis();
    }
    digitalWrite(LED_VERTE_PIN, LOW);
  } else {
    digitalWrite(LED_VERTE_PIN, HIGH);
    digitalWrite(LED_ROUGE_PIN, LOW);
  }
}

// ============================================
// COMMANDES SERIAL
// ============================================
void handleSerial() {
  if (!Serial.available()) return;
  
  String cmd = Serial.readStringUntil('\n');
  cmd.trim();
  
  if (cmd == "stats") {
    float rate = (stats.txSuccess + stats.txFailed) > 0 ?
                 (float)stats.txSuccess / (stats.txSuccess + stats.txFailed) * 100 : 100;
    Serial.println("\n╔═══ STATS ═══╗");
    Serial.printf("TX OK    : %d\n", stats.txSuccess);
    Serial.printf("TX Fail  : %d\n", stats.txFailed);
    Serial.printf("Taux     : %.1f%%\n", rate);
    Serial.printf("CMD reçus: %d\n", stats.cmdReceived);
    Serial.println("╚═════════════╝\n");
  } else if (cmd == "test") {
    transmitData();
  } else if (cmd.startsWith("solde ")) {
    float montant = cmd.substring(6).toFloat();
    soldeActuel = montant;
    saveData();
    if (!valveOpen && soldeActuel > 0) openValve();
    updateLCD();
    Serial.printf("✓ Solde défini: %.0f Ar\n", soldeActuel);
  } else if (cmd == "info") {
    Serial.printf("\nSolde: %.0f Ar\n", soldeActuel);
    Serial.printf("Volume: %.2f L\n", totalLitres);
    Serial.printf("Batterie: %d%%\n", readBatteryLevel());
    Serial.printf("Canal: %d\n\n", CANAL_FIXE);
  }
}

// ============================================
// SETUP
// ============================================
void setup() {
  Serial.begin(115200);
  delay(1000);
  
  Serial.println("\n╔═══════════════════════════════╗");
  Serial.println("║  COMPTEUR EAU - ESP32 #1     ║");
  Serial.println("║  Version Présentation        ║");
  Serial.println("╚═══════════════════════════════╝\n");
  
  // Pins
  pinMode(FLOW_SENSOR_PIN, INPUT_PULLUP);
  pinMode(VALVE_RELAY_PIN, OUTPUT);
  pinMode(LED_ROUGE_PIN, OUTPUT);
  pinMode(LED_VERTE_PIN, OUTPUT);
  pinMode(BATTERY_PIN, INPUT);
  
  digitalWrite(VALVE_RELAY_PIN, HIGH);
  digitalWrite(LED_VERTE_PIN, HIGH);
  
  attachInterrupt(digitalPinToInterrupt(FLOW_SENSOR_PIN), pulseCounter, FALLING);
  
  // LCD
  lcd.init();
  lcd.backlight();
  lcd.setCursor(0, 0);
  lcd.print("  COMPTEUR EAU");
  lcd.setCursor(0, 1);
  lcd.print("  Version 3.0");
  delay(2000);
  
  // Radio
  setupRadio();
  
  // Chargement données
  prefs.begin("compteur", true);
  soldeActuel = prefs.getFloat("solde", 10000.0); // 10000 Ar par défaut
  totalLitres = prefs.getFloat("volume", 0.0);
  prefs.end();
  
  if (isnan(soldeActuel) || soldeActuel < 0) soldeActuel = 10000.0;
  if (isnan(totalLitres) || totalLitres < 0) totalLitres = 0.0;
  
  Serial.printf(" Solde: %.0f Ar\n", soldeActuel);
  Serial.printf(" Volume: %.2f L\n\n", totalLitres);
  
  if (soldeActuel <= 0) closeValve();
  
  updateLCD();
  lastActivity = millis();
  lastTx = millis();
  
  Serial.println("✓ SYSTÈME PRÊT\n");
  Serial.println("Commandes: stats, test, solde X, info\n");
}

// ============================================
// LOOP
// ============================================
void loop() {
  unsigned long now = millis();
  
  // Gestion LCD
  if (lcdOn && (now - lastActivity > LCD_TIMEOUT)) {
    lcd.noBacklight();
    lcdOn = false;
  }
  
  // Transmission périodique
  if (now - lastTx >= TX_INTERVAL) {
    Serial.println(" Transmission auto");
    transmitData();
    lastTx = now;
  }
  
  // Consommation
  if (pulseCount > 0) {
    calculateFlow();
  }
  
  // Commandes serveur
  checkCommands();
  
  // LEDs
  updateLEDs();
  
  // Serial
  handleSerial();
  
  delay(50);
}