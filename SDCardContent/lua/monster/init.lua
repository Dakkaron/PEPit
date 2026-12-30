
function rgb(r, g, b)
  return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
end

MASK = 0x0000

TFT_BLACK  = 0x0000
TFT_BLUE   = 0x001F
COL_TEXT   = rgb(245, 248, 250)
COL_BARFRM = rgb(240, 240, 248)
COL_GREEN  = rgb(0, 255, 0)
COL_YELLOW = rgb(255, 255, 0)
COL_ORANGE = rgb(255, 128, 0)
COL_RED    = rgb(255, 0, 0)

monsterCount = 386
maxMonsterCount = 400
MonsterDataChunks = 5

Monsters = {}
Attacks = {}

RunScript("data/attacks.lua")
for chunk = 1, MonsterDataChunks do
  RunScript("data/monsters" .. chunk .. ".lua")
end

for id, m in pairs(Monsters) do
  m.id = id
  m.attack = Attacks[m.attackId]
end

if next(Monsters) == nil then
  SerialPrintln("monster: data load failed - no monsters loaded")
  error("monster data missing")
end
for id, m in pairs(Monsters) do
  if m.attack == nil then
    SerialPrintln("monster: attack data missing for monster " .. tostring(id))
    error("monster attack data missing")
  end
end

function MonsterById(id)
  return Monsters[id] or Monsters[1]
end

function PickEvolutionTarget(monster)
  if monster.evolves == nil or #monster.evolves == 0 then return 0 end
  return monster.evolves[math.random(#monster.evolves)]
end

Levels = {}
local blob = PrefsGetBytes("levels")
if blob ~= nil then
  for i = 0, maxMonsterCount - 1 do
    Levels[i] = string.byte(blob, i + 1) or 0
  end
else
  for i = 0, maxMonsterCount - 1 do Levels[i] = 0 end
  Levels[1] = 1
end

function SaveLevels()
  local chars = {}
  for i = 0, maxMonsterCount - 1 do chars[i + 1] = string.char(Levels[i] or 0) end
  PrefsSetBytes("levels", table.concat(chars))
end

function SavePlayerMonsterId()
  local id = PlayerMonster.id
  if (Levels[id] or 0) == 0 then
    Levels[id] = 1
    SaveLevels()
  end
  PrefsSetInt("playerMonsterId", id)
end

function CaughtCount()
  local n = 0
  for i = 0, monsterCount - 1 do
    if (Levels[i] or 0) > 0 then n = n + 1 end
  end
  return n
end

math.randomseed(Ms or 1)

function GetRandomMonsterId()
  return math.random(1, monsterCount)
end

function GetRandomCaughtMonster()
  for _ = 1, 5000 do
    local id = math.random(0, monsterCount - 1)
    if (Levels[id] or 0) > 0 then return id end
  end
  return 1
end

function GetSafariMonster(targetRarity)
  targetRarity = math.min(3, math.max(1, targetRarity))
  for _ = 1, 5000 do
    local id = math.random(1, monsterCount)
    local r = Monsters[id] and Monsters[id].rarity or 0
    if r ~= 0 and r <= targetRarity then return id end
  end
  return 1
end

Slots = {}
LoadedFor = {}

function FreeRole(role)
  if Slots[role] ~= nil and Slots[role] >= 0 then FreeSprite(Slots[role]) end
  Slots[role] = nil
end

function LoadRoleSprite(role, loader)
  local h = loader()
  if h == nil or h < 0 then return false end
  FreeRole(role)
  Slots[role] = h
  return true
end

function LoadMonsterAnim(role, monster)
  if LoadedFor[role] == monster.id then return true end
  if LoadRoleSprite(role, function()
    return LoadAnimSprite(monster.path .. "/anim_front.bmp", 64, 64, 0, MASK)
  end) then
    LoadedFor[role] = monster.id
    return true
  end
  return false
end

function LoadMonsterBack(role, monster)
  if LoadedFor[role] == monster.id then return true end
  if LoadRoleSprite(role, function()
    return LoadSprite(monster.path .. "/back.bmp", 0, MASK)
  end) then
    LoadedFor[role] = monster.id
    return true
  end
  return false
end

function LoadAttack(role, attack)
  if attack == nil then return end
  if LoadedFor[role] == attack.id then return end
  if (attack.frames or 0) < 1 or attack.path == nil or attack.path == "" then
    FreeRole(role)
    LoadedFor[role] = attack.id
    return
  end
  local opts = (role == "atkEnemy") and FLIPPED_H or 0
  if LoadRoleSprite(role, function()
    if attack.frames == 1 then
      return LoadSprite(attack.path, opts, MASK)
    end
    return LoadAnimSprite(attack.path, attack.frameW, attack.frameH, opts, MASK)
  end) then
    LoadedFor[role] = attack.id
  end
end

function LoadBushes(set)
  for i = 1, 4 do
    LoadRoleSprite("bush" .. i, function()
      return LoadSprite("gfx/safari/Bush" .. set .. "_" .. i .. ".bmp", 0, MASK)
    end)
  end
end

function ProgressBar(x, y, w, h, percent)
  DrawRect(x, y, w, h, COL_BARFRM)
  local fill = math.floor(w * percent / 100)
  local off = math.abs(100 - percent)
  local col
  if off < 100 then col = COL_GREEN
  elseif off < 25 then col = COL_YELLOW
  elseif off < 45 then col = COL_ORANGE
  else col = COL_RED end
  if fill > 2 then FillRect(x + 1, y + 1, fill - 2, h - 2, col) end
  local label = percent .. "%"
  SetTextSize(1)
  SetTextColor(TFT_BLACK)
  SetCursor(x - 1, y - 12); Print(label)
  SetCursor(x - 1, y - 10); Print(label)
  SetCursor(x + 1, y - 12); Print(label)
  SetCursor(x + 1, y - 10); Print(label)
  SetTextColor(COL_TEXT)
  SetCursor(x, y - 11); Print(label)
end

local savedId = PrefsGetInt("playerMonsterId", 1)
savedId = math.max(1, savedId % (monsterCount + 1))
PlayerMonster = MonsterById(savedId)

EnemyMonster = nil
LastLongInit = -1
LastShortInit = -1
ResLatched = -1
CatchState = "none"
ModeEvolution = false
EvolutionTarget = 0
FailBase = 0
SeenFails = 0
ActiveAnim = nil
CombatAttacks = nil
BushSetLoaded = 1
SafariWinDone = false
SafariJumpLoaded = -1
SelectArmed = false
DexPage = 0
DexCurPage = -1
DexActiveId = PlayerMonster.id
DexWasTouched = false
DexSlots = {}
DexSel = 0
DexNavMoved = false
DexJoyWasPressed = false

LoadRoleSprite("ball", function()
  return LoadSprite("gfx/interface/ball_caught_indicator.bmp", 0, MASK)
end)
LoadRoleSprite("qicon", function()
  return LoadSprite("gfx/question.bmp", 0, MASK)
end)
LoadBushes(1)
