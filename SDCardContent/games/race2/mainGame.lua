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
  end
  if boostPend > 0 then
    local add = boostPend * dt / BOOST_RAMP
    if add >= boostPend then
      add = boostPend
    end
    boostPend = boostPend - add
    kmh = kmh + add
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
      lastGain = math.floor(CP_BASE * MULT / tmin)
      money = money + lastGain
      ProgAdd(lastGain)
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
      PositionEntity(c.bent, c.x, 0, c.z)
      RotateEntity(c.bent, 0, c.yaw, 0)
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
