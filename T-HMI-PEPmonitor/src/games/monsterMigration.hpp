#ifndef __MONSTER_MIGRATION_H__
#define __MONSTER_MIGRATION_H__

#include <Arduino.h>

#define MONSTER_TEMPLATE_NAME "monster"
#define MONSTER_SKELETON_DIR "/lua/monster"

// gameconfig.ini (template = lua) is rewritten LAST, and within it the
// template = lua line is written last: every earlier step may fail, and a
// half-migrated game must stay on template = monster (invisible, retryable on
// the next scan) instead of breaking the selection screen. A failed write
// inside the rewrite restores the original config from an in-memory backup.
bool migrateMonsterGame(const String& gamePath, String* errorMessage);

#endif /* __MONSTER_MIGRATION_H__ */