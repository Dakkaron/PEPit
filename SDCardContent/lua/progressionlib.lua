local C_BG = 0x0000
local C_TEXT = 0xFFFF
local C_FIELD = 0x001F
local C_OK = 0x07E0
local C_LOCK = 0xF800
local C_DIM = 0x2222
local C_TAB = 0x5FC0
local C_ACTIVE = 0xFFE0
local C_OWNED = 0x7BEF
local C_PANEL = 0x94B2
local C_GOLD = 0xF64B

local TAB_X = 124
local TAB_Y = 2
local TAB_H = 28
local TAB_GAP = 4
local TAB_R = 316
local ROW_X = 10
local ROW_W = 220
local ROW_H = 60
local ROW_STEP = 64
local ROW_TOP = 35
local VISIBLE = 3
local MONEY_R = 316
local MONEY_W = 84
local SC_X = 275
local SC_UP_Y = 100
local SC_DOWN_Y = 150
local SC_W = 32
local PANEL_X = 30
local PANEL_Y = 30
local PANEL_W = 260
local PANEL_H = 160
local PANEL_TEXT_X = 40
local PANEL_TEXT_R = 280
local DONE_X = 240
local DONE_Y = 200
local DONE_W = 80
local DONE_H = 40

local ADV1 = {
  [32] = 3, [33] = 3, [34] = 4, [38] = 6, [39] = 3, [40] = 3, [41] = 3, [42] = 6,
  [43] = 6, [44] = 3, [45] = 6, [46] = 3, [47] = 6, [58] = 3, [59] = 3, [60] = 5,
  [61] = 6, [62] = 5, [63] = 6, [64] = 6, [91] = 4, [92] = 6, [93] = 4, [94] = 6,
  [95] = 6, [96] = 4, [123] = 4, [124] = 2, [125] = 4, [126] = 5, [49] = 4,
  [105] = 2, [108] = 2, [109] = 6, [118] = 6, [119] = 6, [120] = 6,
}
local ADV2 = { [132] = 6, [150] = 6, [156] = 6, [159] = 4, [164] = 5, [182] = 5, [188] = 5 }

function ProgTextW(text, size)
  local w = 0
  local i = 1
  local n = #text
  while i <= n do
    local b = text:byte(i)
    if b == 195 then
      w = w + (ADV2[text:byte(i + 1) or 0] or 6)
      i = i + 2
    elseif b == 226 then
      w = w + 6
      i = i + 3
    elseif b < 32 then
      i = i + 1
    else
      local a = ADV1[b]
      if not a then
        if b >= 48 and b <= 57 then a = 6
        elseif b >= 65 and b <= 90 then a = 6
        elseif b >= 97 and b <= 122 then a = 5
        else a = 6 end
      end
      w = w + a
      i = i + 1
    end
  end
  return w * (size or 1)
end

function ProgCenter(text, cx, y, size)
  DrawString(text, cx - math.floor(ProgTextW(text, size) / 2), y)
end

function ProgNum(n)
  n = math.floor(n + 0.5)
  if n < 10000 then return tostring(n) end
  local scales = { { 1000000000000, "Bill." }, { 1000000000, "Mrd." }, { 1000000, "Mio." }, { 1000, "Tsd." } }
  for i = 1, #scales do
    local d = scales[i][1]
    if n >= d then
      local v = n / d
      local s
      if v < 100 then
        s = string.format("%.1f", v)
      else
        s = string.format("%.0f", v)
      end
      return string.gsub(s, "%.", ",") .. " " .. scales[i][2]
    end
  end
  return tostring(n)
end

function ProgKey(k)
  return ProgCatalog.prefix .. k
end

