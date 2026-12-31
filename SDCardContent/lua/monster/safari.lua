
local ms = Ms or 0
local rep = CurrentRepetition or 0
local msLeft = MsLeft or 0

if msLeft < 0 then
  if not SafariWinDone then
    SafariWinDone = true
    PlayerMonster = MonsterById(GetSafariMonster(math.min(3, 1 + math.floor(rep / 100))))
    SavePlayerMonsterId()
    LoadMonsterAnim("playerAnim", PlayerMonster)
  end
  local p = Slots["playerAnim"]
  if p ~= nil and p >= 0 then
    DrawSprite(p, 144, 104, {frame = math.floor(ms / 250) % 2})
  end
  return
end

if rep > SafariJumpLoaded then
  SafariJumpLoaded = SafariJumpLoaded + 50
  LoadBushes(math.min(10, math.max(1, 1 + math.floor(rep / 50))))
end

local shift = CurrentlyJumping and 10 * ((math.floor(ms / 500) % 2)) or 0
local pos = {
  {"bush1", 180, 80},
  {"bush1", 80, 80},
  {"bush2", 120, 101},
  {"bush3", 170, 123},
  {"bush4", 115, 141},
  {"bush4", 100, 141},
  {"bush4", 200, 141},
}
for i = 1, #pos do
  local s = Slots[pos[i][1]]
  if s ~= nil and s >= 0 then
    DrawSprite(s, pos[i][2], pos[i][3] + shift)
  end
end
