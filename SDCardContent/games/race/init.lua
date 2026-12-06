math.randomseed(GetFreeRAM() + Ms)

function rgb(r, g, b)
  return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
end

HORIZON_Y = 60
BASELINE_Y = 190
ROAD_W = 260
ANIM_MS = 2000
FIELD_SIZE = 32
SPEED_BASE = 0.030
SPEED_BLOW = 0.034
SPEED_NITRO = 0.045
TUNNEL_BAND = 1000
TUNNEL_LEN = 500

COL_SKY = 0x31B4
COL_ASPHALT_A = 0x5AEB
COL_ASPHALT_B = 0x8410
COL_CURB_A = 0xF800
COL_CURB_B = 0xFFFF
COL_SAND_A = 0x94A0
COL_SAND_B = 0xCE80
COL_POLE_A = 0xBDF7
COL_POLE_B = 0xCE59
COL_LAMP = 0xFFFF
COL_ROCK = 0x7BEF
COL_DOOR = 0x3166
COL_WHITE = 0xFFFF
COL_RED = 0xF800
COL_SIGN = 0x0540
COL_PIT = rgb(70, 70, 80)
COL_PIT_LINE = rgb(150, 150, 160)

Distance = 0
RoadXOffset = 0
Nitro = PrefsGetInt("nitro", 0)
Position = 31
EnemyId = math.random(0, 3)
EnemySide = 1
EnemyZ = 9
EnemyFromZ = 9
EnemyAnimType = 0
EnemyAnimStartMs = 0
NitroFlame = false
NitroFlameStartMs = 0
FailFlashMs = -999999
FloatText = ""
FloatStartMs = -999999
PrevBlowEndMs = 0
TurnSeg = nil
TurnSegStart = 0
TrampolineBankedTask = -1
BankedMsgMs = -999999
BankedAmount = 0
RacePlayed = false

TurnTargets = { 0, -25, 25, -45, 45 }
TurnRates = { 60, 40, 40, 80, 80 }

SpriteHandles = {}

