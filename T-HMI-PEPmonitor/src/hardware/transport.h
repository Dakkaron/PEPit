#ifndef __TRANSPORT_H__
#define __TRANSPORT_H__

#include <Arduino.h>
#ifndef PEPIT_COMPAT
#include <esp_heap_caps.h>
#endif

#define FILE_BUFFER_BLOCK_SIZE 4096

class Transport {
public:
  virtual ~Transport() {}

  virtual bool connected() = 0;
  virtual int available() = 0;
  virtual int read() = 0;
  virtual size_t readBytes(uint8_t* buffer, size_t length) = 0;
  virtual void write(uint8_t byte) = 0;
  virtual void write(const uint8_t* buffer, size_t length) = 0;
  virtual void print(const char* text) = 0;
  virtual void printNumber(long long number) = 0;
  virtual void flush() = 0;
  virtual void setTimeout(uint32_t ms) {}
  virtual uint32_t idleTimeoutMs() { return 0; }

  void printChar(char character) { write((uint8_t)character); }
  // println must emit \r\n: the file manager in scripts/ terminates its ls/cat reads on \r\n sequences
  void println(const char* text) { print(text); printChar('\r'); printChar('\n'); }
  void printlnNumber(long long number) { printNumber(number); printChar('\r'); printChar('\n'); }
  void println() { printChar('\r'); printChar('\n'); }

  String readLine() {
    String line;
    uint32_t lastActivity = millis();
    uint32_t nextYield = millis() + 1;
    while (connected()) {
      if (available() > 0) {
        char readCharacter = (char)read();
        printChar(readCharacter);
        lastActivity = millis();
        if (readCharacter == 0 || readCharacter == 10 || readCharacter == 13) {
          return line;
        }
        line += readCharacter;
      }
      // Without this bound a stalled client freezes the main loop forever
      if (idleTimeoutMs() > 0 && millis() - lastActivity > idleTimeoutMs()) {
        return line;
      }
      if (millis() > nextYield) {
        nextYield = millis() + 1;
        vTaskDelay(1);
      }
    }
    return line;
  }
};

class SerialTransport : public Transport {
public:
  bool connected() override { return true; }
  int available() override { return Serial.available(); }
  int read() override { return Serial.read(); }
  size_t readBytes(uint8_t* buffer, size_t length) override { return Serial.readBytes(buffer, length); }
  void write(uint8_t byte) override { Serial.write(byte); }
  void write(const uint8_t* buffer, size_t length) override { Serial.write(buffer, length); }
  void print(const char* text) override { Serial.print(text); }
  void printNumber(long long number) override { Serial.print(number); }
  void flush() override { Serial.flush(); }
  void setTimeout(uint32_t ms) override { Serial.setTimeout(ms); }
};

extern SerialTransport serialTransport;
extern uint8_t* getBlockBuffer();

#endif /* __TRANSPORT_H__ */
