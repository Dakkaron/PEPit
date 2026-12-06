if Position ~= nil and Nitro ~= nil then
  PrefsSetInt("nitro", Nitro)
  if RacePlayed then
    local best = PrefsGetInt("best", 999)
    if Position < best then
      PrefsSetInt("best", Position)
    end
  end
end
if SpriteHandles ~= nil then
  for i = 1, #SpriteHandles do
    FreeSprite(SpriteHandles[i])
  end
  SpriteHandles = {}
end
