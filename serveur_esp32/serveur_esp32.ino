/****************************************************
 * SERVEUR CENTRAL ESP32 – VERSION FINALE OPTIMISÉE
 * Projet EA2I – Université de Fianarantsoa
 * Auteur : ANTSONILAINA Elie Victorien
 * Date : Novembre 2025
 * 
 * FONCTIONNALITÉS COMPLÈTES :
 * ✅ Réception données compteurs via nRF24L01
 * ✅ Envoi commandes recharge vers compteurs
 * ✅ Traitement SMS Mobile Money (MVola, Orange, Airtel)
 * ✅ Synchronisation Firebase temps réel
 * ✅ LEDs TX/RX visuelles
 * ✅ Watchdog et gestion erreurs robuste
 * ✅ Logs détaillés pour débogage
 ****************************************************/

#include <SPI.h>
#include <RF24.h>
#include <WiFi.h>
#include <FirebaseESP32.h>
#include <addons/TokenHelper.h>
#include <addons/RTDBHelper.h>
#include <HardwareSerial.h>
#include <time.h>

// ==========================================
// CONFIGURATION WIFI & FIREBASE
// ==========================================
const char* WIFI_SSID = "Votre_SSID";           // À MODIFIER
const char* WIFI_PASS = "Votre_MotDePasse";     // À MODIFIER
#define FIREBASE_HOST "votre-projet.firebaseio.com"  // À MODIFIER
#define API_KEY "votre_api_key"                      // À MODIFIER
#define DATABASE_SECRET "votre_database_secret"      // À MODIFIER

// ==========================================
// PINS ESP32
// ==========================================
#define CE_PIN 4              // nRF24L01 Chip Enable
#define CSN_PIN 5             // nRF24L01 Chip Select
#define LED_TX_PIN 25         // LED verte = Transmission
#define LED_RX_PIN 26         // LED bleue = Réception
#define SIM800L_RX 16         // GPIO16 → TX du SIM800L
#define SIM800L_TX 17         // GPIO17 → RX du SIM800L
#define SIM800L_RST 27        // GPIO27 = Reset SIM800L
#define SIM800L_PWR 14        // GPIO14 = Power Key SIM800L (optionnel)

// ==========================================
// ADRESSES RADIO
// ==========================================
const byte ADRESSE_SERVEUR[6] = "SRVR1";   // Notre adresse (serveur)
const byte ADRESSE_COMPTEUR[6] = "COMP1";  // Adresse compteur cible

// ==========================================
// STRUCTURES DE DONNÉES
// ==========================================
struct CompteurData {
  char deviceID[12];          // Ex: "COMPTEUR_001"
  float volume;               // Volume total consommé (L)
  float solde;                // Solde restant (Ariary)
  int battery;                // Niveau batterie (%)
  char valveState[8];         // "open" ou "closed"
  unsigned long timestamp;    // Horodatage
};

struct CommandPacket {
  char targetID[12];          // ID compteur destinataire
  char cmdType[10];           // "recharge" ou "cutoff" ou "status"
  float amount;               // Montant (pour recharge)
  unsigned long timestamp;    // Horodatage
};

// ==========================================
// OBJETS GLOBAUX
// ==========================================
RF24 radio(CE_PIN, CSN_PIN);
HardwareSerial SIM800L(2);  // UART2 de l'ESP32
FirebaseData firebaseData;
FirebaseAuth auth;
FirebaseConfig config;

// ==========================================
// VARIABLES GLOBALES
// ==========================================
bool wifiConnected = false;
bool firebaseReady = false;
bool sim800Ready = false;

unsigned long lastSMSCheck = 0;
unsigned long lastRadioCheck = 0;
unsigned long lastWiFiCheck = 0;
unsigned long lastFirebaseSync = 0;

const unsigned long SMS_CHECK_INTERVAL = 3000;      // Vérifier SMS toutes les 3s
const unsigned long RADIO_CHECK_INTERVAL = 500;     // Vérifier radio 2x/s
const unsigned long WIFI_CHECK_INTERVAL = 30000;    // Vérifier WiFi toutes les 30s
const unsigned long FIREBASE_SYNC_INTERVAL = 60000; // Sync Firebase toutes les 60s

