/****************************************************
*  DioFanova — ESP32 Gateway
*  AUTEUR: Elie Victorien ANTSONILAINA
****************************************************/

#include <SPI.h>
#include <nRF24L01.h>
#include <RF24.h>
#include <WiFi.h>
#include <FirebaseESP32.h>
#include <Preferences.h>
#include <HardwareSerial.h>
#include <esp_task_wdt.h>
#include <time.h>

// ------------------------------------------------------------
//  PINS
// ------------------------------------------------------------
#define PIN_NRF_CE    13
#define PIN_NRF_CSN   14
#define PIN_NRF_MOSI  26
#define PIN_NRF_MISO  27
#define PIN_NRF_SCK   32
#define PIN_SIM_TX    17
#define PIN_SIM_RX    16

// ------------------------------------------------------------
//  WIFI — fixe pour phase test
//  Après test : configurez via l'app Flutter
// ------------------------------------------------------------
#define WIFI_SSID  "A26"
#define WIFI_PWD   "12345678"

// ------------------------------------------------------------
//  FIREBASE
// ------------------------------------------------------------
#define FIREBASE_HOST  "diofanova-b3995-default-rtdb.firebaseio.com"
#define FIREBASE_AUTH  "AIzaSyC13OSQHMxrBAf0XUnttGK5UlE4YfKZhjg"

// ------------------------------------------------------------
//  INTERVALLES
// ------------------------------------------------------------
#define TIMEOUT_HORS_LIGNE      120000
#define DELAI_VERIF_HORS_LIGNE   30000
#define DELAI_SYNC_CONFIG       300000
#define WATCHDOG_TIMEOUT            120
#define MAX_RESPONSABLES              3
#define DELAI_ANTI_DOUBLON_SMS    60000

// NTP Madagascar UTC+3
#define NTP_SERVER  "pool.ntp.org"
#define GMT_OFFSET  10800
#define DST_OFFSET  0

// ------------------------------------------------------------
//  STRUCTURE nRF
// ------------------------------------------------------------
struct DataPoubelle {
  uint8_t id;
  uint8_t niveau;
  uint8_t statut;
  bool    alerte;
  bool    capteur_pir_ok;
  bool    capteur_ultra_ok;
  bool    capteur_servo_ok;
  uint8_t batterie_pct;
  bool    batterie_faible;
};

// ------------------------------------------------------------
//  OBJETS
// ------------------------------------------------------------
RF24           radio(PIN_NRF_CE, PIN_NRF_CSN);
FirebaseData   fbData;
FirebaseData   fbData2; // Second objet pour éviter conflits
FirebaseConfig fbConfig;
FirebaseAuth   fbAuth;
Preferences    prefs;
HardwareSerial sim900(2);

const byte ADRESSE[6] = "PBL01";

bool wifiConnecte       = false;
bool firebaseInitialise = false;
bool ntpSynchronise     = false;

// Responsables
struct Responsable {
  String telephone;
  String nom;
  bool   actif;
};
Responsable responsables[MAX_RESPONSABLES];
int nbResponsables = 0;

// Suivi poubelles
unsigned long dernierSignal[10]      = {0};
bool          etaitEnLigne[10]       = {false};
bool          alertePleineActive[10] = {false};
unsigned long dernierSMSPleine[10]   = {0};
unsigned long dernierSMSHors[10]     = {0};

unsigned long dernierVerifHorsLigne  = 0;
unsigned long derniereSyncConfig     = 0;

