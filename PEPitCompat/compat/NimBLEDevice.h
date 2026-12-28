/*
 * PEPitCompat — NimBLE Device Shim (stub, no real Bluetooth on Linux)
 *
 * All BLE operations are no-op stubs returning OK.
 * Defines CONFIG_BT_ENABLED and CONFIG_BLUEDROID_ENABLED so the original code's
 * compile-time check doesn't trigger #error.
 * Covers the surface used by bluetoothHandler.cpp and bleNus.cpp.
 */

#ifndef NIMBLEDEVICE_H
#define NIMBLEDEVICE_H

#include <cstdint>
#include <cstddef>
#include <string>

// Required by bluetoothHandler.cpp compile-time check
#define CONFIG_BT_ENABLED 1
#define CONFIG_BLUEDROID_ENABLED 1

typedef enum {
    READ       = 0x02,
    WRITE      = 0x08,
    WRITE_NR   = 0x04,
    NOTIFY     = 0x10,
    INDICATE   = 0x20
} NIMBLE_PROPERTY;

class NimBLEConnInfo {};

class NimBLEAttValue {
public:
    const uint8_t* data() const { return nullptr; }
    uint16_t size() const { return 0; }
};

class NimBLECharacteristic;
class NimBLEServer;

class NimBLEServerCallbacks {
public:
    virtual void onConnect(NimBLEServer* pServer, NimBLEConnInfo& connInfo) {}
    virtual void onDisconnect(NimBLEServer* pServer, NimBLEConnInfo& connInfo, int reason) {}
    virtual ~NimBLEServerCallbacks() {}
};

class NimBLECharacteristicCallbacks {
public:
    virtual void onWrite(NimBLECharacteristic* pCharacteristic, NimBLEConnInfo& connInfo) {}
    virtual ~NimBLECharacteristicCallbacks() {}
};

class NimBLECharacteristic {
public:
    void setCallbacks(NimBLECharacteristicCallbacks* pCallbacks) {}
    void setValue(const uint8_t* data, size_t size) {}
    bool notify() const { return false; }
    NimBLEAttValue getValue() const { return NimBLEAttValue(); }
};

class NimBLEService {
public:
    NimBLECharacteristic* createCharacteristic(const char* uuid, uint8_t properties) {
        static NimBLECharacteristic chr;
        return &chr;
    }
    bool start() { return true; }
    bool stop() { return true; }
};

class NimBLEServer {
public:
    void setCallbacks(NimBLEServerCallbacks* pCallbacks, bool deleteCallbacks = true) {}
    NimBLEService* createService(const char* uuid) {
        static NimBLEService svc;
        return &svc;
    }
    bool start() { return true; }
    bool stop() { return true; }
};

class NimBLEAdvertising {
public:
    void setName(const char* name) {}
    bool addServiceUUID(const char* serviceUUID) { return true; }
    bool start(uint32_t duration = 0, const void* dirAddr = nullptr) { return true; }
    bool stop() { return true; }
};

class NimBLEDevice {
public:
    static void init(const char* name) {}
    static NimBLEAdvertising* getAdvertising() {
        static NimBLEAdvertising adv;
        return &adv;
    }
    static void setSecurityPasskey(uint32_t passkey) {}
    static NimBLEServer* createServer() {
        static NimBLEServer server;
        return &server;
    }
    static NimBLEServer* getServer() {
        static NimBLEServer server;
        return &server;
    }
    static void deinit(bool reset) {}
};

#endif // NIMBLEDEVICE_H