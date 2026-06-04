#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <EEPROM.h>
#include <esp_task_wdt.h>

// Configuration WiFi et MQTT
const char* WIFI_SSID = "ElieV";
const char* WIFI_PASS = "aucun_code";
const char* MQTT_BROKER = "broker.hivemq.com";
const int MQTT_PORT = 1883;

// Topics MQTT - IMPORTANT: Doit correspondre exactement à l'app Flutter !
const char* PROJECT_NAME = "monprojet";  // ⬅️ CHANGEZ ICI selon votre projet
const char* TOPIC_CONTROL = "monprojet/led/control";
const char* TOPIC_STATUS = "monprojet/led/status";
const char* TOPIC_HEARTBEAT = "monprojet/led/heartbeat";
const char* TOPIC_INFO = "monprojet/led/info";

// Configuration matérielle
const int LED_PIN = 2;
const int STATUS_LED_PIN = 2; // LED d'état intégrée (même que LED_PIN pour simplicité)
const int BUTTON_PIN = 0; // Bouton de reset/config (GPIO0)

// Alternative : définir LED_BUILTIN si pas défini
#ifndef LED_BUILTIN
#define LED_BUILTIN 2
#endif

// Variables d'état
enum LedMode {
  LED_OFF,
  LED_ON,
  LED_BLINK,
  LED_FADE,
  LED_PULSE
};

struct SystemState {
  LedMode currentMode = LED_OFF;
  bool ledPhysicalState = false;
  unsigned long lastHeartbeat = 0;
  unsigned long lastStatusSend = 0;
  unsigned long blinkStartTime = 0;
  int blinkCount = 0;
  int maxBlinkCount = 5;
  unsigned long blinkInterval = 200;
  bool blinkState = false;
  int fadeValue = 0;
  int fadeDirection = 1;
  bool buttonPressed = false;
  unsigned long buttonPressTime = 0;
  unsigned long lastReconnectAttempt = 0;
  int reconnectAttempts = 0;
  bool configMode = false;
};

SystemState state;

// Clients réseau
WiFiClient espClient;
PubSubClient client(espClient);

// Constantes de timing
const unsigned long HEARTBEAT_INTERVAL = 30000;    // 30 secondes
const unsigned long STATUS_INTERVAL = 5000;        // 5 secondes
const unsigned long WATCHDOG_TIMEOUT = 60000;      // 1 minute
const unsigned long RECONNECT_INTERVAL = 5000;     // 5 secondes
const unsigned long BUTTON_DEBOUNCE = 50;          // 50ms
const unsigned long LONG_PRESS_TIME = 3000;        // 3 secondes
const int MAX_RECONNECT_ATTEMPTS = 10;

// Prototypes de fonctions
void setupWiFi();
void setupMQTT();
void callback(char* topic, byte* payload, unsigned int length);
void reconnectMQTT();
void handleLedControl();
void sendStatus();
void sendHeartbeat();
void sendDeviceInfo();
void handleButton();
void enterConfigMode();
void handleWiFiReconnection();
void updateStatusLED();
String getModeString(LedMode mode);
void setLedMode(LedMode mode, int param1 = 0, int param2 = 0);

void setup() {
  Serial.begin(115200);
  Serial.println("\n=== ESP32 MQTT LED Controller ===");
  Serial.println("Version: 2.0");
  Serial.println("Démarrage du système...");

  // Configuration des GPIO
  pinMode(LED_PIN, OUTPUT);
  pinMode(STATUS_LED_PIN, OUTPUT);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  
  // Initialisation EEPROM pour la sauvegarde des paramètres
  EEPROM.begin(512);
  
  // Configuration du watchdog
  esp_task_wdt_init(WATCHDOG_TIMEOUT / 1000, true);
  esp_task_wdt_add(NULL);

  // État initial
  digitalWrite(LED_PIN, LOW);
  digitalWrite(STATUS_LED_PIN, HIGH); // LED d'état allumée au démarrage
  
  // Génération d'un seed aléatoire
  randomSeed(analogRead(A0));
  
  // Configuration réseau
  setupWiFi();
  setupMQTT();
  
  // Envoi des informations du dispositif
  sendDeviceInfo();
  
  Serial.println("Système prêt !");
  Serial.println("Commandes disponibles: ON, OFF, BLINK, STATUS, INFO, RESET");
}

