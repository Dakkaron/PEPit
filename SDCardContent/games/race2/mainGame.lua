dt = MsDelta / 1000
if dt > MAX_DT then
  dt = MAX_DT
end

ZBX = 276
ZBY = 32
ZBW = 40
ZBH = 18
zbufOn = zbufOn == nil and true or zbufOn
if IsTapInZone(ZBX, ZBY, ZBW, ZBH) then
  zbufOn = not zbufOn
  SetZBufferEnabled(zbufOn)
end

lvlMotor = ProgLevel("motor")
lvlReifen = ProgLevel("reifen")
lvlAero = ProgLevel("aero")
steerLimit = STEER_LIMIT * (1 + STEER_STEP * lvlReifen)
steerRate = STEER_RATE * (1 + STEER_STEP * lvlReifen)
decayTau = DECAY_TAU * (1 + AERO_STEP * lvlAero)
boostK = BOOST_K * (1 + MOTOR_STEP * lvlMotor)

steer = 0
if IsJoystickPresent() then
  steer = GetJoystickX()
  if math.abs(steer) < DEADZONE then
    steer = 0
  elseif steer > 1 then
    steer = 1
  elseif steer < -1 then
    steer = -1
  end
end

if dt > 0 then
  wall = 0
  if lat >= LIMIT - CONTACT_EPS then
    wall = 1
  elseif lat <= -LIMIT + CONTACT_EPS then
    wall = -1
  end

  if wall ~= 0 then
    if onWall == 0 and hitT <= 0 then
      hits = hits + 1
      kmh = kmh - HIT_DROP
      kick = -wall * KICK_V * MOTION_MUL
      hitT = HIT_COOLDOWN
    end
    hitSide = wall
    onWall = wall
    kmh = kmh * (1 - SCRAPE_K * dt)
  elseif math.abs(lat) < LIMIT - LEAVE_EPS then
    onWall = 0
  end

  c0 = chain[carSeg]
  sgn = SHAPES[c0.sh]
  wheelAng = steerLimit * steer
  if hitT > 0 then
    target = -hitSide * KNOCK_DEG
    rate = KNOCK_RATE
    d = target - ang
    step = rate * dt
    if d > step then
      d = step
    elseif d < -step then
      d = -step
    end
  elseif onWall == 0 or onWall * steer <= 0 then
    d = steerRate * steer * dt
  else
    d = 0
  end

  v = kmh / 3.6 * UNITS_M
  m = v * MOTION_MUL
  rad = ang / DEG
  if kick ~= 0 then
    kick = kick * math.exp(-dt / KICK_TAU)
    if math.abs(kick) < 0.01 then
      kick = 0
    end
  end
  fac = 1
  if sgn ~= 0 then
    fac = R / (R - sgn * lat)
  end
  ds = m * math.cos(rad) * fac * dt
  lat = lat + (m * math.sin(rad) + kick) * dt
  if lat > LIMIT then
    lat = LIMIT
  elseif lat < -LIMIT then
    lat = -LIMIT
  end
  s = s + ds

  ang = ang + d - sgn * A_DEG * ds / L
  if ang > steerLimit then
    ang = steerLimit
  elseif ang < -steerLimit then
    ang = -steerLimit
  end

  hitT = hitT - dt
  kmh = kmh * math.exp(-dt / decayTau)
  if kmh > KMH_MAX then
    kmh = KMH_MAX
  elseif kmh < KMH_FLOOR then
    kmh = KMH_FLOOR
  end

  if CurrentlyBlowing then
    if not wasBlowing then
      wasBlowing = true
      bHold = 0
      bTotal = 0
    end
    bTotal = bTotal + dt
    if Pressure >= TURBO_PCT then
      bHold = bHold + dt
    end
  else
    wasBlowing = false
  end

  if NewRepetition and LastBlowStatus == 1 then
    boostPend = boostPend + boostK * (TargetDurationMs or 0)
    flash = 900
    if bTotal > 0 and bHold / bTotal >= TURBO_HOLD then
      boostPend = boostPend + boostK * (TargetDurationMs or 0) * TURBO_EXTRA
      turboFlash = 900
    end
    local tt = TaskType or 0
    local ct = CumulatedTaskNumber or 0
    if ct ~= lastTaskCt then
      lastTaskCt = ct
      taskSucc = 0
    end
    taskSucc = taskSucc + 1
    if not rivalDone and taskSucc == 2 then
      local chance = (tt == 5 or tt == 6) and 0.9 or 0.7
      if math.random() < chance then
        rivalDone = true
        rivalPhase = 1
        rivaleT = RIVALE_MS
      end
    end
  end
  if boostPend > 0 then
    local add = boostPend * dt / BOOST_RAMP
    if add >= boostPend then
      add = boostPend
    end
    boostPend = boostPend - add
    kmh = kmh + add
  end
  if lockT > 0 then
    lockT = lockT - dt
    kmh = 88
    skidTick = skidTick - dt
    if skidTick <= 0 then
      skidTick = 0.08
      local ch = math.cos(heading or 0)
      local sh = math.sin(heading or 0)
      for sg = -1, 1, 2 do
        local ox = sg * HR[1]
        local oz = HR[3]
        local x = (wx or 0) + ox * ch + oz * sh
        local z = (wz or 0) - ox * sh + oz * ch
        for _, sm in pairs(skidPool) do
          if sm.life <= 0 then
            sm.life = 1.2
            HideEntity(sm.ent, 0)
            PositionEntity(sm.ent, x, 0.02, z)
            RotateEntity(sm.ent, 0, heading or 0, 0)
            break
          end
        end
      end
    end
  end
  for _, sm in pairs(skidPool) do
    if sm.life > 0 then
      sm.life = sm.life - dt
      if sm.life <= 0 then
        sm.life = 0
        HideEntity(sm.ent, 1)
      else
        local k = sm.life / 1.2
        EntityEmissive(sm.ent, math.floor(255 * k), math.floor(120 * k), math.floor(20 * k))
      end
    end
  end
  if westStage == 1 then
    fadeK = fadeK - dt / 0.8
    if fadeK <= 0 then
      fadeK = 0
      enterWest()
      westStage = 3
    end
  elseif westStage == 3 then
    fadeK = fadeK + dt / 0.8
    if fadeK >= 1 then
      fadeK = 1
      westStage = 2
    end
  elseif westStage == 4 then
    if westBurntTex < 0 then
      westBurntTex = LoadTexture("models/track_west_burnt.bmp")
      for _, m in pairs(segMesh) do
        SetMeshTexture(m, westBurntTex)
      end
      SetMeshTexture(cpMesh, westBurntTex)
    end
    fadeK = fadeK - dt / 0.8
    if fadeK <= 0 then
      fadeK = 0
      exitWest()
      westStage = 5
    end
  elseif westStage == 5 then
    fadeK = fadeK + dt / 0.8
    if fadeK >= 1 then
      fadeK = 1
      westStage = 0
    end
  end
  if westStage > 0 then
    lightFaded = true
  end
  if lightFaded then
    AmbientLight(math.floor(AMB[1] * fadeK), math.floor(AMB[2] * fadeK), math.floor(AMB[3] * fadeK))
    if sun then
      FreeLight(sun)
    end
    sun = CreateLight(math.floor(SUNA[1] * fadeK), math.floor(SUNA[2] * fadeK), math.floor(SUNA[3] * fadeK), SUNA[4], SUNA[5], SUNA[6], 0, DIRECTIONALLIGHT)
    if westStage == 0 and fadeK >= 1 then
      lightFaded = false
    end
  end

  cpT = cpT + dt
  while s >= L do
    s = s - L
    carSeg = carSeg + 1
    if isCp(carSeg) then
      if lastT > 0 then
        df = cpT - lastT
        if df > 0 then
          flashD = "+" .. string.format("%.3f", df)
          flashC = HUD_RED
        elseif df < 0 then
          flashD = "-" .. string.format("%.3f", -df)
          flashC = HUD_BLUE
        else
          flashD = "+0.000"
          flashC = HUD_ON
        end
      else
        flashD = ""
      end
      flashT = cpT
      cpFlash = CP_FLASH
      tmin = cpT
      if tmin < CP_MIN_T then
        tmin = CP_MIN_T
      end
      lastGain = math.floor(CP_BASE * (westOn and MULT * 2 or MULT) / tmin)
      money = money + lastGain
      ProgAdd(lastGain)
      if not westOn and not westDone and kmh >= 82 and kmh <= 95 then
        westDone = true
        westStage = 1
        lockT = 4
      end
      if westOn and westStage == 2 then
        westCp = westCp - 1
        if westCp <= 0 then
          westStage = 4
        end
      end
      if raceOn then
        cpLeft = cpLeft - 1
        if cpLeft <= 0 then
          raceOn = false
          if rRef <= 0 then
            rRef = math.max(kmh + boostPend, RIVAL_REF_FLOOR)
          end
          if rC > carSeg * L + s then
            rivalPhase = 4
          else
            rivalPhase = 5
            winT = WIN_MS
            ProgAdd(250)
          end
        end
      end
      lastT = cpT
      cpT = 0
      floatGain = lastGain
      floatY = FLOAT_CAR_Y
      floatT = FLOAT_LIFE
    end
  end
  if floatT > 0 then
    floatT = floatT - dt * 1000
    floatY = floatY - FLOAT_RATE * dt
    if floatY < FLOAT_STOP then
      floatT = 0
    end
  end
  roll = (roll + (m * math.cos(rad) / WHEEL_R) * dt * DEG) % 360
  flash = flash - MsDelta
  cpFlash = cpFlash - MsDelta
  winT = winT - math.max(0, MsDelta)
  if winT < 0 then
    winT = 0
  end
  turboFlash = turboFlash - math.max(0, MsDelta)
  if turboFlash < 0 then
    turboFlash = 0
  end

