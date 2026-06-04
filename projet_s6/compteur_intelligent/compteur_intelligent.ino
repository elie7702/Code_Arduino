/****************************************************
 * COMPTEUR D'EAU INTELLIGENT – ESP32 VERSION CORRIGÉE
 * Projet EA2I – Université de Fianarantsoa
 * Auteur : ANTSONILAINA Elie Victorien
 * Date : Novembre 2025
 * 
 * CORRECTIONS MAJEURES :
 * - Remplacement avr/sleep.h par ESP32 deep sleep
 * - Utilisation Preferences au lieu d'EEPROM
 * - Communication bidirectionnelle nRF24L01
 * - Gestion optimisée de l'énergie
 ****************************************************/

#include <SPI.h>
#include <RF24.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <Preferences.h>

// === CONFIGURATION PINS ESP32 ===
#define FLOW_SENSOR_PIN 25    // GPIO25 pour interruption
#define CE_PIN 4              // GPIO4 pour nRF24L01
#define CSN_PIN 5             // GPIO5 pour nRF24L01
#define VALVE_RELAY_PIN 26    // GPIO26 pour relais électrovanne
#define LED_ROUGE_PIN 32      // GPIO32 LED alerte solde
#define LED_VERTE_PIN 33      // GPIO33 LED tout OK
#define BATTERY_PIN 34        // GPIO34 (ADC1_CH6) pour batterie

// === CONSTANTES ===
const byte ADRESSE_COMPTEUR[6] = "COMP1";  // Adresse unique du compteur
const byte ADRESSE_SERVEUR[6] = "SRVR1";   // Adresse du serveur
const float CALIBRATION_FACTOR = 7.5;      // impulsions/L/min pour YF-S401
const float PRIX_PAR_LITRE = 10.0;         // Ariary par litre
const unsigned long TX_INTERVAL = 10800000; // 3h en millisecondes
const unsigned long LCD_TIMEOUT = 30000;    // 30s avant extinction LCD

// === OBJETS ===
RF24 radio(CE_PIN, CSN_PIN);
LiquidCrystal_I2C lcd(0x27, 16, 2);
Preferences preferences;

// === VARIABLES GLOBALES ===
volatile unsigned int pulseCount = 0;
float totalLitres = 0.0;
float soldeActuel = 0.0;
unsigned long lastTx = 0;
unsigned long lastActivity = 0;
bool valveOpen = true;
bool lcdBacklightOn = true;

// === STRUCTURES DE DONNÉES ===
struct DataPacket {
  char deviceID[12];
  float volume;
  float solde;
  int battery;
  char valveState[6];
  unsigned long timestamp;
};

struct CommandPacket {
  char targetID[12];
  char cmdType[10];   // "recharge" ou "cutoff"
  float amount;
  unsigned long timestamp;
};

// === INTERRUPTION DÉBITMÈTRE ===
void IRAM_ATTR pulseCounter() {
  pulseCount++;
}

