/****************************************************
 * SERVEUR CENTRAL - STRUCTURES CORRIGÉES
 * ESP32 #2 - Version Finale Soutenance
 * 
 *  Structures identiques au compteur
 *  Firebase avec retry SSL
 *  Parser MVola fonctionnel
 *  AUTEUR : Elie Victorien
 ****************************************************/

#include <SPI.h>
#include <RF24.h>
#include <WiFi.h>
#include <FirebaseESP32.h>
#include <HardwareSerial.h>
#include <time.h>

#define USE_WIFI true
#define USE_FIREBASE true

const char* WIFI_SSID = "ElieV";
const char* WIFI_PASS = "1234567890";
#define FIREBASE_HOST "water-management-connect-default-rtdb.firebaseio.com"
#define DATABASE_SECRET "5adWL0ZNVVFORbNcK7xWtM24wrpK0LHkWdHnPLG5"

#define CE_PIN 4
#define CSN_PIN 5
#define LED_TX_PIN 25
#define LED_RX_PIN 26
#define SIM900_RX 16
#define SIM900_TX 17
#define SIM900_PWR 14

const uint8_t CANAL_FIXE = 108;
const uint8_t ADRESSE_SERVEUR[6] = "SERV1";
const uint8_t ADRESSE_COMPTEUR[6] = "COMP1";

RF24 radio(CE_PIN, CSN_PIN);
HardwareSerial SIM900(2);
FirebaseData firebaseData;
FirebaseAuth auth;
FirebaseConfig config;

bool wifiOK = false;
bool firebaseOK = false;
bool sim900OK = false;

unsigned long lastSMSCheck = 0;
unsigned long lastRadioCheck = 0;
unsigned long lastStatsDisplay = 0;

const unsigned long SMS_CHECK_INTERVAL = 3000;
const unsigned long RADIO_CHECK_INTERVAL = 100;
const unsigned long STATS_INTERVAL = 300000;

struct Stats {
  uint16_t rxSuccess = 0;
  uint16_t cmdSent = 0;
  uint16_t recharges = 0;
} stats;

//  STRUCTURES IDENTIQUES AU COMPTEUR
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

String getTimestamp() {
  time_t now;
  time(&now);
  struct tm t;
  localtime_r(&now, &t);
  char buf[30];
  strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S", &t);
  return String(buf);
}

String getDate() {
  time_t now;
  time(&now);
  struct tm t;
  localtime_r(&now, &t);
  char buf[15];
  strftime(buf, sizeof(buf), "%Y-%m-%d", &t);
  return String(buf);
}

void setupWiFi() {
  if (!USE_WIFI) {
    Serial.println("WiFi: OFF\n");
    return;
  }
  Serial.print("WiFi [");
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
    Serial.println(" OK");
    Serial.print("IP: ");
    Serial.println(WiFi.localIP());
    wifiOK = true;
  } else {
    Serial.println(" FAIL\n");
  }
}

void setupFirebase() {
  if (!USE_FIREBASE || !wifiOK) {
    Serial.println("Firebase: OFF\n");
    return;
  }
  Serial.print("Firebase...");
  config.database_url = FIREBASE_HOST;
  config.signer.tokens.legacy_token = DATABASE_SECRET;
  Firebase.begin(&config, &auth);
  Firebase.reconnectWiFi(true);
  firebaseData.setBSSLBufferSize(1024, 1024);
  firebaseData.setResponseSize(1024);
  delay(2000);
  if (Firebase.ready()) {
    Serial.println(" OK");
    if (Firebase.get(firebaseData, "/smart-water-counters/configuration")) {
      Serial.println("DB OK\n");
      firebaseOK = true;
    } else {
      Serial.println("ERR: " + firebaseData.errorReason() + "\n");
    }
  } else {
    Serial.println(" FAIL\n");
  }
}

