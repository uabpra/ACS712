#include <Arduino.h>

// Konfiguration
const int SENSOR_PIN = 0;          // ADC-pinne på ESP32-C3 (t.ex. GPIO 0 / ADC1_CH0)
const float VCC = 3.3;             // ESP32 logiknivå för ADC-referens (max spänning ADC kan mäta)
const int ADC_RESOLUTION = 4095;   // 12-bitars ADC

// RS-485 Konfiguration (MAX485)
const int RS485_RX_PIN = 4;        // RX Pin (Justera efter shield)
const int RS485_TX_PIN = 5;        // TX Pin (Justera efter shield)
const int RS485_RE_DE_PIN = 6;     // Kontrollpinne för att växla mellan Sänd/Mottag
const long RS485_BAUD = 9600;      // Standard hastighet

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

// Globala variabler för pumpstatus
bool pumpRunning = false;
uint16_t pumpCurrentSpeed = 0;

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
    
    // Initiera RS-485
    pinMode(RS485_RE_DE_PIN, OUTPUT);
    digitalWrite(RS485_RE_DE_PIN, LOW); // Starta i mottagningsläge
    Serial1.begin(RS485_BAUD, SERIAL_8N1, RS485_RX_PIN, RS485_TX_PIN);

    analogReadResolution(12); // Säkerställ 12-bitars upplösning

    OFFSET_VOLTAGE = calibrateOffsetVoltage(); // Kalibrera nollpunkten vid start
    Serial.print("Kalibrerad OFFSET_VOLTAGE: ");
    Serial.print(OFFSET_VOLTAGE, 3);
    Serial.println("V");
}

/**
 * Beräknar Modbus RTU CRC-16 kontrollsumma.
 */
uint16_t calculateCRC(uint8_t *buf, int len) {
    uint16_t crc = 0xFFFF;
    for (int pos = 0; pos < len; pos++) {
        crc ^= (uint16_t)buf[pos];
        for (int i = 8; i != 0; i--) {
            if ((crc & 0x0001) != 0) {
                crc >>= 1;
                crc ^= 0xA001;
            } else {
                crc >>= 1;
            }
        }
    }
    return crc;
}

/**
 * Skickar rådata över RS-485.
 * Används för binära protokoll som Modbus RTU.
 */
void sendRawRS485(uint8_t* data, size_t len) {
    // Växla till sändningsläge (High = Transmit)
    digitalWrite(RS485_RE_DE_PIN, HIGH);
    delay(2); // Låt MAX485 stabiliseras

    Serial1.write(data, len);
    
    Serial1.flush(); // Vänta tills sista byten lämnat UART-bufferten
    digitalWrite(RS485_RE_DE_PIN, LOW); // Tillbaka till mottagningsläge
}

/**
 * Styr AquaSquare iSaver1000+ (Modbus RTU)
 */
void iSaverSetRegister(uint16_t reg, uint16_t value) {
    uint8_t frame[8];
    frame[0] = 0x01;          // Slav-ID (Standard är 1)
    frame[1] = 0x06;          // Modbus funktion: Write Single Register
    frame[2] = reg >> 8;      // Register Adress High
    frame[3] = reg & 0xFF;    // Register Adress Low
    frame[4] = value >> 8;    // Data High
    frame[5] = value & 0xFF;  // Data Low

    uint16_t crc = calculateCRC(frame, 6);
    frame[6] = crc & 0xFF;    // CRC Low
    frame[7] = crc >> 8;      // CRC High

    sendRawRS485(frame, 8);
}

void setPumpPower(bool turnOn) {
    Serial.print("iSaver1000: ");
    Serial.println(turnOn ? "START" : "STOPP");
    // Register 0x0001 styr power: 1 = Run, 0 = Stop
    iSaverSetRegister(0x0001, turnOn ? 1 : 0);
}

void setPumpSpeed(uint16_t rpm) {
    // iSaver1000+ accepterar oftast 1200 - 2900 RPM
    if (rpm < 1200) rpm = 1200;
    if (rpm > 2900) rpm = 2900;
    
    Serial.print("iSaver1000: Sätter hastighet till ");
    Serial.print(rpm);
    Serial.println(" RPM");
    
    // Register 0x0002 styr hastighet
    iSaverSetRegister(0x0002, rpm);
}

/**
 * Läser status och hastighet från iSaver1000+
 */
