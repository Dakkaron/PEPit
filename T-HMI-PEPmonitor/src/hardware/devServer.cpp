#include "devServer.h"
#include <WiFi.h>
#include "serialHandler.h"
#include "systemconfig.h"
#include "systemStateHandler.h"
#include "hardware/wifiHandler.h"

#define DEV_SERVER_PORT 8255
#define DEV_SERVER_IDLE_TIMEOUT_MS 30000
#define DEV_SERVER_READ_TIMEOUT_MS 10000

class TcpTransport : public Transport {
public:
  NetworkClient client;

  bool connected() override { return client.connected(); }
  int available() override { return client.available(); }
  int read() override { return client.read(); }
  size_t readBytes(uint8_t* buffer, size_t length) override { return client.readBytes((char*)buffer, length); }
  void write(uint8_t byte) override { client.write(byte); }
  void write(const uint8_t* buffer, size_t length) override { client.write(buffer, length); }
  void print(const char* text) override { client.print(text); }
  void printNumber(long long number) override { client.print(number); }
  void flush() override { client.flush(); }
  void setTimeout(uint32_t ms) override { client.setTimeout(ms); }
  uint32_t idleTimeoutMs() override { return DEV_SERVER_IDLE_TIMEOUT_MS; }
};

static TcpTransport tcpTransport;
static WiFiServer devServer(DEV_SERVER_PORT);
static CommandReader tcpCommandReader;
static bool devServerStarted = false;

void handleDevServer() {
  if (!systemConfig.devServer) {
    return;
  }

  if (!devServerStarted) {
    if (getWifiStatus() != WIFI_CONNECTION_OK) {
      return;
    }
    devServer.begin();
    devServer.setTimeout(DEV_SERVER_READ_TIMEOUT_MS/1000);
    devServer.setNoDelay(true);
    Serial.print("Dev server listening on port ");
    Serial.print(DEV_SERVER_PORT);
    Serial.print(" (");
    Serial.print(getWifiIpAddress());
    Serial.println(")");
    devServerStarted = true;
    return;
  }

  // Blow timing must not be affected: the poll only runs while no game is in progress
  if (getSystemState() == STATE_GAME_RUNNING) {
    return;
  }

  if (tcpTransport.connected()) {
    handleCommands(tcpTransport, tcpCommandReader);
    return;
  }

  if (!devServer.hasClient()) {
    return;
  }

  NetworkClient incoming = devServer.accept();
  if (!incoming.connected()) {
    return;
  }
  if (tcpTransport.connected()) {
    incoming.stop();
    return;
  }

  tcpTransport.client = incoming;
  tcpCommandReader.characterCount = 0;
  for (uint32_t i=0;i<16;i++) {
    tcpCommandReader.buffer[i] = 0;
  }
  Serial.print("Dev client connected: ");
  Serial.println(incoming.remoteIP().toString());
  tcpTransport.setTimeout(DEV_SERVER_READ_TIMEOUT_MS);
}
