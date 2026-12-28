#ifndef BLE_NUS_H
#define BLE_NUS_H

#include <cstddef>
#include <cstdint>

class NimBLEServer;
class NimBLEService;
class NimBLECharacteristic;

class BleNus {
public:
  void begin(uint32_t baud = 115200);
  void end();
  bool isConnected() const;
  size_t print(const char* data);
  int available();
  int read();

  void onConnected();
  void onDisconnected();
  void onRxData(const uint8_t* data, size_t len);

private:
  static const uint16_t RING_SIZE = 512;
  static const uint16_t RING_MASK = RING_SIZE - 1;

  NimBLEServer* m_server = nullptr;
  NimBLEService* m_service = nullptr;
  NimBLECharacteristic* m_tx = nullptr;
  NimBLECharacteristic* m_rx = nullptr;
  volatile bool m_connected = false;
  bool m_started = false;
  uint8_t m_ring[RING_SIZE];
  volatile uint16_t m_head = 0;
  volatile uint16_t m_tail = 0;
};

extern BleNus bleNus;

#endif