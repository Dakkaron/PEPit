DEBUG = false

GROUND_SNAP = 64
MESH_TOTAL = 15
CAM_H = 115
CAM_BACK = 150
CAM_PITCH = -34
CAM_ZOOM = 1.0
CAM_NEAR = 20
CAM_FAR = 780
VP_X = 0
VP_Y = 30
VP_W = 320
VP_H = 145
WALK_SPEED = 95
TURN_RATE = 800
BANK_CUP = 0.25
BANK_MAX = 6
BOB_AMP = 1.8
IDLE_LEVEL = 0.30
FLAME_SY0 = 1.05
FLAME_SY1 = 2.00
FLAME_SZ0 = 0.85
FLAME_SZ1 = 1.60
FLAME_PART_N = 18
FLAME_PART_T = 500
FLAME_PART_SPAWN = 0.06
FLAME_PART_BLOW_SPAWN = 0.04
FLAME_PART_SP0 = 30
FLAME_PART_SP1 = 15
FLAME_PART_SZ0 = 6.5
FLAME_PART_SZ1 = 3.5
FLAME_KEY_COLOR = 0x000000
TORCH_BBG_H = 17.0
TORCH_BBG_WF = 0.60
DRAGON_SCALE = 0.47
MOUTH_Y = 2.6 * DRAGON_SCALE
MOUTH_Z = 30.0 * DRAGON_SCALE
GROUND_TILE = 64.0
FLAME_PART_WALK = 0.55
FLAME_PART_DRIFT = 12
TORCH_FLAME_N = 3
START_CLEAR2 = 10000
DEMO_TORCH_X = 40
DEMO_TORCH_Z = -45
TAIL_PIV_Y = 16 * DRAGON_SCALE
TAIL_PIV_Z = -24 * DRAGON_SCALE
HIP_X = 17 * DRAGON_SCALE
HIP_Y = 27 * DRAGON_SCALE
HIP_Z = -6 * DRAGON_SCALE
SH_X = 19 * DRAGON_SCALE
SH_Y = 30 * DRAGON_SCALE
SH_Z = 14 * DRAGON_SCALE
WING_X = 19 * DRAGON_SCALE
WING_Y = 30 * DRAGON_SCALE
WING_Z = 14 * DRAGON_SCALE
WING_REST = 4
WING_FLAP_WALK = 5
WING_FLAP_IDLE = 3
WING_FLAP_BLOW = 18
WING_PITCH = 5
NECK_Y = 34 * DRAGON_SCALE
NECK_Z = 26 * DRAGON_SCALE
FLAME_Y = -0.64 * DRAGON_SCALE
FLAME_Z = 22.3 * DRAGON_SCALE
FLAME_LIGHT_Y = 20 * DRAGON_SCALE
FLAME_LIGHT_Z = 10 * DRAGON_SCALE
FLAME_LIGHT_DY = 5.0
FLAME_LIGHT_DZ = 8.0
LEG_AMP = 26
ARM_AMP = 20
TAIL_AMP = 12
LEG_SPREAD = 7
ARM_SPREAD = 6
PHASE_RATE = 0.014 * 2 * math.pi
INPUT_SX = 1
INPUT_SZ = -1
TOUCH_CX = 160
TOUCH_CY = 103
TOUCH_DEAD = 18
TOUCH_SCALE = 90
AMBIENT_BASE_R = 12
AMBIENT_BASE_G = 14
AMBIENT_BASE_B = 22
PRESSURE_FULL = 100
LIGHT_R = 235
LIGHT_G = 125
LIGHT_B = 45
LIGHT_RANGE0 = 62
LIGHT_DRANGE = 135
CELL = 132
TORCH_P = 0.78
CHEST_P = 0.81
ACTIVATE_R = 560
PRUNE_R = 950
CELL_SCAN = 5
VIEW_ROW_TOP = 30
VIEW_ROW_BOT = 174
VIEW_TAN_TOP = 0.827
VIEW_TAN_BOT = 0.266
VIEW_LAT = 2.2
VIEW_KEEP_LO = -140
HASH10 = 0x7C15
HASH11 = 0x7F4A
HASH12 = 0x79B9
HASH13 = 0x9E37
HASH20 = 0xE5B9
HASH21 = 0x1CE4
HASH22 = 0x476D
HASH23 = 0xBF58
HASH30 = 0x11EB
HASH31 = 0x1331
HASH32 = 0x49BB
HASH33 = 0x94D0
TORCH_POOL = 6
TORCH_SEP2 = 36100
TORCH_EVICT2 = 22500
TORCH_FLAME_DX = {0, -2.4, 2.2}
TORCH_FLAME_DY = {0.50, 0.30, 0.82}
TORCH_FLAME_HW = {1.00, 0.62, 0.44}
TORCH_FLAME_HH = {1.00, 0.66, 0.55}
TORCH_BOWL_Y = 25
TORCH_HIT_TOP = 22
TORCH_LIGHT_Y = 26
TORCH_LIGHT_R = LIGHT_R
TORCH_LIGHT_G = LIGHT_G
TORCH_LIGHT_B = LIGHT_B
TORCH_RANGE = 500
HIT_TORCH0 = 20
HIT_TORCH1 = 26
HIT_CHEST0 = 44
HIT_CHEST1 = 30
CHEST_TOP = 20
CHEST_YAW = 180
CHEST_SY = 0.75
RUBBLE_CELL = 44
RUBBLE_P = 0.60
RUBBLE_POOL = 12
RUBBLE_SCAN = 4
RUBBLE_PRUNE = 350
RUBBLE_ENTER = 8
RUBBLE_KEEP = 100
RUBBLE_SEED_MUL = 1664525
RUBBLE_SEED_ADD = 1013904223
RUBBLE_SEED_WRAP = 16777216
GOLD_Y = 0
REWARD_TORCH = 2
REWARD_CHEST = 15
FLASH_R = 165
FLASH_G = 160
FLASH_B = 175
FLASH_UP = 380
FLASH_HOLD = 1500
FLASH_DOWN = 1400
FLOAT_MS = 2000
FLOAT_X = 150
FLOAT_Y0 = 104
FLOAT_RISE = 52
COIN_R = 5
FLAME_TIP_Z = 11.75
FLAME_TIP_Y = 2.2
GOLD_FLASH = 235

