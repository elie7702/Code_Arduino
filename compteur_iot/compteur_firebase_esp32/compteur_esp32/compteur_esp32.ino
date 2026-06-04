#include <PZEM004Tv30.h>
#include <LiquidCrystal_I2C.h>
#include <WiFi.h>
#include <Firebase_ESP_Client.h>
#include <EEPROM.h>
#include <time.h>

// CONFIGURATION
#define WIFI_SSID        "ENIB"
#define WIFI_PASSWORD    "123@En1*#!"
#define FIREBASE_URL     "https://compteur-iot-default-rtdb.firebaseio.com"
#define FIREBASE_SECRET  "JqEPM1YdzXMBL7fql1Cg2ZkVfQg1sCmfHdRzMGmA"

// MATÉRIEL
PZEM004Tv30 pzem(Serial2, 16, 17);
LiquidCrystal_I2C lcd(0x27, 16, 2);

#define PIN_RELAIS       26
#define SEUIL_PUISSANCE  2000.0
#define EEPROM_SIZE      64    // octets réservés

// FIREBASE
FirebaseData fbdo;
FirebaseAuth auth;
FirebaseConfig config;

// EEPROM — structure des données sauvegardées
struct DonneesEEPROM {
  float tension;
  float courant;
  float puissance;
  float energie;
  float frequence;
  float facteurP;
  bool  valide;       // true = données présentes à renvoyer
  char  padding[3];   // alignement mémoire
};

// VARIABLES GLOBALES
bool  relaisOuvert    = false;
int   pageLCD         = 0;
bool  firebaseOk      = false;
bool  wifiOk          = false;
unsigned long dernierEnvoi     = 0;
unsigned long derniereVerifWifi = 0;
unsigned long dernierChangePage = 0;
const unsigned long INTERVALLE_ENVOI  = 2000;   // ms entre chaque envoi
const unsigned long INTERVALLE_WIFI   = 10000;  // vérification WiFi toutes les 10s
const unsigned long INTERVALLE_PAGE   = 3000;   // rotation LCD toutes les 3s

// EEPROM — Sauvegarder les données
void sauvegarderEEPROM(float t, float i, float p, float e, float f, float pf) {
  DonneesEEPROM d;
  d.tension   = t;
  d.courant   = i;
  d.puissance = p;
  d.energie   = e;
  d.frequence = f;
  d.facteurP  = pf;
  d.valide    = true;

  EEPROM.put(0, d);
  EEPROM.commit();
  Serial.println("[EEPROM] Données sauvegardées.");
}

// EEPROM — Effacer après renvoi réussi
void effacerEEPROM() {
  DonneesEEPROM d;
  d.valide = false;
  EEPROM.put(0, d);
  EEPROM.commit();
  Serial.println("[EEPROM] Données effacées.");
}

// EEPROM — Lire les données
DonneesEEPROM lireEEPROM() {
  DonneesEEPROM d;
  EEPROM.get(0, d);
  return d;
}

// WIFI — Connexion initiale
void connecterWifi() {
  Serial.print("[WiFi] Connexion à ");
  Serial.println(WIFI_SSID);

  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print("WiFi...");

  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  int tentatives = 0;
  while (WiFi.status() != WL_CONNECTED && tentatives < 20) {
    delay(500);
    Serial.print(".");
    tentatives++;
  }

  if (WiFi.status() == WL_CONNECTED) {
    wifiOk = true;
    Serial.println("\n[WiFi] Connecté ! IP: " + WiFi.localIP().toString());
    lcd.clear();
    lcd.setCursor(0, 0);
    lcd.print("WiFi OK!");
    lcd.setCursor(0, 1);
    lcd.print(WiFi.localIP().toString());
    delay(1500);
  } else {
    wifiOk = false;
    Serial.println("\n[WiFi] Échec connexion.");
    lcd.clear();
    lcd.setCursor(0, 0);
    lcd.print("WiFi ECHEC");
    lcd.setCursor(0, 1);
    lcd.print("Mode hors ligne");
    delay(1500);
  }
}

// FIREBASE — Initialisation

void initFirebase() {
  config.database_url = FIREBASE_URL;
  config.signer.tokens.legacy_token = FIREBASE_SECRET;

  Firebase.begin(&config, &auth);
  Firebase.reconnectWiFi(true);
  fbdo.setResponseSize(4096);

  firebaseOk = Firebase.ready();
  if (firebaseOk) {
    Serial.println("[Firebase] Connecté !");
  } else {
    Serial.println("[Firebase] Erreur connexion.");
  }
}

