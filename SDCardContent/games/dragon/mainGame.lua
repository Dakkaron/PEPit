local md = MsDelta or 1
local dt = md * 0.001
dbgSumMs = dbgSumMs + md
dbgFrames = dbgFrames + 1
if md > dbgMaxMs then
  dbgMaxMs = md
end
if md < dbgMinMs then
  dbgMinMs = md
end

local jx, jy = GetJoystickXY()
local tx = GetTouchX()
local ty = GetTouchY()
local touching = IsTouchInZone(0, 0, 320, 240) and not IsTouchInZone(240, 210, 80, 30) and not IsTouchInZone(0, 210, 80, 30) and not IsTouchInZone(zBufTapZone[1], zBufTapZone[2], zBufTapZone[3], zBufTapZone[4]) and not IsTouchInZone(blockTapZone[1], blockTapZone[2], blockTapZone[3], blockTapZone[4])

local jb = false
if IsJoystickPresent() ~= 0 then
  jb = GetJoystickButton()
end
local shadeTap = IsTouchInZone(shadeTapZone[1], shadeTapZone[2], shadeTapZone[3], shadeTapZone[4])
if (jb and not shadeBtnPrev) or (shadeTap and not shadeTapPrev) then
  shadeMode = shadeMode + 1
  if shadeMode > 8 then
    shadeMode = 0
  end
  if SetShadingMode then
    if shadeMode >= 2 then
      -- px modes: ground-only per-pixel, everything else stays vertex
      SetShadingMode(0)
      if SetEntityShadingMode and groundEnt >= 0 then
        SetEntityShadingMode(groundEnt, shadeMode >= 6 and 3 or 2)
      end
    else
      SetShadingMode(SHADE_MODE[shadeMode + 1])
      if SetEntityShadingMode and groundEnt >= 0 then
        SetEntityShadingMode(groundEnt, -1)
      end
    end
  end
  local nm = SHADE_NM[shadeMode + 1]
  if nm >= 0 then
    setNmState(nm)
  end
  local nmName = "keep"
  if nm == 0 then
    nmName = "off"
  elseif nm == 1 then
    nmName = "bilinear"
  elseif nm == 2 then
    nmName = "nearest"
  end
  SerialPrintln("dragon shading mode " .. shadeMode .. " nm " .. nmName)
end
shadeBtnPrev = jb
shadeTapPrev = shadeTap

local zBufTap = IsTouchInZone(zBufTapZone[1], zBufTapZone[2], zBufTapZone[3], zBufTapZone[4])
if zBufTap and not zBufTapPrev then
  zBufOn = not zBufOn
  if SetZBufferEnabled then
    SetZBufferEnabled(zBufOn)
  end
  SerialPrintln("dragon zbuf " .. (zBufOn and "on" or "off"))
end
zBufTapPrev = zBufTap

local blockTap = IsTouchInZone(blockTapZone[1], blockTapZone[2], blockTapZone[3], blockTapZone[4])
if blockTap and not blockTapPrev then
  blockTest = (blockTest + 1) % 4
  local cfg = BLOCK_TEST[blockTest + 1]
  if SetLightBlockMode then
    SetLightBlockMode(cfg[1], cfg[2], cfg[3] and true or false, cfg[4] and true or false, cfg[5] and true or false)
  end
  local bname = blockTest == 0 and "B1" or (blockTest == 1 and "B3" or (blockTest == 2 and "B4" or "B5"))
  SerialPrintln("block test " .. bname .. ": " .. cfg[1] .. "x" .. cfg[2] .. (cfg[3] and " nm-per-pixel" or " nm-per-block") .. (cfg[4] and " SIMD" or "") .. (cfg[5] and " NR2" or ""))
end
blockTapPrev = blockTap

local mdx = 0
local mdz = 0
local mag = 0
if touching then
  local vx = tx - TOUCH_CX
  local vy = ty - TOUCH_CY
  local m = math.sqrt(vx * vx + vy * vy)
  if m > TOUCH_DEAD then
    mag = Constrain(m / TOUCH_SCALE, 0, 1)
    mdx = vx / m
    mdz = -vy / m
  end
