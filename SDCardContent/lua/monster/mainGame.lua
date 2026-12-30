
local ATTACK_FNS = {
  confusion = true, ember = true, throwFastAnim = true, scratch = true,
  lightning = true, catch = true, rareCandy = true, ice = true,
}

local t = (Ms or 0) - (BlowEndMs or 0)
local status = LastBlowStatus or 0
local rep = CurrentRepetition or 0
local total = Repetitions or 1
local cum = CumulatedTaskNumber or 0

local function fnOf(attack)
  if attack ~= nil and attack.fn ~= nil and ATTACK_FNS[attack.fn] then return attack.fn end
  return nil
end

local function slotReady(role)
  local s = Slots[role]
  return (s ~= nil and s >= 0) and s or nil
end

local function DrawConfusionStars(targetIsEnemy, t)
  local cx = targetIsEnemy and 232 or 82
  local cy = targetIsEnemy and 82 or 120
  local spin = math.floor(t / 125) % 24
  for k = 0, 2 do
    local a = ((spin + k * 8) / 24) * 2 * math.pi
    local x = cx + math.floor(20 * math.cos(a))
    local y = cy + math.floor(10 * math.sin(a))
    FillCircle(x - 3, y - 3, 4, (k % 2 == 0) and COL_YELLOW or COL_ORANGE)
  end
  DrawCircle(cx - 16, cy - 16, 24, COL_YELLOW)
end

local COL_PUFF1 = rgb(200, 200, 215)
local COL_PUFF2 = rgb(150, 150, 170)

local function DrawBreakoutCloud(cx, cy, age)
  for k = 0, 5 do
    local a = (k / 6) * 2 * math.pi
    local spread = 4 + age / 12
    local r = 4 + math.floor(age / 45)
    local x = cx + math.floor(spread * math.cos(a))
    local y = cy + math.floor(spread * math.sin(a) * 0.8)
    FillCircle(x, y, r, (k % 2 == 0) and COL_PUFF1 or COL_PUFF2)
  end
  FillCircle(cx, cy, 5 + math.floor(age / 30), COL_PUFF1)
end

local COL_CRUMB1 = rgb(232, 220, 248)
local COL_CRUMB2 = rgb(176, 148, 160)

local COL_ICE1 = rgb(110, 190, 235)
local COL_ICE2 = rgb(45, 85, 175)
local ICE_SP = { {4, 3}, {-4, 3}, {3, -4}, {-3, -4}, {4, -3}, {-4, -3} }
local CRUMB_DX = { -3, 3, -6, 6, -2, 2 }
local CRUMB_DY = { -5, -4, -1, -2, 7, 9 }

local function DrawCrunch(cx, cy, t)
  if t < 900 then return end
  local bites = 0
  if t >= 1000 then bites = 1 end
  if t >= 1200 then bites = 2 end
  if t >= 1400 then bites = 3 end
  local closStart = bites >= 1 and 1000 + (bites - 1) * 200 or 0
  local clos = bites > 0 and t >= closStart and t < closStart + 100
  local r = 7
  for k = 1, bites do
    FillCircle(cx + (k % 2 == 1 and 7 or 17), cy + (k % 2 == 1 and 9 or 14), r, TFT_BLACK)
    r = r - 1
  end
  if t < 1500 then
    if clos then
      FillRect(cx + 2, cy + 8, 20, 2, COL_TEXT)
      FillRect(cx + 2, cy + 14, 20, 2, COL_TEXT)
      for i = 0, 2 do
        FillRect(cx + 5 + i * 6, cy + 10, 3, 2, COL_TEXT)
        FillRect(cx + 8 + i * 6, cy + 12, 3, 2, COL_TEXT)
      end
    else
      FillRect(cx + 2, cy - 4, 20, 2, COL_TEXT)
      FillRect(cx + 2, cy + 26, 20, 2, COL_TEXT)
      for i = 0, 2 do
        FillRect(cx + 5 + i * 6, cy - 2, 3, 2, COL_TEXT)
        FillRect(cx + 8 + i * 6, cy + 24, 3, 2, COL_TEXT)
      end
    end
  end
  if bites > 0 then
    local d = t - (closStart + 40)
    if d >= 0 and d < 240 then
      local u = d / 240
      for j = 1, 6 do
        local x = cx + 12 + math.floor(CRUMB_DX[j] * u * 2)
        local y = cy + 12 + math.floor(CRUMB_DY[j] * u * 2 + 8 * u * u)
        FillRect(x, y, 2, 2, (j % 2 == 0) and COL_CRUMB1 or COL_CRUMB2)
      end
    end
  end