// ------------------------------------------------------------
//  SETUP
// ------------------------------------------------------------
void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("\n=== DioFanova Gateway FINAL v2 ===");

  // Watchdog — désactiver d'abord si déjà initialisé
  esp_task_wdt_deinit();
  esp_task_wdt_config_t wdt_config = {
    .timeout_ms     = WATCHDOG_TIMEOUT * 1000,
    .idle_core_mask = (1 << portNUM_PROCESSORS) - 1,
    .trigger_panic  = true,
  };
  esp_task_wdt_init(&wdt_config);
  esp_task_wdt_add(NULL);

  // SIM900
  sim900.begin(9600, SERIAL_8N1, PIN_SIM_RX, PIN_SIM_TX);
  delay(1000);
  sim900Init();

  // nRF24L01
  SPI.begin(PIN_NRF_SCK, PIN_NRF_MISO, PIN_NRF_MOSI, PIN_NRF_CSN);
  if (!radio.begin()) {
    Serial.println("[ERREUR] nRF24L01 non détecté !");
    while (1) { esp_task_wdt_reset(); delay(1000); }
  }
  radio.openReadingPipe(1, ADRESSE);
  radio.setPALevel(RF24_PA_HIGH);
  radio.setDataRate(RF24_250KBPS);
  radio.setChannel(76);
  radio.startListening();
  Serial.println("[OK] nRF24L01 en écoute");

  // Preferences
  prefs.begin("diofanova", false);

  // Charger responsables locaux
  chargerResponsablesLocaux();

  // WiFi fixe pour test
  Serial.println("[WiFi] Connexion à " + String(WIFI_SSID) + "...");
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PWD);

  int tentatives = 0;
  while (WiFi.status() != WL_CONNECTED && tentatives < 30) {
    delay(500);
    Serial.print(".");
    tentatives++;
    esp_task_wdt_reset();
  }

  if (WiFi.status() == WL_CONNECTED) {
    wifiConnecte = true;
    Serial.println("\n[WiFi] Connecté ! IP: " + WiFi.localIP().toString());

    // Sauvegarder pour usage futur via app Flutter
    prefs.putString("wifi_ssid", WIFI_SSID);
    prefs.putString("wifi_mdp",  WIFI_PWD);

    // Firebase
    initialiserFirebase();

    // NTP
    synchroniserNTP();

    // Charger config responsables depuis Firebase
    chargerConfigDepuisFirebase();

    // Vider buffer données en attente
    envoyerDonneesEnAttente();

  } else {
    Serial.println("\n[WiFi] Echec connexion — mode hors ligne");
    Serial.println("[INFO] Verifiez SSID et mot de passe");
  }

  derniereSyncConfig = millis();
  esp_task_wdt_reset();
  Serial.println("[OK] Gateway pret !");
  Serial.println("-------------------------------------------");
}

// ------------------------------------------------------------
//  LOOP
// ------------------------------------------------------------
void loop() {
  unsigned long maintenant = millis();
  esp_task_wdt_reset();

  // Reconnecter WiFi si perdu
  if (WiFi.status() != WL_CONNECTED) {
    if (wifiConnecte) {
      wifiConnecte = false;
      Serial.println("[WiFi] Connexion perdue — reconnexion...");
    }
    WiFi.reconnect();
    delay(1000);
    if (WiFi.status() == WL_CONNECTED) {
      wifiConnecte = true;
      Serial.println("[WiFi] Reconnecté !");
      if (!firebaseInitialise) initialiserFirebase();
      if (!ntpSynchronise)     synchroniserNTP();
      envoyerDonneesEnAttente();
    }
  }

  // Sync config Firebase toutes les 5 min
  if (wifiConnecte && firebaseInitialise &&
      (maintenant - derniereSyncConfig >= DELAI_SYNC_CONFIG)) {
    derniereSyncConfig = maintenant;
    chargerConfigDepuisFirebase();
  }

  // Paquet nRF disponible
  if (radio.available()) {
    DataPoubelle data;
    radio.read(&data, sizeof(data));
    Serial.println("\n[nRF] Paquet recu de poubelle #" + String(data.id));
    traiterPaquet(data, maintenant);
  }

  // Vérification hors-ligne
  if (maintenant - dernierVerifHorsLigne >= DELAI_VERIF_HORS_LIGNE) {
    dernierVerifHorsLigne = maintenant;
    verifierHorsLigne(maintenant);
  }

  delay(20);
}