function ProgInit(catalog)
  ProgCatalog = catalog
  if not ProgCatalog.prefix then ProgCatalog.prefix = "prog_" end
  ProgState = { balance = 0, lvl = {}, bits = {}, sel = {} }
  if ProgCatalog.balancePref then
    ProgState.balance = PrefsGetInt(ProgCatalog.balancePref, 0)
  else
    ProgState.balance = tonumber(PrefsGetString(ProgKey("balance"), "0")) or 0
  end
  for i = 1, #ProgCatalog.tracks do
    local t = ProgCatalog.tracks[i]
    ProgState.lvl[t.id] = PrefsGetInt(ProgKey("lvl_" .. t.id), 0)
  end
  for i = 1, #ProgCatalog.groups do
    local g = ProgCatalog.groups[i]
    ProgState.bits[g.id] = PrefsGetInt(ProgKey("unl_" .. g.id), g.defaultUnlocked or 1)
    ProgState.sel[g.id] = PrefsGetInt(ProgKey("sel_" .. g.id), 1)
  end
  ProgSprUp = nil
  ProgSprDown = nil
  if ProgCatalog.scrollSprites then
    local up = LoadSprite(ProgCatalog.scrollSprites.up, 0, 0xF81F)
    if up >= 0 then ProgSprUp = up end
    local down = LoadSprite(ProgCatalog.scrollSprites.down, 0, 0xF81F)
    if down >= 0 then ProgSprDown = down end
  end
  ProgTab = 0
  ProgSel = 0
  ProgOff = 0
  ProgConfirm = false
  ProgConfirmKind = 0
  ProgConfirmIdx = 0
  ProgConfirmTrack = nil
  ProgConfirmGroup = nil
  ProgItems = {}
  ProgTouch = {}
  ProgNavMoved = false
  ProgJoyWas = false
  ProgLock = false
  ProgArmed = false
end

function ProgSave()
  if ProgCatalog.balancePref then
    PrefsSetInt(ProgCatalog.balancePref, math.floor(ProgState.balance))
  else
    PrefsSetString(ProgKey("balance"), string.format("%d", math.floor(ProgState.balance)))
  end
  for i = 1, #ProgCatalog.tracks do
    local t = ProgCatalog.tracks[i]
    PrefsSetInt(ProgKey("lvl_" .. t.id), ProgState.lvl[t.id])
  end
  for i = 1, #ProgCatalog.groups do
    local g = ProgCatalog.groups[i]
    PrefsSetInt(ProgKey("unl_" .. g.id), ProgState.bits[g.id])
    PrefsSetInt(ProgKey("sel_" .. g.id), ProgState.sel[g.id])
  end
end

function ProgTrack(id)
  for i = 1, #ProgCatalog.tracks do
    if ProgCatalog.tracks[i].id == id then return ProgCatalog.tracks[i] end
  end
  return nil
end

function ProgGroup(id)
  for i = 1, #ProgCatalog.groups do
    if ProgCatalog.groups[i].id == id then return ProgCatalog.groups[i] end
  end
  return nil
end

function ProgGroupItem(gid, idx)
  local g = ProgGroup(gid)
  if not g then return nil end
  return g.items[idx]
end

function ProgBalance()
  return ProgState.balance
end

function ProgLevel(id)
  return ProgState.lvl[id] or 0
end

function ProgGroupBits(g)
  return ProgState.bits[g.id]
end

function ProgGroupUnlocked(gid, idx)
  local g = ProgGroup(gid)
  if not g then return false end
  if idx == 1 then return true end
  return (ProgGroupBits(g) >> (idx - 1)) & 1 == 1
end

function ProgGroupSelected(gid)
  return ProgState.sel[gid] or 1
end

function ProgReq(obj, lvl)
  local req = obj.requires or obj.req
  if not req then return true end
  if type(req) == "function" then return req(lvl) end
  for i = 1, #req do
    if ProgLevel(req[i].id) < req[i].level then return false end
  end
  return true
end

function ProgReqText(obj)
  local req = obj.requires or obj.req
  if not req or type(req) == "function" then return "" end
  local parts = {}
  for i = 1, #req do
    local t = ProgTrack(req[i].id)
    table.insert(parts, (t and t.name or req[i].id) .. " " .. req[i].level)
  end
  return table.concat(parts, ", ")
end

function ProgPrice(track)
  if track.price then return track.price(ProgLevel(track.id)) end
  if track.costs then return track.costs[ProgLevel(track.id) + 1] end
  return math.floor(track.base * (track.growth ^ ProgLevel(track.id)))