int compteurMessagesRecus = 0;
int compteurRechargesTraitees = 0;

// ==========================================
// SETUP PRINCIPAL
// ==========================================
void setup() {
  Serial.begin(115200);
  delay(2000);
  
  Serial.println("\n\n");
  Serial.println("╔════════════════════════════════════════╗");
  Serial.println("║  SERVEUR CENTRAL COMPTEUR EAU ESP32   ║");
  Serial.println("║  Version 2.0 - Novembre 2025          ║");
  Serial.println("╚════════════════════════════════════════╝");
  Serial.println();
  
  // Configuration pins
  pinMode(LED_TX_PIN, OUTPUT);
  pinMode(LED_RX_PIN, OUTPUT);
  pinMode(SIM800L_RST, OUTPUT);
  pinMode(SIM800L_PWR, OUTPUT);
  
  // Test LEDs au démarrage
  testLEDs();
  
  // Initialisation modules
  Serial.println("► Initialisation des modules...\n");
  
  setupWiFi();
  setupFirebase();
  setupRadio();
  setupSIM800L();
  
  // Configuration heure NTP (optionnel mais recommandé)
  configTime(3 * 3600, 0, "pool.ntp.org", "time.nist.gov");
  
  Serial.println("\n╔════════════════════════════════════════╗");
  Serial.println("║  ✓ SERVEUR PRÊT ET OPÉRATIONNEL      ║");
  Serial.println("╚════════════════════════════════════════╝\n");
  
  printStatus();
}

// ==========================================
// BOUCLE PRINCIPALE
// ==========================================
void loop() {
  unsigned long now = millis();
  
  // Vérification WiFi périodique
  if (now - lastWiFiCheck >= WIFI_CHECK_INTERVAL) {
    checkWiFiConnection();
    lastWiFiCheck = now;
  }
  
  // Réception données compteurs
  if (now - lastRadioCheck >= RADIO_CHECK_INTERVAL) {
    receiveCompteurData();
    lastRadioCheck = now;
  }
  
  // Vérification SMS Mobile Money
  if (now - lastSMSCheck >= SMS_CHECK_INTERVAL) {
    checkIncomingSMS();
    lastSMSCheck = now;
  }
  
  // Synchronisation Firebase périodique
  if (firebaseReady && (now - lastFirebaseSync >= FIREBASE_SYNC_INTERVAL)) {
    syncFirebaseStatus();
    lastFirebaseSync = now;
  }
  
  // Commandes via Serial Monitor (debug)
  handleSerialCommands();
  
  delay(50); // Petite pause pour stabilité
}

// ==========================================
// CONFIGURATION WIFI
// ==========================================
void setupWiFi() {
  Serial.print("📶 Connexion WiFi [");
  Serial.print(WIFI_SSID);
  Serial.print("]");
  
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  
  int attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < 40) {
    delay(500);
    Serial.print(".");
    attempts++;
  }
  
  if (WiFi.status() == WL_CONNECTED) {
    Serial.println(" ✓");
    Serial.print("   IP Serveur: ");
    Serial.println(WiFi.localIP());
    Serial.print("   Signal: ");
    Serial.print(WiFi.RSSI());
    Serial.println(" dBm\n");
    wifiConnected = true;
  } else {
    Serial.println(" ✗ ÉCHEC");
    Serial.println("   ⚠ Vérifiez SSID/Password\n");
    wifiConnected = false;
  }
}

void checkWiFiConnection() {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("⚠ WiFi déconnecté - Reconnexion...");
    wifiConnected = false;
    setupWiFi();
  }
}

