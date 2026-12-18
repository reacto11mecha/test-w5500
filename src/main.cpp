#include <Arduino.h>
#include <SPI.h>
#include <Ethernet.h>
#include <PubSubClient.h>
#include <Preferences.h>

// ================= PIN HARDWARE =================
#define W5500_SCK   14
#define W5500_MISO  27
#define W5500_MOSI  13
#define W5500_CS    26
#define W5500_RST   25
#define BTN_MAINT   0   // Tombol BOOT (Active LOW)

// ================= WRAPPER ESP32 =================
class ESP32EthernetServer : public EthernetServer {
public:
  ESP32EthernetServer(uint16_t port) : EthernetServer(port) {}
  void begin(uint16_t port = 0) override {
    EthernetServer::begin();
  }
};

// ================= STRUKTUR & STATE =================
struct NetConfig {
  bool maintMode;
  bool useDhcp;
  String staticIp;
  String gateway;
  String subnet;
  String mqttIp;
};

enum SystemState {
  STATE_NET_INIT,
  STATE_NORMAL_RUN,
  STATE_MAINT_AUTO,
  STATE_MAINT_MANUAL
};

// ================= VARIABEL GLOBAL =================
byte mac[] = { 0xDE, 0xAD, 0xBE, 0xEF, 0xFE, 0xED };
const IPAddress ZERO_IP(0, 0, 0, 0);
const uint16_t MQTT_PORT     = 1883;
const char* MQTT_TOPIC       = "esp32/w5500/test";
const uint8_t MAX_MQTT_ROUNDS = 3; // Jumlah putaran gagal sebelum MAINT_AUTO

Preferences prefs;
NetConfig cfg;
volatile SystemState currentState = STATE_NET_INIT;

ESP32EthernetServer server(80);
EthernetClient ethMqttClient;
PubSubClient mqttClient(ethMqttClient);

// Daftar target MQTT otomatis: [0] Gateway, [1] Manual (unik & valid)
IPAddress gatewayIpCfg;
IPAddress manualMqttIpCfg;
IPAddress mqttTargets[2];
uint8_t mqttTargetCount = 0;
uint8_t mqttTargetIdx   = 0;
uint8_t failedInRound   = 0;
uint8_t mqttFailRounds  = 0;
IPAddress activeMqttIp;

bool webServerStarted = false;
uint32_t msgCounter   = 0;

// ================= HELPER NVS =================
void loadConfig() {
  prefs.begin("netcfg", true);
  cfg.maintMode = prefs.getBool("maint", false);
  cfg.useDhcp   = prefs.getBool("dhcp", true);
  cfg.staticIp  = prefs.getString("ip", "192.168.0.177");
  cfg.gateway   = prefs.getString("gw", "192.168.0.1");
  cfg.subnet    = prefs.getString("sn", "255.255.255.0");
  cfg.mqttIp    = prefs.getString("mqtt", "192.168.0.2");
  prefs.end();
}

void saveConfig() {
  prefs.begin("netcfg", false);
  prefs.putBool("maint", cfg.maintMode);
  prefs.putBool("dhcp", cfg.useDhcp);
  prefs.putString("ip", cfg.staticIp);
  prefs.putString("gw", cfg.gateway);
  prefs.putString("sn", cfg.subnet);
  prefs.putString("mqtt", cfg.mqttIp);
  prefs.end();
}

const char* getStateName(SystemState s) {
  switch (s) {
    case STATE_NET_INIT:     return "NET_INIT";
    case STATE_NORMAL_RUN:   return "NORMAL_RUN";
    case STATE_MAINT_AUTO:   return "MAINT_AUTO";
    case STATE_MAINT_MANUAL: return "MAINT_MANUAL";
    default:                 return "UNKNOWN";
  }
}

void setState(SystemState newState) {
  if (currentState == newState) return;
  currentState = newState;
  Serial.printf("[STATE] -> %s\n", getStateName(currentState));

  if ((currentState == STATE_MAINT_AUTO || currentState == STATE_MAINT_MANUAL) && !webServerStarted) {
    server.begin();
    webServerStarted = true;
    Serial.print("[WEB] Web Maintenance AKTIF di http://");
    Serial.println(Ethernet.localIP());
  }
}