end

ensureChain(carSeg + AHEAD)
prune()

for i = carSeg - BACK, carSeg + AHEAD do
  local c = chain[i]
  if c then
    if c.ent >= 0 then
      PositionEntity(c.ent, c.x, 0, c.z)
      RotateEntity(c.ent, 0, c.yaw, 0)
    end
    if c.bent and c.bent >= 0 then
      if westOn then
        HideEntity(c.bent, 1)
      else
        PositionEntity(c.bent, c.x, 0, c.z)
        RotateEntity(c.bent, 0, c.yaw, 0)
      end
    end
  end
end

c = chain[carSeg]
if c then
  sgn = SHAPES[c.sh]
  phi = A_RAD * s / L
  cp = math.cos(phi)
  sp = math.sin(phi)
  if sgn == 0 then
    lx = lat
    lz = s
  else
    lx = sgn * R * (1 - cp) + lat * cp
    lz = R * sp - lat * sgn * sp
  end
  yaw0 = c.yaw / DEG
  wx = c.x + lx * math.cos(yaw0) + lz * math.sin(yaw0)
  wz = c.z - lx * math.sin(yaw0) + lz * math.cos(yaw0)
  heading = c.yaw + sgn * A_DEG * s / L + ang
  PositionEntity(car, wx, 0, wz)
  RotateEntity(car, 0, heading, 0)

  camYaw = camYaw + (heading - camYaw) * math.min(1, CAM_LERP * dt)
  cy = camYaw / DEG
  PositionCamera(cam, wx - math.sin(cy) * CAM_BACK, CAM_HIGH, wz - math.cos(cy) * CAM_BACK)
  RotateCamera(cam, CAM_PITCH, camYaw, 0)