else
  local vx = INPUT_SX * jx
  local vz = INPUT_SZ * jy
  local m = math.sqrt(vx * vx + vz * vz)
  if m > 0.001 then
    mag = Constrain(m, 0, 1)
    mdx = vx / m
    mdz = vz / m
  end
end

if mag > 0 then
  px = px + mdx * mag * WALK_SPEED * dt
  pz = pz + mdz * mag * WALK_SPEED * dt
  phase = phase + mag * WALK_SPEED * dt * PHASE_RATE
  local target = math.deg(math.atan(mdx, mdz))
  local diff = (target - yaw + 180) % 360 - 180
  local step = TURN_RATE * dt
  if diff > step then
    diff = step
  elseif diff < -step then
    diff = -step
  end
  yaw = (yaw + diff + 180) % 360 - 180
  bank = Constrain(bank + diff * BANK_CUP, -BANK_MAX, BANK_MAX)
else
  bank = bank * math.max(0, 1 - 6 * dt)
end

local bob = BOB_AMP * DRAGON_SCALE * math.sin(2 * phase) * mag
PositionEntity(root, px, bob, pz)
RotateEntity(root, 0, yaw, bank)

local sp = math.sin(phase)
local legPitchL = LEG_AMP * mag * sp
local legPitchR = -LEG_AMP * mag * sp
local armPitchL = -ARM_AMP * mag * sp
local armPitchR = ARM_AMP * mag * sp
RotateEntity(hipL, legPitchL, 0, -LEG_SPREAD)
RotateEntity(hipR, legPitchR, 0, LEG_SPREAD)
RotateEntity(shoulderL, armPitchL, 0, -ARM_SPREAD)
RotateEntity(shoulderR, armPitchR, 0, ARM_SPREAD)
RotateEntity(tailPivot, 2 * math.sin(phase * 0.5 + 1), TAIL_AMP * math.sin(phase * 0.5), 0)

local blowing = CurrentlyBlowing or false
local blowTarget = IDLE_LEVEL
if blowing then
  local progress = Constrain((Ms - (BlowStartMs or 0)) / math.max(TargetDurationMs or 1, 1), 0, 1)
  local pressureF = Constrain((Pressure or 0) / PRESSURE_FULL, 0, 1)
  blowTarget = 0.30 + 0.70 * progress * (0.6 + 0.4 * pressureF)
end
if blowTarget > flameLevel then
  flameLevel = math.min(blowTarget, flameLevel + 2.2 * dt)
else
  flameLevel = math.max(blowTarget, flameLevel - 3.5 * dt)
end
local L = flameLevel
RotateEntity(neckPivot, -6 + 18 * L, 0, 0)

local ms = Ms or 0
local wingFlap = WING_REST + WING_FLAP_WALK * mag * sp + WING_FLAP_IDLE * math.sin(ms * 0.0041)
wingFlap = wingFlap + WING_FLAP_BLOW * L * (0.55 + 0.45 * math.sin(ms * 0.0092))
local wingPitch = WING_PITCH * mag * math.sin(phase + 1.0)
RotateEntity(wingLPivot, wingPitch, 0, -wingFlap)
RotateEntity(wingRPivot, wingPitch, 0, wingFlap)

local t = ms * 0.0025
ScaleEntity(bodyEnt, 1 + 0.02 * math.sin(t), 1 + 0.03 * math.sin(t), 1)

local fsz = FLAME_SZ0 + FLAME_SZ1 * L
local fsy = FLAME_SY0 + FLAME_SY1 * L

syaw = math.sin(math.rad(yaw))
cyaw = math.cos(math.rad(yaw))