end

local function DrawIceBurst(cx, cy, age)
  for k = 0, 5 do
    local a = (k / 6) * 2 * math.pi
    local L = 4 + math.floor(age / 25)
    for t = 1, L do
      local x = cx + math.floor(math.cos(a) * t)
      local y = cy + math.floor(math.sin(a) * t)
      FillCircle(x, y, 1, (t <= 2) and COL_TEXT or COL_ICE2)
    end
    if age >= 300 then
      for s = -1, 1, 2 do
        local fa = a + s * math.pi / 3
        local bx = cx + math.floor(6 * math.cos(a))
        local by = cy + math.floor(6 * math.sin(a))
        for t = 1, 3 do
          FillCircle(bx + math.floor(math.cos(fa) * t), by + math.floor(math.sin(fa) * t), 1, COL_ICE1)
        end
      end
    end
  end
  FillCircle(cx, cy, 2, COL_TEXT)
  if age > 200 then DrawCircle(cx, cy, 7 + math.floor(age / 45), COL_ICE1) end
  if age > 150 then
    local sp = math.floor(age / 100) % 6
    for k = 1, 6 do
      if k ~= sp then
        FillRect(cx + ICE_SP[k][1] * 2, cy + ICE_SP[k][2] * 2, 2, 2, COL_TEXT)
      end
    end
  end
end

