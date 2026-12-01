# Second player kit (Foxhound build, 2026-12-01)

Each PC shows the other player as a walking pedestrian that is moved to the other player's position.
Both PCs must run the same layer build. Since 2026-12-01 that is Foxhound v0.8.2 with the multiplayer client
(`runtime\target\release\victory.exe`). The earlier `runtime\victory.exe` (VIctory sm86) is retired: do not mix them.

Game build: Xbox 1.0.2.1 with ScriptHook VI 1.7. No game files are in this kit.

## Install

1. Keep the whole `runtime` folder together, anywhere outside the game folder. It holds
   `Join.ps1`, `scripts\play-foxhound.ps1` and `target\release\victory.exe`.
2. Copy `shvi\plugins\vicewire_remote.asi` into the game's `shvi\plugins\`.
3. Back up the game's `shvi\natives\1794606036.json`, then copy this kit's `shvi\natives\1794606036.json` over it.
4. Check every file against `SHA256SUMS.txt`.

## Join

```
pwsh -File runtime\Join.ps1 -Game "<game folder>" -Name <your name>
```

It asks for the room code (hidden), writes the join config beside itself, starts the game and removes the
config when the game ends. Options: `-Dlss balanced` and `-FrameGen` (need NVIDIA Streamline, see the Foxhound
README), `-SeriesX` (default is the lighter Series S profile), `-PrepareOnly` (translate shaders and compile
pipelines, do not start).

- The first start after a new `victory.exe` prepares shaders and pipelines before the window opens: several
  minutes, up to about 15.
- Do not start multiplayer through `Foxhound.exe`: it clears the switches `Join.ps1` sets.
- The layer takes its switches from the environment, not from `--set`.

Check `<game>\shvi\remote_status.txt`: `mode=on`, `mailbox=open`, and `peers=1` once the other player is in.
The client log is `runtime\g6mp-client.log`.

## Meeting point

`Join.ps1` writes `<game>\shvi\remote_meet.txt` (`x y z` in world metres, default a spot on Shorefront Ave). About
20 seconds after the world is up the plugin moves you there with the game's own teleport, which loads the area
first, so both players start side by side wherever their saves load. It takes you out of a vehicle.
`remote_status.txt` shows `meet=waiting`, `moving`, then `arrived`, with `meet_tries=`. It runs once per start;
walk away afterwards and it leaves you alone. `-Meet ''` switches it off.

## Limits today

The pedestrian slides (no walk animation), wears his own clothes, and one friend only. Stay outside on a street
with people walking: interiors have nobody to borrow. Never use a trainer teleport of about a kilometre in one
jump: it crashes the game.

To switch it off: put `off` in `<game>\shvi\remote.txt` (takes effect within a second).

## If remote_status.txt says mode=blocked, "required native unavailable"

The game's ScriptHook native table is not the kit's (install step 3). The line after "required native
unavailable" in `shvi\shvi.log` names the missing native.

## Source

`source\foxhound-mp.patch` is the full change against readmet3xt-lab/foxhound v0.8.2 (GPL-3.0-or-later, licence in
`runtime\LICENSE`). `source\plugin` is the chooser plugin.
