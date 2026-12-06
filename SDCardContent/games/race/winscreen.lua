WinscreenStartMs = WinscreenStartMs or Ms

SetTextColor(COL_WHITE)
SetTextDatum(1)
SetTextSize(4)
DrawString("ZIEL!", 160, 8)
SetTextSize(2)
DrawString(Position .. ". Platz von " .. FIELD_SIZE, 160, 90)
if Nitro > 0 then
  DrawString(Nitro .. "x Nitro gespeichert", 160, 120)
end
SetTextSize(1)
DrawString("Bester Platz: " .. PrefsGetInt("best", Position), 160, 150)
SetTextDatum(0)
SetTextSize(1)
FillRect(240, 210, 80, 30, 0x001F)
SetTextSize(1)
SetTextDatum(2)
DrawString("Fertig", 312, 214)
SetTextDatum(0)
if Ms - WinscreenStartMs > 1000 and (GetJoystickButton() or IsTouchInZone(240, 210, 80, 30)) then
  CloseWinScreen()
end
