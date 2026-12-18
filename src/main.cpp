#include <Arduino.h>
#include <SPI.h>
#include <Ethernet.h>
#include <PubSubClient.h>

// Pin W5500 (Deretan kanan: VIN - EN)
#define W5500_SCK  14
#define W5500_MISO 27
#define W5500_MOSI 13
#define W5500_CS   26
#define W5500_RST  25

// Konfigurasi Jaringan
byte mac[] = { 0xDE, 0xAD, 0xBE, 0xEF, 0xFE, 0xED };
IPAddress fallbackIP(192, 168, 0, 177);
IPAddress gateway(192, 168, 0, 1);
IPAddress subnet(255, 255, 255, 0);

// Konfigurasi MQTT
const IPAddress mqttServer(192, 168, 0, 7);
const uint16_t mqttPort = 1883;
const char* mqttTopic = "esp32/w5500/test";

// Objek Ethernet, WebServer (port 80), dan MQTT

// Tambahkan wrapper ini untuk mengatasi pure virtual Server::begin(uint16_t) di ESP32
class ESP32EthernetServer : public EthernetServer {
public:
  ESP32EthernetServer(uint16_t port) : EthernetServer(port) {}
  void begin(uint16_t port = 0) override {
    EthernetServer::begin();
  }
};

// Ganti baris EthernetServer server(80); menjadi:
ESP32EthernetServer server(80);
EthernetClient ethMqttClient;
PubSubClient mqttClient(ethMqttClient);

unsigned long lastPublishMs = 0;
unsigned long lastReconnectMs = 0;
uint32_t msgCounter = 0;

void resetW5500() {
  pinMode(W5500_RST, OUTPUT);
  digitalWrite(W5500_RST, LOW);
  delay(50);
  digitalWrite(W5500_RST, HIGH);
  delay(200);
}

void handleWebServer() {
  EthernetClient client = server.available();
  if (!client) return;

  bool currentLineIsBlank = true;
  unsigned long timeout = millis() + 2000;

  while (client.connected() && millis() < timeout) {
    if (client.available()) {
      char c = client.read();
      if (c == '\n' && currentLineIsBlank) {
        // Kirim HTTP Response sederhana
        client.println("HTTP/1.1 200 OK");
        client.println("Content-Type: text/html");
        client.println("Connection: close");
        client.println();
        client.println("<!DOCTYPE HTML><html><head><meta charset='utf-8'>");
        client.println("<meta http-equiv='refresh' content='5'>");
        client.println("<title>ESP32 W5500 Test</title></head>");
        client.println("<body style='font-family:sans-serif; padding:20px;'>");
        client.println("<h2>ESP32 + W5500 Web Server</h2>");
        client.print("<p><b>IP ESP32:</b> ");
        client.print(Ethernet.localIP());
        client.println("</p>");
        client.print("<p><b>Status MQTT (192.168.0.2):</b> ");
        client.print(mqttClient.connected() ? "TERHUBUNG" : "TERPUTUS");
        client.println("</p>");
        client.print("<p><b>Pesan MQTT Terkirim:</b> ");
        client.print(msgCounter);
        client.println("</p>");
        client.print("<p><b>Uptime:</b> ");
        client.print(millis() / 1000);
        client.println(" detik</p>");
        client.println("</body></html>");
        break;
      }
      if (c == '\n') {
        currentLineIsBlank = true;
      } else if (c != '\r') {
        currentLineIsBlank = false;
      }
    }
  }
  delay(5);
  client.stop();
}

void handleMqtt() {
  if (!mqttClient.connected()) {
    // Reconnect non-blocking tiap 5 detik agar web server tidak macet
    if (millis() - lastReconnectMs >= 5000) {
      lastReconnectMs = millis();
      Serial.print("[MQTT] Menghubungkan ke 192.168.0.2... ");
      if (mqttClient.connect("esp32-w5500-client")) {
        Serial.println("BERHASIL");
      } else {
        Serial.print("GAGAL, rc=");
        Serial.println(mqttClient.state());
      }
    }
    return;
  }

  mqttClient.loop();

  // Kirim data dummy tiap 5 detik
  if (millis() - lastPublishMs >= 5000) {
    lastPublishMs = millis();
    msgCounter++;

    char payload[96];
    snprintf(payload, sizeof(payload),
             "{\"device\":\"esp32-w5500\",\"count\":%lu,\"uptime\":%lu}",
             (unsigned long)msgCounter, millis() / 1000);

    if (mqttClient.publish(mqttTopic, payload)) {
      Serial.print("[MQTT] Publish -> ");
      Serial.println(payload);
    } else {
      Serial.println("[MQTT] Gagal publish!");
    }
  }
}

void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("\n=== Start ESP32 W5500 ===");

  // 1. Hard reset W5500
  resetW5500();

  // 2. Remap SPI ke deretan kanan & init CS
  SPI.begin(W5500_SCK, W5500_MISO, W5500_MOSI, W5500_CS);
  Ethernet.init(W5500_CS);

  // 3. Mulai Ethernet (DHCP dulu, fallback ke Static IP)
  Serial.println("[ETH] Mencoba DHCP...");
  if (Ethernet.begin(mac) == 0) {
    Serial.println("[ETH] DHCP gagal, cek hardware...");
    if (Ethernet.hardwareStatus() == EthernetNoHardware) {
      Serial.println("[ETH] ERROR: Modul W5500 tidak terdeteksi! Cek kabel SPI & power.");
      while (true) delay(1000);
    }
    Serial.println("[ETH] Menggunakan Static IP fallback.");
    Ethernet.begin(mac, fallbackIP, gateway, gateway, subnet);
  }

  Serial.print("[ETH] IP Address: ");
  Serial.println(Ethernet.localIP());

  // 4. Mulai Web Server & Setup MQTT
  server.begin();
  mqttClient.setServer(mqttServer, mqttPort);
}

void loop() {
  Ethernet.maintain();
  handleWebServer();
  handleMqtt();
}