local neckPitch = -6 + 18 * L
local snoutLZ = MOUTH_Z * math.cos(math.rad(neckPitch)) - MOUTH_Y * math.sin(math.rad(neckPitch))
local snoutLY = MOUTH_Z * math.sin(math.rad(neckPitch)) + MOUTH_Y * math.cos(math.rad(neckPitch))
local snoutFZ = NECK_Z + snoutLZ
muzzleX = px + snoutFZ * syaw
muzzleZ = pz + snoutFZ * cyaw
muzzleY = NECK_Y + bob + snoutLY
walkVX = mdx * mag * WALK_SPEED
walkVZ = mdz * mag * WALK_SPEED

if flameLight and flameLight >= 0 then
  local rngCap = LIGHT_RANGE0 + LIGHT_DRANGE * L
  local fl = (0.05 + 0.03 * L) * (math.sin(ms * 0.021) + 0.5 * math.sin(ms * 0.053 + 1.3))
  local rng = rngCap * (1 + fl)
  if rng > rngCap then
    rng = rngCap
  end
  SetLightRange(flameLight, rng)
  PositionEntity(flameLight, 0, FLAME_LIGHT_Y + FLAME_LIGHT_DY * L, FLAME_LIGHT_Z + FLAME_LIGHT_DZ * L)
end

local tipLZ = NECK_Z + FLAME_Z + FLAME_TIP_Z * fsz
tipX = px + tipLZ * syaw
tipZ = pz + tipLZ * cyaw
tipY = NECK_Y + FLAME_Y + FLAME_TIP_Y * fsy

local pBB = particleBB
local pAge = particleAge
local pPX = particlePosX
local pPZ = particlePosZ
local pVX = particleVelX
local pVZ = particleVelZ
local pY0 = particleY0
local pSpin = particleSpin
local pWob = particleWob
local pSz = particleSize
for i = 1, FLAME_PART_N do
  local bb = pBB[i]
  if bb >= 0 then
    local age = pAge[i]
    if age >= 0 then
      age = age + md
      if age >= FLAME_PART_T then
        pAge[i] = -1
        HideBillboard(bb, 1)
      else
        pAge[i] = age
        local u = age / FLAME_PART_T
        local pxx = pPX[i] + pVX[i] * dt
        local pzz = pPZ[i] + pVZ[i] * dt
        local cdx = pxx - px
        local cdz = pzz - pz + CAM_BACK
        local cl2 = cdx * cdx + cdz * cdz
        if cl2 > 1 then
          local dr = FLAME_PART_DRIFT * dt / math.sqrt(cl2)
          pxx = pxx + cdx * dr
          pzz = pzz + cdz * dr
        end
        pPX[i] = pxx
        pPZ[i] = pzz
        local sz = pSz[i]
        PositionBillboard(bb, pxx, pY0[i] + 2.2 * u, pzz)
        ScaleBillboard(bb, sz * (0.80 + 0.30 * u) * 0.60, sz * (0.80 + 0.30 * u))
        RotateBillboard(bb, pSpin[i] + pWob[i] * math.sin(ms * 0.011 + i))
        SetBillboardEmissive(bb,
          math.floor(250 * (1 - u) * (1 - u)),
          math.floor(196 * (1 - u) * (1 - u)),
          math.floor(96 * (1 - u)))
      end
    end
  end
end

local spawnGap = FLAME_PART_SPAWN
if blowing then
  spawnGap = FLAME_PART_BLOW_SPAWN
