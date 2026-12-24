
local PAGE_SIZE = 12
local COLS = 4
local CELL_W = 79
local CELL_H = 48
local GRID_X = 4
local GRID_Y = 50

local BTN_BACK = 12
local BTN_FWD = 13
local BTN_LABEL = 14
local BTN_DONE = 15
local NAV_COUNT = 16
local BTN_Y = 200
local BACK_X = 10
local FWD_X = 80
local DONE_X = 240

local caught = CaughtCount()
local pages = math.floor((monsterCount + PAGE_SIZE - 1) / PAGE_SIZE)
if DexPage >= pages then DexPage = pages - 1 end
if DexPage < 0 then DexPage = 0 end
if DexSel == nil or DexSel < 0 or DexSel > BTN_DONE then DexSel = 0 end
if DexStartLogged == nil then
  DexStartLogged = true
  SerialPrintln("Dex cursor start " .. DexSel)
end

FillRect(0, 0, 320, 240, TFT_BLACK)
SetTextSize(3)
SetTextColor(COL_TEXT)
DrawString("Monsterdex", 82, 6)
SetTextSize(2)
DrawString(caught .. "/" .. monsterCount .. " gefangen", 172, 34)

local first = DexPage * PAGE_SIZE + 1

if DexCurPage ~= DexPage then
  for id, slot in pairs(DexSlots) do
    if slot >= 0 then FreeSprite(slot) end
  end
  DexSlots = {}
  DexCurPage = DexPage
  SerialPrintln("Dex menu shows page " .. (DexPage + 1))
  for k = 0, PAGE_SIZE - 1 do
    local id = first + k
    local m = Monsters[id]
    if m ~= nil and (Levels[id] or 0) > 0 then
      local h = LoadAnimSprite(m.path .. "/anim_front.bmp", 64, 64, 0, MASK)
      if h ~= nil and h >= 0 then DexSlots[id] = h end
    end
  end
end

local frame = math.floor((Ms or 0) / 500) % 2
for k = 0, PAGE_SIZE - 1 do
  local id = first + k
  local m = Monsters[id]
  if m ~= nil then
    local col = k % COLS
    local row = math.floor(k / COLS)
    local cx = GRID_X + col * CELL_W
    local cy = GRID_Y + row * CELL_H
    local slot = DexSlots[id]
    if slot ~= nil then
      DrawSprite(slot, cx + 23, cy, {frame = frame, scaleX = 0.5, scaleY = 0.5})
    else
      local q = Slots["qicon"]
      if q ~= nil and q >= 0 then DrawSprite(q, cx + 23, cy) end
    end
    SetTextSize(1)
    SetTextColor((Levels[id] or 0) > 0 and COL_TEXT or COL_ORANGE)
    DrawString(string.format("%03d", id), cx, cy)
    DrawString(m.name:sub(1, 9), cx + 6, cy + 33)
    if id == DexActiveId then
      DrawRect(cx - 1, cy - 1, CELL_W, 44, COL_YELLOW)
    end
  end
end

SetTextSize(2)
SetTextColor(COL_TEXT)
FillRect(BACK_X, BTN_Y, 60, 40, TFT_BLUE)
FillRect(FWD_X, BTN_Y, 60, 40, TFT_BLUE)
FillRect(DONE_X, BTN_Y, 75, 40, TFT_BLUE)
DrawString("<", 34, BTN_Y + 10)
DrawString(">", 104, BTN_Y + 10)
DrawString("Fertig", 252, BTN_Y + 10)
SetTextSize(1)
DrawString("Seite " .. (DexPage + 1) .. "/" .. pages, 150, 212)

if DexSel <= BTN_BACK - 1 then
  local col = DexSel % COLS
  local row = math.floor(DexSel / COLS)
  DrawRect(GRID_X + col * CELL_W - 4, GRID_Y + row * CELL_H - 4, CELL_W + 7, 50, COL_TEXT)
elseif DexSel == BTN_BACK then
  DrawRect(BACK_X - 2, BTN_Y - 2, 64, 44, COL_TEXT)
elseif DexSel == BTN_FWD then
  DrawRect(FWD_X - 2, BTN_Y - 2, 64, 44, COL_TEXT)
elseif DexSel == BTN_DONE then
  DrawRect(DONE_X - 2, BTN_Y - 2, 79, 44, COL_TEXT)
end

local function ActivateSelection(idx)
  if idx == BTN_BACK then
    DexPage = DexPage - 1
    SerialPrintln("Dex page -> " .. (DexPage + 1))
  elseif idx == BTN_FWD then
    DexPage = DexPage + 1
    SerialPrintln("Dex page -> " .. (DexPage + 1))
  elseif idx == BTN_DONE then
    SerialPrintln("Dex done")
    CloseProgressionMenu()
  else
    local id = first + idx
    if (Levels[id] or 0) > 0 then
      DexActiveId = id
      PlayerMonster = MonsterById(id)
      PrefsSetInt("playerMonsterId", id)
      SerialPrintln("Dex active -> " .. id)
    end
  end
end

local jx, jy = GetJoystickXY()
if not DexNavMoved then
  local from = DexSel
  if math.abs(jx) > 0.2 then
    for _ = 1, NAV_COUNT do
      DexSel = (DexSel + (jx > 0 and 1 or -1)) % NAV_COUNT
      if DexSel ~= BTN_LABEL then break end
    end
    DexNavMoved = true
  elseif math.abs(jy) > 0.2 then
    if jy > 0 and DexSel + COLS <= BTN_DONE and DexSel + COLS ~= BTN_LABEL then
      DexSel = DexSel + COLS
      DexNavMoved = true
    elseif jy < 0 and DexSel >= COLS then
      DexSel = DexSel - COLS
      DexNavMoved = true
    end
  end
  if DexSel ~= from then
    SerialPrintln("Dex cursor " .. from .. " -> " .. DexSel)
  end
elseif math.abs(jx) <= 0.2 and math.abs(jy) <= 0.2 then
  DexNavMoved = false
end

local joyBtn = GetJoystickButton()
if joyBtn and not DexJoyWasPressed then
  ActivateSelection(DexSel)
end
DexJoyWasPressed = joyBtn

local down = IsTouchInZone(0, 0, 320, 240)
local freshTap = down and not DexWasTouched
DexWasTouched = down

if freshTap then
  local tapped = -1
  if IsTouchInZone(BACK_X, BTN_Y, 60, 40) then
    tapped = BTN_BACK
  elseif IsTouchInZone(FWD_X, BTN_Y, 60, 40) then
    tapped = BTN_FWD
  elseif IsTouchInZone(DONE_X, BTN_Y, 75, 40) then
    tapped = BTN_DONE
  else
    for k = 0, PAGE_SIZE - 1 do
      local col = k % COLS
      local row = math.floor(k / COLS)
      if IsTouchInZone(GRID_X + col * CELL_W, GRID_Y + row * CELL_H, CELL_W - 1, 44) then
        tapped = k
        break
      end
    end
  end
  if tapped >= 0 then
    DexSel = tapped
    SerialPrintln("Dex cursor touch -> " .. tapped)
    ActivateSelection(tapped)
  end
end