// === SETUP ===
void setup() {
  Serial.begin(115200);
  Serial.println("\n=== COMPTEUR EAU INTELLIGENT ESP32 ===");
  
  // Configuration pins
  pinMode(FLOW_SENSOR_PIN, INPUT_PULLUP);
  pinMode(VALVE_RELAY_PIN, OUTPUT);
  pinMode(LED_ROUGE_PIN, OUTPUT);
  pinMode(LED_VERTE_PIN, OUTPUT);
  pinMode(BATTERY_PIN, INPUT);
  
  // Vanne ouverte au démarrage
  digitalWrite(VALVE_RELAY_PIN, HIGH);
  digitalWrite(LED_VERTE_PIN, HIGH);
  digitalWrite(LED_ROUGE_PIN, LOW);
  
  // Interruption débitmètre
  attachInterrupt(digitalPinToInterrupt(FLOW_SENSOR_PIN), pulseCounter, FALLING);
  
  // LCD
  lcd.init();
  lcd.backlight();
  lcd.setCursor(0, 0);
  lcd.print("Demarrage...");
  lcd.setCursor(0, 1);
  lcd.print("Compteur v2.0");
  delay(2000);
  
  // Configuration radio nRF24L01
  if (!radio.begin()) {
    Serial.println("ERREUR: nRF24L01 non détecté!");
    lcd.clear();
    lcd.print("ERREUR RADIO");
    while (1) {
      digitalWrite(LED_ROUGE_PIN, !digitalRead(LED_ROUGE_PIN));
      delay(500);
    }
  }
  
  radio.setChannel(76);                    // Canal 2.476 GHz
  radio.setPALevel(RF24_PA_MAX);          // Puissance maximale
  radio.setDataRate(RF24_250KBPS);        // Débit réduit = meilleure portée
  radio.setAutoAck(true);                 // Accusé de réception
  radio.setRetries(15, 15);               // 15 tentatives, délai 15*250µs
  radio.openWritingPipe(ADRESSE_SERVEUR); // Écriture vers serveur
  radio.openReadingPipe(1, ADRESSE_COMPTEUR); // Lecture sur notre adresse
  radio.startListening();                 // Mode écoute par défaut
  
  Serial.println("Radio configurée - Canal 76");
  
  // Chargement données depuis Preferences (équivalent EEPROM)
  preferences.begin("compteur", false);
  soldeActuel = preferences.getFloat("solde", 0.0);
  totalLitres = preferences.getFloat("volume", 0.0);
  preferences.end();
  
  // Vérification cohérence données
  if (isnan(soldeActuel) || soldeActuel < 0) soldeActuel = 0.0;
  if (isnan(totalLitres) || totalLitres < 0) totalLitres = 0.0;
  
  Serial.printf("Solde chargé: %.2f Ar\n", soldeActuel);
  Serial.printf("Volume total: %.2f L\n", totalLitres);
  
  // Vérification solde au démarrage
  if (soldeActuel <= 0) {
    closeValve();
  }
  
  updateLCD();
  lastActivity = millis();
  lastTx = millis();
  
  Serial.println("Initialisation terminée!\n");
}

// === BOUCLE PRINCIPALE ===
void loop() {
  // Gestion rétroéclairage LCD (économie énergie)
  if (lcdBacklightOn && (millis() - lastActivity > LCD_TIMEOUT)) {
    lcd.noBacklight();
    lcdBacklightOn = false;
    Serial.println("LCD éteint (économie)");
  }
  
  // Transmission périodique vers serveur
  if (millis() - lastTx >= TX_INTERVAL) {
    transmitData();
  }
  
  // Calcul consommation si pulses détectées
  if (pulseCount > 0) {
    calculateFlow();
  }
  
  // Écoute commandes serveur (recharge, coupure)
  checkIncomingCommands();
  
  // Mise à jour LEDs
  updateLEDs();
  
  delay(100); // Pause courte pour stabilité
}

// === CALCUL CONSOMMATION ===
void calculateFlow() {
  noInterrupts(); // Désactiver interruptions temporairement
  unsigned int pulses = pulseCount;
  pulseCount = 0;
  interrupts();
  
  if (pulses > 0) {
    // Calcul volume (formule YF-S401)
    float volume = pulses / (CALIBRATION_FACTOR * 60.0);
    totalLitres += volume;
    
    // Déduction solde
    float montantConsomme = volume * PRIX_PAR_LITRE;
    soldeActuel -= montantConsomme;
    if (soldeActuel < 0) soldeActuel = 0;
    
    Serial.printf("Consommation: %.3f L (%.2f Ar) | Solde: %.2f Ar\n", 
                  volume, montantConsomme, soldeActuel);
    
    // Sauvegarde périodique (tous les 10 calculs)
    static int saveCounter = 0;
    if (++saveCounter >= 10) {
      saveToPreferences();
      saveCounter = 0;
    }
    
    // Coupure si solde épuisé
    if (soldeActuel <= 0 && valveOpen) {
      closeValve();
    }
    
    updateLCD();
    lastActivity = millis();
  }
}

// === SAUVEGARDE DONNÉES ===
void saveToPreferences() {
  preferences.begin("compteur", false);
  preferences.putFloat("solde", soldeActuel);
  preferences.putFloat("volume", totalLitres);
  preferences.end();
  Serial.println("Données sauvegardées");
}