void setupRadio() {
  Serial.print("Radio...");
  if (!radio.begin()) {
    Serial.println(" FAIL");
    while (1) {
      digitalWrite(LED_RX_PIN, !digitalRead(LED_RX_PIN));
      delay(200);
    }
  }
  radio.setChannel(CANAL_FIXE);
  radio.setPALevel(RF24_PA_HIGH);
  radio.setDataRate(RF24_1MBPS);
  radio.setAutoAck(true);
  radio.setRetries(5, 15);
  radio.setCRCLength(RF24_CRC_16);
  radio.setPayloadSize(sizeof(DataPacket));
  radio.openWritingPipe(ADRESSE_COMPTEUR);
  radio.openReadingPipe(1, ADRESSE_SERVEUR);
  radio.startListening();
  Serial.printf(" OK (Canal %d)\n", CANAL_FIXE);
  Serial.printf("Taille DataPacket: %d octets\n\n", sizeof(DataPacket));
}

void setupSIM900() {
  Serial.print("SIM900...");
  pinMode(SIM900_PWR, OUTPUT);
  digitalWrite(SIM900_PWR, LOW);
  delay(1000);
  digitalWrite(SIM900_PWR, HIGH);
  delay(2000);
  digitalWrite(SIM900_PWR, LOW);
  delay(3000);
  SIM900.begin(9600, SERIAL_8N1, SIM900_RX, SIM900_TX);
  delay(2000);
  if (!sendAT("AT", 1000, "OK")) {
    Serial.println(" FAIL\n");
    sim900OK = false;
    return;
  }
  sendAT("AT+CMGF=1", 1000, "OK");
  sendAT("AT+CNMI=2,2,0,0,0", 1000, "OK");
  sendAT("AT+CSCS=\"GSM\"", 1000, "OK");
  sendAT("AT+CMGD=1,4", 2000, "OK");
  String signal = sendATRead("AT+CSQ", 1000);
  Serial.println(" OK");
  Serial.println(signal + "\n");
  sim900OK = true;
}

bool sendAT(String cmd, int timeout, String expected) {
  SIM900.println(cmd);
  unsigned long start = millis();
  String resp = "";
  while (millis() - start < timeout) {
    while (SIM900.available()) { resp += (char)SIM900.read(); }
    if (resp.indexOf(expected) != -1) return true;
  }
  return false;
}

String sendATRead(String cmd, int timeout) {
  SIM900.println(cmd);
  unsigned long start = millis();
  String resp = "";
  while (millis() - start < timeout) {
    while (SIM900.available()) { resp += (char)SIM900.read(); }
  }
  return resp;
}

void receiveData() {
  if (!radio.available()) return;
  digitalWrite(LED_RX_PIN, HIGH);

  DataPacket data;
  memset(&data, 0, sizeof(data));  // Initialiser
  radio.read(&data, sizeof(data));

  stats.rxSuccess++;

  Serial.println("\n=== DONNEES RECUES ===");
  Serial.printf("ID       : %s\n", data.deviceID);
  Serial.printf("Volume   : %.2f L\n", data.volume);
  Serial.printf("Solde    : %.0f Ar\n", data.solde);
  Serial.printf("Batterie : %d%%\n", data.battery);
  Serial.printf("Vanne    : %s\n", data.valveOpen ? "ON" : "OFF");
  Serial.printf("Paquet   : #%d\n", data.packetNum);
  Serial.printf("RX Total : %d\n", stats.rxSuccess);
  Serial.println("======================\n");

  if (firebaseOK) {
    sendToFirebase(data);
  } else {
    Serial.println("Firebase OFF - data en local\n");
  }

  checkAlerts(data);

  delay(100);
  digitalWrite(LED_RX_PIN, LOW);
}