local function DrawCombat(list, isCatch, drawPlayerBar)
  local n = #list
  if n == 0 then return end
  local drawAtk = list[(rep % n) + 1]
  local logicAtk = list[((rep + (status == 2 and 1 or 0)) % n) + 1]
  local drawFn = fnOf(drawAtk)
  local logicFn = fnOf(logicAtk)
  local playerAttacking = (rep % 2) == 0
  local animActive = drawFn ~= nil and (BlowEndMs or 0) > 0 and t < 2000 and status ~= 4

  local pAlive, pDodge, eAlive, eDodge = false, false, false, false
  if (BlowEndMs or 0) > 0 and drawFn ~= nil and logicFn ~= nil then
    if logicFn == "catch" then
      if status == 2 then
        pAlive, eDodge = true, true
      elseif t >= 2000 or status == 4 then
        pAlive, eAlive = true, true
      else
        pAlive = true
      end
    elseif logicFn == "rareCandy" then
      if status == 2 then pAlive, eDodge = true, true
      else pAlive, eAlive = true, true end
    else
      if status == 2 then
        if playerAttacking then pAlive, eDodge = true, true
        else pAlive, eAlive = true, true end
      else
        if playerAttacking then pAlive, eAlive = true, true
        else pDodge, eAlive = true, true end
      end
    end
  else
    pAlive, eAlive = true, true
  end

  local fails = (Fails or 0) - FailBase
  local hp = 100 - 10 * fails
  if hp <= 0 and (t >= 2000 or status == 4) then
    FailBase = Fails or 0
    PlayerMonster = MonsterById(GetRandomCaughtMonster())
    if isCatch then LoadMonsterAnim("playerAnim", PlayerMonster)
    else LoadMonsterBack("playerBack", PlayerMonster) end
    LoadAttack("atkPlayer", PlayerMonster.attack)
    SavePlayerMonsterId()
  end

  local playerAnimSprite = isCatch and math.min(3, math.floor(t / 100)) or 0
  local pSlot = slotReady(isCatch and "trainer" or "playerBack")
  if pSlot ~= nil then
    if hp <= 0 then
      DrawSprite(pSlot, 50, 88 + math.min(150, math.floor(t / 3)), {frame = playerAnimSprite})
    elseif pAlive or (pDodge and t >= 2000) then
      DrawSprite(pSlot, 50, 88, {frame = playerAnimSprite})
    elseif pDodge then
      DrawSprite(pSlot, 50 - math.min(50, math.floor(t / 10)), 88, {frame = playerAnimSprite})
    end
  end
  if drawPlayerBar and PlayerMonster ~= nil then
    ProgressBar(10, 146, 100, 10, math.max(1, 100 - 10 * fails))
    SetTextColor(COL_TEXT)
    SetTextSize(2)
    DrawString(PlayerMonster.name, 10, 158)
  end

  local eSlot = slotReady("enemyAnim")
  local eFrame = math.floor((Ms or 0) / 500) % 2
  local ex, ey = 200, 50
  local eVis = eAlive or (eDodge and t >= 2000)
  if animActive and drawFn == "catch" then
    eVis = t < 500 or t >= 1000
    if t >= 1000 and t < 1500 then
      local u = (t - 1000) / 500
      ex = 192 + math.floor(8 * u)
      ey = 58 - math.floor(8 * u)
    end
  end
  if animActive and drawFn == "rareCandy" and status ~= 2 and t >= 1000 and t < 1500
      and (t - 1000) % 200 < 100 then
    ey = ey + 3
  end
  if eSlot ~= nil then
    if eVis then
      DrawSprite(eSlot, ex, ey, {frame = eFrame})
    elseif eDodge then
      DrawSprite(eSlot, 200 + math.min(50, math.floor(t / 10)), 50, {frame = eFrame})
    end
  end
  local ball = slotReady("ball")
  if ball ~= nil and EnemyMonster ~= nil and (Levels[EnemyMonster.id] or 0) > 0 then
    DrawSprite(ball, 190, 32)
  end
  if EnemyMonster ~= nil then
    SetTextColor(COL_TEXT)
    SetTextSize(2)
    SetCursor(200, 33)
    Print(EnemyMonster.name)
  end
  if isCatch then
    ProgressBar(200, 20, 100, 10, math.min(100, math.floor(100 * rep / total)))
  else
    local hpPerCycle = math.floor(100 / total)
    ProgressBar(200, 20, 100, 10, hpPerCycle * 2 * math.floor((total - rep + 1) / 2))
  end

  if animActive then
    local jitter = math.floor(t / 250) % 3
    if drawFn == "confusion" then
      if t < 1900 then
        DrawConfusionStars(playerAttacking, t)
      end
    else
      local attacker = playerAttacking and PlayerMonster or EnemyMonster
      local frames = (attacker and attacker.attack and attacker.attack.frames) or 1
      if frames < 1 then frames = 1 end
      local slot = slotReady(playerAttacking and "atkPlayer" or "atkEnemy")
      local x, y, frame = nil, nil, 0
      if drawFn == "catch" then
        slot = slotReady("atkPlayer")
        if t < 500 then
          local u = t / 500
          x = 105 + math.floor(111 * (1 - (1 - u) * (1 - u)))
          y = 130 - math.floor(48 * u + 38 * math.sin(math.pi * u))
          frame = math.floor(t / 125) % (Attacks["catch_ball"].frames or 3)
        elseif t < 1000 then
          x = 216 + math.floor(4 * math.sin(t / 60))
          y = 82
          frame = 1
        elseif t < 1500 then
          x, y, frame = 216, 82, 0
        else
          x, y, frame = 211 + jitter * 5, 82, 0
        end
      elseif drawFn == "rareCandy" then
        slot = slotReady("atkPlayer")
        if t < 900 then
          local u = t / 900
          x = 91 + math.floor(120 * (1 - (1 - u) * (1 - u)))
          y = 124 - math.floor(42 * u + 30 * math.sin(math.pi * u))
        elseif t < 1500 then
          if status == 2 then
            local v = (t - 900) / 600
            x = 211
            y = 82 - math.floor(18 * math.abs(math.sin(v * 2 * math.pi)) * (1 - v))
          else
            local ph = (t - 1000) % 200
            local clos = t >= 1000 and ph < 100
            x = 211 + jitter * 2
            y = 82 + (clos and 3 or 0)
          end
        else
          if status == 2 then x, y = 211 + jitter * 5, 82 end
        end
      elseif drawFn == "ember" then
        frame = frames - 1 - math.min(frames - 1, math.floor(t / math.max(1, math.floor(2000 / frames))))
        if playerAttacking then
          if t < 1000 then
            local off = math.floor((1000 - t) / 7)
            x, y = 216 - off, 82 + math.floor(off / 3)
          else
            x, y = 206 + jitter * 10, 82
          end
        else
          if t < 1000 then
            local off = math.floor((1000 - t) / 7)
            x, y = 66 + off, 120 - math.floor(off / 3)
          else
            x, y = 56 + jitter * 10, 120
          end
        end
      elseif drawFn == "throwFastAnim" then
        frame = math.floor(t / 100) % frames
        if playerAttacking then
          if t < 1000 then
            local off = math.floor((1000 - t) / 7)
            x, y = 216 - off, 82 + math.floor(off / 3)
          else
            x, y = 206 + jitter * 10, 82
          end
        else
          if t < 1000 then
            local off = math.floor((1000 - t) / 7)
            x, y = 66 + off, 120 - math.floor(off / 3)
          else
            x, y = 56 + jitter * 10, 120
          end
        end
      elseif drawFn == "scratch" then
        frame = math.floor(t / 100) % frames
        if playerAttacking then x, y = 206 + jitter * 10, 82
        else x, y = 56 + jitter * 10, 120 end
      elseif drawFn == "lightning" then
        frame = math.floor(t / 100) % frames
        if playerAttacking then x, y = 216, 66
        else x, y = 66, 104 end
      elseif drawFn == "ice" then
        if status == 2 then
          frame = t < 700 and 0 or 1
          if playerAttacking then x, y = 66 + jitter * 2, 104
          else x, y = 216 + jitter * 2, 66 end
        elseif t < 1000 then
          frame = math.min(2, math.floor(t / 300))
          local u = t / 1000
          local off = math.floor(150 * (1 - (1 - u) * (1 - u)))
          if playerAttacking then
            x, y = 66 + off, 104 - math.floor(off * 2 / 7)
          else
            x, y = 216 - off, 66 + math.floor(off * 2 / 7)
          end
        else
          frame = 3
          if playerAttacking then x, y = 216 + jitter * 2, 66
          else x, y = 66 + jitter * 2, 104 end
        end
      end
      if slot ~= nil and x ~= nil then
        DrawSprite(slot, x, y, {frame = frame})
      end
      if drawFn == "catch" and t >= 1000 and t < 1500 then
        DrawBreakoutCloud(224, 88, t - 1000)
      elseif drawFn == "rareCandy" and status ~= 2 then
        DrawCrunch(211, 82, t)
      elseif drawFn == "ice" and status ~= 2 and t >= 1000 and t < 1500 then
        DrawIceBurst(playerAttacking and 232 or 82, playerAttacking and 82 or 120, t - 1000)
      end
    end
  end