void setupWiFi() {
  Serial.println("Configuration WiFi...");
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  
  int attempts = 0;
  const int maxAttempts = 20;
  
  while (WiFi.status() != WL_CONNECTED && attempts < maxAttempts) {
    delay(500);
    Serial.print(".");
    attempts++;
    
    // Clignotement rapide de la LED d'état pendant la connexion
    digitalWrite(STATUS_LED_PIN, !digitalRead(STATUS_LED_PIN));
  }
  
  if (WiFi.status() == WL_CONNECTED) {
    Serial.println();
    Serial.println("WiFi connecté !");
    Serial.println("Adresse IP: " + WiFi.localIP().toString());
    Serial.println("Force du signal: " + String(WiFi.RSSI()) + " dBm");
    digitalWrite(STATUS_LED_PIN, LOW); // LED d'état éteinte = WiFi OK
  } else {
    Serial.println("\nÉchec de la connexion WiFi !");
    enterConfigMode();
  }
}

void setupMQTT() {
  client.setServer(MQTT_BROKER, MQTT_PORT);
  client.setCallback(callback);
  client.setKeepAlive(60);
  client.setSocketTimeout(30);
  
  Serial.println("=== Configuration MQTT ===");
  Serial.println("Broker: " + String(MQTT_BROKER) + ":" + String(MQTT_PORT));
  Serial.println("Topic CONTROL: " + String(TOPIC_CONTROL));
  Serial.println("Topic STATUS: " + String(TOPIC_STATUS));
  Serial.println("===============================");
  
  // Tentative de connexion initiale
  reconnectMQTT();
}

void callback(char* topic, byte* payload, unsigned int length) {
  // Conversion du payload en string
  String message = "";
  for (unsigned int i = 0; i < length; i++) {
    message += (char)payload[i];
  }
  
  Serial.println("=== MESSAGE MQTT REÇU ===");
  Serial.println("Topic: " + String(topic));
  Serial.println("Message: " + message);
  Serial.println("Longueur: " + String(length));
  Serial.println("========================");
  
  // Vérification si c'est le bon topic
  if (String(topic) != String(TOPIC_CONTROL)) {
    Serial.println("⚠️  ATTENTION: Topic reçu différent du topic attendu !");
    Serial.println("Attendu: " + String(TOPIC_CONTROL));
    Serial.println("Reçu: " + String(topic));
    return;
  }
  
  // Reset du watchdog à la réception d'un message
  esp_task_wdt_reset();
  
  // Traitement des commandes
  message.toUpperCase(); // Insensible à la casse
  
  if (message == "ON") {
    setLedMode(LED_ON);
    Serial.println("→ LED allumée");
  }
  else if (message == "OFF") {
    setLedMode(LED_OFF);
    Serial.println("→ LED éteinte");
  }
  else if (message.startsWith("BLINK")) {
    // Format: BLINK ou BLINK:count:interval
    int count = 5;
    int interval = 200;
    
    int firstColon = message.indexOf(':');
    if (firstColon != -1) {
      int secondColon = message.indexOf(':', firstColon + 1);
      count = message.substring(firstColon + 1, 
                               secondColon != -1 ? secondColon : message.length()).toInt();
      if (secondColon != -1) {
        interval = message.substring(secondColon + 1).toInt();
      }
    }
    
    setLedMode(LED_BLINK, count, interval);
    Serial.println("→ LED clignote (" + String(count) + "x, " + String(interval) + "ms)");
  }
  else if (message == "FADE") {
    setLedMode(LED_FADE);
    Serial.println("→ LED en mode fade");
  }
  else if (message == "PULSE") {
    setLedMode(LED_PULSE);
    Serial.println("→ LED en mode pulse");
  }
  else if (message == "STATUS") {
    sendStatus();
    Serial.println("→ Statut envoyé");
  }
  else if (message == "INFO") {
    sendDeviceInfo();
    Serial.println("→ Informations envoyées");
  }
  else if (message == "RESET") {
    Serial.println("→ Redémarrage demandé...");
    delay(1000);
    ESP.restart();
  }
  else {
    Serial.println("→ Commande inconnue: " + message);
    // Envoyer la liste des commandes disponibles
    client.publish(TOPIC_STATUS, "ERREUR: Commande inconnue. Disponibles: ON, OFF, BLINK, FADE, PULSE, STATUS, INFO, RESET");
  }
}