void sendToFirebase(DataPacket data) {
  Serial.print("Firebase...");

  // Retry si erreur SSL
  for (int retry = 0; retry < 2; retry++) {
    String path = "/smart-water-counters/compteurs/" + String(data.deviceID);
    FirebaseJson json;
    json.set("niveauBatterie", data.battery);
    json.set("electrovanneOuverte", data.valveOpen == 1);
    json.set("statut", data.valveOpen ? "ACTIF" : "INACTIF");
    json.set("derniereCommunication", getTimestamp());

    if (Firebase.updateNode(firebaseData, path.c_str(), json)) {
      Serial.print(" Compteur OK");
      break;
    } else {
      String err = firebaseData.errorReason();
      if (err.indexOf("SSL") != -1 || err.indexOf("timeout") != -1) {
        if (retry == 0) {
          Serial.print(" SSL retry...");
          delay(500);
          continue;
        }
      }
      Serial.print(" ECHEC: " + err);
      return;
    }
  }

  // Mesure
  String date = getDate();
  String pathMes = "/smart-water-counters/mesures/" + String(data.deviceID) + "/" + date + "/mesure_" + String(millis());
  FirebaseJson jsonMes;
  jsonMes.set("id", "mesure_" + String(millis()));
  jsonMes.set("compteurId", data.deviceID);
  jsonMes.set("timestamp", getTimestamp());
  jsonMes.set("volumeTotal", data.volume);
  jsonMes.set("statut", "NORMAL");
  if (Firebase.setJSON(firebaseData, pathMes.c_str(), jsonMes)) Serial.print(" | Mesure OK");

  // Abonné
  String pathAb = "/smart-water-counters/abonnes/abonne_001";// le numero d'abonnée
  FirebaseJson jsonAb;
  jsonAb.set("solde", (int)data.solde);
  jsonAb.set("volumeConsomme", data.volume);
  jsonAb.set("statutCompte", data.solde > 0 ? "ACTIF" : "INACTIF");
  if (Firebase.updateNode(firebaseData, pathAb.c_str(), jsonAb)) Serial.println(" | Abonne OK");
}

void checkAlerts(DataPacket data) {
  if (data.battery < 20) { Serial.printf("ALERTE Batterie %d%%\n", data.battery); }
  if (data.solde < 5000 && data.solde > 0) { Serial.printf("ALERTE Solde %.0f Ar\n", data.solde); }
  Serial.println();
}

bool sendCommand(String compteurID, String cmdType, float amount) {
  digitalWrite(LED_TX_PIN, HIGH);

  CommandPacket cmd;
  memset(&cmd, 0, sizeof(cmd));  //  Initialiser

  strncpy(cmd.targetID, compteurID.c_str(), 15);
  cmd.targetID[15] = '\0';
  strncpy(cmd.cmdType, cmdType.c_str(), 15);
  cmd.cmdType[15] = '\0';
  cmd.amount = amount;
  cmd.timestamp = millis();

  radio.stopListening();
  delay(10);

  bool success = radio.write(&cmd, sizeof(cmd));

  radio.startListening();
  delay(100);
  digitalWrite(LED_TX_PIN, LOW);

  if (success) {
    stats.cmdSent++;
    Serial.printf("CMD %s OK (%.0f Ar)\n", cmdType.c_str(), amount);
  } else {
    Serial.printf("CMD %s FAIL\n", cmdType.c_str());
  }

  return success;
}

void checkSMS() {
  if (!sim900OK || !SIM900.available()) return;
  String sms = "";
  while (SIM900.available()) {
    sms += (char)SIM900.read();
    delay(5);
  }
  if (sms.length() < 10) return;
  Serial.println("\nSMS RECU:\n" + sms + "\n");
  if (sms.indexOf("MVola") != -1 || sms.indexOf("Ar reçu") != -1) processPaymentMVola(sms);
}

