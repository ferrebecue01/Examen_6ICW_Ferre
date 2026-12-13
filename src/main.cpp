#include <Arduino.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoMqttClient.h>
#include <ArduinoJson.h>

// ============================================================
// 1. INSTELLINGEN — HIER VUL JE JE EIGEN GEGEVENS IN
// ============================================================

// De wifi waarmee de ESP32 verbinding moet maken.
constexpr char WIFI_NAAM[] = "VUL_HIER_JE_WIFI_NAAM_IN";
constexpr char WIFI_PASS[] = "VUL_HIER_JE_WIFI_WACHTWOORD_IN";

// Het IPv4-adres van de Windows-pc waarop Node-RED en Mosquitto draaien.
// Open PowerShell en typ: ipconfig
// Neem het IPv4-adres van je actieve wifi- of ethernetadapter.
// Voorbeeld: "192.168.1.50". Vul hier alleen het adres in.
constexpr char PC_IP[] = "192.168.1.50";

// REST API op je pc.
// Met deze voorbeeldinstellingen wordt de volledige URL:
// http://192.168.1.50:1880/6icw/klimaat
constexpr const char* API_HOST = PC_IP;
constexpr unsigned short API_POORT = 1880;
constexpr char API_PAD[] = "/6icw/klimaat";

// MQTT-broker op je pc.
// 1884 is de poort die we voor dit oefenproject gekozen hebben.
constexpr const char* BROKER_HOST = PC_IP;
constexpr unsigned short BROKER_POORT = 1884;
constexpr char MQTT_USER[] = "ferre";
constexpr char MQTT_PASS[] = "VUL_HIER_JE_BROKER_WACHTWOORD_IN";

// De ESP publiceert op dit topic.
// De 'mqtt in'-node in Node-RED moet op exact hetzelfde topic luisteren.
constexpr char MQTT_TOPIC[] = "6icw/ferre/klimaat/meting";

// Veldnamen die de ESP ontvangt van de REST API.
// Voorbeeldantwoord: {"temperature":22.4,"pressure":101325}
constexpr char API_TEMP[] = "temperature";
constexpr char API_DRUK[] = "pressure";

// Veldnamen die de ESP via MQTT naar Node-RED stuurt.
// Voorbeeldbericht: {"temperatuur_c":22.4,"luchtdruk_hpa":1013.25}
// Als je deze namen wijzigt, wijzig ze dan ook in de Node-RED-function.
constexpr char UIT_TEMP[] = "temperatuur_c";
constexpr char UIT_DRUK[] = "luchtdruk_hpa";

// true  = de API geeft druk in Pa. De ESP deelt door 100.
// false = de API geeft druk al in hPa. De ESP neemt de waarde over.
constexpr bool DRUK_IN_PASCAL = true;

// Alle tijden hieronder staan in milliseconden.
constexpr unsigned long INTERVAL_MS = 5000;          // Elke 5 s een GET.
constexpr unsigned long BROKER_HERPROBEER_MS = 5000; // Opnieuw verbinden.
constexpr unsigned short VERBIND_TIMEOUT_MS = 1500;
constexpr unsigned short LEES_TIMEOUT_MS = 2500;

// Zelfde waarde als monitor_speed in platformio.ini.
constexpr unsigned long BAUDRATE = 115200;


// ============================================================
// 2. VERBINDINGEN EN TIJDSTEMPELS
// ============================================================

// MQTT gebruikt een verbinding die tussen de metingen openblijft.
// De HTTP-aanvraag krijgt verderop een eigen, tijdelijke verbinding.
WiFiClient brokerSocket;
MqttClient mqtt(brokerSocket);

unsigned long laatsteMeting = 0;
unsigned long laatsteBrokerPoging = 0;


// ============================================================
// 3. JSON LEZEN, GEGEVENS VERWERKEN EN VIA MQTT VERSTUREN
// ============================================================

