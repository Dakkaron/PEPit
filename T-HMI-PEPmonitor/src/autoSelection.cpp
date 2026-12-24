#include "autoSelection.h"
#include <cstdio>
#include <cstring>

namespace {

struct AutoTarget {
  String spec;
  bool armed = false;
  bool numeric = false;
  int32_t slot = -1;
  bool matched = false;
};

AutoTarget targets[2];

const char* stageName(uint32_t stage) {
  return stage == AUTO_STAGE_PROFILE ? "profile" : "game";
}

// A spec of only digits is a slot index, otherwise an entry name.
bool isSlotIndex(const String& spec) {
  if (spec.isEmpty()) return false;
  const char* c = spec.c_str();
  while (*c) {
    if (*c < '0' || *c > '9') return false;
    c++;
  }
  return true;
}

void logStage(uint32_t stage, const char* message) {
  Serial.printf("[autoNav] %s: %s\n", stageName(stage), message);
}

}  // namespace

void armFromSelectionLine(const char* line) {
  char profile[128];
  char game[256];
  profile[0] = game[0] = 0;

  while (*line == ' ' || *line == '\t') line++;

  const char* rest = nullptr;
  if (*line == '"') {
    const char* quoteEnd = strchr(line + 1, '"');
    if (quoteEnd == nullptr) {
      Serial.printf("[autoNav] warning: unterminated quote in selection line: %s\n", line);
    }
    size_t nameLength = quoteEnd != nullptr ? (size_t)(quoteEnd - line - 1) : strlen(line + 1);
    if (nameLength > sizeof(profile) - 1) nameLength = sizeof(profile) - 1;
    memcpy(profile, line + 1, nameLength);
    profile[nameLength] = 0;
    if (quoteEnd != nullptr) rest = quoteEnd + 1;
  } else {
    const char* space = strchr(line, ' ');
    size_t nameLength = space != nullptr ? (size_t)(space - line) : strlen(line);
    if (nameLength > sizeof(profile) - 1) nameLength = sizeof(profile) - 1;
    memcpy(profile, line, nameLength);
    profile[nameLength] = 0;
    if (space != nullptr) rest = space + 1;
  }

  if (rest != nullptr) {
    while (*rest == ' ' || *rest == '\t' || *rest == '\r' || *rest == '\n') rest++;
    snprintf(game, sizeof(game), "%s", rest);
  }

  setAutoSelectionTarget(AUTO_STAGE_PROFILE, String(profile));
  if (game[0] != 0) setAutoSelectionTarget(AUTO_STAGE_GAME, String(game));
}

void setAutoSelectionTarget(uint32_t stage, String spec) {
  spec.trim();
  if (spec.isEmpty() || spec.equals("-")) return;
  AutoTarget& target = targets[stage];
  target.spec = spec;
  target.armed = true;
  target.matched = false;
  target.numeric = isSlotIndex(spec);
  target.slot = target.numeric ? spec.toInt() : -1;
  char message[160];
  snprintf(message, sizeof(message), "target '%s' (%s)", spec.c_str(),
           target.numeric ? "slot index" : "name");
  logStage(stage, message);
}

int32_t checkAutoSelection(uint32_t stage, char** names, uint32_t count) {
  AutoTarget& target = targets[stage];
  if (!target.armed) return -1;
  target.armed = false;

  int32_t index = -1;
  if (target.numeric) {
    if (target.slot >= 0 && (uint32_t)target.slot < count) index = target.slot;
  } else if (names != nullptr) {
    for (uint32_t i = 0; i < count; i++) {
      if (names[i] != nullptr && String(names[i]).equalsIgnoreCase(target.spec)) {
        index = (int32_t)i;
        break;
      }
    }
  }

  char message[160];
  if (index < 0) {
    snprintf(message, sizeof(message), "not resolved (%s, %u entries)",
             target.numeric ? "index out of range" : "name not found", count);
    logStage(stage, message);
    return -1;
  }
  target.matched = true;
  snprintf(message, sizeof(message), "resolved slot %d of %u", index, count);
  logStage(stage, message);
  return index;
}

bool consumeAutoSelectionMatch(uint32_t stage) {
  bool matched = targets[stage].matched;
  targets[stage].matched = false;
  return matched;
}

void resetAutoSelection() {
  for (uint32_t stage = 0; stage < 2; stage++) {
    targets[stage].spec = "";
    targets[stage].armed = false;
    targets[stage].numeric = false;
    targets[stage].slot = -1;
    targets[stage].matched = false;
  }
}