// ================= HELPER TARGET MQTT =================
void buildMqttTargets() {
  mqttTargetCount = 0;
  mqttTargetIdx   = 0;
  failedInRound   = 0;
  mqttFailRounds  = 0;
  activeMqttIp    = ZERO_IP;

  gatewayIpCfg = Ethernet.gatewayIP();
  if (!manualMqttIpCfg.fromString(cfg.mqttIp)) {
    manualMqttIpCfg = ZERO_IP;
  }

  // Prioritas 1: Gateway (otomatis kena saat direct laptop / Shared)
  if (!(gatewayIpCfg == ZERO_IP)) {
    mqttTargets[mqttTargetCount++] = gatewayIpCfg;
  }

  // Prioritas 2: IP Manual NVS (jika valid & berbeda dari Gateway)
  if (!(manualMqttIpCfg == ZERO_IP) && !(manualMqttIpCfg == gatewayIpCfg)) {
    mqttTargets[mqttTargetCount++] = manualMqttIpCfg;
  }

  Serial.printf("[MQTT] Target otomatis (%u):\n", mqttTargetCount);
  for (uint8_t i = 0; i < mqttTargetCount; i++) {
    Serial.printf("  [%u] %s (%s)\n", i + 1, mqttTargets[i].toString().c_str(),
                  (mqttTargets[i] == gatewayIpCfg) ? "Gateway" : "Manual");
  }
}

// ================= INISIALISASI W5500 =================
void resetW5500() {
  pinMode(W5500_RST, OUTPUT);
  digitalWrite(W5500_RST, LOW);
  vTaskDelay(pdMS_TO_TICKS(50));
  digitalWrite(W5500_RST, HIGH);
  vTaskDelay(pdMS_TO_TICKS(300));
}

bool initNetwork() {
  resetW5500();
  Ethernet.init(W5500_CS);

  bool dhcpOk = false;
  if (cfg.useDhcp) {
    Serial.println("[ETH] Mencoba DHCP (timeout 5 detik)...");
    if (Ethernet.begin(mac, 5000, 2000) != 0) {
      dhcpOk = true;
      Serial.println("[ETH] DHCP Berhasil.");
    } else {
      Serial.println("[ETH] DHCP Gagal.");
    }
  }

  if (!dhcpOk) {
    IPAddress ip, gw, sn;
    ip.fromString(cfg.staticIp);
    gw.fromString(cfg.gateway);
    sn.fromString(cfg.subnet);
    Ethernet.begin(mac, ip, gw, gw, sn);
    Serial.println("[ETH] Menggunakan Static IP.");
  }

  if (Ethernet.hardwareStatus() == EthernetNoHardware) {
    Serial.println("[ETH] ERROR: W5500 tidak terdeteksi! Cek kabel SPI.");
    return false;
  }

  vTaskDelay(pdMS_TO_TICKS(500));
  if (Ethernet.linkStatus() == LinkOFF) {
    Serial.println("[ETH] Kabel LAN belum terpasang, menunggu...");
    return false;
  }

  Serial.print("[ETH] IP Address : ");
  Serial.println(Ethernet.localIP());
  Serial.print("[ETH] Gateway    : ");
  Serial.println(Ethernet.gatewayIP());

  buildMqttTargets();
  return true;
}

// ================= WEB SERVER MAINTENANCE =================
String getQueryParam(const String& req, const String& key) {
  int start = req.indexOf(key + "=");
  if (start == -1) return "";
  start += key.length() + 1;
  int end = req.indexOf('&', start);
  int space = req.indexOf(' ', start);
  if (end == -1 || (space != -1 && space < end)) end = space;
  if (end == -1) end = req.length();
  return req.substring(start, end);
}

