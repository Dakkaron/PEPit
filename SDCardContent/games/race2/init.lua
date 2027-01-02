RunScript("progressionlib.lua")

function rgb(r, g, b)
  return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
end

L = 40.0
W = 9.0
DEG = 180 / math.pi

CAR_LEN = 6.444
CAR_HALF = 1.387
WHEEL_R = 0.6
UNITS_M = CAR_LEN / 5.0
LIMIT = W - CAR_HALF

DEADZONE = 0.15
STEER_LIMIT = 22.0
STEER_RATE = 50.0
KNOCK_DEG = 15.0
KNOCK_RATE = 60.0
HIT_DROP = 10.0
SCRAPE_K = 0.35
HIT_COOLDOWN = 1.0
CONTACT_EPS = 0.05
LEAVE_EPS = 0.30
MAX_DT = 0.05
KICK_V = 6.5
KICK_TAU = 0.45

KMH_FLOOR = 0
KMH_IDLE = 30
KMH_MAX = 150
DECAY_TAU = 4.0
BOOST_K = 0.02
BOOST_RAMP = 0.5
TURBO_PCT = 80
TURBO_HOLD = 0.5
TURBO_EXTRA = 0.5
RIVAL_SCALE = 0.75
RIVAL_REF_FLOOR = 55
RIVAL_OVER_KMH = 40
RIVAL_CRUISE = 0.35
RIVAL_LANE = 3.3
RIVAL_FLEE_ADD = 70
RIVAL_DESPAWN_F = 80
RIVAL_DESPAWN_B = 40
RIVALE_MS = 1000
WIN_MS = 2000

MOTOR_STEP = 0.4
STEER_STEP = 0.2
AERO_STEP = 0.4

CAM_BACK = 11.0
CAM_HIGH = 4.5
CAM_PITCH = -10.0
CAM_LERP = 4.0
CAM_NEAR = 2.5
CAM_FAR = 140.0

CAR_ORDER = -6
GATE_ORDER = -3
SEG_ORDER = 4

MOTION_MUL = 1.5

SKY_W = 653
SKY_H = 88
SKY_RATE = SKY_W / 360.0

BACK = 2
AHEAD = 8
WINDOW = BACK + AHEAD + 1
MAXRUN = 4
MAXBARRIER = 3

CHECKPOINT_EVERY = 8
CP_BASE = 240
CP_MIN_T = 0.5
CP_FLASH = 2000

CAR_COLORS = {
  { mesh = "models/racecar.obj", tex = "models/racecar.bmp" },
  { mesh = "models/racecar_blau.obj", tex = "models/racecar_blau.bmp" },
  { mesh = "models/racecar_gruen.obj", tex = "models/racecar_gruen.bmp" },
  { mesh = "models/racecar_gold.obj", tex = "models/racecar_gold.bmp" }
}

TRACKS = {
  { name = "Rennstrecke", join = 15.0, bar = 0, mult = 1.0, trees = true,
    gate = "models/cp_gate.obj", ground = "models/grass.bmp",
    atlas = "models/track.bmp",
    meshes = {
      [1] = "models/seg_straight_wall.obj",
      [2] = "models/seg_straight_rail.obj",
      [3] = "models/seg_arc_r_wall.obj",
      [4] = "models/seg_arc_r_rail.obj",
      [5] = "models/seg_arc_l_wall.obj",
      [6] = "models/seg_arc_l_rail.obj"
    } },
  { name = "Wüste", join = 30.0, bar = 2, mult = 1.1, props = true,
    sky = "gfx/sky_wuest.bmp", ambient = {150, 150, 148},
    atlas = "models/track_wuest.bmp",
    sun = {255, 236, 196, 0.22, 0.92, 0.3},
    gate = "models/cp_gate_wuest.obj", ground = "models/sand.bmp",
    meshes = {
      [2] = "models/segw_straight_rail.obj",
      [4] = "models/segw_arc_r_rail.obj",
      [6] = "models/segw_arc_l_rail.obj"
    } },
  { name = "Stadtkurs", join = 45.0, bar = 1, mult = 1.2,
    gate = "models/cp_gate_stadt.obj", ground = "models/city_ground.bmp",
    atlas = "models/track_stadt.bmp",
    bldg = { [1] = "models/segs_bldg_straight.obj", [3] = "models/segs_bldg_arc_r.obj",
             [5] = "models/segs_bldg_arc_l.obj" },
    meshes = {
      [1] = "models/segs_straight_wall.obj",
      [3] = "models/segs_arc_r_wall.obj",
      [5] = "models/segs_arc_l_wall.obj"
    } }
}