// ------------------------------------------------------------
//  TRAITEMENT PAQUET
// ------------------------------------------------------------
void traiterPaquet(DataPoubelle data, unsigned long maintenant) {
  int idx = data.id - 1;
  if (idx < 0 || idx >= 10) return;

  Serial.println("  Niveau   : " + String(data.niveau) + "%");
  Serial.println("  Statut   : " + String(data.statut));
  Serial.println("  Alerte   : " + String(data.alerte ? "OUI" : "NON"));
  Serial.println("  Batterie : " + String(data.batterie_pct) + "%");

  // Marquer en ligne
  dernierSignal[idx] = maintenant;
  if (!etaitEnLigne[idx]) {
    etaitEnLigne[idx] = true;
    Serial.println("  [INFO] Poubelle #" + String(data.id) + " en ligne");
  }

  // Envoyer Firebase
  if (wifiConnecte && firebaseInitialise) {
    bool ok = envoyerFirebase(data);
    if (!ok) {
      Serial.println("  [RETRY] Nouvelle tentative Firebase...");
      delay(500);
      ok = envoyerFirebase(data); // Une retry
      if (!ok) stockerLocalement(data);
    }
  } else {
    Serial.println("  [OFFLINE] Stockage local");
    stockerLocalement(data);
  }

  // SMS poubelle pleine avec anti-doublon
  if (data.alerte) {
    if (!alertePleineActive[idx] ||
        (maintenant - dernierSMSPleine[idx] >= DELAI_ANTI_DOUBLON_SMS)) {
      alertePleineActive[idx] = true;
      dernierSMSPleine[idx]   = maintenant;
      String msg = "DIOFANOVA ALERTE\n"
                   "Poubelle #" + String(data.id) + " est PLEINE\n"
                   "Niveau : " + String(data.niveau) + "%\n"
                   "Heure  : " + horodatage() + "\n"
                   "Intervention requise !";
      envoyerSMSTous(msg);
    }
  } else {
    alertePleineActive[idx] = false;
  }

  // SMS capteur HS
  if (!data.capteur_pir_ok || !data.capteur_ultra_ok ||
      !data.capteur_servo_ok) {
    String detail = "";
    if (!data.capteur_pir_ok)   detail += "Approche ";
    if (!data.capteur_ultra_ok) detail += "Niveau ";
    if (!data.capteur_servo_ok) detail += "Servo ";
    String msg = "DIOFANOVA PANNE\n"
                 "Poubelle #" + String(data.id) + "\n"
                 "Capteur(s) HS : " + detail + "\n"
                 "Heure : " + horodatage();
    envoyerSMSTous(msg);

    if (wifiConnecte && firebaseInitialise) {
      String base = "/poubelles/poubelle_" + String(data.id);
      Firebase.setBool(fbData2, base + "/capteurs/pir",      data.capteur_pir_ok);
      Firebase.setBool(fbData2, base + "/capteurs/ultrason", data.capteur_ultra_ok);
      Firebase.setBool(fbData2, base + "/capteurs/servo",    data.capteur_servo_ok);
      Firebase.setString(fbData2, base + "/panne/type",    "CAPTEUR");
      Firebase.setString(fbData2, base + "/panne/message", detail);
      Firebase.setString(fbData2, base + "/panne/horodatage", horodatage());
    }
  }

  // SMS batterie faible
  if (data.batterie_faible) {
    String msg = "DIOFANOVA BATTERIE\n"
                 "Poubelle #" + String(data.id) + "\n"
                 "Batterie faible : " + String(data.batterie_pct) + "%\n"
                 "Heure : " + horodatage() + "\n"
                 "Recharge panneau solaire requise.";
    envoyerSMSTous(msg);
  }
}

// ------------------------------------------------------------
//  FIREBASE
// ------------------------------------------------------------
void initialiserFirebase() {
  Serial.println("[Firebase] Initialisation...");
  fbConfig.host                        = FIREBASE_HOST;
  fbConfig.signer.tokens.legacy_token  = FIREBASE_AUTH;
  fbData.setBSSLBufferSize(1024, 1024);
  fbData2.setBSSLBufferSize(1024, 1024);
  Firebase.begin(&fbConfig, &fbAuth);
  Firebase.reconnectWiFi(true);
  Firebase.setDoubleDigits(5);

  // Test connexion
  if (Firebase.ready()) {
    firebaseInitialise = true;
    Serial.println("[Firebase] Connecte et pret !");
  } else {
    Serial.println("[Firebase] Attention — pas encore pret, attente...");
    delay(2000);
    firebaseInitialise = true; // On continue quand même
  }
}

