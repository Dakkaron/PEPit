FreeAll3D()

carSeg = carSeg or 0
s = s or 0
hits = hits or 0
money = money or 0
UNITS_M = UNITS_M or 1

if ProgState then
  ProgSave()
end

SetTextSize(2)
SetTextColor(rgb(240, 240, 240))
DrawString("Turbo Racer 2", 110, 40)
SetTextSize(1)
DrawString("Distance: " .. math.floor((carSeg * L + s) / UNITS_M) .. " m", 110, 70)
DrawString("Wall hits: " .. hits, 110, 86)
DrawString("Earned this session: " .. CAT.currency .. money, 110, 102)