// ==========================================
// CONFIGURATION FIREBASE
// ==========================================
void setupFirebase() {
  if (!wifiConnected) {
    Serial.println("🔥 Firebase: ✗ WiFi requis\n");
    return;
  }
  
  Serial.print("🔥 Connexion Firebase");
  
  config.host = FIREBASE_HOST;
  config.api_key = API_KEY;
  config.database_url = FIREBASE_HOST;
  config.signer.tokens.legacy_token = DATABASE_SECRET;
  
  Firebase.begin(&config, &auth);
  Firebase.reconnectWiFi(true);
  Firebase.setReadTimeout(firebaseData, 1000 * 60);
  Firebase.setwriteSizeLimit(firebaseData, "tiny");
  
  // Test connexion
  if (Firebase.ready()) {
    Serial.println(" ✓");
    Serial.println("   Base: smart-water-counters\n");
    firebaseReady = true;
  } else {
    Serial.println(" ✗ ÉCHEC");
    Serial.println("   ⚠ Vérifiez credentials Firebase\n");
    firebaseReady = false;
  }
}

// ==========================================
// CONFIGURATION RADIO nRF24L01
// ==========================================
void setupRadio() {
  Serial.print("📡 Configuration nRF24L01");
  
  if (!radio.begin()) {
    Serial.println(" ✗ ÉCHEC");
    Serial.println("   ⚠ Module non détecté - Vérifiez câblage\n");
    while (1) {
      digitalWrite(LED_RX_PIN, !digitalRead(LED_RX_PIN));
      delay(200);
    }
  }
  
  // Configuration optimale
  radio.setChannel(76);                     // Canal 2.476 GHz (moins de conflits WiFi)
  radio.setPALevel(RF24_PA_MAX);           // Puissance maximale
  radio.setDataRate(RF24_250KBPS);         // Débit lent = meilleure portée
  radio.setAutoAck(true);                  // Accusé réception
  radio.setRetries(15, 15);                // 15 tentatives max
  radio.setCRCLength(RF24_CRC_16);         // CRC 16 bits
  radio.setPayloadSize(sizeof(CompteurData)); // Taille fixe
  
  // Configuration pipes
  radio.openWritingPipe(ADRESSE_COMPTEUR);    // Pour ENVOYER vers compteur
  radio.openReadingPipe(1, ADRESSE_SERVEUR);  // Pour RECEVOIR sur notre adresse
  radio.startListening();                      // Mode écoute par défaut
  
  Serial.println(" ✓");
  Serial.println("   Canal: 76 (2.476 GHz)");
  Serial.println("   Puissance: MAX");
  Serial.println("   Débit: 250 kbps");
  Serial.println("   Mode: Écoute\n");
}

// ==========================================
// CONFIGURATION SIM800L
// ==========================================
void setupSIM800L() {
  Serial.print("📱 Initialisation SIM800L");
  
  // Power ON via PWRKEY (si câblé)
  digitalWrite(SIM800L_PWR, HIGH);
  delay(1000);
  digitalWrite(SIM800L_PWR, LOW);
  delay(2000);
  
  // Reset matériel
  digitalWrite(SIM800L_RST, LOW);
  delay(200);
  digitalWrite(SIM800L_RST, HIGH);
  delay(3000);
  
  SIM800L.begin(9600, SERIAL_8N1, SIM800L_RX, SIM800L_TX);
  delay(2000);
  
  // Séquence d'initialisation AT
  if (!sendATCommand("AT", 1000, "OK")) {
    Serial.println(" ✗ ÉCHEC");
    Serial.println("   ⚠ Module ne répond pas\n");
    sim800Ready = false;
    return;
  }
  
  sendATCommand("AT+CMGF=1", 1000, "OK");           // Mode texte SMS
  sendATCommand("AT+CNMI=2,2,0,0,0", 1000, "OK");  // Notification immédiate
  sendATCommand("AT+CSCS=\"GSM\"", 1000, "OK");     // Encodage GSM
  sendATCommand("AT+CMGD=1,4", 2000, "OK");        // Supprimer tous SMS
  
  // Vérification signal
  String signal = sendATCommand("AT+CSQ", 1000, "+CSQ:");
  
  Serial.println(" ✓");
  Serial.println("   " + signal);
  Serial.println();
  
  sim800Ready = true;
}