meshCount = 0
texCount = 0
entityCount = 0
meshFail = 0
texFail = 0

function rgb(r, g, b)
  return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
end

HUD_BG = rgb(16, 22, 34)
HUD_LINE = rgb(112, 92, 40)
HUD_MONEY = rgb(255, 226, 142)
COIN_FILL = rgb(214, 170, 62)
COIN_RIM = rgb(128, 96, 34)
COIN_HI = rgb(246, 216, 126)
SHADE_TXT = rgb(140, 190, 255)
TIP_TXT = rgb(210, 210, 210)
ZBG_ON = rgb(120, 200, 130)
ZBG_OFF = rgb(96, 96, 104)
ZTXT_ON = rgb(150, 255, 165)
ZTXT_OFF = rgb(140, 140, 148)
BLK_BG = rgb(96, 96, 104)
BLK_TXT = rgb(255, 200, 120)

function mul6(a0, a1, a2, a3, b0, b1, b2, b3)
  local p = a0 * b0
  local o0 = p & 0xFFFF
  local car = p >> 16
  p = a1 * b0
  local lo = p & 0xFFFF
  local hi = p >> 16
  p = a0 * b1
  lo = lo + (p & 0xFFFF)
  hi = hi + (p >> 16)
  lo = lo + car
  local o1 = lo & 0xFFFF
  car = (lo >> 16) + hi
  p = a2 * b0
  lo = p & 0xFFFF
  hi = p >> 16
  p = a1 * b1
  lo = lo + (p & 0xFFFF)
  hi = hi + (p >> 16)
  p = a0 * b2
  lo = lo + (p & 0xFFFF)
  hi = hi + (p >> 16)
  lo = lo + car
  local o2 = lo & 0xFFFF
  car = (lo >> 16) + hi
  p = a3 * b0
  lo = p & 0xFFFF
  hi = p >> 16
  p = a2 * b1
  lo = lo + (p & 0xFFFF)
  hi = hi + (p >> 16)
  p = a1 * b2
  lo = lo + (p & 0xFFFF)
  hi = hi + (p >> 16)
  p = a0 * b3
  lo = lo + (p & 0xFFFF)
  hi = hi + (p >> 16)
  lo = lo + car
  local o3 = lo & 0xFFFF
  return o0, o1, o2, o3
end

function hashLimbs(cx, cz, salt)
  local key = cx + cz * 4096
  local k0 = key & 0xFFFF
  local k1 = (key >> 16) & 0xFFFF
  local k2 = 0
  local k3 = 0
  if key < 0 then
    k2 = 0xFFFF
    k3 = 0xFFFF
  end
  local n = salt + 1
  local p = HASH10 * n
  local z0 = (p + k0) & 0xFFFF
  local car = (p + k0) >> 16
  p = HASH11 * n
  local z1 = (p + k1 + car) & 0xFFFF
  car = (p + k1 + car) >> 16
  p = HASH12 * n
  local z2 = (p + k2 + car) & 0xFFFF
  car = (p + k2 + car) >> 16
  p = HASH13 * n
  local z3 = (p + k3 + car) & 0xFFFF
  z0 = z0 ~ ((z1 >> 14) | ((z2 & 0x3FFF) << 2))
  z1 = z1 ~ ((z2 >> 14) | ((z3 & 0x3FFF) << 2))
  z2 = z2 ~ (z3 >> 14)
  z0, z1, z2, z3 = mul6(z0, z1, z2, z3, HASH20, HASH21, HASH22, HASH23)
  z0 = z0 ~ ((z1 >> 11) | ((z2 & 0x7FF) << 5))
  z1 = z1 ~ ((z2 >> 11) | ((z3 & 0x7FF) << 5))
  z2 = z2 ~ (z3 >> 11)
  z0, z1, z2, z3 = mul6(z0, z1, z2, z3, HASH30, HASH31, HASH32, HASH33)
  z0 = z0 ~ ((z1 >> 15) | ((z2 & 0x7FFF) << 1))
  z1 = z1 ~ ((z2 >> 15) | ((z3 & 0x7FFF) << 1))
  z2 = z2 ~ (z3 >> 15)
  return z0, z1, z2, z3
end

function rand01(cx, cz, salt)
  local _, _, z2, z3 = hashLimbs(cx, cz, salt)
  return ((z3 << 8) | (z2 >> 8)) / 16777216.0
end

function cellKey(cx, cz)
  return (cx % 4096 + 4096) % 4096 + cz * 4096
end

recs = {}
recCount = 0
recMax = 0
snapGX = 0
snapGZ = 0
dbgWin = -1
dbgSumMs = 0
dbgFrames = 0
dbgMaxMs = 0
dbgMinMs = 1000000