end

function ProgAdd(n)
  n = math.floor(n)
  if n > 0 then ProgState.balance = ProgState.balance + n end
end

function ProgSpend(n)
  n = math.floor(n)
  if n > 0 then ProgState.balance = ProgState.balance - n end
end

function ProgBuyTrack(track)
  local lvl = ProgLevel(track.id)
  local price = ProgPrice(track)
  if lvl >= track.max or not ProgReq(track, lvl) or ProgBalance() < price then return false end
  ProgSpend(price)
  ProgState.lvl[track.id] = lvl + 1
  if track.onBuy then track.onBuy(lvl + 1, price) end
  ProgSave()
  return true
end

function ProgBuyGroup(g, idx)
  local item = g.items[idx]
  if not item or ProgGroupUnlocked(g.id, idx) or not ProgReq(item, idx) or ProgBalance() < item.cost then return false end
  ProgSpend(item.cost)
  ProgState.bits[g.id] = ProgGroupBits(g) | (1 << (idx - 1))
  ProgState.sel[g.id] = idx
  if g.onUnlock then g.onUnlock(idx, item.cost) end
  ProgSave()
  return true
end

function ProgGroupSelect(gid, idx)
  if ProgGroupUnlocked(gid, idx) then
    ProgState.sel[gid] = idx
    ProgSave()
    return true
  end
  return false
end

function ProgRegister(id, x, y, w, h, act)
  table.insert(ProgItems, { id = id, x = x, y = y, w = w, h = h, act = act })
  local touched = IsTouchInZone(x, y, w, h)
  if touched then
    if ProgArmed and not ProgTouch[id] and not ProgLock then
      ProgTouch[id] = true
      act()
    end
  else
    ProgTouch[id] = false
  end
end

function ProgOpenConfirm(kind, obj, idx)
  ProgConfirm = true
  ProgLock = true
  ProgConfirmKind = kind
  ProgConfirmIdx = idx
  ProgSel = 0
  if kind == 1 then
    ProgConfirmTrack = obj
  else
    ProgConfirmGroup = obj
  end
end

function ProgDrawConfirm()
  FillRect(PANEL_X, PANEL_Y, PANEL_W, PANEL_H, C_PANEL)
  local name
  local action
  local desc
  local cost
  if ProgConfirmKind == 1 then
    local t = ProgConfirmTrack
    local lvl = ProgLevel(t.id)
    name = t.name
    action = "Stufe " .. lvl .. " -> " .. (lvl + 1)
    cost = ProgPrice(t)
    if t.desc then
      desc = t.desc(lvl + 1)
    elseif t.effect then
      desc = t.effect(lvl + 1)
    end
  else
    local g = ProgConfirmGroup
    local item = g.items[ProgConfirmIdx]
    name = item.name
    action = "freischalten"
    cost = item.cost
    desc = item.desc or item.info
  end
  SetTextColor(C_TEXT)
  SetTextSize(2)
  SetTextDatum(0)
  DrawString(name, PANEL_TEXT_X, 36)
  DrawString(action, PANEL_TEXT_X, 54)
  SetTextSize(1)
  if desc then DrawString(desc, PANEL_TEXT_X, 76) end
  SetTextSize(2)
  local afford = ProgBalance() >= cost
  DrawString("Kosten:", PANEL_TEXT_X, 96)
  SetTextDatum(2)
  DrawString((ProgCatalog.currency or "") .. ProgNum(cost), PANEL_TEXT_R, 96)
  SetTextDatum(0)
  if afford then
    DrawString("Danach:", PANEL_TEXT_X, 114)
    SetTextDatum(2)
    DrawString((ProgCatalog.currency or "") .. ProgNum(ProgBalance() - cost), PANEL_TEXT_R, 114)
  else
    DrawString("Nicht genug Geld", PANEL_TEXT_X, 114)
  end
  SetTextDatum(0)
  FillRect(40, 145, 110, 40, C_FIELD)
  ProgCenter("Abbrechen", 95, 157, 2)
  FillRect(170, 145, 110, 40, afford and C_FIELD or C_DIM)
  ProgCenter("Kaufen", 225, 157, 2)
  ProgRegister("no", 40, 145, 110, 40, function()
    ProgConfirm = false
    ProgLock = true
  end)
  if afford then
    ProgRegister("yes", 170, 145, 110, 40, function()
      if ProgConfirmKind == 1 then
        ProgBuyTrack(ProgConfirmTrack)
      else
        ProgBuyGroup(ProgConfirmGroup, ProgConfirmIdx)
      end
      ProgConfirm = false
      ProgLock = true
    end)
  end