void handleWebServer() {
  EthernetClient client = server.available();
  if (!client) return;

  String reqLine = "";
  bool isFirstLine = true;
  bool currentLineIsBlank = true;
  unsigned long timeout = millis() + 2000;

  while (client.connected() && millis() < timeout) {
    if (client.available()) {
      char c = client.read();
      if (isFirstLine) {
        if (c == '\n') isFirstLine = false;
        else if (c != '\r') reqLine += c;
      }
      if (c == '\n' && currentLineIsBlank) {
        if (reqLine.startsWith("GET /save?")) {
          cfg.useDhcp   = (getQueryParam(reqLine, "dhcp") == "1");
          cfg.maintMode = (getQueryParam(reqLine, "maint") == "1");

          String vIp   = getQueryParam(reqLine, "ip");
          String vGw   = getQueryParam(reqLine, "gw");
          String vSn   = getQueryParam(reqLine, "sn");
          String vMqtt = getQueryParam(reqLine, "mqtt");

          if (vIp.length() >= 7)   cfg.staticIp = vIp;
          if (vGw.length() >= 7)   cfg.gateway  = vGw;
          if (vSn.length() >= 7)   cfg.subnet   = vSn;
          if (vMqtt.length() >= 7) cfg.mqttIp   = vMqtt;

          saveConfig();

          client.println("HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nConnection: close\r\n");
          client.println("<html><body style='font-family:sans-serif;padding:20px;'>");
          client.println("<h3>Konfigurasi Tersimpan ke NVS!</h3><p>ESP32 sedang reboot...</p>");
          client.println("</body></html>");
          vTaskDelay(pdMS_TO_TICKS(100));
          client.stop();
          vTaskDelay(pdMS_TO_TICKS(300));
          ESP.restart();
          return;
        }

        const String activeStr = (activeMqttIp == ZERO_IP)
                                   ? String("Belum terhubung")
                                   : activeMqttIp.toString();

        client.println("HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nConnection: close\r\n");
        client.println("<!DOCTYPE HTML><html><head><meta charset='utf-8'>");
        client.println("<meta name='viewport' content='width=device-width,initial-scale=1'>");
        client.println("<title>ESP32 Maintenance</title>");
        client.println("<style>body{font-family:sans-serif;max-width:420px;margin:20px auto;padding:0 15px;}");
        client.println("label{display:block;margin-top:10px;font-weight:bold;}");
        client.println("input[type=text]{width:100%;padding:6px;box-sizing:border-box;}");
        client.println("button{margin-top:16px;padding:10px 16px;width:100%;cursor:pointer;}</style></head><body>");

        client.println("<h2>ESP32 W5500 Maintenance</h2>");
        client.printf("<p><b>State:</b> %s<br><b>IP Aktif:</b> %s<br>"
                      "<b>Target 1 (Gateway):</b> %s<br>"
                      "<b>Target 2 (Manual):</b> %s<br>"
                      "<b>MQTT Terakhir OK:</b> %s</p><hr>",
                      getStateName(currentState),
                      Ethernet.localIP().toString().c_str(),
                      gatewayIpCfg.toString().c_str(),
                      manualMqttIpCfg.toString().c_str(),
                      activeStr.c_str());

        client.println("<form action='/save' method='GET'>");
        client.printf("<label><input type='checkbox' name='dhcp' value='1' %s> Gunakan DHCP (Fallback Static)</label>",
                      cfg.useDhcp ? "checked" : "");
        client.printf("<label>Static IP:</label><input type='text' name='ip' value='%s'>", cfg.staticIp.c_str());
        client.printf("<label>Gateway:</label><input type='text' name='gw' value='%s'>", cfg.gateway.c_str());
        client.printf("<label>Subnet:</label><input type='text' name='sn' value='%s'>", cfg.subnet.c_str());
        client.printf("<label>MQTT Broker IP (Fallback Manual):</label><input type='text' name='mqtt' value='%s'>", cfg.mqttIp.c_str());
        client.printf("<label><input type='checkbox' name='maint' value='1' %s> Tetap di Maintenance Mode saat Boot</label>",
                      cfg.maintMode ? "checked" : "");
        client.println("<button type='submit'>Simpan & Reboot</button></form>");
        client.println("</body></html>");
        break;
      }
      if (c == '\n') currentLineIsBlank = true;
      else if (c != '\r') currentLineIsBlank = false;
    }
  }
  vTaskDelay(pdMS_TO_TICKS(5));
  client.stop();
}

// ================= TASK 1: TOMBOL FISIK (CORE 0) =================
void taskButton(void* pvParameters) {
  pinMode(BTN_MAINT, INPUT_PULLUP);
  uint32_t holdMs = 0;

  for (;;) {
    if (digitalRead(BTN_MAINT) == LOW) {
      holdMs += 50;
      if (holdMs >= 3000) {
        cfg.maintMode = !cfg.maintMode;
        saveConfig();
        Serial.printf("\n[BTN] Toggle Maintenance Mode -> %s. Rebooting...\n",
                      cfg.maintMode ? "ON" : "OFF");
        vTaskDelay(pdMS_TO_TICKS(300));
        ESP.restart();
      }
    } else {
      holdMs = 0;
    }
    vTaskDelay(pdMS_TO_TICKS(50));
  }
}