function IconMotor(x, y)
  FillRect(x + 2, y + 12, 22, 14, rgb(116, 120, 128))
  FillRect(x + 6, y + 4, 6, 8, rgb(84, 88, 96))
  FillRect(x + 16, y + 8, 4, 20, rgb(168, 172, 180))
  FillRect(x + 4, y + 15, 10, 4, rgb(60, 62, 68))
end

function IconReifen(x, y)
  FillCircle(x + 15, y + 16, 12, rgb(38, 38, 42))
  FillCircle(x + 15, y + 16, 7, rgb(168, 172, 180))
  FillCircle(x + 15, y + 16, 2, rgb(60, 62, 66))
end

function IconAero(x, y)
  FillRect(x + 2, y + 20, 26, 4, rgb(110, 156, 214))
  FillRect(x + 6, y + 16, 20, 4, rgb(130, 172, 224))
  FillRect(x + 10, y + 12, 14, 4, rgb(152, 190, 232))
  FillRect(x + 14, y + 8, 8, 4, rgb(180, 210, 240))
end

function IconFarbe(x, y, item)
  FillCircle(x + 15, y + 16, 11, item.cd)
  FillCircle(x + 15, y + 16, 8, item.c)
  FillCircle(x + 11, y + 12, 2, rgb(235, 235, 235))
end

function IconStrecke(x, y, item)
  FillRect(x + 2, y + 4, 26, 8, item.c)
  FillRect(x + 2, y + 12, 26, 3, item.cd)
  FillRect(x + 5, y + 17, 22, 10, rgb(60, 62, 66))
  FillRect(x + 9, y + 21, 4, 2, rgb(235, 235, 235))
  FillRect(x + 19, y + 21, 4, 2, rgb(235, 235, 235))
end

CAT = {
  prefix = "race_",
  balancePref = "coins",
  currency = "€",
  title = "Tuning-Werkstatt",
  scrollSprites = { up = "gfx/buttonUp.bmp", down = "gfx/buttonDown.bmp" },
  tracks = {
    { id = "motor", name = "Motor", max = 3, costs = { 2300, 11500, 23000 }, icon = IconMotor,
      effect = function(l)
        if l == 0 then return "Basis-Boost" end
        return "Boost +" .. 40 * l .. " %"
      end,
      desc = function(l)
        return "Nach einem gültigen Pusten kommt\nmehr Anschub: Boost +" .. 40 * l .. " %."
      end },
    { id = "reifen", name = "Reifen", max = 3, costs = { 1700, 8500, 17000 }, icon = IconReifen,
      effect = function(l)
        if l == 0 then return "Standardlenkung" end
        return "Lenkung +" .. 20 * l .. " %"
      end,
      desc = function(l)
        return "Größerer Lenkeinschlag und\nschnelleres Einlenken: +" .. 20 * l .. " %."
      end },
    { id = "aero", name = "Aerodynamik", max = 3, costs = { 2000, 10000, 20000 }, icon = IconAero,
      effect = function(l)
        if l == 0 then return "Standard" end
        return "Auslauf x" .. string.format("%.1f", 1 + AERO_STEP * l)
      end,
      desc = function(l)
        return "Ohne Pusten sinkt das Tempo\nlangsamer: Auslauf x" .. string.format("%.1f", 1 + AERO_STEP * l) .. "."
      end }
  },
  groups = {
    { id = "farbe", name = "Farben", icon = IconFarbe, items = {
      { name = "Rot", c = rgb(214, 52, 48), cd = rgb(140, 34, 30), cost = 0,
        info = "Hausfarbe", desc = "Das Auto in der Grundfarbe:\nrot mit weißem Zierstreifen." },
      { name = "Blau", c = rgb(60, 110, 225), cd = rgb(36, 60, 131), cost = 2000,
        info = "kühles Sportblau", desc = "Kompletter Neuanstrich des\nWagens in Sportblau." },
      { name = "Grün", c = rgb(46, 165, 80), cd = rgb(28, 104, 50), cost = 4000,
        info = "sattes Waldgrün", desc = "Kompletter Neuanstrich des\nWagens in Waldgrün." },
      { name = "Gold", c = rgb(228, 180, 54), cd = rgb(150, 116, 34), cost = 7500,
        info = "metallisches Gold", desc = "Kompletter Neuanstrich des\nWagens in metallischem Gold." }
    } },
    { id = "strecke", name = "Strecken", icon = IconStrecke, items = {
      { name = TRACKS[1].name, c = rgb(92, 150, 96), cd = rgb(60, 100, 64), cost = 0,
        info = "Basisstrecke", desc = "Die bekannte Strecke mit\nMauern und Leitplanken." },
      { name = TRACKS[2].name, c = rgb(214, 186, 134), cd = rgb(160, 132, 88), cost = 10000,
        info = "+10 % Geld", desc = "Sandpiste mit engeren Kurven\nund nur Leitplanken.\nGeldverdienst +10 %." },
      { name = TRACKS[3].name, c = rgb(122, 138, 164), cd = rgb(84, 96, 120), cost = 20000,
        info = "+20 % Geld", desc = "Engste Kurven, nur Mauern.\nGeldverdienst +20 %." }
    } }
  },
  tabs = {
    { name = "Tuning", kind = "tracks", tracks = { 1, 2, 3 } },
    { name = "Auto", kind = "group", group = "farbe" },
    { name = "Strecke", kind = "group", group = "strecke" }
  }
}