end
if ms >= particleSpawnNext then
  particleSpawnNext = ms + math.floor(spawnGap * 1000)
  if DIAG_FAN ~= nil and fanIdx < 4 then
    for i = 1, FLAME_PART_N do
      if pBB[i] >= 0 and pAge[i] < 0 and fanIdx < 4 then
        fanIdx = fanIdx + 1
        pAge[i] = 0
        HideBillboard(pBB[i], 0)
        pPX[i] = px - 120 + (1 - (fanIdx % 2) * 2) * 22
        pPZ[i] = pz + 100
        pY0[i] = muzzleY - (fanIdx - 1) * 30
        pVX[i] = 0
        pVZ[i] = 0
        pSpin[i] = (fanIdx - 1) * 90
        pSz[i] = 30
        pWob[i] = 0
      end
    end
  end
  for i = 1, FLAME_PART_N do
    if pBB[i] >= 0 and pAge[i] < 0 then
      local jitter = math.sin(ms * 0.037 + i * 2.3)
      pAge[i] = 0
      HideBillboard(pBB[i], 0)
      pPX[i] = muzzleX
      pPZ[i] = muzzleZ
      pY0[i] = muzzleY
      local spd = FLAME_PART_SP0 + FLAME_PART_SP1 * L
      pVX[i] = spd * syaw + jitter * 3.0 + FLAME_PART_WALK * walkVX
      pVZ[i] = spd * cyaw + math.cos(ms * 0.029 + i * 1.7) * 3.0 + FLAME_PART_WALK * walkVZ
      pSpin[i] = yaw + jitter * 10
      pWob[i] = 4
      pSz[i] = FLAME_PART_SZ0 + FLAME_PART_SZ1 * L
      break
    end
  end
end

if px ~= lastWXP or pz ~= lastWZP then
  lastWXP = px
  lastWZP = pz
  updateCells()
  pruneCells()
  updateRubble()
  snapGrid()
  updateTorches()
  updateChest()
end

local tFlame = torchFlameBB
local tLight = torchLight
for s = 1, TORCH_POOL do
  local rec = torchShown[s]
  if rec ~= 0 and rec.lit then
    local fbb = tFlame[s]
    if fbb[1] >= 0 then
      local fk = 1 + 0.12 * math.sin(ms * 0.013 + s * 2.1)
      local e = 0.92 + 0.08 * math.sin(ms * 0.0113 + s * 2.7)
      for k = 1, TORCH_FLAME_N do
        local bb = fbb[k]
        if bb >= 0 then
          local hh = TORCH_BBG_H * TORCH_FLAME_HH[k] * fk
          ScaleBillboard(bb, hh * TORCH_BBG_WF * TORCH_FLAME_HW[k], hh)
          RotateBillboard(bb, (2.2 + 2.4 * k) * math.sin(ms * 0.0057 + s * 1.9 + k * 1.4))
          local ek = e * (k == 1 and 1.0 or 0.82 + 0.18 * k)
          SetBillboardEmissive(bb, math.min(255, math.floor(205 * ek)), math.min(255, math.floor(140 * ek)), math.min(255, math.floor(55 * ek)))
        end
      end
    end
    if tLight[s] >= 0 then
      SetLightRange(tLight[s], TORCH_RANGE * (1 - 0.08 * (0.5 + 0.5 * math.sin(ms * 0.011 + s * 1.7))))
    end
  end
end

local tEnt = torchEnt
if blowing then
  local rT = HIT_TORCH0 + HIT_TORCH1 * L
  local pulse = (ms % 400) < 200
  for s = 1, TORCH_POOL do
    local rec = torchShown[s]
    if rec ~= 0 then
      local st = 3
      if rec.lit then
        st = 1
      elseif hitRec(rec, TORCH_HIT_TOP, rT) and pulse then
        st = 2
      end
      if rec.colState ~= st then
        rec.colState = st
        if st == 1 then
          EntityColor(tEnt[s], 255, 205, 140)
        elseif st == 2 then
          EntityColor(tEnt[s], 255, 245, 215)
        else
          EntityColor(tEnt[s], 215, 190, 160)
        end
      end
    end
  end
  local crec = chestShown
  if crec ~= 0 and not crec.opened then
    local cst = (hitRec(crec, CHEST_TOP, HIT_CHEST0 + HIT_CHEST1 * L) and pulse) and 2 or 3
    if crec.colState ~= cst then
      crec.colState = cst
      if cst == 2 then
        EntityColor(chestClosedEnt, 255, 240, 205)
      else
        EntityColor(chestClosedEnt, 215, 190, 150)
      end
    end
  end
