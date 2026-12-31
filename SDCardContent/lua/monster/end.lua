
SaveLevels()
for role, handle in pairs(Slots) do
  if handle ~= nil and handle >= 0 then
    FreeSprite(handle)
  end
end
Slots = {}
LoadedFor = {}