end

if rivalPhase == 1 then
  rivaleT = rivaleT - MsDelta
  if rivaleT <= 0 then
    rivalPhase = 2
    rC = carSeg * L + s - 30
    rLat = lat
    rLane = lat >= 0 and -1 or 1
    rKmh = kmh + boostPend + RIVAL_OVER_KMH
    EntityColor(rivalEnt, 120, 160, 235)
    HideEntity(rivalEnt, 0)
    for _, w in pairs({rwFL, rwFR, rwRL, rwRR}) do
      HideEntity(w, 0)
    end
    raceOn = true
  end
elseif rivalPhase > 1 then
  rv = rKmh / 3.6 * UNITS_M * MOTION_MUL
  rC = rC + rv * dt
  pC = carSeg * L + s
  RotateEntity(rwFL, roll, 0, 0)
  RotateEntity(rwFR, roll, 0, 0)
  RotateEntity(rwRL, roll, 0, 0)
  RotateEntity(rwRR, roll, 0, 0)
  if rivalPhase == 2 then
    rLat = rLat + (rLane * RIVAL_LANE - rLat) * math.min(1, 3 * dt)
    if rC - pC > 15 then
      rivalPhase = 3
      rRef = math.max(kmh + boostPend, RIVAL_REF_FLOOR)
    end
  elseif rivalPhase == 3 then
    if rSlowT > 0 then
      rSlowT = rSlowT - dt
    end
    tgt = rRef * RIVAL_CRUISE * (rSlowT > 0 and 0.5 or 1)
    rKmh = rKmh + (tgt - rKmh) * math.min(1, dt / 1.2)
    rLat = rLat + (rLane * RIVAL_LANE - rLat) * math.min(1, 3 * dt)
    if math.abs(rC - pC) < 5.8 and math.abs(rLat - lat) < 2.5 then
      rKickV = rLat - lat >= 0 and 6 or -6
      rSlowT = 0.8
    end
    rLat = rLat + rKickV * dt
    if rKickV ~= 0 then
      rKickV = rKickV * math.exp(-dt / 0.3)
      if math.abs(rKickV) < 0.1 then
        rKickV = 0
      end
    end
  elseif rivalPhase == 4 then
    rKmh = rKmh + (rRef + RIVAL_FLEE_ADD - rKmh) * math.min(1, dt / 0.8)
    if rC - pC > RIVAL_DESPAWN_F then
      HideEntity(rivalEnt, 1)
      for _, w in pairs({rwFL, rwFR, rwRL, rwRR}) do
        HideEntity(w, 1)
      end
      rivalPhase = 0
    end
  elseif rivalPhase == 5 then
    rKmh = rKmh * math.exp(-dt / 0.6)
    if pC - rC > RIVAL_DESPAWN_B then
      HideEntity(rivalEnt, 1)
      for _, w in pairs({rwFL, rwFR, rwRL, rwRR}) do
        HideEntity(w, 1)
      end
      rivalPhase = 0
    end
  end
  if rLat > LIMIT - 1 then
    rLat = LIMIT - 1
  elseif rLat < -(LIMIT - 1) then
    rLat = -(LIMIT - 1)
  end
  ri = math.floor(rC / L)
  ci = chain[ri]
  if ci then
    rs = rC - ri * L
    sgn2 = SHAPES[ci.sh]
    cp2 = math.cos(A_RAD * rs / L)
    sp2 = math.sin(A_RAD * rs / L)
    if sgn2 == 0 then
      lx2 = rLat
      lz2 = rs
    else
      lx2 = sgn2 * R * (1 - cp2) + rLat * cp2
      lz2 = R * sp2 - rLat * sgn2 * sp2
    end
    yaw2 = ci.yaw / DEG
    wx2 = ci.x + lx2 * math.cos(yaw2) + lz2 * math.sin(yaw2)
    wz2 = ci.z - lx2 * math.sin(yaw2) + lz2 * math.cos(yaw2)
    PositionEntity(rivalEnt, wx2, 0, wz2)
    RotateEntity(rivalEnt, 0, ci.yaw + sgn2 * A_DEG * rs / L, 0)
  end