else
  for s = 1, TORCH_POOL do
    local rec = torchShown[s]
    if rec ~= 0 and not rec.lit and rec.colState ~= 3 then
      rec.colState = 3
      EntityColor(tEnt[s], 215, 190, 160)
    end
  end
  if chestShown ~= 0 and not chestShown.opened and chestShown.colState ~= 3 then
    chestShown.colState = 3
    EntityColor(chestClosedEnt, 215, 190, 150)
  end
end

if (NewRepetition or false) and (LastBlowStatus or 0) == 1 then
  local rT = HIT_TORCH0 + HIT_TORCH1 * L
  for s = 1, TORCH_POOL do
    local rec = torchShown[s]
    if rec ~= 0 and not rec.lit and hitRec(rec, TORCH_HIT_TOP, rT) then
      rec.lit = true
      money = money + REWARD_TORCH
      torchKills = torchKills + 1
      PrefsSetInt("money", money)
      PrefsSetInt("torchKills", torchKills)
      addFloat("+" .. REWARD_TORCH)
      showTorchSlot(s, rec)
      SerialPrintln(string.format("dragon reward: torch cx=%d cz=%d money=%d lit=%d", rec.cx, rec.cz, money, torchKills))
    end
  end
  local crec = chestShown
  if crec ~= 0 and not crec.opened and hitRec(crec, CHEST_TOP, HIT_CHEST0 + HIT_CHEST1 * L) then
    crec.opened = true
    money = money + REWARD_CHEST
    chestsOpened = chestsOpened + 1
    PrefsSetInt("money", money)
    PrefsSetInt("chestsOpened", chestsOpened)
    flashT = 0
    ScaleEntity(goldEnt, 1, CHEST_SY, 1)
    PositionEntity(goldEnt, crec.x, GOLD_Y, crec.z)
    HideEntity(goldEnt, 0)
    pendingFloat = REWARD_CHEST
    HideEntity(chestClosedEnt, 1)
    HideEntity(chestOpenEnt, 0)
    SerialPrintln(string.format("dragon reward: chest cx=%d cz=%d money=%d chests=%d", crec.cx, crec.cz, money, chestsOpened))
  end
end

if flashT >= 0 then
  flashT = flashT + md
  local f
  if flashT < FLASH_UP then
    local u = flashT / FLASH_UP
    f = u * u * (3 - 2 * u)
  elseif flashT < FLASH_UP + FLASH_HOLD then
    f = 1
  elseif flashT < FLASH_UP + FLASH_HOLD + FLASH_DOWN then
    local u = 1 - (flashT - FLASH_UP - FLASH_HOLD) / FLASH_DOWN
    f = u * u * (3 - 2 * u)
    local g = u * u
    ScaleEntity(goldEnt, g, CHEST_SY * g, g)
    if g <= 0.02 and pendingFloat ~= 0 then
      addFloat("+" .. pendingFloat)
      pendingFloat = 0
      HideEntity(goldEnt, 1)
    end
  else
    flashT = -1
    f = 0
    HideEntity(goldEnt, 1)
    if pendingFloat ~= 0 then
      addFloat("+" .. pendingFloat)
      pendingFloat = 0
    end
  end
  AmbientLight(
    math.floor(AMBIENT_BASE_R + (FLASH_R - AMBIENT_BASE_R) * f),
    math.floor(AMBIENT_BASE_G + (FLASH_G - AMBIENT_BASE_G) * f),
    math.floor(AMBIENT_BASE_B + (FLASH_B - AMBIENT_BASE_B) * f))
  ambState = 1
else
  if ambState ~= 0 then
    ambState = 0
    AmbientLight(AMBIENT_BASE_R, AMBIENT_BASE_G, AMBIENT_BASE_B)
  end
end

PositionCamera(cam, px, CAM_H, pz - CAM_BACK)
RotateCamera(cam, CAM_PITCH, 0, 0)

RenderWorld()

if money ~= lastMoney then
  lastMoney = money
  hudMoney = "$" .. money
  hudSize = #hudMoney > 5 and 1 or 2
  hudMoneyX = 314 - 6 * hudSize * #hudMoney