// FIREBASE — Envoyer les données
bool envoyerFirebase(float t, float i, float p, float e, float f, float pf) {
  if (!Firebase.ready()) {
    firebaseOk = false;
    return false;
  }

  // Obtenir timestamp (millisecondes)
  unsigned long ts = millis();

  bool succes = true;
  succes &= Firebase.RTDB.setFloat(&fbdo, "/data/tension",          t);
  succes &= Firebase.RTDB.setFloat(&fbdo, "/data/courant",          i);
  succes &= Firebase.RTDB.setFloat(&fbdo, "/data/puissance",        p / 1000.0); // W → kW
  succes &= Firebase.RTDB.setFloat(&fbdo, "/data/energie",          e);
  succes &= Firebase.RTDB.setFloat(&fbdo, "/data/frequence",        f);
  succes &= Firebase.RTDB.setFloat(&fbdo, "/data/facteur_puissance",pf);
  succes &= Firebase.RTDB.setFloat(&fbdo, "/data/thd",              0.0); // si pas de capteur THD
  succes &= Firebase.RTDB.setInt  (&fbdo, "/data/timestamp",        ts);

  // Statut relais
  succes &= Firebase.RTDB.setBool(&fbdo, "/data/relais_ouvert", relaisOuvert);

  if (succes) {
    firebaseOk = true;
    Serial.println("[Firebase] Données envoyées ✓");
  } else {
    firebaseOk = false;
    Serial.println("[Firebase] Erreur envoi: " + fbdo.errorReason());
  }

  return succes;
}

// FIREBASE — Renvoyer données EEPROM si connexion rétablie
void renvoyerDonneesEEPROM() {
  DonneesEEPROM d = lireEEPROM();
  if (!d.valide) return;

  Serial.println("[EEPROM] Renvoi des données sauvegardées...");
  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print("Renvoi EEPROM");

  bool succes = envoyerFirebase(
    d.tension, d.courant, d.puissance,
    d.energie, d.frequence, d.facteurP
  );

  if (succes) {
    effacerEEPROM();
    lcd.setCursor(0, 1);
    lcd.print("Renvoi OK!");
    delay(1000);
  } else {
    lcd.setCursor(0, 1);
    lcd.print("Renvoi echec");
    delay(1000);
  }
}

// LCD — Afficher les données
void afficherLCD(float t, float i, float p, float e, float f, float pf, bool ok) {
  lcd.clear();

  if (!ok) {
    lcd.setCursor(0, 0);
    lcd.print("PZEM: erreur!");
    lcd.setCursor(0, 1);
    lcd.print("Verifie cables");
    return;
  }

  switch (pageLCD) {
    case 0:
      lcd.setCursor(0, 0);
      lcd.print("U:");
      lcd.print(t, 1);
      lcd.print("V ");
      lcd.print(wifiOk ? "W" : "X");   // W=WiFi OK, X=pas WiFi
      lcd.setCursor(0, 1);
      lcd.print("I:");
      lcd.print(i, 2);
      lcd.print("A");
      break;
    case 1:
      lcd.setCursor(0, 0);
      lcd.print("P:");
      lcd.print(p, 1);
      lcd.print("W");
      lcd.setCursor(0, 1);
      lcd.print("E:");
      lcd.print(e, 3);
      lcd.print("kWh");
      break;
    case 2:
      lcd.setCursor(0, 0);
      lcd.print("F:");
      lcd.print(f, 1);
      lcd.print("Hz");
      lcd.setCursor(0, 1);
      lcd.print("PF:");
      lcd.print(pf, 2);
      break;
    case 3:
      lcd.setCursor(0, 0);
      lcd.print("Relais:");
      lcd.print(relaisOuvert ? "COUPE" : "OK");
      lcd.setCursor(0, 1);
      lcd.print(firebaseOk ? "FB:OK" : "FB:---");
      break;
  }
}

