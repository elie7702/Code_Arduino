/****************************************************
* COMPTEUR EAU-VERSION CORRIGÉE
* Recharge met à jour le solde immédiatement
* LCD affiche le nouveau solde
* Sauvegarde immédiate en FLASH
* Animation de confirmation
* AUTEUR:Elie Victorien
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
unsigned long lastSave = 0;
bool valveOpen = true;
bool lcdOn = true;
struct Stats {
  uint16_t txSuccess = 0;
  uint16_t txFailed = 0;
  uint16_t cmdReceived = 0;
  uint16_t recharges = 0;
  float totalRecharge = 0;
} stats;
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
float lastSavedSolde = 0;
void IRAM_ATTR pulseCounter() {
  pulseCount++;
}
void setupRadio() {
  Serial.print("Radio...");
  if (!radio.begin()) {
    Serial.println(" ✗ FAIL");
    while (1) {
      digitalWrite(LED_ROUGE_PIN, !digitalRead(LED_ROUGE_PIN));
      delay(200);
    }
  }
  radio.setChannel(CANAL_FIXE);
  radio.setPALevel(RF24_PA_HIGH);
  radio.setDataRate(RF24_1MBPS);
  radio.setAutoAck(true);
  radio.setRetries(5, 15);
  radio.setCRCLength(RF24_CRC_16);
  radio.setPayloadSize(32);
  radio.openWritingPipe(ADRESSE_SERVEUR);
  radio.openReadingPipe(1, ADRESSE_COMPTEUR);
  radio.startListening();
  Serial.printf(" ✓ OK (Canal %d)\n", CANAL_FIXE);
  Serial.printf("Payload: %d bytes (CMD: %d, DATA: %d)\n", 32, sizeof(CommandPacket), sizeof(DataPacket));
}
bool transmitData() {
  DataPacket pkt;
  memset(&pkt, 0, sizeof(pkt));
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
  bool success = false;
  for (int retry = 0; retry < 3 && !success; retry++) {
    success = radio.write(&pkt, sizeof(pkt));
    if (!success && retry < 2) delay(50);
  }
  radio.startListening();
  if (success) {
    stats.txSuccess++;
    Serial.printf(" TX OK (#%d)\n", packetCounter);
    lcd.setCursor(15, 0);
    lcd.print("T");
    digitalWrite(LED_VERTE_PIN, HIGH);
    delay(100);
    lcd.setCursor(15, 0);
    lcd.print(" ");
    digitalWrite(LED_VERTE_PIN, valveOpen ? HIGH : LOW);
  } else {
    stats.txFailed++;
    Serial.printf(" TX FAIL (#%d)\n", packetCounter);
    for (int i = 0; i < 3; i++) {
      digitalWrite(LED_ROUGE_PIN, HIGH);
      delay(100);
      digitalWrite(LED_ROUGE_PIN, LOW);
      delay(100);
    }
  }
  return success;
}
void checkCommands() {
  if (!radio.available()) return;
  CommandPacket cmd;
  memset(&cmd, 0, sizeof(cmd));
  radio.read(&cmd, sizeof(cmd));
  Serial.printf("\n Commande reçue: target=%s type=%s\n", cmd.targetID, cmd.cmdType);
  if (strcmp(cmd.targetID, "compteur_001") != 0) {
    Serial.println(" Commande ignorée (mauvais ID)");
    return;
  }
  stats.cmdReceived++;
  if (strcmp(cmd.cmdType, "recharge") == 0) {
    Serial.printf("\n RECHARGE: +%.0f Ar\n", cmd.amount);
    stats.recharges++;
    stats.totalRecharge += cmd.amount;
    float ancienSolde = soldeActuel;
    soldeActuel += cmd.amount;
    if (soldeActuel < 0) soldeActuel = 0;
    saveData();
    lastSavedSolde = soldeActuel;
    Serial.printf("Solde: %.0f → %.0f Ar\n", ancienSolde, soldeActuel);
    if (!valveOpen && soldeActuel > 0) {
      openValve();
    }
    lcd.clear();
    lcd.setCursor(0, 0);
    lcd.print(" RECHARGE OK!");
    lcd.setCursor(0, 1);
    lcd.printf(" +%.0f Ar", cmd.amount);
    for (int i = 0; i < 4; i++) {
      digitalWrite(LED_VERTE_PIN, LOW);
      delay(150);
      digitalWrite(LED_VERTE_PIN, HIGH);
      delay(150);
    }
    delay(2000);
    updateLCD();
    delay(500);
    transmitData();
  } else if (strcmp(cmd.cmdType, "status") == 0) {
    Serial.println("\n📡 Demande de status reçue");
    transmitData();
  } else {
    Serial.printf(" Type de commande inconnu: %s\n", cmd.cmdType);
  }
}
void calculateFlow() {
  noInterrupts();
  unsigned int pulses = pulseCount;
  pulseCount = 0;
  interrupts();
  if (pulses == 0) return;
  float volume = pulses / (CALIBRATION_FACTOR * 60.0);
  totalLitres += volume;
  float montant = volume * PRIX_PAR_LITRE;
  float ancienSolde = soldeActuel;
  soldeActuel -= montant;
  if (soldeActuel < 0) soldeActuel = 0;
  Serial.printf(" %.3f L (%.2f Ar) | Solde: %.0f Ar\n", volume, montant, soldeActuel);
  static int saveCounter = 0;
  if (abs(soldeActuel - lastSavedSolde) >= 100 || ++saveCounter >= 5) {
    saveData();
    lastSavedSolde = soldeActuel;
    saveCounter = 0;
  }
  if (soldeActuel <= 0 && ancienSolde > 0) {
    closeValve();
  } else if (soldeActuel < 1000 && ancienSolde >= 1000) {
    Serial.println(" Solde critique < 1000 Ar");
    for (int i = 0; i < 3; i++) {
      digitalWrite(LED_ROUGE_PIN, HIGH);
      digitalWrite(LED_VERTE_PIN, HIGH);
      delay(200);
      digitalWrite(LED_ROUGE_PIN, LOW);
      digitalWrite(LED_VERTE_PIN, LOW);
      delay(200);
    }
    digitalWrite(LED_VERTE_PIN, HIGH);
  }
  updateLCD();
  lastActivity = millis();
}
void updateLCD() {
  if (!lcdOn) {
    lcd.backlight();
    lcdOn = true;
  }
  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print("Solde:");
  if (soldeActuel >= 10000) {
    lcd.printf("%.0fAr", soldeActuel);
  } else if (soldeActuel >= 1000) {
    lcd.printf("%.0f Ar", soldeActuel);
  } else {
    lcd.printf("%.0f Ar ", soldeActuel);
  }
  uint8_t batt = readBatteryLevel();
  lcd.setCursor(15, 0);
  if (batt > 80) lcd.write(byte(0xFF));
  else if (batt > 20) lcd.print("=");
  else lcd.print("!");
  lcd.setCursor(0, 1);
  lcd.print("Conso:");
  if (totalLitres >= 1000) {
    lcd.printf("%.1fL", totalLitres);
  } else if (totalLitres >= 100) {
    lcd.printf("%.1f L", totalLitres);
  } else {
    lcd.printf("%.2f L", totalLitres);
  }
  lcd.setCursor(13, 0);
  lcd.print(valveOpen ? " ON" : "OFF");
  lastActivity = millis();
}
void openValve() {
  if (RELAY_TYPE_ACTIVE_LOW) {
    digitalWrite(VALVE_RELAY_PIN, LOW);
  } else {
    digitalWrite(VALVE_RELAY_PIN, HIGH);
  }
  valveOpen = true;
  Serial.println(" Vanne OUVERTE");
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
  Serial.println(" Vanne FERMÉE");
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
  lastSave = millis();
  Serial.println(" Sauvegardé");
}
uint8_t readBatteryLevel() {
  return 85;
}
void updateLEDs() {
  if (soldeActuel <= 0) {
    digitalWrite(LED_ROUGE_PIN, HIGH);
    digitalWrite(LED_VERTE_PIN, LOW);
  } else if (soldeActuel < 1000) {
    static unsigned long lastBlink = 0;
    if (millis() - lastBlink > 500) {
      digitalWrite(LED_ROUGE_PIN, !digitalRead(LED_ROUGE_PIN));
      lastBlink = millis();
    }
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
void displayStats() {
  float rate = (stats.txSuccess + stats.txFailed) > 0 ? (float)stats.txSuccess / (stats.txSuccess + stats.txFailed) * 100 : 100;
  Serial.println("\n╔═══════════════════════════╗");
  Serial.println("║ STATISTIQUES ║");
  Serial.println("╠═══════════════════════════╣");
  Serial.printf("║ TX Success: %-13d ║\n", stats.txSuccess);
  Serial.printf("║ TX Failed : %-13d ║\n", stats.txFailed);
  Serial.printf("║ Taux : %-12.1f%% ║\n", rate);
  Serial.printf("║ CMD reçus : %-13d ║\n", stats.cmdReceived);
  Serial.printf("║ Recharges : %-13d ║\n", stats.recharges);
  Serial.printf("║ Total rech: %-11.0f Ar ║\n", stats.totalRecharge);
  Serial.println("╠═══════════════════════════╣");
  Serial.printf("║ Solde : %-11.0f Ar ║\n", soldeActuel);
  Serial.printf("║ Volume : %-12.2f L ║\n", totalLitres);
  Serial.printf("║ Batterie : %-12d%% ║\n", readBatteryLevel());
  Serial.printf("║ Vanne : %-13s ║\n", valveOpen ? "OUVERTE" : "FERMÉE");
  Serial.println("╚═══════════════════════════╝\n");
}
void handleSerial() {
  if (!Serial.available()) return;
  String cmd = Serial.readStringUntil('\n');
  cmd.trim();
  if (cmd == "stats") {
    displayStats();
  } else if (cmd == "test") {
    Serial.println("\n Test transmission...");
    transmitData();
  } else if (cmd == "open") {
    openValve();
  } else if (cmd == "close") {
    closeValve();
  } else if (cmd == "testrelais") {
    Serial.println("\n╔══ TEST RELAIS ══╗");
    Serial.println("Ouverture...");
    openValve();
    delay(2000);
    Serial.println("Fermeture...");
    closeValve();
    delay(2000);
    Serial.println("Ouverture...");
    openValve();
    Serial.println(" Test OK\n");
  } else if (cmd.startsWith("solde ")) {
    float montant = cmd.substring(6).toFloat();
    soldeActuel = montant;
    saveData();
    lastSavedSolde = soldeActuel;
    if (!valveOpen && soldeActuel > 0) openValve();
    updateLCD();
    Serial.printf(" Solde: %.0f Ar\n", soldeActuel);
  } else if (cmd == "reset") {
    Serial.println("\n RÉINITIALISATION COMPLÈTE...");
    soldeActuel = 5000;
    totalLitres = 0;
    saveData();
    lastSavedSolde = soldeActuel;
    memset(&stats, 0, sizeof(stats));
    packetCounter = 0;
    if (soldeActuel > 0 && !valveOpen) openValve();
    updateLCD();
    Serial.println(" Réinitialisation OK");
    Serial.println(" Solde : 5000 Ar");
    Serial.println(" Volume: 0 L");
    Serial.println(" Stats : RAZ");
    Serial.println(" Vanne : OUVERTE\n");
  } else if (cmd == "info") {
    Serial.println("\n╔═══════════════════════════╗");
    Serial.println("║ INFORMATIONS ║");
    Serial.println("╠═══════════════════════════╣");
    Serial.printf("║ Solde : %-13.0f Ar ║\n", soldeActuel);
    Serial.printf("║ Volume : %-14.2f L ║\n", totalLitres);
    Serial.printf("║ Batterie: %-14d%% ║\n", readBatteryLevel());
    Serial.printf("║ Vanne : %-15s ║\n", valveOpen ? "OUVERTE" : "FERMÉE");
    Serial.printf("║ Canal RF: %-13d MHz ║\n", 2400 + CANAL_FIXE);
    Serial.printf("║ Uptime : %-13lu s ║\n", millis() / 1000);
    Serial.println("╚═══════════════════════════╝\n");
  } else if (cmd == "save") {
    saveData();
  } else if (cmd == "help") {
    Serial.println("\n╔═══════════════════════════════════╗");
    Serial.println("║ COMMANDES ║");
    Serial.println("╠═══════════════════════════════════╣");
    Serial.println("║ stats - Statistiques ║");
    Serial.println("║ test - Test transmission ║");
    Serial.println("║ info - Infos système ║");
    Serial.println("║ open - Ouvrir vanne ║");
    Serial.println("║ close - Fermer vanne ║");
    Serial.println("║ testrelais - Test relais ║");
    Serial.println("║ solde 5000 - Définir solde ║");
    Serial.println("║ reset - Réinitialisation (5000Ar) ║");
    Serial.println("║ save - Sauvegarder ║");
    Serial.println("║ help - Aide ║");
    Serial.println("╚═══════════════════════════════════╝\n");
  }
}
void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.println("\n\n╔═══════════════════════════════════╗");
  Serial.println("║ COMPTEUR EAU - VERSION CORRIGÉE ║");
  Serial.println("║ Présentation 11 Décembre 2025 ║");
  Serial.println("╚═══════════════════════════════════╝\n");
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
  lcd.print(" COMPTEUR EAU");
  lcd.setCursor(0, 1);
  lcd.print("Version Corrigée");
  delay(2000);
  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print("Initialisation");
  lcd.setCursor(0, 1);
  lcd.print(" Radio...");
  setupRadio();
  lcd.setCursor(0, 1);
  lcd.print(" Memoire...");
  prefs.begin("compteur", true);
  soldeActuel = prefs.getFloat("solde", 0.0);
  totalLitres = prefs.getFloat("volume", 0.0);
  prefs.end();
  if (isnan(soldeActuel) || soldeActuel < 0) soldeActuel = 0.0;
  if (isnan(totalLitres) || totalLitres < 0) totalLitres = 0.0;
  lastSavedSolde = soldeActuel;
  Serial.printf(" Solde : %.0f Ar\n", soldeActuel);
  Serial.printf(" Volume: %.2f L\n\n", totalLitres);
  if (soldeActuel <= 0) {
    closeValve();
  }
  updateLCD();
  lastActivity = millis();
  lastTx = millis();
  Serial.println("╔═══════════════════════════════════╗");
  Serial.println("║ SYSTÈME PRÊT ║");
  Serial.println("╚═══════════════════════════════════╝");
  Serial.println("\n Commandes: stats|test|info|help\n");
}
void loop() {
  unsigned long now = millis();
  if (lcdOn && (now - lastActivity > LCD_TIMEOUT)) {
    lcd.noBacklight();
    lcdOn = false;
  }
  checkCommands();
  if (now - lastTx >= TX_INTERVAL) {
    Serial.println(" TX auto");
    transmitData();
    lastTx = now;
  }
  if (pulseCount > 0) {
    calculateFlow();
  }
  updateLEDs();
  handleSerial();
  delay(10);
}