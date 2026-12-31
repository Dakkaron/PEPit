Game `.lua` under `SDCardContent/games/` and `WIPSDCardContent/games/` is parsed on-device: comments cost runtime resources. No comments unless essential, then minimal. Dev knowledge → `TASK_INFO/` notes. Strip only with `scripts/strip_lua_comments.py`, never by hand. Load the `create-game` skill before game work; never edit it unless asked.

## Comments (all code, not just Lua)

- A comment must explain WHY, not WHAT. Delete comments that restate what the adjacent code already shows (unit/field labels, return-value paraphrases, "round to nearest ..." translations of a bit mask). Exception: short trailing meaning labels on numeric code tables whose numbers are opaque (e.g. the datum codes in `gfxHandler.hpp`) are welcome.
- Never document the functionality of functions, objects, modules, or features that belong to other code segments — such documentation belongs to the owning module or to `docs/`. A comment may cite another module only as the reason for a decision in the code it sits in.