// SETUP
void setup() {
  Serial.begin(115200);
  EEPROM.begin(EEPROM_SIZE);

  pinMode(PIN_RELAIS, OUTPUT);
  digitalWrite(PIN_RELAIS, LOW);

  lcd.init();
  lcd.backlight();
  lcd.setCursor(0, 0);
  lcd.print("Compteur Smart");
  lcd.setCursor(0, 1);
  lcd.print("Demarrage...");
  delay(2000);
  lcd.clear();

  // Connexion WiFi + Firebase
  connecterWifi();
  if (wifiOk) {
    initFirebase();
    // Renvoyer données EEPROM si connexion rétablie après coupure
    renvoyerDonneesEEPROM();
  }
}

// LOOP
void loop() {
  unsigned long maintenant = millis();

  // ---- Vérification WiFi périodique ----
  if (maintenant - derniereVerifWifi >= INTERVALLE_WIFI) {
    derniereVerifWifi = maintenant;

    bool etaitConnecte = wifiOk;
    wifiOk = (WiFi.status() == WL_CONNECTED);

    if (!etaitConnecte && wifiOk) {
      // WiFi vient de se reconnecter
      Serial.println("[WiFi] Reconnecté !");
      initFirebase();
      renvoyerDonneesEEPROM();  // renvoyer ce qui était en EEPROM
    } else if (etaitConnecte && !wifiOk) {
      Serial.println("[WiFi] Connexion perdue !");
      // Tentative de reconnexion
      WiFi.reconnect();
    }
  }

  // ---- Lecture capteur PZEM ----
  if (maintenant - dernierEnvoi >= INTERVALLE_ENVOI) {
    dernierEnvoi = maintenant;

    float tension   = pzem.voltage();
    float courant   = pzem.current();
    float puissance = pzem.power();
    float energie   = pzem.energy();
    float frequence = pzem.frequency();
    float facteurP  = pzem.pf();

    bool ok = !isnan(tension) && !isnan(courant) &&
              !isnan(puissance) && !isnan(energie);

    // ---- Contrôle relais ----
    if (ok && puissance > SEUIL_PUISSANCE && !relaisOuvert) {
      digitalWrite(PIN_RELAIS, HIGH);
      relaisOuvert = true;
      Serial.println("!!! SURCHARGE - Courant COUPE !!!");
    }
    if (ok && puissance < (SEUIL_PUISSANCE - 200) && relaisOuvert) {
      digitalWrite(PIN_RELAIS, LOW);
      relaisOuvert = false;
      Serial.println("Courant RETABLI");
    }

    // ---- Envoi Firebase ou sauvegarde EEPROM ----
    if (ok) {
      if (wifiOk && firebaseOk) {
        bool envoye = envoyerFirebase(tension, courant, puissance,
                                       energie, frequence, facteurP);
        if (!envoye) {
          // Échec envoi → sauvegarder en EEPROM
          sauvegarderEEPROM(tension, courant, puissance,
                            energie, frequence, facteurP);
        }
      } else {
        // Pas de connexion → sauvegarder en EEPROM
        sauvegarderEEPROM(tension, courant, puissance,
                          energie, frequence, facteurP);
        Serial.println("[EEPROM] Hors ligne, données sauvegardées.");
      }
    }

    // ---- Serial Monitor ----
    Serial.println("_______________________________________");
    Serial.print("WiFi: ");   Serial.println(wifiOk    ? "OK" : "HORS LIGNE");
    Serial.print("Firebase: ");Serial.println(firebaseOk ? "OK" : "HORS LIGNE");
    Serial.print("U: ");  Serial.print(tension);   Serial.println(" V");
    Serial.print("I: ");  Serial.print(courant);   Serial.println(" A");
    Serial.print("P: ");  Serial.print(puissance); Serial.println(" W");
    Serial.print("E: ");  Serial.print(energie);   Serial.println(" kWh");
    Serial.print("F: ");  Serial.print(frequence); Serial.println(" Hz");
    Serial.print("PF: "); Serial.println(facteurP);
  }

  // ---- Rotation page LCD ----
  if (maintenant - dernierChangePage >= INTERVALLE_PAGE) {
    dernierChangePage = maintenant;

    float tension   = pzem.voltage();
    float courant   = pzem.current();
    float puissance = pzem.power();
    float energie   = pzem.energy();
    float frequence = pzem.frequency();
    float facteurP  = pzem.pf();
    bool  ok = !isnan(tension) && !isnan(courant);

    afficherLCD(tension, courant, puissance, energie, frequence, facteurP, ok);
    pageLCD = (pageLCD + 1) % 4;
  }
}
