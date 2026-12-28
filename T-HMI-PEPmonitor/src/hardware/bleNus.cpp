#include "bleNus.h"

#include <NimBLEDevice.h>

#include <string.h>

#define NUS_SERVICE_UUID "6E400001-B5A3-F393-E0A9-E50E24DCCA9E"
#define NUS_TX_UUID      "6E400002-B5A3-F393-E0A9-E50E24DCCA9E"
#define NUS_RX_UUID      "6E400003-B5A3-F393-E0A9-E50E24DCCA9E"

BleNus bleNus;
static BleNus* s_bleNus = nullptr;

class NusServerCallbacks : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer* pServer, NimBLEConnInfo& connInfo) override {
    if (s_bleNus) s_bleNus->onConnected();
  }
  void onDisconnect(NimBLEServer* pServer, NimBLEConnInfo& connInfo, int reason) override {
    if (s_bleNus) s_bleNus->onDisconnected();
  }
};

class NusRxCallbacks : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pCharacteristic, NimBLEConnInfo& connInfo) override {
    if (!s_bleNus) return;
    NimBLEAttValue value = pCharacteristic->getValue();
    s_bleNus->onRxData(value.data(), value.size());
  }
};

static NusServerCallbacks s_serverCallbacks;
static NusRxCallbacks s_rxCallbacks;

void BleNus::begin(uint32_t) {
  if (m_started) return;
  s_bleNus = this;
  m_server = NimBLEDevice::createServer();
  m_server->setCallbacks(&s_serverCallbacks, false);
  m_service = m_server->createService(NUS_SERVICE_UUID);
  m_tx = m_service->createCharacteristic(NUS_TX_UUID, NIMBLE_PROPERTY::NOTIFY);
  m_rx = m_service->createCharacteristic(NUS_RX_UUID,
      NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  m_rx->setCallbacks(&s_rxCallbacks);
  m_server->start();
  NimBLEAdvertising* pAdv = NimBLEDevice::getAdvertising();
  pAdv->addServiceUUID(NUS_SERVICE_UUID);
  pAdv->start();
  m_head = 0;
  m_tail = 0;
  m_connected = false;
  m_started = true;
}

void BleNus::end() {
  if (!m_started) return;
  m_connected = false;
  m_head = 0;
  m_tail = 0;
  if (NimBLEDevice::getAdvertising()) NimBLEDevice::getAdvertising()->stop();
  m_tx = nullptr;
  m_rx = nullptr;
  m_service = nullptr;
  m_server = nullptr;
  s_bleNus = nullptr;
  m_started = false;
}

bool BleNus::isConnected() const {
  return m_connected;
}

size_t BleNus::print(const char* data) {
  if (!m_connected || !m_tx || !data) return 0;
  size_t len = strlen(data);
  m_tx->setValue(reinterpret_cast<const uint8_t*>(data), len);
  m_tx->notify();
  return len;
}

int BleNus::available() {
  return (int)(m_head - m_tail) & RING_MASK;
}

int BleNus::read() {
  if (m_head == m_tail) return -1;
  uint8_t byte = m_ring[m_tail];
  m_tail = (m_tail + 1) & RING_MASK;
  return byte;
}

void BleNus::onConnected() {
  m_connected = true;
}

void BleNus::onDisconnected() {
  m_connected = false;
  m_head = 0;
  m_tail = 0;
}

void BleNus::onRxData(const uint8_t* data, size_t len) {
  for (size_t i = 0; i < len; i++) {
    uint16_t next = (m_head + 1) & RING_MASK;
    if (next == m_tail) break;
    m_ring[m_head] = data[i];
    m_head = next;
  }
}