// ================= TASK 2: JARINGAN & STATE MACHINE (CORE 1) =================
void taskNetwork(void* pvParameters) {
  SPI.begin(W5500_SCK, W5500_MISO, W5500_MOSI, W5500_CS);

  // Percepat timeout agar pindah dari gateway mati ke IP manual tidak lama menggantung
  ethMqttClient.setConnectionTimeout(1500);
  mqttClient.setSocketTimeout(2);

  unsigned long lastMqttTryMs   = 0;
  unsigned long lastPublishMs   = 0;
  unsigned long lastLinkCheckMs = 0;

  for (;;) {
    // 1. Cek kabel LAN tiap 2 detik
    if (currentState != STATE_NET_INIT && (millis() - lastLinkCheckMs >= 2000)) {
      lastLinkCheckMs = millis();
      if (Ethernet.linkStatus() == LinkOFF) {
        Serial.println("[ETH] Kabel LAN terputus!");
        mqttClient.disconnect();
        setState(STATE_NET_INIT);
      }
    }

    // 2. State Machine
    switch (currentState) {
      case STATE_NET_INIT:
        if (initNetwork()) {
          lastMqttTryMs = 0;
          setState(cfg.maintMode ? STATE_MAINT_MANUAL : STATE_NORMAL_RUN);
        } else {
          vTaskDelay(pdMS_TO_TICKS(2000));
        }
        break;

      case STATE_NORMAL_RUN:
      case STATE_MAINT_AUTO: {
        Ethernet.maintain();

        if (currentState == STATE_MAINT_AUTO) {
          handleWebServer();
        }

        if (mqttTargetCount == 0) {
          if (currentState == STATE_NORMAL_RUN) {
            Serial.println("[MQTT] Tidak ada target IP valid -> Aktifkan Web Maintenance.");
            setState(STATE_MAINT_AUTO);
          }
          break;
        }

        if (!mqttClient.connected()) {
          unsigned long retryInterval = (currentState == STATE_MAINT_AUTO) ? 5000 : 2000;
          if (lastMqttTryMs == 0 || (millis() - lastMqttTryMs >= retryInterval)) {
            lastMqttTryMs = millis();
            IPAddress targetIp = mqttTargets[mqttTargetIdx];
            mqttClient.setServer(targetIp, MQTT_PORT);

            Serial.printf("[MQTT] Menghubungkan ke %s (%s)... ",
                          targetIp.toString().c_str(),
                          (targetIp == gatewayIpCfg) ? "Gateway" : "Manual");

            if (mqttClient.connect("esp32-w5500-client")) {
              Serial.println("BERHASIL");
              activeMqttIp   = targetIp;
              failedInRound  = 0;
              mqttFailRounds = 0;
              if (currentState == STATE_MAINT_AUTO) {
                setState(STATE_NORMAL_RUN);
              }
            } else {
              Serial.printf("GAGAL (rc=%d)\n", mqttClient.state());
              failedInRound++;
              if (failedInRound >= mqttTargetCount) {
                failedInRound = 0;
                mqttFailRounds++;
              }
              mqttTargetIdx = (mqttTargetIdx + 1) % mqttTargetCount;

              if (currentState == STATE_NORMAL_RUN && mqttFailRounds >= MAX_MQTT_ROUNDS) {
                Serial.printf("[MQTT] Semua target gagal %u putaran -> Web Maintenance otomatis.\n",
                              MAX_MQTT_ROUNDS);
                setState(STATE_MAINT_AUTO);
              }
            }
          }
        } else {
          mqttClient.loop();
          if (millis() - lastPublishMs >= 5000) {
            lastPublishMs = millis();
            msgCounter++;
            char payload[96];
            snprintf(payload, sizeof(payload),
                     "{\"device\":\"esp32-w5500\",\"count\":%lu,\"uptime\":%lu}",
                     (unsigned long)msgCounter, millis() / 1000);
            if (mqttClient.publish(MQTT_TOPIC, payload)) {
              Serial.printf("[MQTT] Publish (%s) -> %s\n",
                            activeMqttIp.toString().c_str(), payload);
            }
          }
        }
        break;
      }

      case STATE_MAINT_MANUAL:
        Ethernet.maintain();
        handleWebServer();
        break;
    }

    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

// ================= SETUP & LOOP =================
void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("\n=== ESP32 W5500 (FreeRTOS Dual-Target) ===");

  loadConfig();
  Serial.printf("[NVS] maint=%d, dhcp=%d, ip=%s, mqtt=%s\n",
                cfg.maintMode, cfg.useDhcp,
                cfg.staticIp.c_str(), cfg.mqttIp.c_str());

  xTaskCreatePinnedToCore(taskButton,  "ButtonTask",  3072, NULL, 1, NULL, 0);
  xTaskCreatePinnedToCore(taskNetwork, "NetworkTask", 6144, NULL, 2, NULL, 1);
}

void loop() {
  vTaskDelay(pdMS_TO_TICKS(1000));
}
