#include <WiFi.h>

// --- Config ---
const char* ssid     = "Wifi ssid";
const char* password = "Wifi password";

// UART2 pins for communicating with STM32
#define STM32_TX 17   // ESP32 TX2 → STM32 RX
#define STM32_RX 16   // ESP32 RX2 ← STM32 TX

HardwareSerial stm32Serial(2); // UART2

void setup() {
  Serial.begin(115200);         // Arduino IDE monitor
  stm32Serial.begin(115200, SERIAL_8N1, STM32_RX, STM32_TX);

  Serial.println("Connecting to WiFi...");
  WiFi.begin(ssid, password);

  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }

  String ip = WiFi.localIP().toString();

  // Print on Arduino IDE terminal
  Serial.println("\n✅ WiFi Connected!");
  Serial.print("ESP32 IP Address: ");
  Serial.println(ip);

  // Send IP to STM32 via UART
  stm32Serial.println("ESP32_IP:" + ip);
  Serial.println("IP sent to STM32 via UART.");
}

void loop() {
  // Optional: resend every 5 seconds
  delay(5000);
  String ip = WiFi.localIP().toString();
  stm32Serial.println("ESP32_IP:" + ip);
}