bool envoyerFirebase(DataPoubelle data) {
  if (!Firebase.ready()) {
    Serial.println("[Firebase] Pas pret !");
    return false;
  }

  String base = "/poubelles/poubelle_" + String(data.id);
  bool ok = true;

  esp_task_wdt_reset();
  ok &= Firebase.setInt(fbData,    base + "/niveau",          data.niveau);
  esp_task_wdt_reset();
  ok &= Firebase.setInt(fbData,    base + "/statut",          data.statut);
  esp_task_wdt_reset();
  ok &= Firebase.setBool(fbData,   base + "/alerte",          data.alerte);
  esp_task_wdt_reset();
  ok &= Firebase.setBool(fbData,   base + "/en_ligne",        true);
  esp_task_wdt_reset();
  ok &= Firebase.setInt(fbData,    base + "/batterie_pct",    data.batterie_pct);
  esp_task_wdt_reset();
  ok &= Firebase.setBool(fbData,   base + "/batterie_faible", data.batterie_faible);
  esp_task_wdt_reset();
  ok &= Firebase.setString(fbData, base + "/derniere_maj",    horodatage());
  esp_task_wdt_reset();

  if (ok) {
    Serial.println("  [Firebase] OK — niveau=" + String(data.niveau) +
                   "% envoye a " + horodatage());
  } else {
    Serial.println("  [Firebase] Erreur : " + fbData.errorReason());
  }
  return ok;
}

void chargerConfigDepuisFirebase() {
  if (!Firebase.ready()) return;
  Serial.println("[Config] Chargement depuis Firebase...");

  // Responsables — reset watchdog entre chaque appel Firebase
  int nb = 0;
  for (int i = 1; i <= MAX_RESPONSABLES; i++) {
    esp_task_wdt_reset(); // reset avant chaque bloc Firebase
    String base  = "/responsables/resp_" + String(i);
    bool   actif = false;
    String tel   = "";
    String nom   = "";

    if (Firebase.getBool(fbData2,   base + "/actif"))     actif = fbData2.boolData();
    esp_task_wdt_reset();
    if (Firebase.getString(fbData2, base + "/telephone")) tel   = fbData2.stringData();
    esp_task_wdt_reset();
    if (Firebase.getString(fbData2, base + "/nom"))       nom   = fbData2.stringData();
    esp_task_wdt_reset();

    prefs.putBool(  ("resp" + String(i) + "_actif").c_str(), actif);
    prefs.putString(("resp" + String(i) + "_tel").c_str(),   tel);
    prefs.putString(("resp" + String(i) + "_nom").c_str(),   nom);

    if (actif && tel.length() > 0) {
      responsables[nb].telephone = tel;
      responsables[nb].nom       = nom.isEmpty() ? "Resp " + String(i) : nom;
      responsables[nb].actif     = true;
      nb++;
      Serial.println("[Config] Resp " + String(i) + " : " +
                     responsables[nb-1].nom + " (" + tel + ")");
    }
  }
  prefs.putInt("nb_resp", nb);
  nbResponsables = nb;
  Serial.println("[Config] " + String(nb) + " responsable(s) actif(s)");
}

void chargerResponsablesLocaux() {
  nbResponsables = 0;
  for (int i = 1; i <= MAX_RESPONSABLES; i++) {
    bool   actif = prefs.getBool(  ("resp" + String(i) + "_actif").c_str(), false);
    String tel   = prefs.getString(("resp" + String(i) + "_tel").c_str(),   "");
    String nom   = prefs.getString(("resp" + String(i) + "_nom").c_str(),   "");
    if (actif && tel.length() > 0) {
      responsables[nbResponsables].telephone = tel;
      responsables[nbResponsables].nom       = nom.isEmpty() ? "Resp " + String(i+1) : nom;
      responsables[nbResponsables].actif     = true;
      nbResponsables++;
      Serial.println("[Prefs] Resp local : " + nom + " (" + tel + ")");
    }
  }
  Serial.println("[Prefs] " + String(nbResponsables) + " responsable(s) local/locaux");
}

// ------------------------------------------------------------
//  PREFERENCES FALLBACK
// ------------------------------------------------------------
void stockerLocalement(DataPoubelle data) {
  int nb = prefs.getInt("nb_pkt", 0);
  if (nb >= 10) nb = 0;
  String valeur = String(data.id) + "," + String(data.niveau) + "," +
                  String(data.statut) + "," + String(data.alerte ? 1 : 0);
  prefs.putString(("pk_" + String(nb)).c_str(), valeur);
  prefs.putInt("nb_pkt", nb + 1);
  Serial.println("[Prefs] Stocke (" + String(nb+1) + " en attente)");
}