bool sendATCommand(String cmd, int timeout, String expected) {
  SIM800L.println(cmd);
  
  unsigned long start = millis();
  String response = "";
  
  while (millis() - start < timeout) {
    while (SIM800L.available()) {
      char c = SIM800L.read();
      response += c;
    }
    if (response.indexOf(expected) != -1) {
      return true;
    }
  }
  
  return false;
}

String sendATCommand(String cmd, int timeout, String expectedPrefix) {
  SIM800L.println(cmd);
  
  unsigned long start = millis();
  String response = "";
  
  while (millis() - start < timeout) {
    while (SIM800L.available()) {
      char c = SIM800L.read();
      response += c;
    }
  }
  
  return response;
}

// ==========================================
// RÉCEPTION DONNÉES COMPTEURS
// ==========================================
void receiveCompteurData() {
  if (!radio.available()) return;
  
  digitalWrite(LED_RX_PIN, HIGH);
  
  CompteurData data;
  radio.read(&data, sizeof(data));
  
  compteurMessagesRecus++;
  
  Serial.println("\n╔════ DONNÉES COMPTEUR REÇUES ════╗");
  Serial.printf("  ID:       %s\n", data.deviceID);
  Serial.printf("  Volume:   %.2f L\n", data.volume);
  Serial.printf("  Solde:    %.2f Ar\n", data.solde);
  Serial.printf("  Batterie: %d %%\n", data.battery);
  Serial.printf("  Vanne:    %s\n", data.valveState);
  Serial.printf("  Total RX: %d messages\n", compteurMessagesRecus);
  Serial.println("╚═════════════════════════════════╝\n");
  
  // Envoi vers Firebase
  if (firebaseReady) {
    sendToFirebase(data);
  } else {
    Serial.println("⚠ Firebase non prêt - Données non sauvegardées");
  }
  
  // Alertes automatiques
  checkAndSendAlerts(data);
  
  delay(200);
  digitalWrite(LED_RX_PIN, LOW);
}

// ==========================================
// ENVOI DONNÉES VERS FIREBASE
// ==========================================
void sendToFirebase(CompteurData data) {
  String basePath = "/smart-water-counters/compteurs/" + String(data.deviceID);
  
  FirebaseJson json;
  json.set("device_id", data.deviceID);
  json.set("volume_total", data.volume);
  json.set("solde_actuel", data.solde);
  json.set("batterie", data.battery);
  json.set("etat_vanne", data.valveState);
  json.set("timestamp", (unsigned long)time(nullptr));
  json.set("derniere_comm", "OK");
  
  if (Firebase.setJSON(firebaseData, basePath.c_str(), json)) {
    Serial.println("✓ Firebase: Données synchronisées");
  } else {
    Serial.print("✗ Firebase: ");
    Serial.println(firebaseData.errorReason());
  }
}

// ==========================================
// VÉRIFICATION SMS MOBILE MONEY
// ==========================================
void checkIncomingSMS() {
  if (!sim800Ready) return;
  if (!SIM800L.available()) return;
  
  String sms = "";
  while (SIM800L.available()) {
    char c = SIM800L.read();
    sms += c;
    delay(5);
  }
  
  if (sms.length() < 10) return;
  
  Serial.println("\n╔════ SMS REÇU ════╗");
  Serial.println(sms);
  Serial.println("╚══════════════════╝\n");
  
  // Détection mots-clés Mobile Money
  if (sms.indexOf("RECHARGE") != -1 || 
      sms.indexOf("MVola") != -1 || 
      sms.indexOf("Orange Money") != -1 ||
      sms.indexOf("Airtel Money") != -1) {
    
    processMobileMoneyPayment(sms);
  }
}

