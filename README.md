# Second player kit (2026-11-30)

Each PC shows the other player as a walking pedestrian that is moved to the other player's position.
Both PCs need the same three changes. Game build: Xbox 1.0.2.1 with ScriptHook VI 1.7.

1. Replace the layer's `victory.exe` with `runtime\victory.exe` from this kit (keep a copy of the old one).
2. Copy `shvi\plugins\vicewire_remote.asi` into the game's `shvi\plugins\` and `shvi\remote.txt` into the
   game's `shvi\` (it contains the line `on ghost`).
3. In the multiplayer config the launcher writes, both lines must be present:
   `ghost = on` and `remote_peds = on`.
   In the player pack that is `payload\Launch.ps1`, the list that ends with `'ghost = on'`: add `'remote_peds = on'`.

Then join with the room code as before. Check `shvi\remote_status.txt`: `mode=on`, `mailbox=open`, and
`peers=1` once the other player is in.

Limits today: the pedestrian slides (no walk animation), wears his own clothes, and one friend only.
Stand within 60 m of walking pedestrians or there is nobody to borrow.

To switch it off: put `off` in `shvi\remote.txt` (takes effect within a second).

## If remote_status.txt says mode=blocked, "required native unavailable"

The game's ScriptHook native table is older than the one this plugin was built against. Back up the game's
`shvi\natives\1794606036.json` and replace it with `shvi\natives\1794606036.json` from this kit, then restart.
The line after "required native unavailable" in `shvi\shvi.log` names the missing native.
