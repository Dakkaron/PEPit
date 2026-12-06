local taskType = TaskType or 0
if taskType == 4 then
  DrawTrampolineScene()
elseif taskType == 1 then
  DrawPitStop()
elseif taskType == 5 or taskType == 6 then
  DrawCruiseScene()
else
  RacePlayed = true
  DrawRaceScene()
end
