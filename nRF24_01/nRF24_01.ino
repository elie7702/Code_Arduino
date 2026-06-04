/*
 * Communication bidirectionnelle entre 2 ESP32 avec nRF24L01
 * Commandes: 'a' = allumer LED, 'e' = éteindre LED
 * 
 * Connexions nRF24L01 vers ESP32:
 * VCC -> 3.3V
 * GND -> GND
 * CE  -> GPIO 4
 * CSN -> GPIO 5
 * SCK -> GPIO 18
 * MOSI-> GPIO 23
 * MISO-> GPIO 19
 */

#include <SPI.h>
#include <RF24.h>

// Configuration des pins
#define CE_PIN 4
#define CSN_PIN 5
#define LED_PIN 2  // LED intégrée ESP32

// Création de l'objet radio
RF24 radio(CE_PIN, CSN_PIN);

// Adresses pour la communication bidirectionnelle
const uint64_t adresse_ecriture = 0xE8E8F0F0E1LL;  // Adresse pour envoyer
const uint64_t adresse_lecture = 0xE8E8F0F0E2LL;   // Adresse pour recevoir

// Variables
char message_recu[32] = "";
char message_envoye[32] = "";
bool etat_led = false;

void setup() {
  Serial.begin(115200);
  Serial.println("=== Test nRF24L01 avec ESP32 ===");
  
  // Configuration de la LED
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);
  
  // Initialisation du module nRF24L01
  if (!radio.begin()) {
    Serial.println("ERREUR: Module nRF24L01 non détecté !");
    while (1); // Arrêt du programme
  }
  
  // Configuration du module
  radio.setPALevel(RF24_PA_LOW);        // Puissance faible pour tests
  radio.setDataRate(RF24_250KBPS);      // Débit de données
  radio.setChannel(76);                 // Canal de communication
  radio.enableAckPayload();             // Accusé de réception
  radio.enableDynamicPayloads();        // Taille de message dynamique
  
  // Configuration des adresses
  radio.openWritingPipe(adresse_ecriture);    // Pour envoyer
  radio.openReadingPipe(1, adresse_lecture);  // Pour recevoir
  
  // Démarrage de l'écoute
  radio.startListening();
  
  Serial.println("Module nRF24L01 initialisé avec succès !");
  Serial.println("Commandes disponibles:");
  Serial.println("  'a' = Allumer la LED de l'autre ESP32");
  Serial.println("  'e' = Éteindre la LED de l'autre ESP32");
  Serial.println("  's' = Afficher le statut du module");
  Serial.println("========================================");
  
  // Affichage des informations de configuration
  radio.printDetails();
}

void loop() {
  // Vérification des messages série
  if (Serial.available()) {
    String commande = Serial.readString();
    commande.trim(); // Supprime les espaces et retours à la ligne
    
    if (commande == "a") {
      envoyerMessage("ALLUMER");
      Serial.println("→ Commande ALLUMER envoyée");
    }
    else if (commande == "e") {
      envoyerMessage("ETEINDRE");
      Serial.println("→ Commande ETEINDRE envoyée");
    }
    else if (commande == "s") {
      afficherStatut();
    }
    else {
      Serial.println("Commande inconnue. Utilisez 'a', 'e' ou 's'");
    }
  }
  
  // Vérification des messages reçus
  if (radio.available()) {
    recevoirMessage();
  }
  
  delay(10); // Petite pause pour éviter la surcharge
}

void envoyerMessage(String msg) {
  // Arrêt de l'écoute pour envoyer
  radio.stopListening();
  
  // Copie du message dans le buffer
  msg.toCharArray(message_envoye, 32);
  
  // Envoi du message
  bool resultat = radio.write(&message_envoye, strlen(message_envoye));
  
  if (resultat) {
    Serial.println("✓ Message envoyé avec succès");
  } else {
    Serial.println("✗ Échec de l'envoi");
  }
  
  // Reprise de l'écoute
  radio.startListening();
}

void recevoirMessage() {
  // Lecture du message
  uint8_t taille = radio.getDynamicPayloadSize();
  radio.read(&message_recu, taille);
  message_recu[taille] = '\0'; // Ajout du caractère de fin
  
  Serial.print("← Message reçu: ");
  Serial.println(message_recu);
  
  // Traitement du message
  String msg = String(message_recu);
  
  if (msg == "ALLUMER") {
    digitalWrite(LED_PIN, HIGH);
    etat_led = true;
    Serial.println("💡 LED allumée");
  }
  else if (msg == "ETEINDRE") {
    digitalWrite(LED_PIN, LOW);
    etat_led = false;
    Serial.println("💡 LED éteinte");
  }
  else {
    Serial.println("Message non reconnu");
  }
}

void afficherStatut() {
  Serial.println("\n=== STATUT DU SYSTÈME ===");
  Serial.print("État LED: ");
  Serial.println(etat_led ? "ALLUMÉE" : "ÉTEINTE");
  
  Serial.print("Canal: ");
  Serial.println(radio.getChannel());
  
  Serial.print("Débit: ");
  if (radio.getDataRate() == RF24_250KBPS) Serial.println("250 kbps");
  else if (radio.getDataRate() == RF24_1MBPS) Serial.println("1 Mbps");
  else Serial.println("2 Mbps");
  
  Serial.print("Puissance: ");
  uint8_t niveau = radio.getPALevel();
  if (niveau == RF24_PA_MIN) Serial.println("MIN (-18dBm)");
  else if (niveau == RF24_PA_LOW) Serial.println("LOW (-12dBm)");
  else if (niveau == RF24_PA_HIGH) Serial.println("HIGH (-6dBm)");
  else Serial.println("MAX (0dBm)");
  
  Serial.print("Adresse d'écriture: 0x");
  Serial.println((unsigned long)adresse_ecriture, HEX);
  Serial.print("Adresse de lecture: 0x");
  Serial.println((unsigned long)adresse_lecture, HEX);
  Serial.println("========================\n");
}