void setLedMode(LedMode mode, int param1, int param2) {
  state.currentMode = mode;
  
  switch (mode) {
    case LED_OFF:
      digitalWrite(LED_PIN, LOW);
      state.ledPhysicalState = false;
      break;
      
    case LED_ON:
      digitalWrite(LED_PIN, HIGH);
      state.ledPhysicalState = true;
      break;
      
    case LED_BLINK:
      state.blinkStartTime = millis();
      state.blinkCount = 0;
      state.maxBlinkCount = param1 > 0 ? param1 : 5;
      state.blinkInterval = param2 > 0 ? param2 : 200;
      state.blinkState = false;
      break;
      
    case LED_FADE:
      state.fadeValue = 0;
      state.fadeDirection = 1;
      break;
      
    case LED_PULSE:
      state.fadeValue = 0;
      state.fadeDirection = 1;
      break;
  }
  
  // Envoi immédiat du nouveau statut
  sendStatus();
}

void handleLedControl() {
  unsigned long currentTime = millis();
  
  switch (state.currentMode) {
    case LED_BLINK:
      if (currentTime - state.blinkStartTime >= state.blinkInterval) {
        if (state.blinkCount < state.maxBlinkCount) {
          state.blinkState = !state.blinkState;
          digitalWrite(LED_PIN, state.blinkState);
          state.ledPhysicalState = state.blinkState;
          
          if (state.blinkState) {
            state.blinkCount++;
          }
          state.blinkStartTime = currentTime;
        } else {
          // Fin du clignotement, retour à OFF
          setLedMode(LED_OFF);
        }
      }
      break;
      
    case LED_FADE:
      if (currentTime % 10 == 0) { // Fade lent
        analogWrite(LED_PIN, state.fadeValue);
        state.fadeValue += state.fadeDirection * 2;
        
        if (state.fadeValue >= 255) {
          state.fadeValue = 255;
          state.fadeDirection = -1;
        } else if (state.fadeValue <= 0) {
          state.fadeValue = 0;
          state.fadeDirection = 1;
        }
        
        state.ledPhysicalState = (state.fadeValue > 0);
      }
      break;
      
    case LED_PULSE:
      if (currentTime % 5 == 0) { // Pulse rapide
        analogWrite(LED_PIN, state.fadeValue);
        state.fadeValue += state.fadeDirection * 5;
        
        if (state.fadeValue >= 255) {
          state.fadeValue = 255;
          state.fadeDirection = -1;
        } else if (state.fadeValue <= 0) {
          state.fadeValue = 0;
          state.fadeDirection = 1;
        }
        
        state.ledPhysicalState = (state.fadeValue > 0);
      }
      break;
      
    default:
      // LED_ON et LED_OFF sont gérés dans setLedMode
      break;
  }
}