function makeCell(cx, cz)
  local r1 = rand01(cx, cz, 1)
  local kind = 0
  if r1 < TORCH_P then
    kind = 1
  elseif r1 < CHEST_P then
    kind = 2
  end
  local x = 0
  local z = 0
  if kind > 0 then
    x = (cx + 0.20 + 0.60 * rand01(cx, cz, 2)) * CELL
    z = (cz + 0.20 + 0.60 * rand01(cx, cz, 3)) * CELL
  end
  if kind > 0 and x * x + z * z < START_CLEAR2 then
    kind = 0
    x = 0
    z = 0
  end
  local key = cellKey(cx, cz)
  local rec = {cx = cx, cz = cz, x = x, z = z, kind = kind, lit = false, opened = false, slot = 0, shown = 0, seen = 0}
  recs[key] = rec
  recCount = recCount + 1
  if recCount > recMax then
    recMax = recCount
  end
  if kind > 0 then
    SerialPrintln(string.format("dragon cell: cx=%d cz=%d kind=%d x=%.2f z=%.2f", cx, cz, kind, x, z))
  end
  return rec
end

function updateCells()
  local c0x = math.floor(px / CELL)
  local c0z = math.floor(pz / CELL)
  if c0x == lastCCX and c0z == lastCCZ then return end
  lastCCX = c0x
  lastCCZ = c0z
  local ar2 = ACTIVATE_R * ACTIVATE_R
  for cz = c0z - CELL_SCAN, c0z + CELL_SCAN do
    for cx = c0x - CELL_SCAN, c0x + CELL_SCAN do
      local dx = (cx + 0.5) * CELL - px
      local dz = (cz + 0.5) * CELL - pz
      if dx * dx + dz * dz <= ar2 and not recs[cellKey(cx, cz)] then
        makeCell(cx, cz)
      end
    end
  end
end

function pruneCells()
  local pr2 = PRUNE_R * PRUNE_R
  for key, rec in pairs(recs) do
    local dx = (rec.cx + 0.5) * CELL - px
    local dz = (rec.cz + 0.5) * CELL - pz
    if dx * dx + dz * dz > pr2 then
      recs[key] = nil
      recCount = recCount - 1
    end
  end
end