void processPaymentMVola(String sms) {
  Serial.println("PAIEMENT MVOLA:");
  String numero = extractPhoneMVola(sms);
  String numeroAbonne = extractNumeroAbonne(sms);
  float montant = extractMontantMVola(sms);
  String reference = extractReference(sms);
  Serial.printf("Tel: %s | Abonne: %s | Montant: %.0f Ar | Ref: %s\n",
                numero.c_str(), numeroAbonne.c_str(), montant, reference.c_str());

  if (numeroAbonne.length() == 0 || montant <= 0) {
    Serial.println("FORMAT INVALIDE");
    sendSMS(numero, "Erreur format SMS");
    return;
  }

  String compteurID = getCompteurFromNumeroAbonne(numeroAbonne);
  if (compteurID.length() == 0) {
    Serial.println("ABONNE INTROUVABLE");
    sendSMS(numero, "Abonne " + numeroAbonne + " introuvable");
    return;
  }

  Serial.println("Compteur: " + compteurID);
  if (sendCommand(compteurID, "recharge", montant)) {
    stats.recharges++;
    sendSMS(numero, "Recharge OK: " + String((int)montant) + " Ar. Ref: " + reference);
    if (firebaseOK) logTransactionMVola(compteurID, numeroAbonne, montant, reference, numero);
  } else {
    sendSMS(numero, "Erreur technique. Ref: " + reference);
  }
}

float extractMontantMVola(String sms) {
  int pos = sms.indexOf("Ar reçu");
  if (pos == -1) pos = sms.indexOf("Ar recu");
  if (pos == -1) return 0.0;
  int start = pos;
  while (start > 0 && (isDigit(sms.charAt(start - 1)) || sms.charAt(start - 1) == ' ')) { start--; }
  String montantStr = sms.substring(start, pos);
  montantStr.trim();
  montantStr.replace(" ", "");
  return montantStr.toFloat();
}

String extractNumeroAbonne(String sms) {
  int pos = sms.indexOf("Raison :");
  if (pos == -1) pos = sms.indexOf("Raison:");
  if (pos == -1) return "";
  pos = sms.indexOf(':', pos) + 1;
  while (pos < sms.length() && sms.charAt(pos) == ' ') { pos++; }
  int end = sms.indexOf('.', pos);
  if (end == -1) end = sms.indexOf('\n', pos);
  if (end == -1) end = sms.length();
  String numeroAbonne = sms.substring(pos, end);
  numeroAbonne.trim();
  return numeroAbonne;
}

String extractPhoneMVola(String sms) {
  int start = sms.indexOf('(');
  int end = sms.indexOf(')', start);
  if (start == -1 || end == -1) return "";
  String numero = sms.substring(start + 1, end);
  numero.replace(" ", "");
  return numero;
}

String extractReference(String sms) {
  int pos = sms.indexOf("Réf :");
  if (pos == -1) pos = sms.indexOf("Ref :");
  if (pos == -1) return "N/A";
  pos = sms.indexOf(':', pos) + 1;
  while (pos < sms.length() && sms.charAt(pos) == ' ') { pos++; }
  int end = pos;
  while (end < sms.length() && isDigit(sms.charAt(end))) { end++; }
  return sms.substring(pos, end);
}

String getCompteurFromNumeroAbonne(String numeroAbonne) {
  if (!firebaseOK) {
    if (numeroAbonne == "AB-001" || numeroAbonne == "abonne_001") return "compteur_001";
    return "";
  }
  return "compteur_001";  // Simplifié pour démo
}

void logTransactionMVola(String compteurID, String numeroAbonne, float montant, String reference, String numeroExp) {
  if (!firebaseOK) return;
  String txnId = "TXN_" + reference;

  // Anti-doublon
  if (Firebase.get(firebaseData, ("/smart-water-counters/transactions/" + txnId).c_str())) {
    if (firebaseData.dataType() == "json") {
      Serial.println("DOUBLON - IGNORE");
      return;
    }
  }

  String path = "/smart-water-counters/transactions/" + txnId;
  FirebaseJson json;
  json.set("id", txnId);
  json.set("compteurId", compteurID);
  json.set("numeroAbonne", numeroAbonne);
  json.set("type", "RECHARGE");
  json.set("montant", montant);
  json.set("moyenPaiement", "MVOLA");
  json.set("statut", "VALIDEE");
  json.set("timestamp", getTimestamp());
  json.set("referenceMVola", reference);
  if (Firebase.setJSON(firebaseData, path.c_str(), json)) { Serial.println("Transaction OK"); }
}

