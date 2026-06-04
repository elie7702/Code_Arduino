/****************************************************
*  DioFanova — Gestion des dechèts (Poubelle)
*  AUTEUR: Elie Victorien ANTSONILAINA
****************************************************/

#include <SPI.h>
#include <nRF24L01.h>
#include <RF24.h>
#include <ESP32Servo.h>

// ------------------------------------------------------------
//  PINS
// ------------------------------------------------------------
// Ultrason APPROCHE (côté poubelle — détecte la main)
#define PIN_TRIG_APPROCHE   4
#define PIN_ECHO_APPROCHE   2

// Ultrason NIVEAU (en haut — mesure le remplissage)
#define PIN_TRIG_NIVEAU     5
#define PIN_ECHO_NIVEAU     18

#define PIN_SERVO     19
#define PIN_BUZZER    23
#define PIN_NRF_CE    13
#define PIN_NRF_CSN   14
#define PIN_NRF_MOSI  26
#define PIN_NRF_MISO  27
#define PIN_NRF_SCK   32
#define PIN_BATTERIE  34

// ------------------------------------------------------------
//  CONFIG SYSTÈME
// ------------------------------------------------------------
#define ID_POUBELLE       1       // Identification de la poubelle
#define HAUTEUR_POUBELLE  12     // cm — hauteur intérieure poubelle

#define SEUIL_PLEINE      80     // % → alerte pleine
#define SEUIL_DEMI        50     // % → à moitié

// Main détectée si distance < SEUIL_APPROCHE cm
#define SEUIL_APPROCHE    8      // cm

// Couvercle
#define SERVO_OUVERT      90 // °
#define SERVO_FERME       0  // °

// Intervalles
#define DELAI_MESURE      500    // ms
#define DELAI_ENVOI_NRF   2000   // ms

#define BAT_SEUIL_BAS     20     // %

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
RF24  radio(PIN_NRF_CE, PIN_NRF_CSN);
Servo servo;

const byte ADRESSE[6] = "PBL01";

bool          couvercleOuvert = false;
bool          poubellePleine  = false;
unsigned long derniereMesure  = 0;
unsigned long dernierEnvoi    = 0;

bool    capteur_approche_ok = true;
bool    capteur_niveau_ok   = true;
bool    capteur_servo_ok    = true;
uint8_t niveauActuel        = 0;
uint8_t statutActuel        = 0;