end

function ProgDrawTrackRow(track, idx, x, y)
  local lvl = ProgLevel(track.id)
  local maxed = lvl >= track.max
  local locked = not ProgReq(track, lvl)
  local price = ProgPrice(track)
  local canbuy = (not maxed) and (not locked) and ProgBalance() >= price
  if maxed then
    FillRect(x, y, ROW_W, ROW_H, C_DIM)
  elseif locked or not canbuy then
    FillRect(x, y, ROW_W, ROW_H, C_LOCK)
  else
    FillRect(x, y, ROW_W, ROW_H, C_FIELD)
  end
  local left = x + 8
  if track.icon then
    track.icon(x, y + 14, idx)
    left = x + 30
  end
  SetTextColor(C_TEXT)
  SetTextSize(2)
  SetTextDatum(0)
  DrawString(track.name .. " " .. lvl .. "/" .. track.max, left, y + 2)
  SetTextSize(2)
  if locked then
    SetTextColor(C_ACTIVE)
    DrawString("Braucht " .. ProgReqText(track), left, y + 24)
  elseif track.effect then
    DrawString(track.effect(lvl), left, y + 24)
  end
  SetTextSize(2)
  SetTextDatum(2)
  if maxed then
    SetTextColor(C_OK)
    DrawString("max", x + ROW_W - 4, y + 44)
  else
    if canbuy then SetTextColor(C_GOLD) end
    DrawString(ProgNum(price), x + ROW_W - 4, y + 44)
  end
  SetTextDatum(0)
  if not maxed and not locked then
    ProgRegister("t_" .. track.id, x, y, ROW_W, ROW_H, function()
      ProgOpenConfirm(1, track, idx)
    end)
  end
end

function ProgDrawGroupRow(group, idx, x, y)
  local item = group.items[idx]
  local unlocked = ProgGroupUnlocked(group.id, idx)
  local active = ProgGroupSelected(group.id) == idx
  local ok = ProgReq(item, idx)
  if active then
    FillRect(x, y, ROW_W, ROW_H, C_ACTIVE)
  elseif unlocked then
    FillRect(x, y, ROW_W, ROW_H, C_OWNED)
  elseif ok and ProgBalance() >= item.cost then
    FillRect(x, y, ROW_W, ROW_H, C_FIELD)
  else
    FillRect(x, y, ROW_W, ROW_H, C_LOCK)
  end
  local left = x + 8
  if group.icon then
    group.icon(x, y + 14, item)
    left = x + 30
  end
  SetTextColor(C_TEXT)
  SetTextSize(2)
  SetTextDatum(0)
  DrawString(item.name, left, y + 2)
  SetTextSize(2)
  if ok then
    if item.info then DrawString(item.info, left, y + 24) end
  else
    SetTextColor(C_ACTIVE)
    DrawString("Braucht " .. ProgReqText(item), left, y + 24)
  end
  SetTextSize(2)
  SetTextDatum(2)
  if active then
    SetTextColor(C_BG)
    DrawString("Aktiv", x + ROW_W - 4, y + 44)
  elseif unlocked then
    DrawString("Im Besitz", x + ROW_W - 4, y + 44)
  else
    DrawString(ProgNum(item.cost), x + ROW_W - 4, y + 44)
  end
  SetTextDatum(0)
  if unlocked then
    if not active then
      ProgRegister("g_" .. group.id .. "_" .. idx, x, y, ROW_W, ROW_H, function()
        ProgGroupSelect(group.id, idx)
      end)
    end
  elseif ok then
    ProgRegister("g_" .. group.id .. "_" .. idx, x, y, ROW_W, ROW_H, function()
      ProgOpenConfirm(2, group, idx)
    end)
  end
