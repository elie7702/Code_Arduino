/*
 * PROJET : Feux Tricolores Avancés (Traffic Light System)
 * PLATFORME : ESP32
 * ARCHITECTURE : Machine à États Finis (FSM) & Programmation Non-bloquante
 *AUTEUR : Elie Victorien ANTSONILAINA
 */

// --- CONFIGURATION DES PINS (GPIO) ---
const int PIN_CAR_RED    = 25;
const int PIN_CAR_YELLOW = 26;
const int PIN_CAR_GREEN  = 27;
const int PIN_PED_RED    = 32;
const int PIN_PED_GREEN  = 33;
const int PIN_BUTTON     = 13; // Bouton piéton

// --- CONFIGURATION DES TEMPS (en millisecondes) ---
const unsigned long TIME_GREEN_MIN = 5000;   // Temps vert minimum
const unsigned long TIME_YELLOW    = 2000;   // Temps jaune
const unsigned long TIME_RED_SAFETY= 1000;   // Temps où tout est rouge (sécurité)
const unsigned long TIME_PED_WALK  = 5000;   // Temps traversée piéton
const unsigned long TIME_PED_BLINK = 2000;   // Temps clignotement piéton avant rouge

// --- DÉFINITION DES ÉTATS DU SYSTÈME ---
enum TrafficState {
  STATE_CAR_GREEN,       // Voitures : VERT, Piétons : ROUGE
  STATE_CAR_YELLOW,      // Voitures : JAUNE, Piétons : ROUGE
  STATE_ALL_RED_PRE,     // Tout ROUGE (Sécurité avant piétons)
  STATE_PED_WALK,        // Voitures : ROUGE, Piétons : VERT
  STATE_PED_BLINKING,    // Voitures : ROUGE, Piétons : VERT CLIGNOTANT
  STATE_ALL_RED_POST     // Tout ROUGE (Sécurité après piétons)
};

// --- CLASSE DE GESTION DU FEU ---
class TrafficLightController {
  private:
    TrafficState currentState;
    unsigned long lastStateChangeTime;
    bool pedestrianRequest; // Mémoire de la demande
    bool blinkState;        // Pour faire clignoter
    unsigned long lastBlinkTime;

  public:
    TrafficLightController() {
      currentState = STATE_CAR_GREEN;
      pedestrianRequest = false;
      lastStateChangeTime = 0;
      blinkState = false;
    }

    void setup() {
      pinMode(PIN_CAR_RED, OUTPUT);
      pinMode(PIN_CAR_YELLOW, OUTPUT);
      pinMode(PIN_CAR_GREEN, OUTPUT);
      pinMode(PIN_PED_RED, OUTPUT);
      pinMode(PIN_PED_GREEN, OUTPUT);
      pinMode(PIN_BUTTON, INPUT_PULLUP); // Bouton connecté au GND

      // État initial
      applyLights(true, false, false, true, false); 
      lastStateChangeTime = millis();
    }

    // Fonction appelée par interruption ou polling pour demander le passage
    void requestCrossing() {
      pedestrianRequest = true;
    }

    // C'est le "Cœur" du système, à appeler dans loop()
    void update() {
      unsigned long currentMillis = millis();
      unsigned long timeInState = currentMillis - lastStateChangeTime;

      switch (currentState) {
        
        // 1. ÉTAT VERT VOITURE
        case STATE_CAR_GREEN:
          applyLights(false, false, true, true, false); // Voiture Vert, Piéton Rouge
          
          // On change si : Temps min écoulé ET demande piéton
          if (pedestrianRequest && timeInState > TIME_GREEN_MIN) {
            changeState(STATE_CAR_YELLOW);
          }
          break;

        // 2. ÉTAT JAUNE VOITURE
        case STATE_CAR_YELLOW:
          applyLights(false, true, false, true, false);
          if (timeInState > TIME_YELLOW) {
            changeState(STATE_ALL_RED_PRE);
          }
          break;

        // 3. SÉCURITÉ (Tout Rouge avant piétons)
        case STATE_ALL_RED_PRE:
          applyLights(true, false, false, true, false);
          if (timeInState > TIME_RED_SAFETY) {
            changeState(STATE_PED_WALK);
          }
          break;

        // 4. PIÉTONS VERT
        case STATE_PED_WALK:
          applyLights(true, false, false, false, true); // Voiture Rouge, Piéton Vert
          pedestrianRequest = false; // Demande traitée
          if (timeInState > TIME_PED_WALK) {
            changeState(STATE_PED_BLINKING);
          }
          break;

        // 5. PIÉTONS CLIGNOTENT (Fin de traversée)
        case STATE_PED_BLINKING:
           // Logique de clignotement sans delay()
           if (currentMillis - lastBlinkTime > 250) { 
             blinkState = !blinkState;
             lastBlinkTime = currentMillis;
             applyLights(true, false, false, !blinkState, blinkState); // Alterne Rouge/Vert piéton
           }
           
           if (timeInState > TIME_PED_BLINK) {
             changeState(STATE_ALL_RED_POST);
           }
           break;

        // 6. SÉCURITÉ (Tout Rouge après piétons)
        case STATE_ALL_RED_POST:
          applyLights(true, false, false, true, false);
          if (timeInState > TIME_RED_SAFETY) {
            changeState(STATE_CAR_GREEN);
          }
          break;
      }
    }

  private:
    // Helper pour changer d'état proprement
    void changeState(TrafficState newState) {
      currentState = newState;
      lastStateChangeTime = millis();
      // Debug
      Serial.print("Changement d'état : ");
      Serial.println(newState);
    }

    // Helper pour contrôler les LEDs (Abstrait le matériel)
    void applyLights(bool cRed, bool cYellow, bool cGreen, bool pRed, bool pGreen) {
      digitalWrite(PIN_CAR_RED, cRed);
      digitalWrite(PIN_CAR_YELLOW, cYellow);
      digitalWrite(PIN_CAR_GREEN, cGreen);
      digitalWrite(PIN_PED_RED, pRed);
      digitalWrite(PIN_PED_GREEN, pGreen);
    }
};

// --- INSTANCIATION ---
TrafficLightController trafficSystem;

// --- GESTION DU BOUTON (Anti-rebond simple) ---
void checkButton() {
  static unsigned long lastPressTime = 0;
  if (digitalRead(PIN_BUTTON) == LOW) { // Si appuyé (INPUT_PULLUP)
    if (millis() - lastPressTime > 200) { // Debounce de 200ms
      trafficSystem.requestCrossing();
      Serial.println(">>> PIÉTON A APPUYÉ SUR LE BOUTON");
      lastPressTime = millis();
    }
  }
}

// --- SETUP ARDUINO ---
void setup() {
  Serial.begin(115200);
  trafficSystem.setup();
  Serial.println("Système de feux démarré.");
}

// --- LOOP ARDUINO ---
void loop() {
  // 1. Vérifier les entrées (Capteurs, Boutons)
  checkButton();

  // 2. Mettre à jour la logique du système
  trafficSystem.update();

}