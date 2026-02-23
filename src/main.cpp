#include <Arduino.h>
#include <WiFi.h>
#include <ESPAsyncWebServer.h>
#include <AsyncTCP.h>
#include <ArduinoJson.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include "esp_bt.h" // Necessário para desativar BT se quiser economizar energia

// --- CONFIGURAÇÕES DE REDE E CAMUFLAGEM ---
const char* ssid = "Bulb_SmartHome_LED"; // SSID do Access Point
const char* password_ap = "12345678"; 
const byte DNS_PORT = 53;
IPAddress apIP(192, 168, 4, 1);
DNSServer dnsServer;

// --- CREDENCIAIS DO PAINEL ADMIN ---
const char* admin_user = "admin";
const char* admin_pass = "root123";

// --- GERENCIAMENTO DE MEMÓRIA E CHAT ---
#define MAX_MESSAGES 15  // Buffer de 15 mensagens para estabilidade da RAM
#define MAX_CLIENTS 4    // Limite de hardware para modo AP estável

struct Message {
    String nick;
    String text;
};

Message chatHistory[MAX_MESSAGES];
int head = 0;           // Aponta para a próxima posição livre no buffer
int messageCount = 0;   // Quantidade de mensagens ativas
String nicknames[10];   // Mapeamento ID de socket -> Nickname

AsyncWebServer server(80);
AsyncWebSocket ws("/chat");

