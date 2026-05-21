#include <Arduino.h>

// Konfiguration
const int SENSOR_PIN = 0;          // ADC-pinne på ESP32-C3 (t.ex. GPIO 0 / ADC1_CH0)
const float VCC = 3.3;             // ESP32 logiknivå för ADC-referens (max spänning ADC kan mäta)
const int ADC_RESOLUTION = 4095;   // 12-bitars ADC

// ACS712 Specifikationer (Välj den som matchar din modul)
// Dessa känslighetsvärden är för ACS712:s *råa* utsignal (ofta 5V-baserad).
// Om en spänningsdelare används för att skala ner signalen till 3.3V för ESP32:s ADC,
// måste SENSITIVITY också skalas ner med samma faktor (t.ex. 3.3V / 5.0V).
// Exempel för 20A-modellen (original): 0.100 V/A (100 mV/A)
// Exempel för 20A-modellen (skalad för 3.3V ADC): 0.100 * (3.3 / 5.0) = 0.066 V/A
const float SENSITIVITY = 0.100;   // Justera detta värde baserat på din modul och eventuell spänningsdelare

// OFFSET_VOLTAGE representerar spänningen från ACS712 när strömmen är 0A.
// För en 5V-driven ACS712 är detta normalt 2.5V.
// Om en spänningsdelare används för att skala ner 5V till 3.3V för ESP32:s ADC,
// måste denna offset också skalas ner. T.ex. 2.5V * (3.3V / 5.0V) = 1.65V.
// Denna variabel kalibreras dynamiskt i setup() och bör reflektera den skalade nollpunkten.
float OFFSET_VOLTAGE = 1.65; 

// Funktion för att kalibrera nollpunkten
float calibrateOffsetVoltage() {
    Serial.println("Kalibrerar ACS712 nollpunkt... Se till att ingen ström flyter genom sensorn.");
    // Ge sensorn en kort stund att stabilisera sig efter uppstart innan kalibrering
    delay(100); 
    long sumRaw = 0;
    int calibrationSamples = 100; // Antal prover för kalibrering
    for (int i = 0; i < calibrationSamples; i++) {
        sumRaw += analogRead(SENSOR_PIN);
        delay(5); // Liten fördröjning mellan samplingar för stabilitet
    }
    float averageRaw = (float)sumRaw / calibrationSamples;
    return (averageRaw / (float)ADC_RESOLUTION) * VCC;
}

void setup() {
    Serial.begin(115200);
    analogReadResolution(12); // Säkerställ 12-bitars upplösning
    OFFSET_VOLTAGE = calibrateOffsetVoltage(); // Kalibrera nollpunkten vid start
    Serial.print("Kalibrerad OFFSET_VOLTAGE: ");
    Serial.print(OFFSET_VOLTAGE, 3);
    Serial.println("V");
}

void loop() {
    int rawValue = 0;
    int samples = 20;

    // Medelvärdesbildning för att minska brus
    for (int i = 0; i < samples; i++) {
        rawValue += analogRead(SENSOR_PIN);
        delay(2);
    }
    float averageRaw = (float)rawValue / samples;

    // 1. Konvertera råvärde till spänning
    // Denna spänning är den som ESP32:s ADC mäter, dvs. den skalade signalen om en spänningsdelare används.
    float voltage = (averageRaw / (float)ADC_RESOLUTION) * VCC;

    // 2. Beräkna strömmen baserat på offset och känslighet
    // Formel: I = (V_ut - V_offset) / Känslighet
    // Här är V_ut den spänning som ESP32 mäter, och V_offset är den kalibrerade nollpunkten
    // för den *skalade* signalen. SENSITIVITY måste också vara den *skalade* känsligheten.
    float current = (voltage - OFFSET_VOLTAGE) / SENSITIVITY;

    // Skriv ut resultaten
    Serial.print("ADC Värde: ");
    Serial.print(averageRaw);
    Serial.print(" | Spänning: ");
    Serial.print(voltage, 3);
    Serial.print("V | Ström: ");
    Serial.print(current, 3);
    Serial.println(" A");

    delay(500);
}