void verwerkEnPubliceer(const String& antwoord) {
    // A. LEZEN
    // Het HTTP-antwoord is tekst. Zet die tekst om naar een JSON-object
    // zodat we de temperatuur en luchtdruk afzonderlijk kunnen opvragen.
    JsonDocument bron;
    auto fout = deserializeJson(bron, antwoord);

    if (fout) {
        Serial.printf("Ongeldige JSON: %s\n", fout.c_str());
        return;
    }

    // B. CONTROLEREN
    // Beide velden moeten bestaan en een getal bevatten.
    // 22.4 is een getal. "22.4" is tekst en wordt hier geweigerd.
    if (!bron[API_TEMP].is<float>() || !bron[API_DRUK].is<float>()) {
        Serial.println("Temperatuur of luchtdruk ontbreekt of is geen getal.");
        return;
    }

    float temperatuurC = bron[API_TEMP].as<float>();
    float drukBron = bron[API_DRUK].as<float>();

    // Een negatieve temperatuur is mogelijk.
    // Voor deze oefening verwachten we een positieve absolute luchtdruk.
    if (!isfinite(temperatuurC) || !isfinite(drukBron) || drukBron <= 0) {
        Serial.println("Ongeldige meetwaarde.");
        return;
    }

    // C. VERWERKEN
    // Voorbeeld: 101325 Pa / 100 = 1013.25 hPa.
    float drukHpa = drukBron;

    if (DRUK_IN_PASCAL) {
        drukHpa = drukBron / 100.0f;
    }

    // D. HET UITGAANDE BERICHT MAKEN
    // Hier bepaal je welke verwerkte waarden naar het dashboard gaan.
    JsonDocument resultaat;
    resultaat[UIT_TEMP] = temperatuurC;
    resultaat[UIT_DRUK] = drukHpa;

    // Maak van het JSON-object weer tekst om via MQTT te versturen.
    String payload;
    serializeJson(resultaat, payload);

    // Zo kun je de verwerking al controleren vóór je naar Node-RED kijkt.
    Serial.print("Verwerkt: ");
    Serial.println(payload);

    // E. PUBLICEREN
    if (!mqtt.connected()) {
        Serial.println("Broker offline. Deze meting is niet gepubliceerd.");
        return;
    }

    mqtt.beginMessage(MQTT_TOPIC); // Kies het topic.
    mqtt.print(payload);           // Schrijf de JSON-tekst in het bericht.

    if (mqtt.endMessage()) {
        Serial.println("MQTT verzonden");
    } else {
        Serial.println("MQTT verzenden mislukt");
    }
}


// ============================================================
// 4. EEN METING OPHALEN BIJ DE REST API
// ============================================================

void haalMetingOp() {
    // Bouw de URL met de instellingen bovenaan.
    String url = String("http://") + API_HOST + ":" + String(API_POORT) + API_PAD;

    WiFiClient apiSocket;
    HTTPClient http;

    http.setConnectTimeout(VERBIND_TIMEOUT_MS);
    http.setTimeout(LEES_TIMEOUT_MS);

    if (!http.begin(apiSocket, url)) {
        Serial.println("Kan HTTP-aanvraag niet voorbereiden.");
        return;
    }

    // Verstuur GET en toon de statuscode in de seriële monitor.
    int status = http.GET();
    Serial.printf("GET %s -> %d\n", url.c_str(), status);

    if (status == 200) {
        String antwoord = http.getString();

        Serial.print("Ruwe API-data: ");
        Serial.println(antwoord);

        verwerkEnPubliceer(antwoord);
    } else {
        Serial.println("Controleer het API-adres, de poort en het pad.");
        Serial.println("Controleer ook of de flow in Node-RED gedeployed is.");
    }

    // Geef de tijdelijke HTTP-verbinding vrij na de aanvraag.
    http.end();
}


// ============================================================
// 5. SETUP — LOOPT EENMAAL BIJ HET OPSTARTEN
// ============================================================

void setup() {
    Serial.begin(BAUDRATE);

    // WIFI_STA laat de ESP verbinden met een bestaand wifi-netwerk.
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.begin(WIFI_NAAM, WIFI_PASS);

    Serial.println("Verbinden met wifi...");

    // Elke ESP krijgt een eigen MQTT-client-ID op basis van zijn MAC-adres.
    mqtt.setId(String("klimaat-") + WiFi.macAddress());

    if (strlen(MQTT_USER) > 0) {
        mqtt.setUsernamePassword(MQTT_USER, MQTT_PASS);
    }

    mqtt.setConnectionTimeout(VERBIND_TIMEOUT_MS);
}


// ============================================================
// 6. LOOP — WORDT VOORTDUREND HERHAALD
// ============================================================

void loop() {
    // static bewaart deze waarde tussen twee uitvoeringen van loop().
    static bool wasOnline = false;

    // Zonder wifi kunnen we geen REST-aanvraag of MQTT-publicatie doen.
    if (WiFi.status() != WL_CONNECTED) {
        if (wasOnline) {
            mqtt.stop();
            Serial.println("Wifi verbroken.");
        }

        wasOnline = false;
        return;
    }

    // Toon het eigen IP van de ESP eenmaal na iedere wifi-verbinding.
    if (!wasOnline) {
        Serial.print("Eigen ESP-IP: ");
        Serial.println(WiFi.localIP());
        wasOnline = true;
    }

    unsigned long nu = millis();

    // Onderhoud de MQTT-verbinding of probeer opnieuw te verbinden.
    if (mqtt.connected()) {
        mqtt.poll();
    } else if (nu - laatsteBrokerPoging >= BROKER_HERPROBEER_MS) {
        laatsteBrokerPoging = nu;

        if (mqtt.connect(BROKER_HOST, BROKER_POORT)) {
            Serial.println("MQTT verbonden");
        } else {
            Serial.printf("Brokerfout: %d\n", mqtt.connectError());
        }
    }

    // Haal op het ingestelde interval een nieuwe meting op.
    // Deze tijdstempel staat los van de herverbinding met de broker.
    // Daardoor kun je REST en JSON ook bij een brokerfout via Serial testen.
    if (nu - laatsteMeting >= INTERVAL_MS) {
        laatsteMeting = nu;
        haalMetingOp();
    }
}