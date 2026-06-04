#include <PZEM004Tv30.h>
#include <LiquidCrystal_I2C.h>

PZEM004Tv30 pzem(Serial2, 16, 17);
LiquidCrystal_I2C lcd(0x27, 16, 2);

#define SEUIL_PUISSANCE 2000.0
#define PIN_RELAIS      26

bool relaisOuvert = false;
int pageLCD = 0;

void setup() {
  Serial.begin(115200);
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
}

void loop() {
  float tension   = pzem.voltage();
  float courant   = pzem.current();
  float puissance = pzem.power();
  float energie   = pzem.energy();
  float frequence = pzem.frequency();
  float facteurP  = pzem.pf();

  bool ok = !isnan(tension) && !isnan(courant);

  lcd.clear();
  if (!ok) {
    lcd.setCursor(0, 0);
    lcd.print("PZEM: erreur!");
    lcd.setCursor(0, 1);
    lcd.print("Verifie cables");
  } else {
    switch (pageLCD) {
      case 0:
        lcd.setCursor(0, 0);
        lcd.print("U:");
        lcd.print(tension, 1);
        lcd.print("V");
        lcd.setCursor(0, 1);
        lcd.print("I:");
        lcd.print(courant, 2);
        lcd.print("A");
        break;
      case 1:
        lcd.setCursor(0, 0);
        lcd.print("P:");
        lcd.print(puissance, 1);
        lcd.print("W");
        lcd.setCursor(0, 1);
        lcd.print("E:");
        lcd.print(energie, 3);
        lcd.print("kWh");
        break;
      case 2:
        lcd.setCursor(0, 0);
        lcd.print("F:");
        lcd.print(frequence, 1);
        lcd.print("Hz");
        lcd.setCursor(0, 1);
        lcd.print("PF:");
        lcd.print(facteurP, 2);
        break;
      case 3:
        lcd.setCursor(0, 0);
        lcd.print("Relais:");
        lcd.print(relaisOuvert ? "COUPE" : "OK");
        lcd.setCursor(0, 1);
        lcd.print(relaisOuvert ? "SURCHARGE!" : "Normal");
        break;
    }
    pageLCD = (pageLCD + 1) % 4;
  }

  // Coupure automatique si surcharge
  if (ok && puissance > SEUIL_PUISSANCE && !relaisOuvert) {
    digitalWrite(PIN_RELAIS, HIGH);
    relaisOuvert = true;
    Serial.println("!!! SURCHARGE - Courant COUPE !!!");
  }

  if (ok && puissance < (SEUIL_PUISSANCE - 200) && relaisOuvert) {
    digitalWrite(PIN_RELAIS, LOW);
    relaisOuvert = false;
    Serial.println(">>> Courant RETABLI");
  }

  // Serial Monitor
  Serial.println("========================");
  Serial.print("U: ");  Serial.print(tension);   Serial.println(" V");
  Serial.print("I: ");  Serial.print(courant);   Serial.println(" A");
  Serial.print("P: ");  Serial.print(puissance); Serial.println(" W");
  Serial.print("E: ");  Serial.print(energie);   Serial.println(" kWh");
  Serial.print("F: ");  Serial.print(frequence); Serial.println(" Hz");
  Serial.print("PF: "); Serial.println(facteurP);

  delay(2000);
}