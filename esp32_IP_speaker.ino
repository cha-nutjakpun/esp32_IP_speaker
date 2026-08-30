#include <Arduino.h>
#include <WiFi.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SH110X.h>
#include <ESP_I2S.h> // เปลี่ยนมาใช้คลาส I2S มาตรฐานใหม่ของ ESP32 Core v3
#include <Preferences.h>
#include <DNSServer.h> 


// 1. Async Web Server
#include <ESPAsyncWebServer.h>  //https://github.com/ESP32Async
#include <ESPAsyncWiFiManager.h> //https://github.com/alanswx/ESPAsyncWiFiManager


// กำหนดขาต่อใช้งาน I2S 
const uint8_t I2S_BCLK_PIN = 26;const uint8_t I2S_WS_PIN = 25;const uint8_t I2S_DATA_PIN = 19;
#define SCREEN_ADDRESS 0x3C
#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
#define OLED_RESET -1 

Adafruit_SH1106G display = Adafruit_SH1106G(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET);
Preferences preferences;
AsyncWebServer server(80);
AsyncWebSocket ws("/ws-audio");
WiFiServer rtspServer(554);// สร้างอ็อบเจกต์ RTSP Server ที่พอร์ต 554
I2SClass i2s; // สร้างอ็อบเจกต์คลาส I2S ตัวใหม่
DNSServer dns;
String ipStr;
volatile bool isUrlChanged = false;
volatile bool shouldRestart = false;
bool shouldSaveConfig = false;
unsigned long lastRetryTime = 0;
const unsigned long retryInterval = 5000; // ลองเชื่อมต่อใหม่ทุก 5 วินาทีแบบ Non-blocking
char stream_url[256] = "HTTP";
String processor(const String& var) {
  if (var == "CURRENT_URL") {
    return String(stream_url);
  }
  return String();
}
void saveConfigCallback() {
  Serial.println("Should save config from WiFiManager");
  shouldSaveConfig = true;
}