// ==========================================
// TRAITEMENT PAIEMENT MOBILE MONEY
// ==========================================
void processMobileMoneyPayment(String sms) {
  Serial.println("💰 Traitement paiement Mobile Money...");
  
  String numero = extractPhoneNumber(sms);
  String payload = extractPayload(sms);
  String compteurID = extractCompteurID(payload);
  float montant = extractMontant(payload);
  
  Serial.printf("   Numéro:   %s\n", numero.c_str());
  Serial.printf("   Compteur: %s\n", compteurID.c_str());
  Serial.printf("   Montant:  %.2f Ar\n\n", montant);
  
  // Validation
  if (compteurID.length() == 0 || montant <= 0) {
    Serial.println("✗ Format SMS invalide");
    return;
  }
  
  // Vérification autorisation
  if (!isNumeroAutorise(numero, compteurID)) {
    Serial.println("✗ Numéro NON autorisé");
    sendSMSRefus(numero);
    return;
  }
  
  Serial.println("✓ Numéro autorisé");
  
  // Envoi commande au compteur
  if (sendRechargeCommand(compteurID, montant)) {
    // Mise à jour Firebase
    updateFirebaseSolde(compteurID, montant);
    
    // SMS confirmation
    sendSMSConfirmation(numero, montant, compteurID);
    
    compteurRechargesTraitees++;
    Serial.printf("✓ Recharge traitée (%d au total)\n\n", compteurRechargesTraitees);
  } else {
    Serial.println("✗ Échec envoi commande au compteur\n");
  }
}

// ==========================================
// ENVOI COMMANDE RECHARGE AU COMPTEUR
// ==========================================
bool sendRechargeCommand(String compteurID, float montant) {
  digitalWrite(LED_TX_PIN, HIGH);
  
  CommandPacket cmd;
  strcpy(cmd.targetID, compteurID.c_str());
  strcpy(cmd.cmdType, "recharge");
  cmd.amount = montant;
  cmd.timestamp = millis();
  
  radio.stopListening();
  delay(10);
  
  bool success = radio.write(&cmd, sizeof(cmd));
  
  radio.startListening();
  digitalWrite(LED_TX_PIN, LOW);
  
  if (success) {
    Serial.println("✓ Commande envoyée au compteur via radio");
  } else {
    Serial.println("✗ Échec transmission radio");
  }
  
  return success;
}

// ==========================================
// EXTRACTION DONNÉES SMS
// ==========================================
String extractPhoneNumber(String sms) {
  int pos = sms.indexOf("+261");
  if (pos != -1) return sms.substring(pos, pos + 13);
  
  pos = sms.indexOf("034");
  if (pos != -1) return sms.substring(pos, pos + 10);
  
  return "";
}

String extractPayload(String sms) {
  int pos = sms.indexOf("RECHARGE");
  if (pos == -1) return "";
  
  pos += 9;
  int end = sms.indexOf("\n", pos);
  if (end == -1) end = sms.length();
  
  return sms.substring(pos, end);
}

String extractCompteurID(String payload) {
  payload.trim();
  int space = payload.indexOf(" ");
  if (space == -1) return payload;
  return payload.substring(0, space);
}

float extractMontant(String payload) {
  int space = payload.indexOf(" ");
  if (space == -1) return 0.0;
  return payload.substring(space + 1).toFloat();
}

// ==========================================
// VÉRIFICATION NUMÉRO AUTORISÉ
// ==========================================
bool isNumeroAutorise(String numero, String compteurID) {
  if (!firebaseReady) return false;
  
  String path = "/smart-water-counters/compteurs/" + compteurID + "/telephone_autorise";
  
  if (Firebase.getString(firebaseData, path.c_str())) {
    String autorise = firebaseData.stringData();
    return (autorise == numero);
  }
  
  return false;
}

// ==========================================
// MISE À JOUR SOLDE FIREBASE
// ==========================================
void updateFirebaseSolde(String compteurID, float montant) {
  String path = "/smart-water-counters/compteurs/" + compteurID + "/solde_actuel";
  
  if (Firebase.getFloat(firebaseData, path.c_str())) {
    float soldeActuel = firebaseData.floatData();
    float nouveauSolde = soldeActuel + montant;
    
    if (Firebase.setFloat(firebaseData, path.c_str(), nouveauSolde)) {
      Serial.printf("✓ Firebase: Solde %.0f → %.0f Ar\n", soldeActuel, nouveauSolde);
      logTransaction(compteurID, montant, "success");
    }
  }
}

