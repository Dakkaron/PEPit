UpdateWorld()
DrawWorld()

money = money or 0
torchKills = torchKills or 0
chestsOpened = chestsOpened or 0
local bestMoney = PrefsGetInt("bestMoney", 0)
PrefsSetInt("money", money)
PrefsSetInt("torchKills", torchKills)
PrefsSetInt("chestsOpened", chestsOpened)
if money > bestMoney then
  bestMoney = money
end
PrefsSetInt("bestMoney", bestMoney)
SerialPrintln(string.format("dragon end: money=%d best=%d torchKills=%d chests=%d", money, bestMoney, torchKills, chestsOpened))

FreeAll3D()

SetTextSize(2)
SetTextColor(rgb(240, 240, 240))
DrawString("Dragon", 110, 40)
SetTextSize(1)
DrawString("Money: $" .. money .. "  Best: $" .. bestMoney, 110, 70)
DrawString("Torches: " .. torchKills .. "  Chests: " .. chestsOpened, 110, 86)