end

local function LongFlow()
  if EnemyMonster == nil or EnemyMonster.id == 0 or cum > LastLongInit then
    LoadMonsterBack("playerBack", PlayerMonster)
    LoadAttack("atkPlayer", PlayerMonster.attack)
    LastLongInit = cum
    EnemyMonster = MonsterById(GetRandomMonsterId())
    LoadMonsterAnim("enemyAnim", EnemyMonster)
    LoadAttack("atkEnemy", EnemyMonster.attack)
  end
  DrawCombat({PlayerMonster.attack, EnemyMonster.attack}, false, true)
  local caught = CaughtCount()
  SetTextColor(COL_TEXT)
  SetTextSize(2)
  SetCursor(230, 200)
  if caught < 100 then Print(" ") end
  if caught < 10 then Print(" ") end
  Print(tostring(caught))
  Print("/")
  Print(tostring(monsterCount))
  SetTextSize(1)
  DrawString("gefangen", 240, 220)
end

local function FinalizeCatchChoice()
  CatchState = "combat"
  LoadRoleSprite("trainer", function()
    return LoadAnimSprite("gfx/trainer/brendan.bmp", 64, 64, 0, MASK)
  end)
  if ModeEvolution then
    EnemyMonster = PlayerMonster
    LoadAttack("atkPlayer", Attacks["rare_candy"])
  else
    LoadAttack("atkPlayer", Attacks["catch_ball"])
  end
  LoadMonsterAnim("enemyAnim", EnemyMonster)