end

function ProgDrawScroll(count)
  if count > VISIBLE then
    if ProgOff > 0 then
      if ProgSprUp then
        DrawSprite(ProgSprUp, SC_X, SC_UP_Y)
      else
        FillRect(SC_X, SC_UP_Y, SC_W, SC_W, C_DIM)
        DrawLine(SC_X + 16, SC_UP_Y + 6, SC_X + 8, SC_UP_Y + 18, C_TEXT)
        DrawLine(SC_X + 16, SC_UP_Y + 6, SC_X + 24, SC_UP_Y + 18, C_TEXT)
      end
      ProgRegister("up", SC_X, SC_UP_Y, SC_W, SC_W, function()
        ProgOff = ProgOff - 1
        if ProgOff < 0 then ProgOff = 0 end
      end)
    end
    if ProgOff < count - VISIBLE then
      if ProgSprDown then
        DrawSprite(ProgSprDown, SC_X, SC_DOWN_Y)
      else
        FillRect(SC_X, SC_DOWN_Y, SC_W, SC_W, C_DIM)
        DrawLine(SC_X + 8, SC_DOWN_Y + 14, SC_X + 16, SC_DOWN_Y + 26, C_TEXT)
        DrawLine(SC_X + 24, SC_DOWN_Y + 14, SC_X + 16, SC_DOWN_Y + 26, C_TEXT)
      end
      ProgRegister("down", SC_X, SC_DOWN_Y, SC_W, SC_W, function()
        ProgOff = ProgOff + 1
        if ProgOff > count - VISIBLE then ProgOff = count - VISIBLE end
      end)
    end
  end
end

local ProgLastTick = nil

function ProgTick()
  local d = 0
  if MsDelta then
    d = MsDelta
  else
    local now = Ms or 0
    if ProgLastTick then d = now - ProgLastTick end
    ProgLastTick = now
  end
  if d < 0 then d = 0 end
  if d > 1000 then d = 1000 end
  if ProgCatalog and ProgCatalog.tick then ProgCatalog.tick(d) end
end