ProgInit(CAT)

TR = TRACKS[ProgGroupSelected("strecke")]
A_DEG = TR.join
A_RAD = A_DEG * math.pi / 180
R = L / A_RAD
EX = R * (1 - math.cos(A_RAD))
EZ = R * math.sin(A_RAD)
MULT = TR.mult

SHAPES = {0, 1, -1}
JOIN = {{0, L, 0}, {EX, EZ, A_DEG}, {-EX, EZ, -A_DEG}}

local carCol = CAR_COLORS[ProgGroupSelected("farbe")]
carMesh = LoadMesh(carCol.mesh)
wfMesh = LoadMesh("models/wheel_front.obj")
wrMesh = LoadMesh("models/wheel_rear.obj")
carTex = LoadTexture(carCol.tex)
SetMeshTexture(carMesh, carTex)
SetMeshTexture(wfMesh, carTex)
SetMeshTexture(wrMesh, carTex)
segMesh = {}
for ty, path in pairs(TR.meshes) do
  segMesh[ty] = LoadMesh(path)
end
cpMesh = LoadMesh(TR.gate)
car = CreateEntity(carMesh)
EntityOrder(car, CAR_ORDER)
local rivalCol = CAR_COLORS[(ProgGroupSelected("farbe") % #CAR_COLORS) + 1]
rivalMesh = LoadMesh(rivalCol.mesh)
rivalTex = LoadTexture(rivalCol.tex)
SetMeshTexture(rivalMesh, rivalTex)
rivalEnt = CreateEntity(rivalMesh)
EntityOrder(rivalEnt, CAR_ORDER)
ScaleEntity(rivalEnt, RIVAL_SCALE, RIVAL_SCALE, RIVAL_SCALE)
HideEntity(rivalEnt, 1)
EntityEmissive(rivalEnt, 220, 90, 30)

HF = {1.350, 0.690, 2.268}
HR = {1.410, 0.765, -2.124}
wFL = CreateEntity(wfMesh)
wFR = CreateEntity(wfMesh)
wRL = CreateEntity(wrMesh)
wRR = CreateEntity(wrMesh)
EntityOrder(wFL, CAR_ORDER)
EntityOrder(wFR, CAR_ORDER)
EntityOrder(wRL, CAR_ORDER)
EntityOrder(wRR, CAR_ORDER)
LinkEntity(wFL, car)
LinkEntity(wFR, car)
LinkEntity(wRL, car)
LinkEntity(wRR, car)
PositionEntity(wFL, -HF[1], HF[2], HF[3])
PositionEntity(wFR, HF[1], HF[2], HF[3])
PositionEntity(wRL, -HR[1], HR[2], HR[3])
PositionEntity(wRR, HR[1], HR[2], HR[3])
rwFL = CreateEntity(wfMesh)
rwFR = CreateEntity(wfMesh)
rwRL = CreateEntity(wrMesh)
rwRR = CreateEntity(wrMesh)
for _, w in pairs({rwFL, rwFR, rwRL, rwRR}) do
  EntityOrder(w, CAR_ORDER)
  HideEntity(w, 1)
end
LinkEntity(rwFL, rivalEnt)
LinkEntity(rwFR, rivalEnt)
LinkEntity(rwRL, rivalEnt)
LinkEntity(rwRR, rivalEnt)
PositionEntity(rwFL, -HF[1], HF[2], HF[3])
PositionEntity(rwFR, HF[1], HF[2], HF[3])
PositionEntity(rwRL, -HR[1], HR[2], HR[3])
PositionEntity(rwRR, HR[1], HR[2], HR[3])

freePool = {}
for ty in pairs(segMesh) do
  freePool[ty] = {}
  for i = 1, WINDOW do
    local e = CreateEntity(segMesh[ty])
    HideEntity(e, 1)
    table.insert(freePool[ty], e)
  end
end

bldgPool = {}
if TR.bldg then
  bldgMesh = {}
  for ty, path in pairs(TR.bldg) do
    bldgMesh[ty] = LoadMesh(path)
    bldgPool[ty] = {}
    for i = 1, WINDOW do
      local e = CreateEntity(bldgMesh[ty])
      HideEntity(e, 1)
      table.insert(bldgPool[ty], e)
    end
  end
end

function takeBldg(ty)
  local f = bldgPool[ty]
  if not f or #f == 0 then
    return -1
  end
  local e = table.remove(f)
  EntityOrder(e, SEG_ORDER)
  HideEntity(e, 0)
  local lum = 0.56 + math.random() * 0.24
  local hue = math.random() * 0.2 - 0.1
  EntityColor(e, math.floor(255 * lum * (1 + hue)),
               math.floor(255 * lum),
               math.floor(255 * lum * (1 - hue)))
  return e
end

function giveBldg(ty, e)
  if e >= 0 then
    HideEntity(e, 1)
    bldgPool[ty][#bldgPool[ty] + 1] = e
  end
end

cpPool = {}
for i = 1, 4 do
  local e = CreateEntity(cpMesh)
  HideEntity(e, 1)
  table.insert(cpPool, e)
end

westOn = false
westDone = false
westStage = 0
westCp = 0
lockT = 0
fadeK = 1
skidTick = 0
lightFaded = false
westTex = -1
westBurntTex = -1
westGroundTex = -1
westGround = -1
westPropReady = false

skidMesh = LoadMesh("models/skid.obj")
SetMeshTexture(skidMesh, carTex)
skidPool = {}
for i = 1, 14 do
  local e = CreateEntity(skidMesh)
  HideEntity(e, 1)
  skidPool[#skidPool + 1] = {ent = e, life = 0}
end

function westPropsInit()
  if westPropReady then
    return
  end
  westPropReady = true
  westWoodTex = LoadTexture("models/prop_wood.bmp")
  westCactusTex = LoadTexture("models/cactus.bmp")
  cactusMesh = LoadMesh("models/cactus.obj")
  houseMesh = LoadMesh("models/house.obj")
  SetMeshTexture(cactusMesh, westCactusTex)
  SetMeshTexture(houseMesh, westWoodTex)
  treePools["cactus"] = {}
  treePools["house"] = {}
  for i = 1, 6 do
    for _, m in pairs({cactusMesh, houseMesh}) do
      local e = CreateEntity(m)
      HideEntity(e, 1)
      local name = m == cactusMesh and "cactus" or "house"
      treePools[name][#treePools[name] + 1] = e
    end
  end
end

function placeWestProp(node)
  if math.random(10) > 7 then
    return
  end
  local variant = math.random(2) == 1 and "cactus" or "house"
  local yaw = node.yaw / DEG
  local sy = math.sin(yaw)
  local cy = math.cos(yaw)
  local fl = math.random() * L
  local side = math.random(2) * 2 - 3
  local lat = side * (14 + math.random() * 10)
  local x = node.x + sy * fl + cy * lat
  local z = node.z + cy * fl - sy * lat
  local need = variant == "house" and 900 or 400
  if not treeFits(x, z, need) then
    return
  end
  local ent = table.remove(treePools[variant])
  if not ent then
    return
  end
  local t = {x = x, z = z, ent = ent, side = side, variant = variant, need = need}
  node.trees = node.trees or {}
  node.trees[#node.trees + 1] = t
  liveTrees[#liveTrees + 1] = t
  HideEntity(ent, 0)
  PositionEntity(ent, x, 0, z)
  RotateEntity(ent, 0, math.random(360), 0)
  local sc = 0.9 + math.random() * 0.5
  ScaleEntity(ent, sc, sc, sc)
  EntityOrder(ent, SEG_ORDER)
  return side
end

function enterWest()
  westTex = LoadTexture("models/track_west.bmp")
  for _, m in pairs(segMesh) do
    SetMeshTexture(m, westTex)
  end
  SetMeshTexture(cpMesh, westTex)
  westGroundTex = LoadTexture("models/sand.bmp")
  westGround = CreatePlane(westGroundTex, -1, 1, 64)
  PositionEntity(westGround, 0, -0.04, 0)
  ScaleEntity(westGround, 12, 1, 12)
  HideEntity(ground, 1)
  FreeSprite(SSky)
  SSky = LoadSprite("gfx/sky_wuest.bmp")
  westPropsInit()
  for i = 1, #liveTrees do
    local tr = liveTrees[i]
    if not tr.dead then
      dropTree(tr)
    end
  end
  westCp = 5
  westOn = true
end

function exitWest()
  local at = LoadTexture(TR.atlas)
  for _, m in pairs(segMesh) do
    SetMeshTexture(m, at)
  end
  SetMeshTexture(cpMesh, at)
  if westTex >= 0 then
    FreeTexture(westTex)
    westTex = -1
  end
  if westBurntTex >= 0 then
    FreeTexture(westBurntTex)
    westBurntTex = -1
  end
  FreeSprite(SSky)
  SSky = LoadSprite(TR.sky or "gfx/sky.bmp")
  HideEntity(westGround, 1)
  if westGroundTex >= 0 then
    FreeTexture(westGroundTex)
    westGroundTex = -1
  end
  HideEntity(ground, 0)
  for i = 1, #liveTrees do
    local tr = liveTrees[i]
    if not tr.dead then
      dropTree(tr)
    end
  end
  westOn = false
end

roadPts = {}
liveTrees = {}
treePools = {}
if TR.trees then
  treeAtlas = LoadTexture("models/tree_atlas.bmp")
  pineMesh = LoadMesh("models/tree_pine.obj")
  pine2Mesh = LoadMesh("models/tree_pine2.obj")
  SetMeshTexture(pineMesh, treeAtlas)
  SetMeshTexture(pine2Mesh, treeAtlas)
  for i = 1, 20 do
    for _, m in pairs({ pineMesh, pine2Mesh }) do
      local e = CreateEntity(m)
      HideEntity(e, 1)
      local name = m == pineMesh and "pine" or "pine2"
      treePools[name] = treePools[name] or {}
      treePools[name][#treePools[name] + 1] = e
    end
  end
end
if TR.props then
  propTex = LoadTexture("models/prop_stone.bmp")
  pyramidMesh = LoadMesh("models/pyramid.obj")
  pillarMesh = LoadMesh("models/pillar.obj")
  SetMeshTexture(pyramidMesh, propTex)
  SetMeshTexture(pillarMesh, propTex)
  for i = 1, 8 do
    for _, m in pairs({ pyramidMesh, pillarMesh }) do
      local e = CreateEntity(m)
      HideEntity(e, 1)
      local name = m == pyramidMesh and "pyramid" or "column"
      treePools[name] = treePools[name] or {}
      treePools[name][#treePools[name] + 1] = e
    end
  end
end

function dropTree(t)
  if t.dead then
    return
  end
  t.dead = true
  HideEntity(t.ent, 1)
  local p = treePools[t.variant]
  p[#p + 1] = t.ent
end

function treeFits(x, z, need)
  for i = 1, #roadPts do
    local dx = roadPts[i][1] - x
    local dz = roadPts[i][2] - z
    if dx * dx + dz * dz < (need or 256) then
      return false
    end
  end
  return true
end

function addRoadPts(x0, z0, x1, z1)
  local dx = x1 - x0
  local dz = z1 - z0
  local len = math.sqrt(dx * dx + dz * dz)
  local n = math.max(1, math.floor(len / 8))
  for i = 0, n do
    local t = i / n
    local px = x0 + dx * t
    local pz = z0 + dz * t
    roadPts[#roadPts + 1] = {px, pz}
    for k = 1, #liveTrees do
      local tr = liveTrees[k]
      if not tr.dead then
        local ddx = tr.x - px
        local ddz = tr.z - pz
        if ddx * ddx + ddz * ddz < (tr.need or 256) then
          dropTree(tr)
        end
      end
    end
  end
end

function placeTrees(node, avoid)
  if math.random(10) > 9 then
    return
  end
  local yaw = node.yaw / DEG
  local sy = math.sin(yaw)
  local cy = math.cos(yaw)
  local fl = math.random() * L
  for try = 1, 3 do
    local side = math.random(2) * 2 - 3
    if avoid and side == avoid then
      side = -side
    end
    local lat = side * (15 + math.random() * 7)
    local x = node.x + sy * fl + cy * lat
    local z = node.z + cy * fl - sy * lat
    if treeFits(x, z) then
      local variant = math.random(2) == 1 and "pine" or "pine2"
      local ent = table.remove(treePools[variant])
      if ent then
        local sc = 1.0 + math.random() * 0.4
        local t = {x = x, z = z, ent = ent, side = side, variant = variant}
        node.trees = node.trees or {}
        node.trees[#node.trees + 1] = t
        liveTrees[#liveTrees + 1] = t
        HideEntity(ent, 0)
        PositionEntity(ent, x, 0, z)
        RotateEntity(ent, 0, math.random(360), 0)
        ScaleEntity(ent, sc, sc, sc)
        EntityOrder(ent, SEG_ORDER)
      end
      return side
    end
  end
  return avoid
end

function placeProp(node)
  if math.random(100) >= 30 then
    return
  end
  local variant = math.random(10) <= 3 and "pyramid" or "column"
  local yaw = node.yaw / DEG
  local sy = math.sin(yaw)
  local cy = math.cos(yaw)
  local fl = math.random() * L
  for try = 1, 3 do
    local side = math.random(2) * 2 - 3
    local lat, need, scMax
    if variant == "pyramid" then
      lat = side * (26 + math.random() * 14)
      need = 630
      scMax = 0.4
    else
      lat = side * (16 + math.random() * 14)
      need = 256
      scMax = 0.6
    end
    local x = node.x + sy * fl + cy * lat
    local z = node.z + cy * fl - sy * lat
    if treeFits(x, z, need) then
      local ent = table.remove(treePools[variant])
      if ent then
        local sc = 0.8 + math.random() * scMax
        local t = {x = x, z = z, ent = ent, side = side, variant = variant, need = need}
        node.trees = node.trees or {}
        node.trees[#node.trees + 1] = t
        liveTrees[#liveTrees + 1] = t
        HideEntity(ent, 0)
        PositionEntity(ent, x, 0, z)
        RotateEntity(ent, 0, math.random(360), 0)
        ScaleEntity(ent, sc, sc, sc)
        EntityOrder(ent, SEG_ORDER)
      end
      return
    end
  end
end

groundTex = LoadTexture(TR.ground)
SSky = LoadSprite(TR.sky or "gfx/sky.bmp")
ground = CreatePlane(groundTex, -1, 1, 64)
PositionEntity(ground, 0, -0.05, 0)
ScaleEntity(ground, 12, 1, 12)

cam = CreateCamera()
CameraRange(cam, CAM_NEAR, CAM_FAR)
if TR.ambient then
  AmbientLight(TR.ambient[1], TR.ambient[2], TR.ambient[3])
else
  AmbientLight(110, 114, 124)
end
if TR.sun then
  sun = CreateLight(TR.sun[1], TR.sun[2], TR.sun[3], TR.sun[4], TR.sun[5], TR.sun[6], 0, DIRECTIONALLIGHT)
else
  sun = CreateLight(196, 206, 224, 0.35, 0.9, 0.28, 0, DIRECTIONALLIGHT)
end
AMB = TR.ambient and TR.ambient or {110, 114, 124}
SUNA = TR.sun or {196, 206, 224, 0.35, 0.9, 0.28}

function takeEnt(ty)
  local f = freePool[ty]
  if #f == 0 then
    return -1
  end
  local e = table.remove(f, 1)
  EntityOrder(e, SEG_ORDER)
  HideEntity(e, 0)
  return e
end

function giveEnt(ty, e)
  if e >= 0 then
    HideEntity(e, 1)
    table.insert(freePool[ty], e)
  end
end

function takeGate()
  if #cpPool == 0 then
    return -1
  end
  local e = table.remove(cpPool, 1)
  EntityOrder(e, GATE_ORDER)
  HideEntity(e, 0)
  return e
end

function giveGate(e)
  if e >= 0 then
    HideEntity(e, 1)
    table.insert(cpPool, e)
  end
end

function pickShape()
  local r = math.random(1000)
  local sh
  if r < 450 then
    sh = 1
  elseif r < 725 then
    sh = 2
  else
    sh = 3
  end
  if sh == genShape and shapeRun >= MAXRUN then
    if sh == 1 then
      sh = math.random(2, 3)
    else
      sh = 1
    end
  end
  if sh == genShape then
    shapeRun = shapeRun + 1
  else
    genShape = sh
    shapeRun = 1
  end
  return sh
end

function pickBarrier()
  if TR.bar ~= 0 then
    return TR.bar
  end
  local bar
  if math.random(1000) < 620 then
    bar = 3 - genBarrier
  else
    bar = genBarrier
  end
  if bar == genBarrier and barrierRun >= MAXBARRIER then
    bar = 3 - bar
  end
  if bar == genBarrier then
    barrierRun = barrierRun + 1
  else
    genBarrier = bar
    barrierRun = 1
  end
  return bar
end

function isCp(g)
  return g > 0 and g % CHECKPOINT_EVERY == 0
end

function prune()
  local lo = carSeg - BACK
  while minGen < lo do
    local c = chain[minGen]
    if c then
      giveEnt(c.ty, c.ent)
      giveBldg(c.ty, c.bent)
      giveGate(c.gate)
      if c.trees then
        for i = 1, #c.trees do
          dropTree(c.trees[i])
        end
      end
      chain[minGen] = nil
    end
    minGen = minGen + 1
  end
end

function ensureChain(target)
  while maxGen < target do
    local prev = chain[maxGen]
    if prev == nil then
      break
    end
    local j = JOIN[prev.sh]
    local c = math.cos(prev.yaw / DEG)
    local s2 = math.sin(prev.yaw / DEG)
    maxGen = maxGen + 1
    local sh = pickShape()
    local bar = pickBarrier()
    local cp = isCp(maxGen)
    chain[maxGen] = {
      sh = sh,
      bar = bar,
      ty = (sh - 1) * 2 + bar,
      x = prev.x + j[1] * c + j[2] * s2,
      z = prev.z - j[1] * s2 + j[2] * c,
      yaw = prev.yaw + j[3],
      ent = takeEnt((sh - 1) * 2 + bar),
      bent = TR.bldg and takeBldg((sh - 1) * 2 + bar) or -1,
      cp = cp,
      gate = -1
    }
    if cp then
      local g = takeGate()
      chain[maxGen].gate = g
      if g >= 0 then
        PositionEntity(g, chain[maxGen].x, 0, chain[maxGen].z)
        RotateEntity(g, 0, chain[maxGen].yaw, 0)
      end
    end
    addRoadPts(prev.x, prev.z, chain[maxGen].x, chain[maxGen].z)
    if westOn then
      if math.random(10) < 7 then
        placeWestProp(chain[maxGen])
      end
    elseif TR.trees or TR.props then
      if TR.trees then
        local s1 = placeTrees(chain[maxGen])
        if math.random(10) < 6 then
          s1 = placeTrees(chain[maxGen], s1) or s1
        end
        if math.random(10) < 3 then
          placeTrees(chain[maxGen])
        end
      end
      if TR.props then
        placeProp(chain[maxGen])
      end
    end
  end
end

chain = {}
genShape = 1
shapeRun = 1
genBarrier = 1
barrierRun = 1
minGen = 0
maxGen = 0
STARTBAR = 1
if TR.bar ~= 0 then
  STARTBAR = TR.bar
end
chain[0] = {sh = 1, bar = STARTBAR, ty = STARTBAR, x = 0, z = 0, yaw = 0, ent = takeEnt(STARTBAR),
            bent = TR.bldg and takeBldg(STARTBAR) or -1, cp = false, gate = -1}

carSeg = 0
s = 0
lat = 0
kmh = KMH_IDLE
ang = 0
hits = 0
onWall = 0
hitT = 0
hitSide = 0
kick = 0
camYaw = 0
roll = 0
flash = 0
turboFlash = 0
boostPend = 0
wasBlowing = false
bHold = 0
bTotal = 0
rivalDone = false
rivalPhase = 0
rivaleT = 0
rC = 0
rLat = 0
rKmh = 0
rRef = 0
rLane = 1
rSlowT = 0
rKickV = 0
cpLeft = 4
raceOn = false
winT = 0
taskSucc = 0
lastTaskCt = -1

money = 0
cpT = 0
lastT = 0
lastGain = 0
floatT = 0
floatY = 0
floatGain = 0

SEG_ON = rgb(70, 170, 255)
SEG_OFF = rgb(14, 34, 62)
BOOST_ON = rgb(255, 176, 60)
DASH_X = 194
DASH_Y = 146
DASH_W = 124
DASH_H = 62
DIG_W = 24
DIG_H = 38
SEG_T = 6
DIG_GAP = 9
DIG_X0 = DASH_X + 10
DIG_Y0 = DASH_Y + 8
DIGITS = {0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F}

HUD_RIGHT = 316
HUD_BAR_H = 14
HUD_BAR_Y = 3
HUD_BAR_BG = rgb(12, 14, 20)
HUD_ON = rgb(236, 240, 245)
HUD_RED = rgb(224, 64, 64)
HUD_BLUE = rgb(64, 128, 224)
HUD_CX = 160
HUD_CY = 40
FONT_ADV2 = 12
FLOAT_ON = rgb(252, 212, 64)
FLOAT_RATE = 12
FLOAT_STOP = 62
FLOAT_CAR_Y = 136
FLOAT_LIFE = 6000

cpFlash = 0
flashT = 0
flashD = ""
flashC = HUD_ON

function segbit(m, p)
  return math.floor(m / p) % 2
end

function draw7(mask, x, y, on)
  local t = SEG_T
  local w = DIG_W
  local h = DIG_H
  local gap = 2
  local midY = y + (h - t) / 2
  local loY = y + (h + t) / 2 + gap
  local sideH = (h - 2 * t) / 2 - gap
  local off = SEG_OFF
  FillRect(x + t, y, w - 2 * t, t, off)
  FillRect(x + w - t, y + t, t, sideH, off)
  FillRect(x + w - t, loY, t, sideH, off)
  FillRect(x + t, y + h - t, w - 2 * t, t, off)
  FillRect(x, loY, t, sideH, off)
  FillRect(x, y + t, t, sideH, off)
  FillRect(x + t, midY, w - 2 * t, t, off)
  if segbit(mask, 1) == 1 then
    FillRect(x + t, y, w - 2 * t, t, on)
  end
  if segbit(mask, 2) == 1 then
    FillRect(x + w - t, y + t, t, sideH, on)
  end
  if segbit(mask, 4) == 1 then
    FillRect(x + w - t, loY, t, sideH, on)
  end
  if segbit(mask, 8) == 1 then
    FillRect(x + t, y + h - t, w - 2 * t, t, on)
  end
  if segbit(mask, 16) == 1 then
    FillRect(x, loY, t, sideH, on)
  end
  if segbit(mask, 32) == 1 then
    FillRect(x, y + t, t, sideH, on)
  end
  if segbit(mask, 64) == 1 then
    FillRect(x + t, midY, w - 2 * t, t, on)
  end
end

function DrawOutlined(text, x, y, color)
  SetTextColor(color)
  DrawStringShaded(text, x, y, 2, rgb(0, 0, 0))
end

function drawSpeedo(v, boosted)
  local on = SEG_ON
  if boosted then
    on = BOOST_ON
  end
  FillRect(DASH_X, DASH_Y, DASH_W, DASH_H, rgb(26, 28, 34))
  DrawRect(DASH_X, DASH_Y, DASH_W, DASH_H, rgb(60, 65, 74))
  FillRect(DIG_X0 - 5, DIG_Y0 - 5, 3 * DIG_W + 2 * DIG_GAP + 10, DIG_H + 10, rgb(8, 10, 14))
  local d1 = math.floor(v / 100)
  local d2 = math.floor(v / 10) % 10
  local m1 = 0
  local m2 = 0
  if d1 > 0 then
    m1 = DIGITS[d1 + 1]
  end
  if d1 > 0 or d2 > 0 then
    m2 = DIGITS[d2 + 1]
  end
  draw7(m1, DIG_X0, DIG_Y0, on)
  draw7(m2, DIG_X0 + DIG_W + DIG_GAP, DIG_Y0, on)
  draw7(DIGITS[(v % 10) + 1], DIG_X0 + 2 * (DIG_W + DIG_GAP), DIG_Y0, on)
  SetTextColor(rgb(150, 158, 170))
  SetTextSize(1)
  DrawString("km/h", DIG_X0 + 28, DIG_Y0 + DIG_H + 4)
end