void updatePumpStatus() {
    uint8_t request[8];
    request[0] = 0x01;       // Slav-ID
    request[1] = 0x03;       // Funktionskod: Read Holding Registers
    request[2] = 0x00;       // Startadress High
    request[3] = 0x01;       // Startadress Low (0x0001)
    request[4] = 0x00;       // Antal register High
    request[5] = 0x02;       // Antal register Low (Läs 2 register: Status + RPM)

    uint16_t crc = calculateCRC(request, 6);
    request[6] = crc & 0xFF;
    request[7] = crc >> 8;

    // Skicka förfrågan
    sendRawRS485(request, 8);

    // Vänta på svar (Timeout efter 100ms)
    unsigned long startTime = millis();
    uint8_t response[12]; // Förväntar oss 9 bytes (1+1+1 + 2*2 + 2)
    int byteIdx = 0;
    Serial1.clear(); // Rensa eventuella gamla data i bufferten innan vi läser

    while (millis() - startTime < 100 && byteIdx < 9) {
        if (Serial1.available()) {
            response[byteIdx++] = Serial1.read();
        }
    }

    // Kontrollera om det är ett Modbus Exception-svar (5 bytes)
    if (byteIdx == 5 && response[0] == 0x01 && (response[1] & 0x80)) { // Slav-ID 0x01 och funktionskod med exception-bit satt
        uint16_t receivedCRC = response[3] | (response[4] << 8);
        uint16_t calculatedCRC = calculateCRC(response, 3); // CRC beräknas över de första 3 byten

        if (receivedCRC == calculatedCRC) {
            uint8_t exceptionCode = response[2];
            Serial.print("[MODBUS FEL] Exception från pump (kod: ");
            Serial.print(exceptionCode, HEX);
            Serial.print("): ");
            switch (exceptionCode) {
                case 0x01: Serial.println("Illegal Function"); break;
                case 0x02: Serial.println("Illegal Data Address"); break;
                case 0x03: Serial.println("Illegal Data Value"); break;
                case 0x04: Serial.println("Slave Device Failure"); break;
                default: Serial.println("Okänt fel"); break;
            }
        } else {
            Serial.println("[MODBUS FEL] CRC-fel i exception-svar!");
        }
        return; // Avsluta funktionen efter att ha hanterat exception
    }

    // Hantera normalt svar (9 bytes)
    if (byteIdx == 9 && response[0] == 0x01 && response[1] == 0x03) { // Slav-ID 0x01 och funktionskod 0x03
        // Validera CRC på svaret
        // Validera CRC på svaret
        uint16_t receivedCRC = response[7] | (response[8] << 8);
        uint16_t calculatedCRC = calculateCRC(response, 7);

        if (receivedCRC == calculatedCRC) {
            // Register 0x0001 (Status) ligger i byte 3-4
            uint16_t status = (response[3] << 8) | response[4];
            // Register 0x0002 (Speed) ligger i byte 5-6
            uint16_t speed = (response[5] << 8) | response[6];

            pumpRunning = (status == 1);
            pumpCurrentSpeed = speed;

            Serial.print("[MODBUS] Status: ");
            Serial.print(pumpRunning ? "KÖR" : "STOPPAD");
            Serial.print(" | Aktuellt RPM: ");
            Serial.println(pumpCurrentSpeed);
        } else {
            Serial.println("[MODBUS] CRC-fel i svar!");
        }
    } else if (byteIdx > 0 && byteIdx != 5) { // Om vi fick *något* men det varken var ett exception eller ett normalt svar
        Serial.println("[MODBUS] Ofullständigt svar från pump.");
    }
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

    // Lyssna på kommandon från Serial Monitor för att testa pumpen
    if (Serial.available()) {
        char c = Serial.read();
        if (c == '1') setPumpPower(true);   // Starta pumpen
        if (c == '0') setPumpPower(false);  // Stoppa pumpen
        if (c == 'h') setPumpSpeed(2900);   // High speed
        if (c == 'm') setPumpSpeed(2000);   // Medium speed
        if (c == 'l') setPumpSpeed(1200);   // Low speed
        if (c == 'r') updatePumpStatus();   // Manuell avläsning
    }

    // Uppdatera status automatiskt var 5:e sekund
    static unsigned long lastUpdate = 0;
    if (millis() - lastUpdate > 5000) {
        updatePumpStatus();
        lastUpdate = millis();
    }

    delay(1000);
}