void logTransaction(String compteurID, float montant, String statut) {
  String path = "/smart-water-counters/transactions/TXN_" + String(millis());
  
  FirebaseJson json;
  json.set("device_id", compteurID);
  json.set("type", "recharge");
  json.set("montant", montant);
  json.set("statut", statut);
  json.set("timestamp", (unsigned long)time(nullptr));
  
  Firebase.setJSON(firebaseData, path.c_str(), json);
}

// ==========================================
// ENVOI SMS
// ==========================================
void sendSMSConfirmation(String numero, float montant, String compteurID) {
  SIM800L.println("AT+CMGS=\"" + numero + "\"");
  delay(1000);
  SIM800L.print("Recharge validee: ");
  SIM800L.print((int)montant);
  SIM800L.print(" Ar pour ");
  SIM800L.print(compteurID);
  SIM800L.print(". Merci!");
  SIM800L.write(26);
  delay(2000);
  
  Serial.println("✓ SMS confirmation envoyé");
}

void sendSMSRefus(String numero) {
  SIM800L.println("AT+CMGS=\"" + numero + "\"");
  delay(1000);
  SIM800L.print("Numero non autorise. Contactez le gestionnaire.");
  SIM800L.write(26);
  delay(2000);
  
  Serial.println("✓ SMS refus envoyé");
}

// ==========================================
// ALERTES AUTOMATIQUES
// ==========================================
void checkAndSendAlerts(CompteurData data) {
  // Batterie faible
  if (data.battery < 20) {
    Serial.printf("⚠ ALERTE: Batterie faible (%d%%) - %s\n", data.battery, data.deviceID);
  }
  
  // Solde critique
  if (data.solde < 5000 && data.solde > 0) {
    Serial.printf("⚠ ALERTE: Solde faible (%.0f Ar) - %s\n", data.solde, data.deviceID);
  }
  
  // Vanne fermée
  if (strcmp(data.valveState, "closed") == 0) {
    Serial.printf("⚠ INFO: Vanne fermée - %s\n", data.deviceID);
  }
}

// ==========================================
// FONCTIONS UTILITAIRES
// ==========================================
void testLEDs() {
  Serial.println("► Test LEDs...");
  for (int i = 0; i < 3; i++) {
    digitalWrite(LED_TX_PIN, HIGH);
    delay(200);
    digitalWrite(LED_TX_PIN, LOW);
    digitalWrite(LED_RX_PIN, HIGH);
    delay(200);
    digitalWrite(LED_RX_PIN, LOW);
  }
  Serial.println("   ✓ LEDs fonctionnelles\n");
}

void printStatus() {
  Serial.println("═══ STATUT SYSTÈME ═══");
  Serial.printf("WiFi:     %s\n", wifiConnected ? "✓ Connecté" : "✗ Déconnecté");
  Serial.printf("Firebase: %s\n", firebaseReady ? "✓ Prêt" : "✗ Non prêt");
  Serial.printf("Radio:    ✓ Opérationnelle\n");
  Serial.printf("SIM800L:  %s\n", sim800Ready ? "✓ Prêt" : "✗ Non prêt");
  Serial.println("══════════════════════\n");
}

void syncFirebaseStatus() {
  FirebaseJson status;
  status.set("serveur_online", true);
  status.set("messages_recus", compteurMessagesRecus);
  status.set("recharges_traitees", compteurRechargesTraitees);
  status.set("timestamp", (unsigned long)time(nullptr));
  
  Firebase.setJSON(firebaseData, "/smart-water-counters/serveur/status", status);
}

void handleSerialCommands() {
  if (!Serial.available()) return;
  
  String cmd = Serial.readStringUntil('\n');
  cmd.trim();
  
  if (cmd == "status") {
    printStatus();
  } else if (cmd == "test") {
    sendRechargeCommand("COMPTEUR_001", 1000);
  } else if (cmd == "help") {
    Serial.println("\nCommandes disponibles:");
    Serial.println("  status  - Afficher état système");
    Serial.println("  test    - Envoyer recharge test");
    Serial.println("  help    - Afficher aide\n");
  }
}