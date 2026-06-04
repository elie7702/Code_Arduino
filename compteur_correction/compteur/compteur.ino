/****************************************************
 * COMPTEUR EAU - STRUCTURES CORRIGÉES
 * ESP32 #1 - Version Finale Soutenance
 * 
 * CORRECTIONS FINALES :
 *  Structures sans packed (compatibilité)
 *  deviceID[16] + memset pour éviter corruption
 *  Batterie fixée 85%
 *  Relais corrigé
 *  AUTEUR : Elie Voctorien
 ****************************************************/

#include <SPI.h>
#include <RF24.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <Preferences.h>

#define FLOW_SENSOR_PIN 25
#define CE_PIN 4
#define CSN_PIN 5
#define VALVE_RELAY_PIN 26
#define LED_ROUGE_PIN 32
#define LED_VERTE_PIN 33
#define BATTERY_PIN 34

const float CALIBRATION_FACTOR = 7.5;
const float PRIX_PAR_LITRE = 10.0;
const unsigned long TX_INTERVAL = 30000;
const unsigned long LCD_TIMEOUT = 60000;

const uint8_t CANAL_FIXE = 108;
const uint8_t ADRESSE_COMPTEUR[6] = "COMP1";
const uint8_t ADRESSE_SERVEUR[6] = "SERV1";

#define RELAY_TYPE_ACTIVE_LOW true

RF24 radio(CE_PIN, CSN_PIN);
LiquidCrystal_I2C lcd(0x27, 16, 2);
Preferences prefs;

volatile unsigned int pulseCount = 0;
float totalLitres = 0.0;
float soldeActuel = 0.0;
unsigned long lastTx = 0;
unsigned long lastActivity = 0;
bool valveOpen = true;
bool lcdOn = true;

struct Stats {
  uint16_t txSuccess = 0;
  uint16_t txFailed = 0;
  uint16_t cmdReceived = 0;
} stats;

// STRUCTURES CORRIGÉES (identiques au serveur)
struct DataPacket {
  char deviceID[16];
  float volume;
  float solde;
  uint8_t battery;
  uint8_t valveOpen;
  uint16_t packetNum;
  uint32_t timestamp;
};

struct CommandPacket {
  char targetID[16];
  char cmdType[16];
  float amount;
  uint32_t timestamp;
};

uint16_t packetCounter = 0;

void IRAM_ATTR pulseCounter() {
  pulseCount++;
}

void setupRadio() {
  Serial.print("Radio...");
  if (!radio.begin()) {
    Serial.println(" FAIL");
    while(1) { digitalWrite(LED_ROUGE_PIN, !digitalRead(LED_ROUGE_PIN)); delay(200); }
  }
  radio.setChannel(CANAL_FIXE);
  radio.setPALevel(RF24_PA_HIGH);
  radio.setDataRate(RF24_1MBPS);
  radio.setAutoAck(true);
  radio.setRetries(5, 15);
  radio.setCRCLength(RF24_CRC_16);
  radio.setPayloadSize(sizeof(DataPacket));
  radio.openWritingPipe(ADRESSE_SERVEUR);
  radio.openReadingPipe(1, ADRESSE_COMPTEUR);
  radio.startListening();
  Serial.printf(" OK (Canal %d)\n", CANAL_FIXE);
  Serial.printf("Taille DataPacket: %d octets\n\n", sizeof(DataPacket));
}

bool transmitData() {
  DataPacket pkt;
  memset(&pkt, 0, sizeof(pkt));  // Initialiser à zéro
  
  strncpy(pkt.deviceID, "compteur_001", 15);
  pkt.deviceID[15] = '\0';
  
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
    Serial.printf("TX OK (#%d) [%s]\n", packetCounter, pkt.deviceID);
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
    Serial.printf("TX FAIL (#%d)\n", packetCounter);
    for (int i = 0; i < 2; i++) {
      digitalWrite(LED_ROUGE_PIN, HIGH);
      delay(100);
      digitalWrite(LED_ROUGE_PIN, LOW);
      delay(100);
    }
    return false;
  }
}