end

local function DrawSelect()
  FillRect(0, 0, 320, 240, TFT_BLACK)
  SetTextColor(COL_TEXT)
  SetTextSize(2)
  DrawString("Entwickeln", 30, 36)
  DrawString("Fangen", 195, 36)
  FillRect(15, 55, 130, 130, TFT_BLUE)
  local p = slotReady("playerAnim")
  if p ~= nil then
    DrawSprite(p, 48, 88, {frame = math.floor((Ms or 0) / 250) % 2})
  end
  FillRect(160, 55, 130, 130, TFT_BLUE)
  local e = slotReady("enemyAnim")
  if e ~= nil then
    DrawSprite(e, 193, 88, {frame = math.floor((Ms or 0) / 250) % 2})
  end
  ProgressBar(210, 218, 100, 10, math.min(100, math.floor(100 * rep / total)))
end

local function ShortFlow()
  if cum > LastShortInit then
    LastShortInit = cum
    ResLatched = -1
    EvolutionTarget = PickEvolutionTarget(PlayerMonster)
    LoadMonsterAnim("playerAnim", PlayerMonster)
    local enemyCan = EnemyMonster ~= nil and EnemyMonster.basic
    if EvolutionTarget > 0 and enemyCan then
      CatchState = "select"
      SerialPrintln("Selection start")
      SelectArmed = false
    elseif EvolutionTarget > 0 then
      ModeEvolution = true
      FinalizeCatchChoice()
    else
      ModeEvolution = false
      if not enemyCan then
        EnemyMonster = MonsterById(0)
      end
      FinalizeCatchChoice()
    end
  end

  if CatchState == "select" and rep < total then
    DrawSelect()
    if not SelectArmed then
      if not IsTouchInZone(0, 0, 320, 240) then SelectArmed = true end
      return
    end
    if IsTouchInZone(15, 55, 130, 130) then
      SerialPrintln("Selection Evolution")
      ModeEvolution = true
      FinalizeCatchChoice()
    elseif IsTouchInZone(145, 55, 130, 130) then
      SerialPrintln("Selection Catch")
      ModeEvolution = false
      FinalizeCatchChoice()
    end
    return
  end

  if rep >= total and cum > ResLatched then
    ResLatched = cum
    if CatchState == "select" then
      SerialPrintln("Keep monster (no selection)")
    elseif CatchState == "combat" then
      if ModeEvolution then
        PlayerMonster = MonsterById(EvolutionTarget)
      else
        if EnemyMonster ~= nil and EnemyMonster.id == 0 then
          local guard = 0
          while not EnemyMonster.basic and guard < 5000 do
            EnemyMonster = MonsterById(GetRandomMonsterId())
            guard = guard + 1
          end
          LoadMonsterAnim("enemyAnim", EnemyMonster)
        end
        PlayerMonster = EnemyMonster
      end
      SavePlayerMonsterId()
      LoadMonsterAnim("playerAnim", PlayerMonster)
    end
  end

  if rep >= total then
    local p = slotReady("playerAnim")
    if p ~= nil then
      DrawSprite(p, 144, 104, {frame = math.floor((Ms or 0) / 250) % 2})
    end
    SetTextColor(COL_TEXT)
    SetTextSize(2)
    DrawString(PlayerMonster.name, 176 - 6 * #PlayerMonster.name, 158)
    return
  end

  if ModeEvolution then
    DrawCombat({Attacks["rare_candy"]}, true, false)
  else
    DrawCombat({Attacks["catch_ball"]}, true, false)
  end
end

local taskType = TaskType or 2
if taskType == 3 then
  if (rep <= total - 3 and t < 2000) or rep <= total - 2 then
    LongFlow()
  else
    ShortFlow()
  end
elseif taskType == 1 then
  ShortFlow()
else
  LongFlow()
end