void envoyerDonneesEnAttente() {
  int nb = prefs.getInt("nb_pkt", 0);
  if (nb == 0) return;
  Serial.println("[Prefs] Envoi " + String(nb) + " paquet(s) en attente...");
  for (int i = 0; i < nb; i++) {
    String valeur = prefs.getString(("pk_" + String(i)).c_str(), "");
    if (valeur.isEmpty()) continue;
    DataPoubelle data;
    sscanf(valeur.c_str(), "%hhu,%hhu,%hhu,%hhu",
           &data.id, &data.niveau, &data.statut, (uint8_t*)&data.alerte);
    data.capteur_pir_ok = data.capteur_ultra_ok =
    data.capteur_servo_ok = true;
    data.batterie_pct    = 76;
    data.batterie_faible = false;
    if (envoyerFirebase(data))
      prefs.remove(("pk_" + String(i)).c_str());
  }
  prefs.putInt("nb_pkt", 0);
}

// ------------------------------------------------------------
//  VÉRIFICATION HORS LIGNE
// ------------------------------------------------------------
void verifierHorsLigne(unsigned long maintenant) {
  for (int i = 0; i < 10; i++) {
    if (dernierSignal[i] == 0) continue;
    bool horsLigne = (maintenant - dernierSignal[i]) > TIMEOUT_HORS_LIGNE;
    if (horsLigne && etaitEnLigne[i]) {
      etaitEnLigne[i] = false;
      int id = i + 1;
      Serial.println("[HORS LIGNE] Poubelle #" + String(id));
      if (wifiConnecte && firebaseInitialise) {
        String base = "/poubelles/poubelle_" + String(id);
        Firebase.setBool(fbData2,   base + "/en_ligne",         false);
        Firebase.setString(fbData2, base + "/panne/type",       "HORS_LIGNE");
        Firebase.setString(fbData2, base + "/panne/message",    "Aucun signal depuis 2 min");
        Firebase.setString(fbData2, base + "/panne/horodatage", horodatage());
      }
      if (maintenant - dernierSMSHors[i] >= DELAI_ANTI_DOUBLON_SMS) {
        dernierSMSHors[i] = maintenant;
        envoyerSMSTous("DIOFANOVA HORS LIGNE\n"
            "Poubelle #" + String(id) + " ne repond plus.\n"
            "Heure : " + horodatage() + "\n"
            "Verifiez alimentation.");
      }
    }
  }
}

// ------------------------------------------------------------
//  NTP
// ------------------------------------------------------------
void synchroniserNTP() {
  configTime(GMT_OFFSET, DST_OFFSET, NTP_SERVER);
  Serial.print("[NTP] Synchronisation");
  int t = 0;
  while (time(nullptr) < 1000000000 && t < 20) {
    delay(500); Serial.print("."); t++;
    esp_task_wdt_reset();
  }
  ntpSynchronise = (time(nullptr) > 1000000000);
  Serial.println(ntpSynchronise ? " OK !" : " Echec");
}

String horodatage() {
  if (ntpSynchronise) {
    time_t now = time(nullptr);
    struct tm* t = localtime(&now);
    char buf[25];
    strftime(buf, sizeof(buf), "%d/%m/%Y %H:%M:%S", t);
    return String(buf);
  }
  unsigned long sec = millis() / 1000;
  char buf[12];
  sprintf(buf, "%02lu:%02lu:%02lu",
          (sec/3600)%24, (sec/60)%60, sec%60);
  return String(buf);
}

// ------------------------------------------------------------
//  SIM900
// ------------------------------------------------------------
void sim900Init() {
  sim900.println("AT");           delay(800);
  sim900.println("AT+CMGF=1");    delay(500);
  sim900.println("AT+CSCS=\"GSM\""); delay(500);
  Serial.println("[SIM900] Pret");
}

void envoyerSMSTous(String message) {
  if (nbResponsables == 0) {
    Serial.println("[SIM900] Aucun responsable — SMS ignore");
    return;
  }
  for (int i = 0; i < nbResponsables; i++) {
    Serial.println("[SIM900] SMS -> " + responsables[i].nom +
                   " (" + responsables[i].telephone + ")");
    sim900.println("AT+CMGS=\"" + responsables[i].telephone + "\"");
    delay(500);
    sim900.print(message);
    delay(100);
    sim900.write(26);
    delay(4000);
    esp_task_wdt_reset();
    Serial.println("[SIM900] Envoye !");
  }
}