function nearestCells()
  local cand = {}
  for _, rec in pairs(recs) do
    if rec.kind > 0 then
      local dx = (rec.cx + 0.5) * CELL - px
      local dz = (rec.cz + 0.5) * CELL - pz
      rec.d2 = dx * dx + dz * dz
      cand[#cand + 1] = rec
    end
  end
  table.sort(cand, function(a, b) return a.d2 < b.d2 end)
  local s = ""
  for i = 1, math.min(3, #cand) do
    local rec = cand[i]
    s = s .. string.format("cx=%d cz=%d kind=%d x=%.1f z=%.1f | ", rec.cx, rec.cz, rec.kind, rec.x, rec.z)
  end
  return s
end

function loadModel(name, fallback)
  local m = LoadMesh("models/" .. name .. ".obj")
  if m < 0 then
    meshFail = meshFail + 1
    SerialPrintln("dragon: LoadMesh FAILED for models/" .. name .. ".obj, fallback=" .. fallback)
    if fallback == 1 then
      m = CreateQuad(128, 128)
    elseif fallback == 2 then
      m = CreateSphere(18, 10)
    else
      m = CreateCube()
    end
  else
    meshCount = meshCount + 1
  end
  return m
end

function loadTex(path)
  local t = LoadTexture(path)
  if t < 0 then
    texFail = texFail + 1
    SerialPrintln("dragon: LoadTexture FAILED for " .. path)
  else
    texCount = texCount + 1
  end
  return t
end

function newEnt(mesh)
  local e = CreateEntity(mesh)
  if e >= 0 then
    entityCount = entityCount + 1
  end
  return e
end

function newPivot()
  local p = CreatePivot()
  if p >= 0 then
    entityCount = entityCount + 1
  end
  return p
end

bodyMesh = loadModel("dragon_body", 2)
tailMesh = loadModel("dragon_tail", 3)
headMesh = loadModel("dragon_head", 2)
armMesh = loadModel("dragon_arm", 2)
legMesh = loadModel("dragon_leg", 2)
wingLMesh = loadModel("dragon_wing_l", 2)
wingRMesh = loadModel("dragon_wing_r", 2)
torchMesh = loadModel("torch", 1)
chestClosedMesh = loadModel("chest_closed", 1)
chestOpenMesh = loadModel("chest_open", 1)
goldMesh = loadModel("gold_pile", 3)
rubbleAMesh = loadModel("rubble_a", 3)
rubbleBMesh = loadModel("rubble_b", 3)
rubbleCMesh = loadModel("rubble_c", 3)
rubbleDMesh = loadModel("rubble_d", 3)

texSkin = loadTex("gfx/skin.bmp")
texWood = loadTex("gfx/wood.bmp")
texFlameSprite = loadTex("gfx/flame_sprite.bmp")
texGround = loadTex("gfx/ground.bmp")
texGroundNormal = -1
if SetPlaneNormalTexture then
  texGroundNormal = loadTex("gfx/ground_normal.bmp")
end

if texSkin >= 0 then
  SetMeshTexture(bodyMesh, texSkin)
  SetMeshTexture(tailMesh, texSkin)
  SetMeshTexture(headMesh, texSkin)
  SetMeshTexture(armMesh, texSkin)
  SetMeshTexture(legMesh, texSkin)
  SetMeshTexture(wingLMesh, texSkin)
  SetMeshTexture(wingRMesh, texSkin)
end
if texWood >= 0 then
  SetMeshTexture(torchMesh, texWood)
  SetMeshTexture(chestClosedMesh, texWood)
  SetMeshTexture(chestOpenMesh, texWood)
end
SetMeshEmissive(goldMesh, 235, 185, 70)
SetMeshEmissive(bodyMesh, 34, 38, 46)
SetMeshEmissive(tailMesh, 34, 38, 46)
SetMeshEmissive(headMesh, 38, 42, 50)
SetMeshEmissive(armMesh, 34, 38, 46)
SetMeshEmissive(legMesh, 34, 38, 46)
SetMeshEmissive(wingLMesh, 165, 115, 72)
SetMeshEmissive(wingRMesh, 165, 115, 72)

px = 0
pz = 0
yaw = 180
bank = 0
phase = 0
flameLevel = IDLE_LEVEL
money = PrefsGetInt("money", 0)
torchKills = PrefsGetInt("torchKills", 0)
chestsOpened = PrefsGetInt("chestsOpened", 0)
floats = {}
flashT = -1
pendingFloat = 0
tipX = 0
tipY = 0
tipZ = 0
syaw = 0
cyaw = -1
poolDbg = ""

root = newPivot()
bodyEnt = newEnt(bodyMesh)
LinkEntity(bodyEnt, root)
PositionEntity(bodyEnt, 0, 0, 0)
EntityColor(bodyEnt, 215, 220, 235)

tailPivot = newPivot()
PositionEntity(tailPivot, 0, TAIL_PIV_Y, TAIL_PIV_Z)
LinkEntity(tailPivot, root)
tailEnt = newEnt(tailMesh)
PositionEntity(tailEnt, 0, 0, 0)
LinkEntity(tailEnt, tailPivot)
EntityColor(tailEnt, 222, 228, 240)

hipL = newPivot()
PositionEntity(hipL, -HIP_X, HIP_Y, HIP_Z)
LinkEntity(hipL, root)
legLEnt = newEnt(legMesh)
PositionEntity(legLEnt, 0, 0, 0)
LinkEntity(legLEnt, hipL)
EntityColor(legLEnt, 228, 234, 246)

hipR = newPivot()
PositionEntity(hipR, HIP_X, HIP_Y, HIP_Z)
LinkEntity(hipR, root)
legREnt = newEnt(legMesh)
PositionEntity(legREnt, 0, 0, 0)
LinkEntity(legREnt, hipR)
EntityColor(legREnt, 228, 234, 246)

shoulderL = newPivot()
PositionEntity(shoulderL, -SH_X, SH_Y, SH_Z)
LinkEntity(shoulderL, root)
armLEnt = newEnt(armMesh)
PositionEntity(armLEnt, 0, 0, 0)
LinkEntity(armLEnt, shoulderL)
EntityColor(armLEnt, 232, 238, 250)

shoulderR = newPivot()
PositionEntity(shoulderR, SH_X, SH_Y, SH_Z)
LinkEntity(shoulderR, root)
armREnt = newEnt(armMesh)
PositionEntity(armREnt, 0, 0, 0)
LinkEntity(armREnt, shoulderR)
EntityColor(armREnt, 232, 238, 250)

wingLPivot = newPivot()
PositionEntity(wingLPivot, -WING_X, WING_Y, WING_Z)
LinkEntity(wingLPivot, root)
wingLEnt = newEnt(wingLMesh)
PositionEntity(wingLEnt, 0, 0, 0)
LinkEntity(wingLEnt, wingLPivot)
EntityColor(wingLEnt, 224, 230, 242)

wingRPivot = newPivot()
PositionEntity(wingRPivot, WING_X, WING_Y, WING_Z)
LinkEntity(wingRPivot, root)
wingREnt = newEnt(wingRMesh)
PositionEntity(wingREnt, 0, 0, 0)
LinkEntity(wingREnt, wingRPivot)
EntityColor(wingREnt, 224, 230, 242)

neckPivot = newPivot()
PositionEntity(neckPivot, 0, NECK_Y, NECK_Z)
LinkEntity(neckPivot, root)
headEnt = newEnt(headMesh)
PositionEntity(headEnt, 0, 0, 0)
LinkEntity(headEnt, neckPivot)
EntityColor(headEnt, 238, 242, 252)

flameLight = CreateLight(LIGHT_R, LIGHT_G, LIGHT_B, 0, FLAME_LIGHT_Y, FLAME_LIGHT_Z, math.floor(LIGHT_RANGE0 + LIGHT_DRANGE * IDLE_LEVEL), POINTLIGHT)
if flameLight >= 0 then
  entityCount = entityCount + 1
  LinkEntity(flameLight, headEnt)
end

particleBB = {}
particleAge = {}
particlePosX = {}
particlePosZ = {}
particleY0 = {}
particleVelX = {}
particleVelZ = {}
particleSize = {}
particleSpin = {}
particleWob = {}
fanIdx = 0
particleSpawnNext = 0
if texFlameSprite >= 0 then
  for i = 1, FLAME_PART_N do
    particleBB[i] = CreateBillboard(texFlameSprite, FLAME_KEY_COLOR, 0)
    particleAge[i] = -1
    if particleBB[i] >= 0 then
      HideBillboard(particleBB[i], 1)
    end
  end
  if particleBB[1] < 0 then
    SerialPrintln("dragon init: CreateBillboard FAILED for flame particles")
  end
end

groundEnt = -1
groundFallbackMesh = -1
if CreatePlane then
  groundEnt = CreatePlane(texGround, -1, 1, 400)
end
if groundEnt >= 0 then
  entityCount = entityCount + 1
  ScaleEntity(groundEnt, GROUND_SNAP, 1, GROUND_SNAP)
  if texGroundNormal >= 0 and SetPlaneNormalTexture then
    SetPlaneNormalTexture(groundEnt, texGroundNormal)
  end
else
  SerialPrintln("dragon: CreatePlane FAILED, ground falls back to mesh tile")
  local gm = LoadMesh("models/ground_tile.obj")
  if gm < 0 then
    gm = CreateQuad(128, 128)
  end
  groundEnt = newEnt(gm)
  groundFallbackMesh = gm
end

shadeMode = 5
shadeBtnPrev = false
shadeTapPrev = false
shadeTapZone = {0, 210, 80, 30}
zBufOn = true
zBufTapPrev = false
zBufTapZone = {272, 184, 44, 20}
blockTest = 3
blockTapPrev = false
blockTapZone = {276, 30, 44, 16}
BLOCK_TEST = {{2, 2, false, false}, {4, 4, true, false}, {4, 4, true, true}, {4, 4, true, false, true}}
SHADE_MODE = {0, 1, 2, 2, 2, 2, 3, 3, 3}
SHADE_NM = {-1, -1, -1, 0, 1, 2, 0, 1, 2}
SHADE_NAME = {"shade vertex", "shade hybrid", "shade pixel", "px nm off", "px nm bilinear", "px nm nearest", "px fp nm off", "px fp nm bilinear", "px fp nm nearest"}
nmMeshList = {bodyMesh, tailMesh, headMesh, armMesh, legMesh, wingLMesh, wingRMesh,
  torchMesh, chestClosedMesh, chestOpenMesh, goldMesh,
  rubbleAMesh, rubbleBMesh, rubbleCMesh, rubbleDMesh}
if groundFallbackMesh >= 0 then
  nmMeshList[#nmMeshList + 1] = groundFallbackMesh
end

function setNmState(state)
  local tex = -1
  if state > 0 and texGroundNormal >= 0 then
    tex = texGroundNormal
  end
  if SetMeshNormalTexture then
    for i = 1, #nmMeshList do
      SetMeshNormalTexture(nmMeshList[i], tex)
    end
  end
  if groundEnt >= 0 and SetPlaneNormalTexture then
    SetPlaneNormalTexture(groundEnt, tex)
  end
  if SetWorld3DNormalFilter then
    SetWorld3DNormalFilter(state == 2)
  end
end

if SetShadingMode then
  if shadeMode >= 2 then
    SetShadingMode(0)
  else
    SetShadingMode(SHADE_MODE[shadeMode + 1])
  end
end
if SetEntityShadingMode and groundEnt >= 0 and shadeMode >= 2 then
  SetEntityShadingMode(groundEnt, shadeMode >= 6 and 3 or 2)
end
local nmBoot = SHADE_NM[shadeMode + 1]
if nmBoot >= 0 then
  setNmState(nmBoot)
end
if SetLightBlockMode then
  local cfg = BLOCK_TEST[blockTest + 1]
  SetLightBlockMode(cfg[1], cfg[2], cfg[3] and true or false,
                    cfg[4] and true or false, cfg[5] and true or false)
end

function snapGrid()
  local gx = math.floor((px + GROUND_SNAP / 2) / GROUND_SNAP)
  local gz = math.floor((pz + GROUND_SNAP / 2) / GROUND_SNAP)
  snapGX = gx
  snapGZ = gz
  PositionEntity(groundEnt, gx * GROUND_SNAP, 0, gz * GROUND_SNAP)
end
snapGrid()

cam = CreateCamera()
SetViewport(VP_X, VP_Y, VP_W, VP_H)
CameraZoom(cam, CAM_ZOOM)
CameraRange(cam, CAM_NEAR, CAM_FAR)
PositionCamera(cam, px, CAM_H, pz - CAM_BACK)
RotateCamera(cam, CAM_PITCH, 0, 0)

AmbientLight(AMBIENT_BASE_R, AMBIENT_BASE_G, AMBIENT_BASE_B)

RotateEntity(neckPivot, -6 + 18 * IDLE_LEVEL, 0, 0)
if DEBUG then
  local ka = cellKey(-1, 1)
  local kb = cellKey(4095, 0)
  SerialPrintln(string.format("dragon init: cellkey k(-1,1)=%d k(4095,0)=%d collide=%s", ka, kb, tostring(ka == kb)))
  SerialPrintln(string.format("dragon init: hashchk %.6f %.6f %.6f %.6f", rand01(0, -1, 1), rand01(-1, -1, 1), rand01(-2, 0, 1), rand01(36, -5, 1)))
end
SerialPrintln("dragon init: meshes=" .. meshCount .. "/" .. MESH_TOTAL .. " fallbacks=" .. meshFail .. " textures=" .. texCount .. "/4 entities=" .. entityCount)

torchEnt = {}
torchLight = {}
torchFlameBB = {}
for s = 1, TORCH_POOL do
  torchEnt[s] = newEnt(torchMesh)
  HideEntity(torchEnt[s], 1)
  EntityColor(torchEnt[s], 215, 190, 160)
  torchFlameBB[s] = {-1, -1, -1}
  if texFlameSprite >= 0 then
    for k = 1, TORCH_FLAME_N do
      torchFlameBB[s][k] = CreateBillboard(texFlameSprite, FLAME_KEY_COLOR, 0)
      if torchFlameBB[s][k] >= 0 then
        SetBillboardEmissive(torchFlameBB[s][k], 205, 140, 55)
        HideBillboard(torchFlameBB[s][k], 1)
      end
    end
  end
  torchLight[s] = CreateLight(TORCH_LIGHT_R, TORCH_LIGHT_G, TORCH_LIGHT_B, 0, TORCH_LIGHT_Y, 0, TORCH_RANGE, POINTLIGHT)
  if torchLight[s] >= 0 then
    entityCount = entityCount + 1
    HideEntity(torchLight[s], 1)
  end
end
RUBBLE_VAR_MESH = {rubbleAMesh, rubbleBMesh, rubbleCMesh, rubbleDMesh}
RUBBLE_COL = {
  {90, 120, 215},
  {245, 190, 120},
  {105, 225, 240},
  {252, 245, 225},
}
RUBBLE_SLOT_VAR = {1, 1, 1, 1, 1, 2, 2, 2, 2, 3, 4, 4}

rubbleEnt = {}
rubbleShown = {}
rubbleVariant = {}
rubbleSeed = 0
for s = 1, RUBBLE_POOL do
  local v = RUBBLE_SLOT_VAR[s]
  rubbleVariant[s] = v
  rubbleEnt[s] = newEnt(RUBBLE_VAR_MESH[v])
  HideEntity(rubbleEnt[s], 1)
  local col = RUBBLE_COL[v]
  EntityColor(rubbleEnt[s], col[1], col[2], col[3])
  rubbleShown[s] = 0
end
chestClosedEnt = newEnt(chestClosedMesh)
chestOpenEnt = newEnt(chestOpenMesh)
goldEnt = newEnt(goldMesh)
HideEntity(chestClosedEnt, 1)
HideEntity(chestOpenEnt, 1)
HideEntity(goldEnt, 1)
EntityColor(chestClosedEnt, 215, 190, 150)
EntityColor(chestOpenEnt, 225, 200, 160)
EntityColor(goldEnt, 255, 214, 120)
RotateEntity(chestClosedEnt, 0, CHEST_YAW, 0)
RotateEntity(chestOpenEnt, 0, CHEST_YAW, 0)
RotateEntity(goldEnt, 0, CHEST_YAW, 0)
ScaleEntity(chestClosedEnt, 1, CHEST_SY, 1)
ScaleEntity(chestOpenEnt, 1, CHEST_SY, 1)
ScaleEntity(goldEnt, 1, CHEST_SY, 1)

torchCand = {}
torchShown = {}
for i = 1, TORCH_POOL do
  torchShown[i] = 0
end
chestShown = 0

demoTorch = {cx = math.floor(DEMO_TORCH_X / CELL), cz = math.floor(DEMO_TORCH_Z / CELL), x = DEMO_TORCH_X, z = DEMO_TORCH_Z, kind = 1, lit = true, opened = false, slot = 0, shown = 0, seen = 0}
recs[cellKey(demoTorch.cx, demoTorch.cz)] = demoTorch
recCount = recCount + 1
if recCount > recMax then
  recMax = recCount
end
SerialPrintln(string.format("dragon cell: cx=%d cz=%d kind=%d x=%.2f z=%.2f lit=1", demoTorch.cx, demoTorch.cz, demoTorch.kind, demoTorch.x, demoTorch.z))

function byD2(a, b)
  local da = a.d2 or ((a.x - px) * (a.x - px) + (a.z - pz) * (a.z - pz))
  local db = b.d2 or ((b.x - px) * (b.x - px) + (b.z - pz) * (b.z - pz))
  return da < db
end

function inRange(x, z)
  local dx = x - px
  local dz = z - pz
  if dz < VIEW_KEEP_LO or dz > ACTIVATE_R then
    return false
  end
  return math.abs(dx) < VIEW_LAT * dz + 90
end

CAM_SP = math.sin(math.rad(CAM_PITCH))
CAM_CP = math.cos(math.rad(CAM_PITCH))
VIEW_PROJ = CAM_ZOOM * 240 * 0.8660254
VIEW_TANX = VP_W * 0.5 / VIEW_PROJ
VIEW_TANY = VP_H * 0.5 / VIEW_PROJ
TORCH_ENTER_M = 12

function inFrustum(x, y, z, m)
  local relX = x - px
  local relY = y - CAM_H
  local relZ = z - pz + CAM_BACK
  local zv = relY * CAM_SP + relZ * CAM_CP
  if zv < CAM_NEAR - m or zv > CAM_FAR + m then
    return false
  end
  if math.abs(relX) > zv * VIEW_TANX + m then
    return false
  end
  local yv = relY * CAM_CP - relZ * CAM_SP
  return math.abs(yv) <= zv * VIEW_TANY + m
end

function torchInView(rec, m)
  return inFrustum(rec.x, 0, rec.z, m) or inFrustum(rec.x, TORCH_HIT_TOP, rec.z, m)
end

function hideTorchSlot(s)
  HideEntity(torchEnt[s], 1)
  for k = 1, TORCH_FLAME_N do
    if torchFlameBB[s][k] >= 0 then
      HideBillboard(torchFlameBB[s][k], 1)
    end
  end
  if torchLight[s] >= 0 then
    HideEntity(torchLight[s], 1)
  end
end

function showTorchSlot(s, rec)
  HideEntity(torchEnt[s], 0)
  PositionEntity(torchEnt[s], rec.x, 0, rec.z)
  if rec.lit then
    EntityColor(torchEnt[s], 255, 205, 140)
    for k = 1, TORCH_FLAME_N do
      if torchFlameBB[s][k] >= 0 then
        PositionBillboard(torchFlameBB[s][k], rec.x + TORCH_FLAME_DX[k], TORCH_BOWL_Y + TORCH_FLAME_DY[k] * TORCH_BBG_H, rec.z)
        ScaleBillboard(torchFlameBB[s][k], TORCH_BBG_H * TORCH_BBG_WF * TORCH_FLAME_HW[k], TORCH_BBG_H * TORCH_FLAME_HH[k])
        HideBillboard(torchFlameBB[s][k], 0)
      end
    end
    if torchLight[s] >= 0 then
      PositionEntity(torchLight[s], rec.x, TORCH_LIGHT_Y, rec.z)
      SetLightRange(torchLight[s], TORCH_RANGE)
      HideEntity(torchLight[s], 0)
    end
  else
    EntityColor(torchEnt[s], 215, 190, 160)
    for k = 1, TORCH_FLAME_N do
      if torchFlameBB[s][k] >= 0 then
        HideBillboard(torchFlameBB[s][k], 1)
      end
    end
    if torchLight[s] >= 0 then
      HideEntity(torchLight[s], 1)
    end
  end
end

function torchFarEnough(rec)
  for i = 1, TORCH_POOL do
    other = torchShown[i]
    if other ~= 0 and other ~= rec then
      local dx = other.x - rec.x
      local dz = other.z - rec.z
      if dx * dx + dz * dz < TORCH_SEP2 then
        return false
      end
    end
  end
  return true
end

function updateTorches()
  local n = 0
  for _, rec in pairs(recs) do
    rec.cand = 0
    if rec.kind == 1 then
      if rec.shown == 1 then
        if torchInView(rec, TORCH_RANGE) then
          rec.cand = 1
        end
      elseif torchInView(rec, -TORCH_ENTER_M) then
        local dz = rec.z - pz
        rec.d2 = (rec.x - px) * (rec.x - px) + dz * dz
        rec.cand = 1
        n = n + 1
        torchCand[n] = rec
      end
    end
  end
  if n > 1 then
    table.sort(torchCand, byD2, 1, n)
  end
  for i = 1, TORCH_POOL do
    local rec = torchShown[i]
    if rec ~= 0 then
      if rec.cand == 0 then
        rec.shown = 0
        rec.slot = 0
        torchShown[i] = 0
        hideTorchSlot(i)
      else
        rec.slot = i
      end
    end
  end
  for i = 1, n do
    local rec = torchCand[i]
    if rec.shown == 0 and (rec.seen == 1 or torchFarEnough(rec)) then
      local slot = 0
      for s = 1, TORCH_POOL do
        if torchShown[s] == 0 then
          slot = s
          break
        end
      end
      if slot == 0 then
        local worst = 0
        local worstD2 = rec.d2 + TORCH_EVICT2
        for s = 1, TORCH_POOL do
          local other = torchShown[s]
          if other ~= 0 then
            local dx = other.x - px
            local dz = other.z - pz
            local od2 = dx * dx + dz * dz
            if od2 > worstD2 then
              worstD2 = od2
              worst = s
            end
          end
        end
        if worst > 0 then
          local out = torchShown[worst]
          out.shown = 0
          out.slot = 0
          torchShown[worst] = 0
          hideTorchSlot(worst)
          slot = worst
        end
      end
      if slot > 0 then
        torchShown[slot] = rec
        rec.slot = slot
        rec.shown = 1
        rec.seen = 1
        rec.cand = 1
        showTorchSlot(slot, rec)
      end
    end
  end
  if DEBUG then
    local s = ""
    for i = 1, TORCH_POOL do
      local rec = torchShown[i]
      if rec ~= 0 then
        s = s .. string.format("t%.0f,%.0f%s ", rec.x, rec.z, rec.lit and "L" or "")
      end
    end
    local rec = chestShown
    if rec ~= 0 then
      s = s .. string.format("c%.0f,%.0f%s", rec.x, rec.z, rec.opened and "O" or "")
    end
    poolDbg = s
  end
end

function updateChest()
  local rec = chestShown
  if rec ~= 0 and not inRange(rec.x, rec.z) then
    chestShown = 0
    HideEntity(chestClosedEnt, 1)
    HideEntity(chestOpenEnt, 1)
    HideEntity(goldEnt, 1)
    pendingFloat = 0
    flashT = -1
    rec = 0
  end
  if rec == 0 then
    local best = 0
    local bd2 = 0
    for _, r2 in pairs(recs) do
      if r2.kind == 2 then
        local dx = r2.x - px
        local dz = r2.z - pz
        local d2 = dx * dx + dz * dz
        if dz >= ACTIVATE_R * VIEW_TAN_TOP and dz <= ACTIVATE_R and d2 < ACTIVATE_R * ACTIVATE_R and (best == 0 or d2 < bd2) then
          best = r2
          bd2 = d2
        end
      end
    end
    if best == 0 then
      for _, r2 in pairs(recs) do
        if r2.kind == 2 then
          local dx = r2.x - px
          local dz = r2.z - pz
          local d2 = dx * dx + dz * dz
          if dz >= VIEW_KEEP_LO and d2 < ACTIVATE_R * ACTIVATE_R and (best == 0 or d2 < bd2) then
            best = r2
            bd2 = d2
          end
        end
      end
    end
    if best ~= 0 then
      chestShown = best
      PositionEntity(chestClosedEnt, best.x, 0, best.z)
      PositionEntity(chestOpenEnt, best.x, 0, best.z)
      if best.opened then
        HideEntity(chestClosedEnt, 1)
        HideEntity(chestOpenEnt, 0)
        if flashT < 0 then
          HideEntity(goldEnt, 1)
        end
      else
        HideEntity(chestClosedEnt, 0)
        HideEntity(chestOpenEnt, 1)
        HideEntity(goldEnt, 1)
      end
    end
  end
end

rubbleRecs = {}
rubbleCount = 0
rubbleCand = {}

function makeRubble(cx, cz)
  local rec = {cx = cx, cz = cz, x = 0, z = 0, kind = 0, sc = 1, shown = 0, slot = 0}
  if rand01(cx, cz, 5) < RUBBLE_P then
    rec.x = (cx + 0.15 + 0.7 * rand01(cx, cz, 6)) * RUBBLE_CELL
    rec.z = (cz + 0.15 + 0.7 * rand01(cx, cz, 7)) * RUBBLE_CELL
    local r8 = rand01(cx, cz, 8)
    if r8 < 0.50 then
      rec.kind = 1
    elseif r8 < 0.80 then
      rec.kind = 2
    elseif r8 < 0.87 then
      rec.kind = 3
    else
      rec.kind = 4
    end
    rec.sc = 0.85 + 0.4 * rand01(cx, cz, 9)
    local near = recs[cellKey(math.floor(rec.x / CELL), math.floor(rec.z / CELL))]
    if near and near.kind > 0 then
      local dx = near.x - rec.x
      local dz = near.z - rec.z
      if dx * dx + dz * dz < 961 then
        rec.kind = 0
      end
    end
  end
  rubbleRecs[cellKey(cx, cz)] = rec
  rubbleCount = rubbleCount + 1
  return rec
end

function updateRubble()
  local c0x = math.floor(px / RUBBLE_CELL)
  local c0z = math.floor(pz / RUBBLE_CELL)
  if c0x ~= lastRCX or c0z ~= lastRCZ then
    lastRCX = c0x
    lastRCZ = c0z
    for cz = c0z - RUBBLE_SCAN, c0z + RUBBLE_SCAN do
      for cx = c0x - RUBBLE_SCAN, c0x + RUBBLE_SCAN do
        local k = cellKey(cx, cz)
        if not rubbleRecs[k] then
          makeRubble(cx, cz)
        end
      end
    end
  end
  local pr2 = RUBBLE_PRUNE * RUBBLE_PRUNE
  local n = 0
  for key, rec in pairs(rubbleRecs) do
    local dx = (rec.cx + 0.5) * RUBBLE_CELL - px
    local dz = (rec.cz + 0.5) * RUBBLE_CELL - pz
    if dx * dx + dz * dz > pr2 then
      rubbleRecs[key] = nil
    elseif rec.kind > 0 and rec.shown == 0 and inFrustum(rec.x, 3, rec.z, -RUBBLE_ENTER) then
      local rdz = rec.z - pz
      rec.d2 = (rec.x - px) * (rec.x - px) + rdz * rdz
      n = n + 1
      rubbleCand[n] = rec
    end
  end
  if n > 1 then
    table.sort(rubbleCand, byD2, 1, n)
  end
  for i = 1, RUBBLE_POOL do
    local rec = rubbleShown[i]
    if rec ~= 0 and not inFrustum(rec.x, 3, rec.z, RUBBLE_KEEP) then
      rec.shown = 0
      rec.slot = 0
      rubbleShown[i] = 0
      HideEntity(rubbleEnt[i], 1)
    end
  end
  for i = 1, n do
    local rec = rubbleCand[i]
    if rec.shown == 0 then
      local slot = 0
      for s = 1, RUBBLE_POOL do
        if rubbleShown[s] == 0 and rubbleVariant[s] == rec.kind then
          slot = s
          break
        end
      end
      if slot > 0 then
        rubbleShown[slot] = rec
        rec.slot = slot
        rec.shown = 1
        rubbleSeed = (rubbleSeed * RUBBLE_SEED_MUL + RUBBLE_SEED_ADD + math.floor(Ms or 0)) % RUBBLE_SEED_WRAP
        local yaw = (rubbleSeed % 3600) * 0.1
        local jitter = 0.9 + 0.2 * (math.floor(rubbleSeed / 4096) % 101) / 100
        local scl = rec.sc * jitter
        PositionEntity(rubbleEnt[slot], rec.x, 0, rec.z)
        RotateEntity(rubbleEnt[slot], 0, yaw, 0)
        ScaleEntity(rubbleEnt[slot], scl, scl, scl)
        HideEntity(rubbleEnt[slot], 0)
      end
    end
  end
end

function hitRec(rec, poleTop, r)
  local dx = rec.x - tipX
  local dz = rec.z - tipZ
  local d2 = dx * dx + dz * dz
  if d2 > r * r then
    return false
  end
  local vd = 0
  if tipY > poleTop then
    vd = tipY - poleTop
  elseif tipY < 0 then
    vd = -tipY
  end
  if vd > 0 and d2 + vd * vd > r * r then
    return false
  end
  return (rec.x - px) * syaw + (rec.z - pz) * cyaw > 0
end

function addFloat(s)
  floats[#floats + 1] = {s = s, t = Ms or 0}
end

SerialPrintln("dragon init: money=" .. money .. " torchKills=" .. torchKills .. " chestsOpened=" .. chestsOpened)