// --- INTERFACE WEB (HTML/CSS/JS) ---
const char index_html[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html>
<head>
    <title>Smart Bulb Configuration</title>
    <meta name="viewport" content="width=device-width, initial-scale=1">
    <style>
        body { font-family: 'Courier New', monospace; background: #0a0a0a; color: #00ff41; margin: 0; padding: 15px; }
        #chatbox { height: 60vh; border: 1px solid #00ff41; overflow-y: auto; padding: 10px; background: #000; margin-bottom: 10px; display: flex; flex-direction: column; }
        .msg { margin: 5px 0; border-left: 2px solid #00ff41; padding-left: 8px; font-size: 0.9em; animation: fadeIn 0.2s; }
        @keyframes fadeIn { from { opacity: 0; } to { opacity: 1; } }
        .nick { color: #ff003c; font-weight: bold; }
        .input-area { display: flex; gap: 5px; }
        input { flex-grow: 1; background: #111; border: 1px solid #00ff41; color: #00ff41; padding: 12px; outline: none; font-size: 16px; }
        button { background: #00ff41; color: #000; border: none; padding: 10px 20px; font-weight: bold; cursor: pointer; }
    </style>
</head>
<body>
    <h3>SYSTEM:OFF GRID TALK</h3>
    <div id="chatbox"></div>
    <div class="input-area">
        <input type="text" id="inputMsg" placeholder="Transmitir..." autofocus>
        <button onclick="send()">SEND</button>
    </div>

    <script>
        var gateway = `ws://${window.location.hostname}/chat`;
        var websocket;
        window.addEventListener('load', () => {
            websocket = new WebSocket(gateway);
            websocket.onmessage = (event) => {
                var data = JSON.parse(event.data);
                // Se receber array, é o histórico inicial
                if(Array.isArray(data)) {
                    document.getElementById('chatbox').innerHTML = "";
                    data.forEach(m => addMessage(m.nick, m.text));
                } else { // Mensagem única em tempo real
                    addMessage(data.nick, data.text);
                }
            };
        });

        function addMessage(nick, text) {
            var chat = document.getElementById('chatbox');
            chat.innerHTML += `<div class="msg"><span class="nick">${nick}:</span> ${text}</div>`;
            chat.scrollTop = chat.scrollHeight; // Auto-scroll para o fim
        }

        function send() {
            var input = document.getElementById('inputMsg');
            if(input.value != "") {
                websocket.send(input.value);
                input.value = "";
            }
        }
        // Atalho tecla Enter
        document.getElementById("inputMsg").addEventListener("keyup", function(e) {
            if (e.keyCode === 13) send();
        });
    </script>
</body>
</html>
)rawliteral";

// --- LÓGICA DO WEBSOCKET ---
void onEvent(AsyncWebSocket *server, AsyncWebSocketClient *client, AwsEventType type, void *arg, uint8_t *data, size_t len) {
    if (type == WS_EVT_CONNECT) {
        if (ws.count() > MAX_CLIENTS) {
            client->close(1008, "Full");
        } else {
            // Atribui nick aleatório ao conectar
            nicknames[client->id() % 10] = "Agent_" + String(random(100, 999));
            
            // Serializa o histórico existente para o novo cliente
            StaticJsonDocument<2048> doc;
            JsonArray array = doc.to<JsonArray>();
            for (int i = 0; i < messageCount; i++) {
                int idx = (head - messageCount + i + MAX_MESSAGES) % MAX_MESSAGES;
                JsonObject obj = array.createNestedObject();
                obj["nick"] = chatHistory[idx].nick;
                obj["text"] = chatHistory[idx].text;
            }
            String output;
            serializeJson(doc, output);
            client->text(output);
        }
    } 
    else if (type == WS_EVT_DATA) {
        String msg = "";
        for(size_t i=0; i<len; i++) msg += (char)data[i];

        // BUFFER CIRCULAR: Salva nova mensagem e move o ponteiro (head)
        chatHistory[head].nick = nicknames[client->id() % 10];
        chatHistory[head].text = msg;
        
        int currentIdx = head;
        head = (head + 1) % MAX_MESSAGES;
        if (messageCount < MAX_MESSAGES) messageCount++;

        // Broadcast: Notifica todos os usuários da nova mensagem
        StaticJsonDocument<512> doc;
        doc["nick"] = chatHistory[currentIdx].nick;
        doc["text"] = msg;
        String output;
        serializeJson(doc, output);
        ws.textAll(output);
    }
}

void setup() {
    Serial.begin(115200);

    // 1. CAMUFLAGEM DE HARDWARE (OUI Spoofing)
    // 00:17:88 é registrado para Philips Lighting
    uint8_t newMACAddress[] = {0x00, 0x17, 0x88, 0xDE, 0xAD, 0x01};
    esp_base_mac_addr_set(newMACAddress);

    // 2. CONFIGURAÇÃO DO ACCESS POINT
    WiFi.mode(WIFI_AP);
    WiFi.setHostname("Hue-Smart-Bulb-01"); // Nome na tabela de dispositivos
    WiFi.softAPConfig(apIP, apIP, IPAddress(255, 255, 255, 0));
    WiFi.softAP(ssid, password_ap, 1, 0, MAX_CLIENTS);

    // 3. CAPTIVE PORTAL (DNS redirection)
    dnsServer.start(DNS_PORT, "*", apIP);

    // 4. CAMUFLAGEM mDNS (Anúncio de serviço de lâmpada)
    if (MDNS.begin("philips-hue-setup")) {
        MDNS.addService("http", "tcp", 80);
        MDNS.addServiceTxt("http", "tcp", "vendor", "Philips");
        MDNS.addServiceTxt("http", "tcp", "model", "LCT001");
    }

    // 5. SERVIDOR WEB E WEBSOCKET
    ws.onEvent(onEvent);
    server.addHandler(&ws);

    // Rota Principal com Autenticação "Admin"
    server.on("/", HTTP_GET, [](AsyncWebServerRequest *request){
        if(!request->authenticate(admin_user, admin_pass))
            return request->requestAuthentication();
        request->send_P(200, "text/html", index_html);
    });

    // Captive Portal Catch-All: Redireciona qualquer erro 404 para o IP do chat
    server.onNotFound([](AsyncWebServerRequest *request){
        request->redirect("http://192.168.4.1/");
    });

    server.begin();
    Serial.println("SISTEMA OPERACIONAL. IDENTIDADE: HUE_BULB");
}

void loop() {
    dnsServer.processNextRequest(); // Mantém o portal captivo ativo
    ws.cleanupClients();           // Remove sockets mortos para liberar RAM
}