function TrackSprite(handle)
  SpriteHandles[#SpriteHandles + 1] = handle
  return handle
end

local MASK = 0x0000

CarStraight0 = TrackSprite(LoadSprite("gfx/car0_0_0.bmp", 0, MASK))
CarStraight1 = TrackSprite(LoadSprite("gfx/car0_0_1.bmp", 0, MASK))
CarTurn0 = TrackSprite(LoadSprite("gfx/car0_1_0.bmp", 0, MASK))
CarTurn1 = TrackSprite(LoadSprite("gfx/car0_1_1.bmp", 0, MASK))
CarHard0 = TrackSprite(LoadSprite("gfx/car0_2_0.bmp", 0, MASK))
CarHard1 = TrackSprite(LoadSprite("gfx/car0_2_1.bmp", 0, MASK))
EnemyCars = {
  CarStraight0,
  TrackSprite(LoadSprite("gfx/car1_0_0.bmp", 0, MASK)),
  TrackSprite(LoadSprite("gfx/car2_0_0.bmp", 0, MASK)),
  TrackSprite(LoadSprite("gfx/car3_0_0.bmp", 0, MASK))
}
PitCar = TrackSprite(LoadSprite("gfx/car0_top.bmp", 1, MASK))
WheelSprite = TrackSprite(LoadSprite("gfx/wheel.bmp", 0, MASK))
NitroBottle = TrackSprite(LoadSprite("gfx/nitroL.bmp", 0, MASK))
NitroIcon = TrackSprite(LoadSprite("gfx/nitroS.bmp", 0, MASK))
NitroFlameSprite = TrackSprite(LoadAnimSprite("gfx/nitroEffect.bmp", 58, 8, 0, MASK))

SetRoadColors(COL_ASPHALT_A, COL_ASPHALT_B, COL_CURB_A, COL_CURB_B, COL_SAND_A, COL_SAND_B, COL_POLE_B, COL_POLE_A, COL_POLE_A, COL_POLE_B, COL_LAMP, COL_ROCK, COL_WHITE)
SetRoadDimensions(ROAD_W, 26, 26, 26, 39, 21, 208)
SetRoadDrawFlags(false, false, true, true, false)

function NewTurnSegment()
  local typ
  if math.random() < 0.3 then
    typ = 1
  else
    local prev = TurnSeg and TurnTargets[TurnSeg.typ] or 0
    local side = prev >= 0 and -1 or 1
    if math.random() < 0.7 then
      typ = side < 0 and 2 or 3
    else
      typ = side < 0 and 4 or 5
    end
  end
  local len
  if typ == 1 then
    len = math.random(150, 350)
  elseif typ == 2 or typ == 3 then
    len = math.random(200, 320)
  else
    len = math.random(140, 240)
  end
  TurnSeg = { typ = typ, len = len }
  TurnSegStart = Distance
end

NewTurnSegment()

function UpdateRaceMotion(cruise)
  if Distance >= TurnSegStart + TurnSeg.len then
    NewTurnSegment()
  end
  local step = TurnRates[TurnSeg.typ] * MsDelta / 1000
  local target = TurnTargets[TurnSeg.typ]
  if RoadXOffset < target then
    RoadXOffset = math.min(target, RoadXOffset + step)
  elseif RoadXOffset > target then
    RoadXOffset = math.max(target, RoadXOffset - step)
  end
  local speed = SPEED_BASE
  if not cruise then
    if CurrentlyBlowing then
      speed = SPEED_BLOW
    end
    if NitroFlame and Ms - NitroFlameStartMs < ANIM_MS then
      speed = SPEED_NITRO
    end
  end
  Distance = Distance + speed * MsDelta
end

function IsTunnelRow(ryo)
  return (ryo % TUNNEL_BAND) < TUNNEL_LEN
end

function DrawTunnelRow(cx, y, pxW, ryo)
  local half = pxW * 0.7
  local roadHalf = pxW * 0.5
  local stripe = (ryo // 6) % 2
  local pave = stripe == 1 and COL_ASPHALT_A or COL_ASPHALT_B
  local wall = stripe == 1 and COL_POLE_A or COL_POLE_B
  local mod40 = ryo % 40
  local lx = math.floor(cx - half)
  local rx = math.floor(cx + half)
  local r0 = math.floor(cx + roadHalf)
  local l1 = math.floor(cx - roadHalf)
  if lx > 0 then
    DrawFastHLine(0, y, lx, COL_ROCK)
  end
  if l1 > math.max(0, lx) then
    DrawFastHLine(math.max(0, lx), y, l1 - math.max(0, lx), wall)
  end
  DrawFastHLine(math.max(0, l1), y, math.max(1, r0 - l1), pave)
  if rx > r0 then
    local side = wall
    if mod40 == 0 then
      side = COL_SIGN
    elseif mod40 == 2 or mod40 == 3 then
      side = COL_DOOR
    end
    DrawFastHLine(r0, y, math.min(rx, 320) - r0, side)
  end
  if rx < 319 then
    DrawFastHLine(math.max(0, rx), y, 320 - math.max(0, rx), COL_ROCK)
  end
  if (ryo // 2) % 6 == 1 and pxW > 6 then
    FillRect(math.floor(cx - pxW * 0.25), y - math.floor(pxW * 0.85), math.max(1, math.floor(pxW * 0.5)), math.max(1, math.floor(pxW * 0.05)), COL_LAMP)
  end
end

function DrawDesertLamp(cx, y, pxW, ryo)
  if pxW < 12 then
    return
  end
  local stripe = (ryo // 6) % 2
  local pole = stripe == 1 and COL_POLE_A or COL_POLE_B
  local poleX = math.floor(cx - pxW * 0.7)
  local poleH = math.max(2, math.floor(pxW * 0.8))
  FillRect(poleX, y - poleH, 2, poleH, pole)
  FillRect(poleX, y - poleH, math.max(2, math.floor(pxW * 0.825)), 2, pole)
  FillRect(math.floor(cx - pxW * 0.125), y - poleH + 2, math.max(2, math.floor(pxW * 0.25)), math.max(1, math.floor(pxW * 0.05)), COL_LAMP)
end

function DrawRoadScene()
  FillRect(0, 0, 320, HORIZON_Y, COL_SKY)
  local lastX, lastW = 0.0, 0.0
  for y = HORIZON_Y, BASELINE_Y - 1 do
    local x, w, ryo = CalculateRoadProperties(y, Distance, HORIZON_Y, BASELINE_Y, RoadXOffset)
    if IsTunnelRow(ryo) then
      DrawTunnelRow(x, y, ROAD_W * w, ryo)
    else
      DrawRaceOutdoor(x, y, w, ryo, lastX, lastW)
      if ryo % 12 == 1 then
        DrawDesertLamp(x, y, ROAD_W * w, ryo)
      end
    end
    lastX, lastW = x, w
  end
end

function UpdateEnemy()
  if EnemyAnimType ~= 0 then
    local t = (Ms - EnemyAnimStartMs) / ANIM_MS
    if t >= 1 then
      if EnemyAnimType == 1 then
        EnemyId = math.random(0, 3)
        EnemySide = math.random() < 0.5 and -1 or 1
        EnemyZ = 9
        EnemyFromZ = 9
      else
        EnemyZ = 18
        EnemyFromZ = 18
      end
      EnemyAnimType = 0
    end
  end
end

function DrawEnemyCar()
  local z = EnemyZ
  if EnemyAnimType == 1 or EnemyAnimType == 2 then
    local t = (Ms - EnemyAnimStartMs) / ANIM_MS
    if t < 0 then
      t = 0
    end
    local e = t * t * (3 - 2 * t)
    if EnemyAnimType == 1 then
      z = EnemyFromZ + (2.1 - EnemyFromZ) * e
    else
      z = EnemyFromZ + (18 - EnemyFromZ) * e
    end
  end
  if z < 2.3 then
    return
  end
  local sx, sy, sc = ProjectRoadPointToScreen(EnemySide * 93, z, HORIZON_Y, BASELINE_Y, RoadXOffset)
  if sc <= 0.02 or sy > BASELINE_Y then
    return
  end
  local w = math.max(4, math.floor(70 * sc))
  local h = math.max(3, math.floor(37 * sc))
  DrawSprite(EnemyCars[EnemyId + 1], math.floor(sx - w / 2), math.floor(sy - h), {scaleX = w / 70, scaleY = h / 37})
end

function PlayerTurnType()
  if RoadXOffset < -35 then
    return 2, 10
  elseif RoadXOffset < -5 then
    return 1, 5
  elseif RoadXOffset > 35 then
    return 4, -10
  elseif RoadXOffset > 5 then
    return 3, -5
  end
  return 0, 0
end

function DrawPlayerCar()
  local ptt, flameOff = PlayerTurnType()
  local anim = (Ms // 200) % 2
  local handle, sx = CarStraight0, 1
  if ptt == 1 then
    handle = anim == 0 and CarTurn0 or CarTurn1
  elseif ptt == 2 then
    handle = anim == 0 and CarHard0 or CarHard1
  elseif ptt == 3 then
    handle = anim == 0 and CarTurn0 or CarTurn1
    sx = -1
  elseif ptt == 4 then
    handle = anim == 0 and CarHard0 or CarHard1
    sx = -1
  else
    handle = anim == 0 and CarStraight0 or CarStraight1
  end
  DrawSprite(handle, 125, 150, {scaleX = sx})
  if NitroFlame and Ms - NitroFlameStartMs < ANIM_MS then
    local f = math.max(0, math.min(4, math.floor((ANIM_MS - (Ms - NitroFlameStartMs)) / 400)))
    DrawSprite(NitroFlameSprite, 125 + flameOff, 170 + (f <= 2 and 6 or 0), {frame = f})
  end
end

function HandleBlowOutcome()
  if IsNewTask then
    PrevBlowEndMs = BlowEndMs
  end
  if BlowEndMs ~= PrevBlowEndMs then
    PrevBlowEndMs = BlowEndMs
    if LastBlowStatus == 1 then
      local gain = 1
      if Nitro > 0 then
        Nitro = Nitro - 1
        gain = 2
        NitroFlame = true
        NitroFlameStartMs = Ms
      end
      Position = math.max(1, Position - gain)
      FloatText = "+" .. gain
      FloatStartMs = Ms
      EnemyFromZ = EnemyZ
      EnemyAnimType = 1
      EnemyAnimStartMs = Ms
    elseif LastBlowStatus == 2 then
      Position = math.min(FIELD_SIZE, Position + 1)
      FloatText = "-1"
      FloatStartMs = Ms
      FailFlashMs = Ms
      EnemyFromZ = EnemyZ
      EnemyAnimType = 2
      EnemyAnimStartMs = Ms
    end
  end
end

function DrawFloatText()
  if Ms - FloatStartMs < 1200 then
    SetTextColor(COL_WHITE)
    SetTextSize(3)
    SetTextDatum(1)
    DrawString(FloatText, 160, 115 - (Ms - FloatStartMs) * 20 / 1200)
    SetTextDatum(0)
    SetTextSize(1)
  end
end

function DrawRaceHUD()
  SetTextColor(COL_WHITE)
  SetTextDatum(2)
  SetTextSize(1)
  DrawString("PLATZ", 318, 110)
  SetTextSize(4)
  DrawString(Position, 318, 126)
  if Nitro > 0 then
    DrawSprite(NitroIcon, 301, 2)
    SetTextSize(2)
    DrawString("x" .. Nitro, 298, 6)
  end
  SetTextDatum(0)
  SetTextSize(1)
end

function DrawRaceScene()
  UpdateEnemy()
  UpdateRaceMotion(false)
  HandleBlowOutcome()
  DrawRoadScene()
  DrawEnemyCar()
  DrawPlayerCar()
  DrawFloatText()
  DrawRaceHUD()
end

function DrawCruiseScene()
  UpdateRaceMotion(true)
  DrawRoadScene()
  DrawPlayerCar()
  SetTextColor(COL_WHITE)
  SetTextSize(2)
  SetTextDatum(1)
  DrawString("Nur ruhig atmen", 160, 40)
  SetTextDatum(0)
  SetTextSize(1)
end

function PitWheelPos(k)
  if k == 1 then
    return 111, 45
  elseif k == 2 then
    return 181, 45
  elseif k == 3 then
    return 111, 130
  end
  return 181, 130
end

function DrawPitStop()
  FillRect(0, 30, 320, 135, COL_PIT)
  for i = 0, 7 do
    FillRect(i * 40, 30, 40, 10, i % 2 == 0 and COL_CURB_A or COL_CURB_B)
    FillRect(i * 40, 155, 40, 10, i % 2 == 0 and COL_CURB_B or COL_CURB_A)
  end
  DrawRect(88, 42, 144, 112, COL_PIT_LINE)
  local reps = CurrentRepetition or 0
  local animTime = Ms - BlowEndMs
  local success = LastBlowStatus == 1
  local animating = animTime >= 0 and animTime <= ANIM_MS and success
  local removing = animating and reps >= 1 and reps <= 4 and reps or 0
  local carX = 96
  local carVisible = reps < 5
  if reps == 5 and animating then
    carX = 96 + animTime * animTime / 5000
  end
  if carVisible then
    DrawSprite(PitCar, math.floor(carX), 65)
  end
  for k = 1, 4 do
    if k > reps or k == removing then
      local wx, wy = PitWheelPos(k)
      if k == removing then
        local t2 = animTime * animTime / 6000
        wx = wx + ((k == 1 or k == 3) and -t2 or t2)
        wy = wy + ((k == 1 or k == 2) and -t2 * 0.8 or t2 * 0.8)
      end
      if wx > -20 and wx < 340 and wy > 28 and wy < 190 then
        DrawSprite(WheelSprite, math.floor(wx), math.floor(wy))
      end
    end
  end
  if Ms - FailFlashMs < 1500 then
    SetTextColor(COL_RED)
    SetTextSize(2)
    SetTextDatum(1)
    DrawString("ZU KURZ!", 160, 80)
    SetTextDatum(0)
  end
  SetTextColor(COL_WHITE)
  SetTextSize(1)
  if reps >= 5 then
    SetTextDatum(1)
    DrawString("Gute Fahrt!", 160, 100)
    SetTextDatum(0)
  end
  DrawString("Boxenstopp", 240, 168)
  DrawString("Kurz pusten!", 240, 60)
  DrawString("Volle Kraft!", 240, 76)
end

function DrawTrampolineScene()
  FillRect(60, 164, 200, 8, rgb(40, 40, 48))
  DrawFastHLine(60, 163, 200, rgb(120, 120, 130))
  local jumps = CurrentRepetition or 0
  local earned = jumps // 100
  local partial = jumps % 100
  if MsLeft ~= nil and MsLeft <= 0 and TrampolineBankedTask ~= CumulatedTaskNumber then
    TrampolineBankedTask = CumulatedTaskNumber
    if earned > 0 then
      Nitro = Nitro + earned
      PrefsSetInt("nitro", Nitro)
      BankedAmount = earned
      BankedMsgMs = Ms
    end
  end
  local shown = math.min(earned, 4)
  for b = 0, shown - 1 do
    DrawSprite(NitroBottle, 40 + 64 * b, 60)
  end
  if earned < 4 then
    local bx = 40 + 64 * earned
    DrawSprite(NitroBottle, bx, 60)
    FillRect(bx, 60, 54, math.floor(96 * (100 - partial) / 100), 0x0000)
  elseif earned > 4 then
    SetTextColor(COL_WHITE)
    SetTextSize(2)
    SetTextDatum(2)
    DrawString("x" .. earned, 318, 70)
    SetTextDatum(0)
    SetTextSize(1)
  end
  SetTextColor(COL_WHITE)
  SetTextSize(1)
  DrawString("100 Sprünge = 1 Nitro", 100, 40)
  if Ms - BankedMsgMs < 2500 and BankedAmount > 0 then
    SetTextColor(COL_CURB_B)
    SetTextSize(3)
    SetTextDatum(1)
    DrawString("Nitro +" .. BankedAmount .. "!", 160, 120)
    SetTextDatum(0)
    SetTextSize(1)
    SetTextColor(COL_WHITE)
  end
end