void sendSMS(String numero, String message) {
  if (!sim900OK) return;
  SIM900.println("AT+CMGS=\"" + numero + "\"");
  delay(1000);
  SIM900.print(message);
  SIM900.write(26);
  delay(2000);
}

void displayStats() {
  Serial.println("\n=== STATS ===");
  Serial.printf("RX        : %d\n", stats.rxSuccess);
  Serial.printf("TX        : %d\n", stats.cmdSent);
  Serial.printf("Recharges : %d\n\n", stats.recharges);
}

void handleSerial() {
  if (!Serial.available()) return;
  String cmd = Serial.readStringUntil('\n');
  cmd.trim();
  if (cmd == "stats") {
    displayStats();
  } else if (cmd.startsWith("recharge ")) {
    int space = cmd.indexOf(' ', 9);
    String id = cmd.substring(9, space);
    float montant = cmd.substring(space + 1).toFloat();
    Serial.printf("\nRECHARGE: %s = %.0f Ar\n", id.c_str(), montant);
    if (sendCommand(id, "recharge", montant)) { stats.recharges++; }
  } else if (cmd == "test") {
    sendCommand("compteur_001", "status", 0);
  } else if (cmd == "help") {
    Serial.println("\nCOMMANDES:\nstats | test | recharge compteur_001 5000 | help\n");
  }
}

void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.println("\n\n================================");
  Serial.println("  SERVEUR MVOLA ESP32");
  Serial.println("  Version Soutenance Finale");
  Serial.println("================================\n");
  pinMode(LED_TX_PIN, OUTPUT);
  pinMode(LED_RX_PIN, OUTPUT);
  for (int i = 0; i < 3; i++) {
    digitalWrite(LED_TX_PIN, HIGH);
    delay(100);
    digitalWrite(LED_TX_PIN, LOW);
    digitalWrite(LED_RX_PIN, HIGH);
    delay(100);
    digitalWrite(LED_RX_PIN, LOW);
  }
  Serial.println("Init...\n");
  setupWiFi();
  setupFirebase();
  setupRadio();
  setupSIM900();
  if (wifiOK) {
    configTime(3 * 3600, 0, "pool.ntp.org");
    delay(1000);
  }
  Serial.println("\n================================");
  Serial.println("  SERVEUR OPERATIONNEL");
  Serial.println("================================\n");
  Serial.printf("Radio    : OK (Canal %d)\n", CANAL_FIXE);
  Serial.printf("WiFi     : %s\n", wifiOK ? "OK" : "OFF");
  Serial.printf("Firebase : %s\n", firebaseOK ? "OK" : "OFF");
  Serial.printf("SIM900   : %s\n\n", sim900OK ? "OK" : "OFF");
  Serial.println("Tapez 'help'\n");
  lastRadioCheck = millis();
  lastSMSCheck = millis();
  lastStatsDisplay = millis();
}

void loop() {
  unsigned long now = millis();
  if (now - lastRadioCheck >= RADIO_CHECK_INTERVAL) {
    receiveData();
    lastRadioCheck = now;
  }
  if (sim900OK && (now - lastSMSCheck >= SMS_CHECK_INTERVAL)) {
    checkSMS();
    lastSMSCheck = now;
  }
  if (now - lastStatsDisplay >= STATS_INTERVAL) {
    displayStats();
    lastStatsDisplay = now;
  }
  handleSerial();
  delay(50);
}