void reconnectMQTT() {
  if (WiFi.status() != WL_CONNECTED) {
    handleWiFiReconnection();
    return;
  }
  
  unsigned long now = millis();
  if (now - state.lastReconnectAttempt < RECONNECT_INTERVAL) {
    return; // Pas encore temps de réessayer
  }
  
  state.lastReconnectAttempt = now;
  
  if (state.reconnectAttempts >= MAX_RECONNECT_ATTEMPTS) {
    Serial.println("Trop de tentatives de reconnexion. Redémarrage...");
    delay(1000);
    ESP.restart();
  }
  
  Serial.print("Tentative de connexion MQTT... ");
  
  // Génération d'un ID client unique
  String clientId = "ESP32Client-" + String(WiFi.macAddress());
  clientId.replace(":", "");
  
  // Connexion avec testament (Last Will)
  if (client.connect(clientId.c_str(), NULL, NULL, TOPIC_STATUS, 1, true, "OFFLINE")) {
    Serial.println("Connecté !");
    
    // Abonnement aux topics
    client.subscribe(TOPIC_CONTROL);
    Serial.println("Abonné au topic: " + String(TOPIC_CONTROL));
    
    // Envoi du statut de connexion
    client.publish(TOPIC_STATUS, "ONLINE", true);
    sendDeviceInfo();
    
    // Reset des compteurs
    state.reconnectAttempts = 0;
    
  } else {
    state.reconnectAttempts++;
    Serial.println("Échec, rc=" + String(client.state()));
    Serial.println("Nouvelle tentative dans " + String(RECONNECT_INTERVAL/1000) + "s (" + 
                   String(state.reconnectAttempts) + "/" + String(MAX_RECONNECT_ATTEMPTS) + ")");
  }
}

void handleWiFiReconnection() {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("Reconnexion WiFi...");
    WiFi.disconnect();
    WiFi.begin(WIFI_SSID, WIFI_PASS);
    
    int attempts = 0;
    while (WiFi.status() != WL_CONNECTED && attempts < 10) {
      delay(500);
      Serial.print(".");
      attempts++;
    }
    
    if (WiFi.status() == WL_CONNECTED) {
      Serial.println("\nWiFi reconnecté !");
      state.reconnectAttempts = 0; // Reset MQTT attempts aussi
    } else {
      Serial.println("\nÉchec reconnexion WiFi");
    }
  }
}

void sendStatus() {
  if (!client.connected()) return;
  
  // Création d'un JSON avec toutes les informations
  StaticJsonDocument<200> doc;
  doc["mode"] = getModeString(state.currentMode);
  doc["led_state"] = state.ledPhysicalState;
  doc["uptime"] = millis() / 1000;
  doc["free_heap"] = ESP.getFreeHeap();
  doc["wifi_rssi"] = WiFi.RSSI();
  
  String jsonString;
  serializeJson(doc, jsonString);
  
  client.publish(TOPIC_STATUS, jsonString.c_str());
  state.lastStatusSend = millis();
}

void sendHeartbeat() {
  if (!client.connected()) return;
  
  StaticJsonDocument<100> doc;
  doc["timestamp"] = millis();
  doc["heap"] = ESP.getFreeHeap();
  doc["rssi"] = WiFi.RSSI();
  
  String jsonString;
  serializeJson(doc, jsonString);
  
  client.publish(TOPIC_HEARTBEAT, jsonString.c_str());
  state.lastHeartbeat = millis();
}

void sendDeviceInfo() {
  if (!client.connected()) return;
  
  StaticJsonDocument<300> doc;
  doc["device_id"] = WiFi.macAddress();
  doc["firmware_version"] = "2.0";
  doc["chip_model"] = ESP.getChipModel();
  doc["chip_revision"] = ESP.getChipRevision();
  doc["cpu_freq"] = ESP.getCpuFreqMHz();
  doc["flash_size"] = ESP.getFlashChipSize();
  doc["free_heap"] = ESP.getFreeHeap();
  doc["ip_address"] = WiFi.localIP().toString();
  doc["mac_address"] = WiFi.macAddress();
  doc["wifi_ssid"] = WiFi.SSID();
  doc["wifi_rssi"] = WiFi.RSSI();
  
  String jsonString;
  serializeJson(doc, jsonString);
  
  client.publish(TOPIC_INFO, jsonString.c_str(), true); // Retained message
}