function ProgDraw()
  ProgItems = {}
  FillRect(0, 0, 320, 240, C_BG)
  ProgTick()
  local anyTouch = IsTouchInZone(0, 0, 320, 240)
  if not anyTouch then ProgLock = false end
  if not anyTouch and not GetJoystickButton() then ProgArmed = true end

  local tabs = ProgCatalog.tabs or {}
  if not ProgConfirm then
    if #tabs == 0 then
      SetTextColor(C_TEXT)
      SetTextSize(2)
      SetTextDatum(0)
      DrawString(ProgCatalog.title or "Menü", TAB_X, 6)
    else
      local avail = TAB_R - TAB_X + 1 - TAB_GAP * (#tabs - 1)
      local tw = {}
      local textSum = 0
      local tabSize = 2
      while true do
        textSum = 0
        for i = 1, #tabs do
          tw[i] = ProgTextW(tabs[i].name, tabSize)
          textSum = textSum + tw[i]
        end
        if textSum + 2 * #tabs <= avail or tabSize == 1 then
          break
        end
        tabSize = 1
      end
      local pad = math.floor((avail - textSum) / #tabs)
      if pad < 2 then pad = 2 end
      local rem = avail - textSum - pad * #tabs
      local x = TAB_X
      for i = 1, #tabs do
        local tabW = tw[i] + pad
        if rem > 0 then
          tabW = tabW + 1
          rem = rem - 1
        end
        FillRect(x, TAB_Y, tabW, TAB_H, ProgTab == (i - 1) and C_TAB or C_FIELD)
        SetTextColor(C_TEXT)
        SetTextSize(tabSize)
        ProgCenter(tabs[i].name, x + tabW / 2, TAB_Y + 6, tabSize)
        ProgRegister("tab_" .. i, x, TAB_Y, tabW, TAB_H, function()
          ProgTab = i - 1
          ProgOff = 0
          ProgSel = 0
        end)
        x = x + tabW + TAB_GAP
      end
    end
  end

  if not ProgConfirm then
    local balText = (ProgCatalog.currency or "") .. ProgNum(ProgBalance())
    local balSize = 2
    if ProgTextW(balText, 2) > MONEY_W then balSize = 1 end
    SetTextColor(C_GOLD)
    SetTextSize(balSize)
    SetTextDatum(2)
    DrawString(balText, MONEY_R, 44)
    SetTextDatum(0)
  end

  local tab = tabs[ProgTab + 1] or { kind = "none" }

  if ProgConfirm then
    ProgDrawConfirm()
  elseif tab.kind == "tracks" then
    local idxs = tab.tracks
    if not idxs then
      idxs = {}
      for i = 1, #ProgCatalog.tracks do table.insert(idxs, i) end
    end
    if #idxs > VISIBLE then
      if ProgOff > #idxs - VISIBLE then ProgOff = #idxs - VISIBLE end
    else
      ProgOff = 0
    end
    for i = 1, math.min(VISIBLE, #idxs) do
      ProgDrawTrackRow(ProgCatalog.tracks[idxs[ProgOff + i]], ProgOff + i, ROW_X, ROW_TOP + (i - 1) * ROW_STEP)
    end
    ProgDrawScroll(#idxs)
  elseif tab.kind == "group" then
    local g = ProgGroup(tab.group)
    if g then
      if #g.items > VISIBLE then
        if ProgOff > #g.items - VISIBLE then ProgOff = #g.items - VISIBLE end
      else
        ProgOff = 0
      end
      for i = 1, math.min(VISIBLE, #g.items) do
        ProgDrawGroupRow(g, ProgOff + i, ROW_X, ROW_TOP + (i - 1) * ROW_STEP)
      end
      ProgDrawScroll(#g.items)
    end
  elseif tab.kind == "stats" then
    SetTextColor(C_TEXT)
    SetTextSize(1)
    SetTextDatum(0)
    local rows = tab.rows()
    for i = 1, math.min(14, #rows) do
      DrawString(rows[i], ROW_X, ROW_TOP + (i - 1) * 10)
    end
  elseif tab.kind == "custom" then
    tab.render()
  end

  FillRect(DONE_X, DONE_Y, DONE_W, DONE_H, C_FIELD)
  SetTextColor(C_TEXT)
  SetTextSize(2)
  SetTextDatum(0)
  ProgCenter("Fertig", DONE_X + DONE_W / 2, DONE_Y + 12, 2)
  ProgRegister("done", DONE_X, DONE_Y, DONE_W, DONE_H, function()
    ProgConfirm = false
    ProgSave()
    CloseProgressionMenu()
  end)

  local n = #ProgItems
  if n > 0 then
    if ProgConfirm and ProgSel >= n then ProgSel = 1 end
    if not ProgConfirm and ProgSel >= n then ProgSel = 0 end
    local jx, jy = GetJoystickXY()
    if not ProgNavMoved then
      local dir = 0
      if math.abs(jy) > 0.2 then
        dir = jy > 0 and 1 or -1
      elseif math.abs(jx) > 0.2 then
        dir = jx > 0 and 1 or -1
      end
      if dir ~= 0 then
        ProgSel = (ProgSel + dir) % n
        ProgNavMoved = true
      end
    elseif math.abs(jx) <= 0.2 and math.abs(jy) <= 0.2 then
      ProgNavMoved = false
    end
    local it = ProgItems[ProgSel + 1]
    if it then
      DrawRect(it.x - 2, it.y - 2, it.w + 4, it.h + 4, C_TEXT)
      local joyBtn = GetJoystickButton()
      if joyBtn and not ProgJoyWas and ProgArmed then
        it.act()
      end
      ProgJoyWas = joyBtn
    end
  end
end