end
FillRect(0, 0, 320, 26, HUD_BG)
FillRect(0, 26, 320, 1, HUD_LINE)
SetTextColor(HUD_MONEY)
SetTextSize(hudSize)
DrawString(hudMoney, hudMoneyX, 6)
local coinX = hudMoneyX - 12
FillCircle(coinX, 13, 8, COIN_FILL)
DrawCircle(coinX, 13, 8, COIN_RIM)
FillCircle(coinX - 3, 10, 3, COIN_HI)
SetTextSize(1)

if shadeMode > 0 then
  SetTextColor(SHADE_TXT)
  DrawString(SHADE_NAME[shadeMode + 1], 6, 30)
end

for i = #floats, 1, -1 do
  local fl = floats[i]
  local age = (Ms or 0) - fl.t
  if age > FLOAT_MS then
    table.remove(floats, i)
  else
    local p = age / FLOAT_MS
    local fy = FLOAT_Y0 - FLOAT_RISE * p
    local v = 245 - math.floor(175 * p)
    local gr = math.floor(235 - 110 * p)
    local gg = math.floor(190 - 90 * p)
    local gb = math.floor(62 - 30 * p)
    local gold = ((gr >> 3) << 11) | ((gg >> 2) << 5) | (gb >> 3)
    local rr = math.floor(120 - 60 * p)
    local rg = math.floor(88 - 44 * p)
    local rb = math.floor(24 - 12 * p)
    local rim = ((rr >> 3) << 11) | ((rg >> 2) << 5) | (rb >> 3)
    local cy = math.floor(fy)
    local hi = ((v >> 3) << 11) | ((v >> 2) << 5) | (v >> 3)
    FillCircle(FLOAT_X, cy, COIN_R, gold)
    DrawCircle(FLOAT_X, cy, COIN_R, rim)
    FillCircle(FLOAT_X - 2, cy - 2, 2, hi)
    SetTextColor(rgb(v, v, math.floor(v * 0.85)))
    DrawString(fl.s, FLOAT_X + COIN_R + 4, cy - 5)
  end
end

if ms < 4000 then
  SetTextColor(TIP_TXT)
  DrawString("stick/touch walk, blow lights", 70, 178)
  DrawString("lower-left tap / stick press: shading", 40, 192)
end

if SetZBufferEnabled then
  local zb = zBufTapZone
  FillRect(zb[1], zb[2], zb[3], zb[4], HUD_BG)
  DrawRect(zb[1], zb[2], zb[3], zb[4], zBufOn and ZBG_ON or ZBG_OFF)
  SetTextColor(zBufOn and ZTXT_ON or ZTXT_OFF)
  SetTextSize(1)
  DrawString("Z", zb[1] + 8, zb[2] + 4)
end

if SetLightBlockMode then
  local bk = blockTapZone
  DrawRect(bk[1], bk[2], bk[3], bk[4], BLK_BG)
  SetTextColor(BLK_TXT)
  SetTextSize(1)
  DrawString(blockTest == 0 and "B1" or (blockTest == 1 and "B3" or (blockTest == 2 and "B4" or "B5")), bk[1] + 6, bk[2] + 4)
end

if DEBUG then
  local win = math.floor((Ms or 0) / 500)
  if win ~= dbgWin then
    if dbgFrames > 0 then
      SerialPrintln(string.format("dbg jx=%.2f jy=%.2f tx=%d ty=%d touch=%d press=%s px=%.1f pz=%.1f yaw=%.1f mag=%.2f gx=%d gz=%d recs=%d pool=%s",
        jx, jy, tx, ty, touching and 1 or 0, tostring(Pressure or -1), px, pz, yaw, mag, snapGX, snapGZ, recCount, poolDbg))
      SerialPrintln("dbg cells: " .. nearestCells())
    end
    dbgWin = win
    dbgSumMs = 0
    dbgFrames = 0
    dbgMaxMs = 0
    dbgMinMs = 1000000
  end
end