// ------------------------------------------------------------
//  SETUP
// ------------------------------------------------------------
void setup() {
  Serial.begin(115200);
  Serial.println("*** DioFanova Poubelle " + String(ID_POUBELLE) + " ****");
  Serial.println("[INFO] US1 APPROCHE : TRIG=" + String(PIN_TRIG_APPROCHE) +
                 " ECHO=" + String(PIN_ECHO_APPROCHE));
  Serial.println("[INFO] US2 NIVEAU   : TRIG=" + String(PIN_TRIG_NIVEAU) +
                 " ECHO=" + String(PIN_ECHO_NIVEAU));

  // Pins ultrason APPROCHE
  pinMode(PIN_TRIG_APPROCHE, OUTPUT);
  pinMode(PIN_ECHO_APPROCHE, INPUT);

  // Pins ultrason NIVEAU
  pinMode(PIN_TRIG_NIVEAU,   OUTPUT);
  pinMode(PIN_ECHO_NIVEAU,   INPUT);

  pinMode(PIN_BUZZER,   OUTPUT);
  pinMode(PIN_BATTERIE, INPUT);
  digitalWrite(PIN_BUZZER, LOW);

  analogReadResolution(12);

  servo.attach(PIN_SERVO);
  fermerCouvercle();

  // nRF24L01
  SPI.begin(PIN_NRF_SCK, PIN_NRF_MISO, PIN_NRF_MOSI, PIN_NRF_CSN);
  if (!radio.begin()) {
    Serial.println("[ERREUR] nRF24L01 non détecté !");
    while (1) { bip(1); delay(2000); }
  }
  radio.openWritingPipe(ADRESSE);
  radio.setPALevel(RF24_PA_HIGH);
  radio.setDataRate(RF24_250KBPS);
  radio.setChannel(76);
  radio.stopListening();
  Serial.println("[OK] nRF24L01 prêt");

  // Auto-test capteur APPROCHE
  float dA = mesurerDistanceApproche();
  capteur_approche_ok = (dA > 0 && dA < 400);
  Serial.println(capteur_approche_ok
    ? "[TEST] US1 APPROCHE OK - " + String(dA, 1) + " cm"
    : "[TEST] US1 APPROCHE HS ! (" + String(dA, 1) + " cm)");
  if (!capteur_approche_ok) bip(3);

  // Auto-test capteur NIVEAU
  float dN = mesurerDistanceNiveau();
  capteur_niveau_ok = (dN > 0 && dN <= HAUTEUR_POUBELLE + 5);
  Serial.println(capteur_niveau_ok
    ? "[TEST] US2 NIVEAU OK — " + String(dN, 1) + " cm"
    : "[TEST] US2 NIVEAU HS ! (" + String(dN, 1) + " cm)");
  if (!capteur_niveau_ok) bip(5);

  // Auto-test servo
  servo.write(SERVO_OUVERT); delay(400);
  servo.write(SERVO_FERME);  delay(400);
  Serial.println("[TEST] Servo OK");

  Serial.println("[OK] Système prêt");
  Serial.println("-----------------------------------");
}

// ------------------------------------------------------------
//  LOOP
// ------------------------------------------------------------
void loop() {
  unsigned long maintenant = millis();

  if (maintenant - derniereMesure >= DELAI_MESURE) {
    derniereMesure = maintenant;

    // Lecture des 2 capteurs indépendants
    float distApproche = mesurerDistanceApproche();
    float distNiveau   = mesurerDistanceNiveau();

    capteur_approche_ok = (distApproche > 0 && distApproche < 400);
    capteur_niveau_ok   = (distNiveau   > 0 && distNiveau   <= HAUTEUR_POUBELLE + 5);

    // ── Calcul du niveau (toujours actif, couvercle ouvert ou fermé) ──
    niveauActuel = calculerNiveau(distNiveau);
    statutActuel = calculerStatut(niveauActuel);

    bool etaitPleine = poubellePleine;
    poubellePleine   = (niveauActuel >= SEUIL_PLEINE);

    if (poubellePleine && !etaitPleine) {
      Serial.println("[ALERTE] Poubelle PLEINE (" +
                     String(niveauActuel) + "%) — buzzer 2s !");
      bipContinu(2000);
    }

    Serial.println("[NIVEAU]   " + String(distNiveau, 1) + " cm | " +
                   String(niveauActuel) + "% | " + nomStatut(statutActuel) +
                   (poubellePleine ? "  PLEINE" : ""));

    Serial.println("[APPROCHE] " + String(distApproche, 1) + " cm" +
                   (distApproche < SEUIL_APPROCHE ? " → MAIN DÉTECTÉE" : ""));

    // Gestion couvercle
    if (couvercleOuvert) {
      // Main retirée → fermer
      if (distApproche >= SEUIL_APPROCHE) {
        Serial.println("[SERVO] Main retirée → fermeture");
        fermerCouvercle();
      }
    } else {
      // Main détectée → ouvrir (si poubelle non pleine)
      if (distApproche < SEUIL_APPROCHE && distApproche > 0) {
        if (poubellePleine) {
          Serial.println("[BLOQUÉ] Poubelle pleine — ouverture refusée");
          bip(3);
        } else {
          Serial.println("[SERVO] Main détectée → ouverture");
          ouvrirCouvercle();
        }
      }
    }
  }

  // Envoi nRF toutes les 2s
  if (maintenant - dernierEnvoi >= DELAI_ENVOI_NRF) {
    dernierEnvoi = maintenant;

    DataPoubelle data;
    data.id               = ID_POUBELLE;
    data.niveau           = niveauActuel;
    data.statut           = statutActuel;
    data.alerte           = poubellePleine;
    data.capteur_pir_ok   = true;
    data.capteur_ultra_ok = capteur_approche_ok && capteur_niveau_ok;
    data.capteur_servo_ok = capteur_servo_ok;
    data.batterie_pct     = 76;
    data.batterie_faible  = false;

    bool ok = radio.write(&data, sizeof(data));
    Serial.println(ok ? "[nRF]  Envoyé" : "[nRF]  Échec");
  }

  delay(50);
}