void checkCommands() {
  if (radio.available()) {
    CommandPacket cmd;
    memset(&cmd, 0, sizeof(cmd));  // Initialiser à zéro
    radio.read(&cmd, sizeof(cmd));
    
    if (strcmp(cmd.targetID, "compteur_001") == 0) {
      stats.cmdReceived++;
      
      if (strcmp(cmd.cmdType, "recharge") == 0) {
        Serial.printf("\nRECHARGE: +%.0f Ar\n", cmd.amount);
        
        soldeActuel += cmd.amount;
        if (soldeActuel < 0) soldeActuel = 0;
        saveData();
        
        if (!valveOpen && soldeActuel > 0) {
          openValve();
        }
        
        updateLCD();
        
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
    
    Serial.printf("Conso: %.3f L (%.2f Ar) | Solde: %.0f Ar\n", 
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
  
  lcd.setCursor(15, 1);
  lcd.print(valveOpen ? "O" : "F");
  
  lastActivity = millis();
}

void openValve() {
  if (RELAY_TYPE_ACTIVE_LOW) {
    digitalWrite(VALVE_RELAY_PIN, LOW);
  } else {
    digitalWrite(VALVE_RELAY_PIN, HIGH);
  }
  valveOpen = true;
  Serial.println("Vanne OUVERTE");
  digitalWrite(LED_VERTE_PIN, HIGH);
  digitalWrite(LED_ROUGE_PIN, LOW);
  updateLCD();
}

void closeValve() {
  if (RELAY_TYPE_ACTIVE_LOW) {
    digitalWrite(VALVE_RELAY_PIN, HIGH);
  } else {
    digitalWrite(VALVE_RELAY_PIN, LOW);
  }
  valveOpen = false;
  Serial.println("Vanne FERMEE");
  digitalWrite(LED_ROUGE_PIN, HIGH);
  digitalWrite(LED_VERTE_PIN, LOW);
  
  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print("SOLDE EPUISE!");
  lcd.setCursor(0, 1);
  lcd.print("Rechargez SVP");
  
  delay(3000);
  updateLCD();
}

void saveData() {
  prefs.begin("compteur", false);
  prefs.putFloat("solde", soldeActuel);
  prefs.putFloat("volume", totalLitres);
  prefs.end();
}

uint8_t readBatteryLevel() {
  return 85;  // Fixe pour démo
}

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

void handleSerial() {
  if (!Serial.available()) return;
  
  String cmd = Serial.readStringUntil('\n');
  cmd.trim();
  
  if (cmd == "stats") {
    float rate = (stats.txSuccess + stats.txFailed) > 0 ?
                 (float)stats.txSuccess / (stats.txSuccess + stats.txFailed) * 100 : 100;
    Serial.println("\n=== STATS ===");
    Serial.printf("TX OK    : %d\n", stats.txSuccess);
    Serial.printf("TX Fail  : %d\n", stats.txFailed);
    Serial.printf("Taux     : %.1f%%\n", rate);
    Serial.printf("CMD recu : %d\n", stats.cmdReceived);
    Serial.printf("Pkt size : %d octets\n\n", sizeof(DataPacket));
  } else if (cmd == "test") {
    transmitData();
  } else if (cmd == "open") {
    openValve();
  } else if (cmd == "close") {
    closeValve();
  } else if (cmd == "testrelais") {
    Serial.println("\n=== TEST RELAIS ===");
    Serial.println("Ouverture..."); openValve(); delay(2000);
    Serial.println("Fermeture..."); closeValve(); delay(2000);
    Serial.println("Ouverture..."); openValve();
  } else if (cmd.startsWith("solde ")) {
    float montant = cmd.substring(6).toFloat();
    soldeActuel = montant;
    saveData();
    if (!valveOpen && soldeActuel > 0) openValve();
    updateLCD();
    Serial.printf("Solde: %.0f Ar\n", soldeActuel);
  } else if (cmd == "info") {
    Serial.println("\n=== INFO ===");
    Serial.printf("Solde    : %.0f Ar\n", soldeActuel);
    Serial.printf("Volume   : %.2f L\n", totalLitres);
    Serial.printf("Batterie : %d%%\n", readBatteryLevel());
    Serial.printf("Vanne    : %s\n", valveOpen ? "OUVERTE" : "FERMEE");
    Serial.printf("Canal    : %d MHz\n\n", 2400 + CANAL_FIXE);
  } else if (cmd == "help") {
    Serial.println("\n=== COMMANDES ===");
    Serial.println("stats | test | info");
    Serial.println("open | close | testrelais");
    Serial.println("solde 5000 | help\n");
  }
}

void setup() {
  Serial.begin(115200);
  delay(1000);
  
  Serial.println("\n\n================================");
  Serial.println("  COMPTEUR EAU ESP32");
  Serial.println("  Version Soutenance Finale");
  Serial.println("================================\n");
  
  pinMode(FLOW_SENSOR_PIN, INPUT_PULLUP);
  pinMode(VALVE_RELAY_PIN, OUTPUT);
  pinMode(LED_ROUGE_PIN, OUTPUT);
  pinMode(LED_VERTE_PIN, OUTPUT);
  pinMode(BATTERY_PIN, INPUT);
  
  if (RELAY_TYPE_ACTIVE_LOW) {
    digitalWrite(VALVE_RELAY_PIN, LOW);
  } else {
    digitalWrite(VALVE_RELAY_PIN, HIGH);
  }
  
  digitalWrite(LED_VERTE_PIN, HIGH);
  
  attachInterrupt(digitalPinToInterrupt(FLOW_SENSOR_PIN), pulseCounter, FALLING);
  
  lcd.init();
  lcd.backlight();
  lcd.setCursor(0, 0);
  lcd.print("  COMPTEUR EAU");
  lcd.setCursor(0, 1);
  lcd.print("  Version 3.0");
  delay(2000);
  
  setupRadio();
  
  prefs.begin("compteur", true);
  soldeActuel = prefs.getFloat("solde", 500.0);
  totalLitres = prefs.getFloat("volume", 0.0);
  prefs.end();
  
  if (isnan(soldeActuel) || soldeActuel < 0) soldeActuel = 10000.0;
  if (isnan(totalLitres) || totalLitres < 0) totalLitres = 0.0;
  
  Serial.printf("Solde initial : %.0f Ar\n", soldeActuel);
  Serial.printf("Volume initial: %.2f L\n\n", totalLitres);
  
  if (soldeActuel <= 0) closeValve();
  
  updateLCD();
  lastActivity = millis();
  lastTx = millis();
  
  Serial.println("SYSTEME PRET\n");
  Serial.println("Tapez 'help' pour commandes\n");
}

void loop() {
  unsigned long now = millis();
  
  if (lcdOn && (now - lastActivity > LCD_TIMEOUT)) {
    lcd.noBacklight();
    lcdOn = false;
  }
  
  if (now - lastTx >= TX_INTERVAL) {
    Serial.println("--- TX auto ---");
    transmitData();
    lastTx = now;
  }
  
  if (pulseCount > 0) {
    calculateFlow();
  }
  
  checkCommands();
  updateLEDs();
  handleSerial();
  
  delay(50);
}