end

RotateEntity(wFL, roll, wheelAng, 0)
RotateEntity(wFR, roll, wheelAng, 0)
RotateEntity(wRL, roll, 0, 0)
RotateEntity(wRR, roll, 0, 0)

skyOff = math.fmod(-camYaw * SKY_RATE, SKY_W)
if skyOff < 0 then
  skyOff = skyOff + SKY_W
end
off = math.floor(skyOff)
DrawSprite(SSky, off, 0)
if off > 0 then
  DrawSprite(SSky, off - SKY_W, 0)
end
RenderWorld()

FillRect(0, 0, 320, HUD_BAR_H, HUD_BAR_BG)
SetTextSize(1)
SetTextColor(HUD_ON)
SetTextDatum(1)
DrawString(string.format("%.3f", cpT), HUD_CX, HUD_BAR_Y)
if raceOn then
  DrawString("CP " .. cpLeft, 240, HUD_BAR_Y)
end
SetTextDatum(2)
DrawString(CAT.currency .. ProgNum(ProgBalance()), HUD_RIGHT, HUD_BAR_Y)

FillRect(ZBX, ZBY, ZBW, ZBH, rgb(26, 28, 34))
DrawRect(ZBX, ZBY, ZBW, ZBH, rgb(60, 65, 74))
if zbufOn then
  SetTextColor(rgb(120, 220, 120))
else
  SetTextColor(rgb(150, 158, 170))
end
DrawString("ZBUF", ZBX + 4, ZBY + 5)

if cpFlash > 0 then
  SetTextSize(2)
  SetTextDatum(1)
  hs = string.format("%.3f", flashT)
  DrawOutlined(hs, HUD_CX - FONT_ADV2 * #flashD / 2, HUD_CY, HUD_ON)
  if flashD ~= "" then
    DrawOutlined(flashD, HUD_CX + FONT_ADV2 * #hs / 2, HUD_CY, flashC)
  end
end
if turboFlash > 0 then
  SetTextSize(2)
  SetTextDatum(1)
  DrawOutlined("TURBO", HUD_CX, 62, BOOST_ON)
  SetTextDatum(0)
end
if rivaleT > 0 then
  SetTextSize(3)
  SetTextDatum(1)
  DrawOutlined("RIVALE", HUD_CX, 96, HUD_ON)
  SetTextSize(1)
  SetTextDatum(0)
end
if winT > 0 then
  SetTextSize(3)
  SetTextDatum(1)
  DrawOutlined("GEWONNEN +250", HUD_CX, 96, FLOAT_ON)
  SetTextSize(1)
  SetTextDatum(0)
end

if floatT > 0 then
  SetTextSize(2)
  SetTextColor(FLOAT_ON)
  SetTextDatum(1)
  DrawString("+€" .. floatGain, HUD_CX, floatY)
end

SetTextDatum(0)
SetTextSize(1)
SetTextColor(rgb(236, 240, 245))
drawSpeedo(math.floor(kmh), flash > 0)