void handleButton() {
  bool currentButtonState = digitalRead(BUTTON_PIN) == LOW;
  
  if (currentButtonState && !state.buttonPressed) {
    // Début de l'appui
    state.buttonPressed = true;
    state.buttonPressTime = millis();
  }
  else if (!currentButtonState && state.buttonPressed) {
    // Fin de l'appui
    state.buttonPressed = false;
    unsigned long pressDuration = millis() - state.buttonPressTime;
    
    if (pressDuration > LONG_PRESS_TIME) {
      // Appui long: mode configuration
      Serial.println("Appui long détecté - Mode configuration");
      enterConfigMode();
    } else if (pressDuration > BUTTON_DEBOUNCE) {
      // Appui court: basculer la LED
      Serial.println("Appui court détecté - Basculement LED");
      setLedMode(state.currentMode == LED_OFF ? LED_ON : LED_OFF);
    }
  }
}

void enterConfigMode() {
  Serial.println("Entrée en mode configuration...");
  state.configMode = true;
  
  // Clignotement rapide pour indiquer le mode config
  for (int i = 0; i < 10; i++) {
    digitalWrite(STATUS_LED_PIN, HIGH);
    delay(100);
    digitalWrite(STATUS_LED_PIN, LOW);
    delay(100);
  }
  
  // Ici, vous pourriez ajouter un portail captif pour la configuration
  // Pour l'instant, on fait juste un redémarrage
  Serial.println("Redémarrage en mode normal...");
  delay(2000);
  ESP.restart();
}

void updateStatusLED() {
  // LED de statut désactivée - utilisez les messages série pour le debug
  static unsigned long lastStatusUpdate = 0;
  
  if (millis() - lastStatusUpdate > 5000) { // Log toutes les 5 secondes
    if (WiFi.status() != WL_CONNECTED) {
      Serial.println("État: WiFi déconnecté");
    } else if (!client.connected()) {
      Serial.println("État: MQTT déconnecté");
    } else {
      Serial.println("État: Tout connecté ✓");
    }
    lastStatusUpdate = millis();
  }
  
  // Optionnel : si vous voulez quand même utiliser STATUS_LED_PIN
  /*
  static unsigned long lastStatusLedUpdate = 0;
  static bool statusLedState = false;
  
  if (millis() - lastStatusLedUpdate > 1000) {
    if (WiFi.status() != WL_CONNECTED) {
      statusLedState = !statusLedState; // Clignotement rapide
    } else if (!client.connected()) {
      statusLedState = (millis() / 2000) % 2; // Clignotement lent
    } else {
      statusLedState = false; // Éteinte si tout va bien
    }
    
    digitalWrite(STATUS_LED_PIN, statusLedState);
    lastStatusLedUpdate = millis();
  }
  */
}

String getModeString(LedMode mode) {
  switch (mode) {
    case LED_OFF: return "OFF";
    case LED_ON: return "ON";
    case LED_BLINK: return "BLINK";
    case LED_FADE: return "FADE";
    case LED_PULSE: return "PULSE";
    default: return "UNKNOWN";
  }
}

void loop() {
  // Reset du watchdog
  esp_task_wdt_reset();
  
  // Gestion de la connexion MQTT
  if (!client.connected()) {
    reconnectMQTT();
  } else {
    client.loop();
  }
  
  // Gestion des LEDs
  handleLedControl();
  
  // Gestion du bouton
  handleButton();
  
  // Mise à jour de la LED de statut
  updateStatusLED();
  
  // Envoi périodique du heartbeat
  if (millis() - state.lastHeartbeat > HEARTBEAT_INTERVAL) {
    sendHeartbeat();
  }
  
  // Envoi périodique du statut
  if (millis() - state.lastStatusSend > STATUS_INTERVAL) {
    sendStatus();
  }
  
  // Petite pause pour éviter la surcharge
  delay(10);
}