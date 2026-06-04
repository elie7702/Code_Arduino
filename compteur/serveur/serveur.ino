/****************************************************
* SERVEUR CENTRAL
* ESP32 #2-Pour Soutenance 11 Décembre 2025
* Utilisation de updateNode au lieu de setJSON
* Gestion robuste des erreurs Firebase
* Structure de données cohérente
* Initialisation complète des compteurs
* Prévention des suppressions accidentelles
* Enregistrement des transactions
* AUTEUR:Elie Victorien ANTSONILAINA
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
unsigned long lastWifiCheck = 0;
const unsigned long SMS_CHECK_INTERVAL = 2000;
const unsigned long RADIO_CHECK_INTERVAL = 100;
const unsigned long WIFI_CHECK_INTERVAL = 30000;
struct Stats {
  uint16_t rxSuccess = 0;
  uint16_t cmdSent = 0;
  uint16_t recharges = 0;
  uint16_t smsReceived = 0;
  uint16_t firebaseErrors = 0;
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
struct PaymentData {
  String numero;
  String numeroAbonne;
  float montant;
  String reference;
  bool valide;
};
String lastProcessedRefs[10];
uint8_t refIndex = 0;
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
String readLine(unsigned long timeout = 3000) {
  String line = "";
  unsigned long start = millis();
  while (millis() - start < timeout) {
    while (SIM900.available()) {
      char c = SIM900.read();
      line += c;
      if (line.endsWith("\r\n")) return line;
    }
  }
  return line;
}
bool isPrintableChar(char c) {
  return (c >= 32 && c <= 126) || c == '\n' || c == '\r';
}
String cleanText(String s) {
  String out = "";
  for (char c : s)
    if (isPrintableChar(c)) out += c;
  return out;
}
bool sendAT(String cmd, int timeout, String expected) {
  SIM900.println(cmd);
  unsigned long start = millis();
  String resp = "";
  while (millis() - start < timeout) {
    while (SIM900.available()) {
      resp += (char)SIM900.read();
    }
    if (resp.indexOf(expected) != -1) return true;
  }
  return false;
}
void sendSMS(String numero, String message) {
  if (!sim900OK || numero.length() == 0) return;
  Serial.println(" Envoi SMS à " + numero);
  SIM900.println("AT+CMGS=\"" + numero + "\"");
  delay(1000);
  SIM900.print(message);
  SIM900.write(26);
  delay(2000);
}
PaymentData parseMVolaSMS(String message) {
  PaymentData data;
  data.valide = false;
  if (message.indexOf("MVola") == -1 && message.indexOf("Ar reçu") == -1 && message.indexOf("Ar recu") == -1) {
    return data;
  }
  int pos = message.indexOf("Ar reçu");
  if (pos == -1) pos = message.indexOf("Ar recu");
  if (pos == -1) pos = message.indexOf("MGA");
  if (pos != -1) {
    int start = pos;
    while (start > 0 && (isDigit(message.charAt(start - 1)) || message.charAt(start - 1) == ' ' || message.charAt(start - 1) == '.')) {
      start--;
    }
    String montantStr = message.substring(start, pos);
    montantStr.trim();
    montantStr.replace(" ", "");
    data.montant = montantStr.toFloat();
  }
  pos = message.indexOf("Raison :");
  if (pos == -1) pos = message.indexOf("Raison:");
  if (pos == -1) pos = message.indexOf("Motif:");
  if (pos != -1) {
    pos = message.indexOf(':', pos) + 1;
    while (pos < message.length() && message.charAt(pos) == ' ') pos++;
    int end = message.indexOf('.', pos);
    if (end == -1) end = message.indexOf('\n', pos);
    if (end == -1) end = message.length();
    data.numeroAbonne = message.substring(pos, end);
    data.numeroAbonne.trim();
  }
  pos = message.indexOf("Réf :");
  if (pos == -1) pos = message.indexOf("Ref :");
  if (pos == -1) pos = message.indexOf("Référence:");
  if (pos != -1) {
    pos = message.indexOf(':', pos) + 1;
    while (pos < message.length() && message.charAt(pos) == ' ') pos++;
    int end = pos;
    while (end < message.length() && (isDigit(message.charAt(end)) || isAlpha(message.charAt(end)))) {
      end++;
    }
    data.reference = message.substring(pos, end);
  }
  if (data.reference.length() == 0) {
    data.reference = "REF_" + String(millis());
  }
  data.valide = (data.montant >= 100 && data.montant <= 500000 && data.numeroAbonne.length() > 0);
  return data;
}
bool isRefProcessed(String ref) {
  for (int i = 0; i < 10; i++) {
    if (lastProcessedRefs[i] == ref) return true;
  }
  return false;
}
void addRefProcessed(String ref) {
  lastProcessedRefs[refIndex] = ref;
  refIndex = (refIndex + 1) % 10;
}
String getCompteurFromNumeroAbonne(String numeroAbonne) {
  if (numeroAbonne == "AB-001" || numeroAbonne == "abonne_001") return "compteur_001";
  if (numeroAbonne == "AB-002" || numeroAbonne == "abonne_002") return "compteur_002";
  if (numeroAbonne == "AB-003" || numeroAbonne == "abonne_003") return "compteur_003";
  return "compteur_001";
}
String getAbonneFromCompteur(String compteurId) {
  if (compteurId == "compteur_001") return "abonne_001";
  if (compteurId == "compteur_002") return "abonne_002";
  if (compteurId == "compteur_003") return "abonne_003";
  return "abonne_001";
}
bool updateFirebaseNode(String path, FirebaseJson& json) {
  if (!firebaseOK) return false;
  if (path.length() == 0 || path == "/") {
    Serial.println(" Chemin invalide");
    return false;
  }
  if (Firebase.updateNode(firebaseData, path, json)) {
    return true;
  } else {
    stats.firebaseErrors++;
    Serial.println(" Firebase: " + firebaseData.errorReason());
    return false;
  }
}
bool nodeExists(String path) {
  if (!firebaseOK) return false;
  return Firebase.get(firebaseData, path);
}
bool initializeCompteur(String compteurId, String abonneId) {
  if (!firebaseOK) return false;
  String path = "/smart-water-counters/compteurs/" + compteurId;
  if (Firebase.get(firebaseData, path + "/id")) {
    Serial.println("ℹ️ Compteur " + compteurId + " existe déjà - SKIP");
    return true;
  }
  Serial.println(" Initialisation compteur " + compteurId);
  FirebaseJson json;
  json.set("id", compteurId);
  json.set("abonneId", abonneId);
  json.set("numeroSerie", "SC" + String(millis()));
  json.set("modele", "SmartWater Pro v2.1");
  json.set("statut", "ACTIF");
  json.set("niveauBatterie", 100);
  json.set("electrovanneOuverte", true);
  json.set("volumeConsomme", 0.0);
  json.set("tarifUnitaire", 10);
  json.set("adresseInstallation", "Non défini");
  json.set("latitude", 0.0);
  json.set("longitude", 0.0);
  json.set("derniereCommunication", getTimestamp());
  json.set("dateInstallation", getTimestamp());
  json.set("versionFirmware", "v2.1.3");
  return Firebase.setJSON(firebaseData, path, json);
}
bool initializeAbonne(String abonneId, String compteurId) {
  if (!firebaseOK) return false;
  String path = "/smart-water-counters/abonnes/" + abonneId;
  if (Firebase.get(firebaseData, path + "/id")) {
    Serial.println("ℹ️ Abonné " + abonneId + " existe déjà - SKIP");
    return true;
  }
  Serial.println(" Initialisation abonné " + abonneId);
  FirebaseJson json;
  json.set("id", abonneId);
  json.set("compteurId", compteurId);
  json.set("numeroAbonne", "AB-" + abonneId.substring(abonneId.length() - 3));
  json.set("nom", "Nouveau");
  json.set("prenom", "Abonné");
  json.set("telephone", "0000000000");
  json.set("adresse", "Non défini");
  json.set("solde", 0);
  json.set("volumeConsomme", 0.0);
  json.set("statutCompte", "ACTIF");
  json.set("dateCreation", getTimestamp());
  return Firebase.setJSON(firebaseData, path, json);
}
bool enregistrerTransaction(String compteurId, float montant, String reference, String type) {
  if (!firebaseOK) return false;
  String abonneId = getAbonneFromCompteur(compteurId);
  String transactionId = "TXN_" + String(millis());
  String path = "/smart-water-counters/transactions/" + transactionId;
  FirebaseJson json;
  json.set("id", transactionId);
  json.set("abonneId", abonneId);
  json.set("compteurId", compteurId);
  json.set("montant", montant);
  json.set("type", type);
  json.set("reference", reference);
  json.set("dateTransaction", getTimestamp());
  json.set("statut", "VALIDEE");
  json.set("methodePaiement", "MVOLA");
  json.set("description", "Recharge automatique via SMS MVola");
  if (Firebase.setJSON(firebaseData, path, json)) {
    Serial.println(" Transaction: " + transactionId);
    return true;
  } else {
    Serial.println(" Erreur transaction");
    return false;
  }
}
void sendToFirebase(DataPacket data) {
  if (!firebaseOK) {
    Serial.println(" Firebase non connecté");
    return;
  }
  Serial.print(" Firebase: ");
  String compteurId = String(data.deviceID);
  String abonneId = getAbonneFromCompteur(compteurId);
  if (compteurId.length() == 0 || compteurId == "") {
    Serial.println(" ID compteur vide - SKIP");
    return;
  }
  String pathCompteur = "/smart-water-counters/compteurs/" + compteurId;
  FirebaseJson jsonCompteur;
  jsonCompteur.set("niveauBatterie", data.battery);
  jsonCompteur.set("electrovanneOuverte", data.valveOpen == 1);
  jsonCompteur.set("statut", data.valveOpen ? "ACTIF" : "INACTIF");
  jsonCompteur.set("derniereCommunication", getTimestamp());
  jsonCompteur.set("volumeConsomme", data.volume);
  if (updateFirebaseNode(pathCompteur, jsonCompteur)) {
    Serial.print("Compteur ✓ ");
  } else {
    Serial.print("Compteur ✗ ");
  }
  String date = getDate();
  String tsUnique = String(millis());
  String pathMes = "/smart-water-counters/mesures/" + compteurId + "/" + date + "/mesure_" + tsUnique;
  FirebaseJson jsonMes;
  jsonMes.set("compteurId", compteurId);
  jsonMes.set("id", "mesure_" + tsUnique);
  jsonMes.set("timestamp", getTimestamp());
  jsonMes.set("volumeTotal", data.volume);
  jsonMes.set("debitInstantane", 0.0);
  jsonMes.set("statut", "NORMAL");
  if (Firebase.setJSON(firebaseData, pathMes, jsonMes)) {
    Serial.print("Mesure ✓ ");
  } else {
    Serial.print("Mesure ✗ ");
  }
  String pathAb = "/smart-water-counters/abonnes/" + abonneId;
  FirebaseJson jsonAb;
  jsonAb.set("solde", (int)data.solde);
  jsonAb.set("volumeConsomme", data.volume);
  jsonAb.set("statutCompte", data.solde > 0 ? "ACTIF" : "INACTIF");
  if (updateFirebaseNode(pathAb, jsonAb)) {
    Serial.println("Abonné ✓");
  } else {
    Serial.println("Abonné ✗");
  }
}
void setupWiFi() {
  if (!USE_WIFI) {
    Serial.println("WiFi: OFF\n");
    return;
  }
  Serial.print("WiFi [" + String(WIFI_SSID) + "]");
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  int attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < 40) {
    delay(500);
    Serial.print(".");
    attempts++;
  }
  if (WiFi.status() == WL_CONNECTED) {
    Serial.println(" ✓ OK");
    Serial.println("IP: " + WiFi.localIP().toString());
    wifiOK = true;
  } else {
    Serial.println(" ✗ FAIL\n");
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
  for (int i = 0; i < 3; i++) {
    if (Firebase.get(firebaseData, "/smart-water-counters/configuration")) {
      Serial.println(" ✓ OK\n");
      firebaseOK = true;
      return;
    }
    delay(1000);
  }
  Serial.println(" ✗ FAIL\n");
}
void setupRadio() {
  Serial.print("Radio...");
  if (!radio.begin()) {
    Serial.println(" ✗ FAIL");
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
  radio.setPayloadSize(32);
  radio.openWritingPipe(ADRESSE_COMPTEUR);
  radio.openReadingPipe(1, ADRESSE_SERVEUR);
  radio.startListening();
  Serial.printf(" ✓ OK (Canal %d)\n", CANAL_FIXE);
  Serial.printf("Payload: 32 bytes (CMD: %d, DATA: %d)\n", sizeof(CommandPacket), sizeof(DataPacket));
}
void setupSIM900() {
  Serial.print("SIM900...");
  SIM900.begin(9600, SERIAL_8N1, SIM900_RX, SIM900_TX);
  delay(3000);
  int attempts = 0;
  while (attempts < 3) {
    if (sendAT("AT", 2000, "OK")) break;
    delay(1000);
    attempts++;
  }
  if (attempts >= 3) {
    Serial.println(" ✗ FAIL\n");
    sim900OK = false;
    return;
  }
  sendAT("ATE0", 1000, "OK");
  sendAT("AT+CMGF=1", 1000, "OK");
  sendAT("AT+CSCS=\"GSM\"", 1000, "OK");
  sendAT("AT+CNMI=2,2,0,0,0", 1000, "OK");
  sendAT("AT+CMGD=1,4", 3000, "OK");
  Serial.println("  OK\n");
  sim900OK = true;
}
void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.println("\n\n╔═══════════════════════════════════╗");
  Serial.println("║ SERVEUR MVOLA - VERSION CORRIGÉE ║");
  Serial.println("║ Présentation 11 Décembre 2025 ║");
  Serial.println("╚═══════════════════════════════════╝\n");
  pinMode(LED_TX_PIN, OUTPUT);
  pinMode(LED_RX_PIN, OUTPUT);
  Serial.println(" Initialisation...\n");
  setupWiFi();
  setupFirebase();
  setupRadio();
  setupSIM900();
  if (wifiOK) {
    configTime(3 * 3600, 0, "pool.ntp.org");
    delay(1000);
  }
  Serial.println("\n╔═══════════════════════════════════╗");
  Serial.println("║ SYSTÈME OPÉRATIONNEL ║");
  Serial.println("╠═══════════════════════════════════╣");
  Serial.printf("║ Radio : %-23s ║\n", "✓ OK");
  Serial.printf("║ WiFi : %-23s ║\n", wifiOK ? "✓ Connecté" : "✗ OFF");
  Serial.printf("║ Firebase : %-23s ║\n", firebaseOK ? "✓ Prêt" : "✗ OFF");
  Serial.printf("║ SIM900 : %-23s ║\n", sim900OK ? "✓ Actif" : "✗ OFF");
  Serial.println("╚═══════════════════════════════════╝");
  Serial.println("\n Commandes: stats|test|demo|help|init\n");
  lastRadioCheck = millis();
  lastSMSCheck = millis();
  lastWifiCheck = millis();
}
void receiveData() {
  if (!radio.available()) return;
  digitalWrite(LED_RX_PIN, HIGH);
  DataPacket data;
  memset(&data, 0, sizeof(data));
  radio.read(&data, sizeof(data));
  stats.rxSuccess++;
  Serial.println("\n╔══ DONNÉES COMPTEUR ══╗");
  Serial.printf("ID : %s\n", data.deviceID);
  Serial.printf("Volume : %.2f L\n", data.volume);
  Serial.printf("Solde : %.0f Ar\n", data.solde);
  Serial.printf("Batterie: %d%%\n", data.battery);
  Serial.printf("Vanne : %s\n", data.valveOpen ? "ON" : "OFF");
  Serial.println("╚══════════════════════╝\n");
  if (firebaseOK) {
    sendToFirebase(data);
  }
  delay(100);
  digitalWrite(LED_RX_PIN, LOW);
}
bool sendCommand(String compteurID, String cmdType, float amount) {
  digitalWrite(LED_TX_PIN, HIGH);
  CommandPacket cmd;
  memset(&cmd, 0, sizeof(cmd));
  strncpy(cmd.targetID, compteurID.c_str(), 15);
  cmd.targetID[15] = '\0';
  strncpy(cmd.cmdType, cmdType.c_str(), 15);
  cmd.cmdType[15] = '\0';
  cmd.amount = amount;
  cmd.timestamp = millis();
  radio.stopListening();
  delay(50);
  bool success = false;
  for (int retry = 0; retry < 5 && !success; retry++) {
    Serial.printf(" Tentative %d/5...", retry + 1);
    success = radio.write(&cmd, sizeof(cmd));
    if (success) {
      Serial.println(" ✓");
    } else {
      Serial.println(" ✗");
      delay(100);
    }
  }
  delay(50);
  radio.startListening();
  delay(100);
  digitalWrite(LED_TX_PIN, LOW);
  if (success) {
    stats.cmdSent++;
    Serial.printf(" Commande %s envoyée (%.0f Ar)\n", cmdType.c_str(), amount);
  } else {
    Serial.printf(" Commande %s échouée après 5 tentatives\n", cmdType.c_str());
    Serial.println("\n VÉRIFIEZ:");
    Serial.println("- Compteur allumé et en écoute");
    Serial.println("- Distance < 2m entre modules");
    Serial.println("- Pas d'obstacle métallique");
    Serial.println("- Canal 108 sur les 2 modules\n");
  }
  return success;
}
void checkSMS() {
  if (!sim900OK || !SIM900.available()) return;
  String raw = readLine(500);
  String data = cleanText(raw);
  if (data.length() == 0) return;
  if (data.startsWith("+CMT:")) {
    stats.smsReceived++;
    int p1 = data.indexOf("\"") + 1;
    int p2 = data.indexOf("\"", p1);
    String numero = data.substring(p1, p2);
    String message = cleanText(readLine());
    message.trim();
    Serial.println("\n╔═══════════════════════════════╗");
    Serial.println("║ NOUVEAU SMS ║");
    Serial.println("╠═══════════════════════════════╣");
    Serial.println("De : " + numero);
    Serial.println("Message: " + message);
    Serial.println("╚═══════════════════════════════╝\n");
    PaymentData payment = parseMVolaSMS(message);
    if (payment.valide) {
      if (isRefProcessed(payment.reference)) {
        Serial.println(" Référence déjà traitée\n");
        return;
      }
      Serial.println(" PAIEMENT MVOLA!");
      Serial.println("─────────────────────────────");
      Serial.printf("Montant : %.0f Ar\n", payment.montant);
      Serial.println("Num abonné: " + payment.numeroAbonne);
      Serial.println("Référence: " + payment.reference);
      Serial.println("─────────────────────────────");
      String compteurID = getCompteurFromNumeroAbonne(payment.numeroAbonne);
      if (sendCommand(compteurID, "recharge", payment.montant)) {
        stats.recharges++;
        addRefProcessed(payment.reference);
        enregistrerTransaction(compteurID, payment.montant, payment.reference, "RECHARGE");
        sendSMS(numero, "Recharge OK: " + String((int)payment.montant) + " Ar. Ref: " + payment.reference);
        Serial.println(" Recharge effectuée\n");
      } else {
        sendSMS(numero, "Erreur technique. Ref: " + payment.reference);
        Serial.println(" Échec recharge\n");
      }
    } else {
      Serial.println("ℹ️ SMS normal (pas MVola)\n");
    }
  }
}
void handleSerial() {
  if (!Serial.available()) return;
  String cmd = Serial.readStringUntil('\n');
  cmd.trim();
  if (cmd == "stats") {
    Serial.println("\n╔═══════════════════════════╗");
    Serial.println("║ STATISTIQUES ║");
    Serial.println("╠═══════════════════════════╣");
    Serial.printf("║ RX Paquets : %-12d ║\n", stats.rxSuccess);
    Serial.printf("║ TX Cmds : %-12d ║\n", stats.cmdSent);
    Serial.printf("║ Recharges : %-12d ║\n", stats.recharges);
    Serial.printf("║ SMS reçus : %-12d ║\n", stats.smsReceived);
    Serial.printf("║ Erreurs FB: %-12d ║\n", stats.firebaseErrors);
    Serial.println("╚═══════════════════════════╝\n");
  } else if (cmd.startsWith("recharge ")) {
    int space = cmd.indexOf(' ', 9);
    String id = cmd.substring(9, space);
    float montant = cmd.substring(space + 1).toFloat();
    if (sendCommand(id, "recharge", montant)) {
      enregistrerTransaction(id, montant, "MANUAL_" + String(millis()), "RECHARGE");
    }
  } else if (cmd == "test") {
    sendCommand("compteur_001", "status", 0);
  } else if (cmd == "demo") {
    Serial.println("\n MODE DÉMO: Simulation SMS MVola\n");
    String fakeMsg = "5000 Ar reçu de Demo. Raison : AB-001. Réf : DEMO123";
    PaymentData payment = parseMVolaSMS(fakeMsg);
    if (payment.valide) {
      Serial.println(" Paiement simulé: " + String((int)payment.montant) + " Ar");
      String compteurID = getCompteurFromNumeroAbonne(payment.numeroAbonne);
      if (sendCommand(compteurID, "recharge", payment.montant)) {
        enregistrerTransaction(compteurID, payment.montant, payment.reference, "RECHARGE");
      }
    }
  } else if (cmd == "init") {
    Serial.println("\n🔧 Initialisation complète Firebase...\n");
    initializeCompteur("compteur_001", "abonne_001");
    initializeAbonne("abonne_001", "compteur_001");
    initializeCompteur("compteur_002", "abonne_002");
    initializeAbonne("abonne_002", "compteur_002");
    initializeCompteur("compteur_003", "abonne_003");
    initializeAbonne("abonne_003", "compteur_003");
    Serial.println("\n Initialisation terminée\n");
  } else if (cmd == "help") {
    Serial.println("\n╔═══════════════════════════════════╗");
    Serial.println("║ COMMANDES ║");
    Serial.println("╠═══════════════════════════════════╣");
    Serial.println("║ stats - Statistiques ║");
    Serial.println("║ test - Test transmission ║");
    Serial.println("║ demo - Simuler paiement MVola ║");
    Serial.println("║ init - Initialiser Firebase ║");
    Serial.println("║ recharge compteur_001 5000 ║");
    Serial.println("║ help - Aide ║");
    Serial.println("╚═══════════════════════════════════╝\n");
  }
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
  if (now - lastWifiCheck >= WIFI_CHECK_INTERVAL) {
    if (wifiOK && WiFi.status() != WL_CONNECTED) {
      Serial.println("\n WiFi déconnecté - Reconnexion...");
      setupWiFi();
      if (wifiOK) setupFirebase();
    }
    lastWifiCheck = now;
  }
  handleSerial();
  delay(50);
}