void updateDisplay(String header, String body) {
  display.clearDisplay();
  display.setTextSize(1);
  display.setTextColor(SH110X_WHITE);
  display.setCursor(0, 0);
  display.println(header);
  display.drawLine(0, 10, 128, 10, SH110X_WHITE);
  
  display.setCursor(0, 16);
  display.println(body);
  display.setCursor(0, 50);
  display.println(ipStr);
  display.display();
}
// หน้าเว็บ HTML
const char index_html[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html>
<head>
  <meta name='viewport' content='width=device-width, initial-scale=1.0'>
  <title>ESP32 Stream Controller</title>
  <style>
    body { font-family: Arial, sans-serif; text-align: center; margin-top: 50px; background: #f4f4f9; font-size: 12px; }
    .container { display: inline-block; text-align: left; padding: 20px; background: white; border-radius: 8px; box-shadow: 0px 0px 10px rgba(0,0,0,0.1); width: 90%; max-width: 400px; font-size: 12px; }
    input[type=text] { width: 100%; padding: 10px; margin: 10px 0; border: 1px solid #ccc; border-radius: 4px; box-sizing: border-box; }
    input[type=submit] { width: 100%; background-color: #007bff; color: white; padding: 10px; border: none; border-radius: 4px; cursor: pointer; font-size: 16px; }
    input[type=submit]:hover { background-color: #0056b3; }
    .btn-reset { width: 100%; background-color: #dc3545; color: white; padding: 10px; border: none; border-radius: 4px; cursor: pointer; font-size: 14px; margin-top: 15px; }
  </style>
</head>
<body>
  <div class='container'>
    <h2>ESP32 Audio Controller</h2>
    <form action='/update' method='GET'>
      <p><label for='url'>Change Protocal</label></p>
      <p><select id="url" name="url">
        <option value="HTTP">HTTP</option>
        <option value="WEBSOCKET">Web Socket</option>
        <option value="RTP">RTP</option>
    </select></p>
    <p><b>Choose protocol : </b>Http ,Web socket same as Broadcaster</p>
      <p><input type='submit' value='Play New Stream'></p>
    </form>
      <hr style='border: 0; border-top: 1px solid #ccc; margin: 20px 0;'>
    <form action='/reset_wifi' method='GET'>
      <input type='submit' class='btn-reset' value='Reset Wi-Fi Settings' onclick="return confirm('Are you sure you want to clear Wi-Fi settings?');">
    </form>
  </div>
</body>
</html>
)rawliteral";


// ฟังก์ชันสำหรับตั้งค่า I2S ให้รองรับ PCM 16kHz Mono (L16)
void initI2S() {
    // ตั้งค่าขาพินให้กับโครงสร้าง I2S ใหม่
  i2s.setPins(I2S_BCLK_PIN, I2S_WS_PIN, I2S_DATA_PIN);
  
  // สั่งเริ่มต้นระบบเสียง: I2S_MODE_STD, ความถี่ 16000Hz, ขนาด 16-bit, แบบ Mono, สล็อตซ้ายอย่างเดียว
  if (!i2s.begin(I2S_MODE_STD, 16000, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO, I2S_STD_SLOT_LEFT)) {
    Serial.println("Failed to initialize I2S!");
    while (1);
  }
  Serial.println("I2S initialized successfully!");
}

void onWsEvent(AsyncWebSocket *server, AsyncWebSocketClient *client, AwsEventType type, void *arg, uint8_t *data, size_t len) {
    if (type == WS_EVT_DATA) {
        AwsFrameInfo *info = (AwsFrameInfo*)arg;
        
        // ตรวจสอบว่าเป็นข้อมูล Binary (ข้อมูลเสียง)
        if (info->opcode == WS_BINARY) {
            // เขียนข้อมูลเสียงดิบเข้าสู่ I2S Buffer ทันที
            size_t bytes_written = 0;
            i2s.write(data, len); 
            updateDisplay("WS NOW PLAYING:", "Broadcasting...");
        }
    }
}

void setup() {
  Serial.begin(115200);
  delay(1000);

  // 1. จอแสดงผล
  display.begin(SCREEN_ADDRESS);
  display.clearDisplay();
  updateDisplay("STATUS", "Booting up...");

  // 2. โหลด URL เดิมจาก Flash Memory
  preferences.begin("audio-config", false);
  if (preferences.isKey("url")) {
    preferences.getString("url", stream_url, sizeof(stream_url));
  }
  Serial.printf("Loaded URL from Flash: %s\n", stream_url);

  // 3. เริ่มระบบ WiFiManager
  AsyncWiFiManager wm(&server, &dns);
  wm.setSaveConfigCallback(saveConfigCallback);

  AsyncWiFiManagerParameter custom_stream_url("url_key", "Default MP3 Stream URL", stream_url, 256);
  wm.addParameter(&custom_stream_url);

  updateDisplay("WiFi Setup", "Connect Wi-Fi AP:\n'ESP32-Setup'");

  if (!wm.autoConnect("ESP32-Setup")) {
    Serial.println("Failed to connect and hit timeout");
    delay(3000);
    ESP.restart();
  }

  ipStr = WiFi.localIP().toString();
  Serial.println("WiFi Connected. IP: " + ipStr);
  updateDisplay("CONNECTED!", "IP Address:\nhttp://" + ipStr);

  // 4. บันทึกค่า URL กรณีแก้ไขตอนตั้งค่า AP Mode
  if (shouldSaveConfig) {
    strcpy(stream_url, custom_stream_url.getValue());
    preferences.putString("url", stream_url);
    Serial.printf("Saved new setup URL to Flash: %s\n", stream_url);
  }
  preferences.end();

  delay(2000);

  // 5. ตั้งค่า Web Server Routes
  server.on("/", HTTP_GET, [](AsyncWebServerRequest *request){
    request->send_P(200, "text/html", index_html, processor);
  });

  server.on("/update", HTTP_GET, [](AsyncWebServerRequest *request){
    if (request->hasParam("url")) {
      String new_url = request->getParam("url")->value();
      preferences.begin("audio-config", false);
      preferences.putString("url", new_url);
      preferences.getString("url", stream_url, sizeof(stream_url));
      preferences.end();
      shouldRestart = true;
      request->send(200, "text/html", "<h3>URL Updated! Streaming new song...</h3><a href='/'>Go Back</a>");
    } else {
      request->send(400, "text/plain", "Bad Request");
    }
  });

  server.on("/reset_wifi", HTTP_GET, [](AsyncWebServerRequest *request){
    request->send(200, "text/plain", "Clearing Wi-Fi settings and restarting...");
    WiFi.disconnect(true, true);
    shouldRestart = true;
  });
  if(String(stream_url)=="HTTP"){
      // สร้าง Endpoint รับข้อมูล POST / GET ที่แนบ Body แบบ Chunked Stream มา
      AsyncCallbackWebHandler* handler = new AsyncCallbackWebHandler();
      handler->setUri("/http-audio");
      handler->setMethod(HTTP_GET); // เปลี่ยนเป็น HTTP_GET ได้หากฝั่ง Client ยืนยันส่ง Body บน GET

      // 1. จัดการเมื่อเริ่มคุยหรือส่งของเสร็จแล้ว
      handler->onRequest([](AsyncWebServerRequest *request) {
        request->send(200, "text/plain", "Stream finished");
      });

      // 2. รับแผ่นข้อมูล (Chunk Data) ที่ทยอยเข้ามาเรื่อยๆ
      handler->onBody([](AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index, size_t total) {
        size_t bytes_written = 0;
        
        // ยิงข้อมูล PCM ดิบเข้าสู่อินเทอร์เฟซ I2S ทันที
        // ฟังก์ชันนี้จะบล็อกการทำงานสั้นๆ จนกว่าจะเขียนข้อมูลลง DMA Buffer ครบ
        if(i2s.write(data, len))updateDisplay("HTTP NOW PLAYING:", "Broadcasting...");
        //Serial.printf("data to DAC: %s\n", data);

      });
      server.addHandler(handler);
      server.begin();
      Serial.println("HttP Server started.");
  }
  else if(String(stream_url)=="RTP"){
    // 6. ตั้งค่า WebSocket และเริ่ม Server
    ws.onEvent(onWsEvent);
    server.addHandler(&ws);
    server.begin();
    Serial.println("WebSocket Server started.");
  }else{

   // --- เริ่มทำงาน RTSP Server (Port 554) ---
  rtspServer.begin();
  Serial.println("RTSP Audio Server started on port 554");

  }
   // 7. ตั้งค่าพิน I2S (MAX98357A)
   initI2S();
}

void loop() {
  if(shouldRestart) {
    delay(1000);
    ESP.restart();
  }
  if(String(stream_url)=="RTP"){
    // ตรวจสอบการเชื่อมต่อจาก Client ของ RTSP
    WiFiClient rtspClient = rtspServer.available();
    
    if (rtspClient) {
      Serial.println("RTSP Client connected!");
     
      // บัฟเฟอร์สำหรับเก็บข้อมูลเสียงจาก I2S เพื่อส่งต่อเข้า Network
      const int bufferSize = 1024;
      uint8_t audioBuffer[bufferSize];
      size_t bytesRead = 0;

      // ลูปส่งข้อมูลเสียงตราบใดที่ Client ยังต่ออยู่
      while (rtspClient.connected()) {
        // อ่านข้อมูลเสียงดิจิตอลจาก I2S ไมโครโฟน
        //i2s_read(I2S_PORT, &audioBuffer, bufferSize, &bytesRead, portMAX_DELAY);
        
        //if (bytesRead > 0) {
          // ส่งแพ็กเก็ตเสียงดิบออกไปยัง RTSP Client
        //  rtspClient.write(audioBuffer, bytesRead);
        //}
        i2s.write(data, len); 
        updateDisplay("WS NOW PLAYING:", "Broadcasting...");
      }
      rtspClient.stop();
      Serial.println("RTSP Client disconnected");
    }
  }
  if(WiFi.status() == WL_CONNECTED && millis() - lastRetryTime > retryInterval) {
    lastRetryTime = millis();updateDisplay("STREAMING:", "Wait Broadcaster...");
  }
}