// ------------------------------------------------------------
//  ULTRASON — 2 fonctions séparées
// ------------------------------------------------------------
float mesurerDistanceApproche() {
  digitalWrite(PIN_TRIG_APPROCHE, LOW);
  delayMicroseconds(2);
  digitalWrite(PIN_TRIG_APPROCHE, HIGH);
  delayMicroseconds(10);
  digitalWrite(PIN_TRIG_APPROCHE, LOW);

  long dur = pulseIn(PIN_ECHO_APPROCHE, HIGH, 30000);
  if (dur == 0) return 400;  // timeout → rien devant

  return (dur * 0.034) / 2.0;
}

float mesurerDistanceNiveau() {
  digitalWrite(PIN_TRIG_NIVEAU, LOW);
  delayMicroseconds(2);
  digitalWrite(PIN_TRIG_NIVEAU, HIGH);
  delayMicroseconds(10);
  digitalWrite(PIN_TRIG_NIVEAU, LOW);

  long dur = pulseIn(PIN_ECHO_NIVEAU, HIGH, 30000);
  if (dur == 0) return HAUTEUR_POUBELLE;  // timeout → poubelle pleine

  float d = (dur * 0.034) / 2.0;
  if (d < 0)                d = 0;
  if (d > HAUTEUR_POUBELLE) d = HAUTEUR_POUBELLE;
  return d;
}

// ------------------------------------------------------------
//  CALCULS NIVEAU
// ------------------------------------------------------------
uint8_t calculerNiveau(float d) {
  float n = ((HAUTEUR_POUBELLE - d) / (float)HAUTEUR_POUBELLE) * 100.0;
  if (n < 0)   n = 0;
  if (n > 100) n = 100;
  return (uint8_t) n;
}

uint8_t calculerStatut(uint8_t n) {
  if (n >= SEUIL_PLEINE) return 3;
  if (n >= SEUIL_DEMI)   return 2;
  if (n > 0)             return 1;
  return 0;
}

String nomStatut(uint8_t s) {
  switch (s) {
    case 0: return "Vide";
    case 1: return "Normal";
    case 2: return "A moitie";
    case 3: return "PLEINE";
    default: return "?";
  }
}

// ------------------------------------------------------------
//  SERVOMOTEUR
// ------------------------------------------------------------
void ouvrirCouvercle() {
  servo.write(SERVO_OUVERT);
  couvercleOuvert  = true;
  capteur_servo_ok = true;
  Serial.println("[SERVO] Ouvert");
}

void fermerCouvercle() {
  servo.write(SERVO_FERME);
  couvercleOuvert = false;
  Serial.println("[SERVO] Fermé");
}

// ------------------------------------------------------------
//  BUZZER
// ------------------------------------------------------------
void bip(int nb) {
  for (int i = 0; i < nb; i++) {
    digitalWrite(PIN_BUZZER, HIGH); delay(200);
    digitalWrite(PIN_BUZZER, LOW);  delay(150);
  }
}

void bipContinu(int dureeMs) {
  digitalWrite(PIN_BUZZER, HIGH);
  delay(dureeMs);
  digitalWrite(PIN_BUZZER, LOW);
}