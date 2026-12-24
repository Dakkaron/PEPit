#ifndef __AUTO_SELECTION_H__
#define __AUTO_SELECTION_H__

#include <Arduino.h>

#define AUTO_STAGE_PROFILE 0
#define AUTO_STAGE_GAME 1

// Arms one menu stage for programmatic selection. `spec` is an entry name
// (case-insensitive) or a 0-based slot index; an empty spec or "-" leaves that
// stage interactive.
void setAutoSelectionTarget(uint32_t stage, String spec);

// Arms both stages from a "<profile> <game>" line, the shape the serial command
// and the control-file command deliver. The game may contain spaces, so the
// profile may only contain them when quoted; "-" or a missing half leaves that
// stage interactive.
void armFromSelectionLine(const char* line);

// Called from a selection page loop with that page's entry names. Returns the
// slot to select, or -1 when the stage is not armed or the spec matches nothing.
// A stage that cannot be resolved is disarmed, so the page stays interactive.
int32_t checkAutoSelection(uint32_t stage, char** names, uint32_t count);

// True when the previous checkAutoSelection on `stage` selected an entry; reading
// clears it (the game selection loop uses this to skip the description screen).
bool consumeAutoSelectionMatch(uint32_t stage);

void resetAutoSelection();

#endif /* __AUTO_SELECTION_H__ */