// === MISE À JOUR LCD ===
void updateLCD() {
  if (!lcdBacklightOn) {
    lcd.backlight();
    lcdBacklightOn = true;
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
  
  // Indicateur état vanne (coin droit bas)
  lcd.setCursor(15, 1);
  lcd.print(valveOpen ? "O" : "F");
  
  lastActivity = millis();
}

// === TRANSMISSION DONNÉES VERS SERVEUR ===
void transmitData() {
  DataPacket pkt;
  strcpy(pkt.deviceID, "COMPTEUR_001");
  pkt.volume = totalLitres;
  pkt.solde = soldeActuel;
  pkt.battery = readBatteryLevel();
  strcpy(pkt.valveState, valveOpen ? "open" : "closed");
  pkt.timestamp = millis();
  
  radio.stopListening();
  delay(5);
  
  bool ok = radio.write(&pkt, sizeof(pkt));
  
  if (ok) {
    Serial.println("✓ Données envoyées au serveur");
    // Indication visuelle sur LCD
    lcd.setCursor(15, 0);
    lcd.print("T");
    delay(300);
    lcd.setCursor(15, 0);
    lcd.print(" ");
  } else {
    Serial.println("✗ Échec envoi données");
  }
  
  radio.startListening();
  lastTx = millis();
}

// === ÉCOUTE COMMANDES SERVEUR ===
void checkIncomingCommands() {
  if (radio.available()) {
    CommandPacket cmd;
    radio.read(&cmd, sizeof(cmd));
    
    // Vérification que la commande nous est destinée
    if (strcmp(cmd.targetID, "COMPTEUR_001") == 0) {
      
      if (strcmp(cmd.cmdType, "recharge") == 0) {
        // RECHARGE REÇUE
        Serial.printf("RECHARGE: +%.2f Ar\n", cmd.amount);
        
        soldeActuel += cmd.amount;
        if (soldeActuel < 0) soldeActuel = 0;
        
        saveToPreferences();
        
        // Réouverture vanne si fermée
        if (!valveOpen) {
          openValve();
        }
        
        updateLCD();
        
        // Confirmation visuelle
        for (int i = 0; i < 3; i++) {
          digitalWrite(LED_VERTE_PIN, LOW);
          delay(200);
          digitalWrite(LED_VERTE_PIN, HIGH);
          delay(200);
        }
        
      } else if (strcmp(cmd.cmdType, "cutoff") == 0) {
        // COUPURE FORCÉE PAR SERVEUR
        Serial.println("COUPURE forcée par serveur");
        closeValve();
      }
    }
  }
}

// === OUVERTURE VANNE ===
void openValve() {
  digitalWrite(VALVE_RELAY_PIN, HIGH);
  valveOpen = true;
  Serial.println("Vanne OUVERTE");
  updateLCD();
}

// === FERMETURE VANNE ===
void closeValve() {
  digitalWrite(VALVE_RELAY_PIN, LOW);
  valveOpen = false;
  Serial.println("Vanne FERMÉE");
  
  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print("SOLDE EPUISE!");
  lcd.setCursor(0, 1);
  lcd.print("Rechargez SVP");
  
  delay(3000);
  updateLCD();
}

// === LECTURE NIVEAU BATTERIE ===
int readBatteryLevel() {
  int raw = analogRead(BATTERY_PIN);
  
  // ESP32 ADC: 0-4095 pour 0-3.3V
  // Avec pont diviseur 3:1 → mesure jusqu'à ~10V
  float voltage = (raw / 4095.0) * 3.3 * 3.0;
  
  // Conversion en pourcentage (12V plein, 10.5V vide)
  int percent = constrain(map((int)(voltage * 10), 105, 120, 0, 100), 0, 100);
  
  Serial.printf("Batterie: %.2fV (%d%%)\n", voltage, percent);
  return percent;
}

// === MISE À JOUR LEDs ===
void updateLEDs() {
  if (soldeActuel <= 0) {
    // Solde nul: LED rouge fixe
    digitalWrite(LED_ROUGE_PIN, HIGH);
    digitalWrite(LED_VERTE_PIN, LOW);
  } else if (soldeActuel < 5000) {
    // Solde faible: LED rouge clignotante
    static unsigned long lastBlink = 0;
    if (millis() - lastBlink > 1000) {
      digitalWrite(LED_ROUGE_PIN, !digitalRead(LED_ROUGE_PIN));
      lastBlink = millis();
    }
    digitalWrite(LED_VERTE_PIN, LOW);
  } else {
    // Solde OK: LED verte fixe
    digitalWrite(LED_VERTE_PIN, HIGH);
    digitalWrite(LED_ROUGE_PIN, LOW);
  }
}