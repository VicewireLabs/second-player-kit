# Second player kit (Foxhound build, 2026-12-01)

This private Windows kit tests remote pedestrian placement. The rebuilt
client and plugin still need a two-PC gameplay check.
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

The original `source\foxhound-mp.patch` applies to readmet3xt-lab/foxhound commit
`297f58aee64f5141e6601909702ffeaf264565fc` (GPL-3.0-or-later, licence in `runtime\LICENSE`).
Apply `source\foxhound-session.patch` second for the experimental relay and client.
`source\plugin` contains the plugin and its Windows tests. The bundled executables
and plugin predate these source changes.

### Windows verification

Use Python 3.11+, PowerShell 7, Git, Rust with Clippy, VS 2022 x64 build tools and
CMake 3.24+. Set `VICEWIRE_FOXHOUND` to a local clone containing the commit above,
`SHVI_SDK` to the ScriptHook VI SDK checkout and `VICEWIRE_BUILD_DIR` to a separate
build directory. Set `CMAKE` to the path of cmake.exe if it is outside PATH.
With the locked Cargo dependencies cached, run `python -B tests/check_kit.py`
from this directory. It checks the packaged hashes, builds both patches in an
isolated tree, and runs launcher, plugin and synthetic network tests. The
`plugin_binary` test loads a private copy of the compiled Windows plugin.
It calls the exported entry point, runs the registered script and checks
passenger placement and cleanup through a mock game interface. The game is
never started. Use `-CheckOnly` with Join.ps1 for local installation checks.
The room code is only checked when a code file is supplied.

Before a multiplayer join, the launcher checks the selected title's x64
executable header and build timestamp against the plugin. It also checks
the optional `shvi/script_heap.txt` override. The plugin accepts no file,
an empty file or the value `2` with surrounding spaces, tabs or line breaks
within 256 bytes. Preflight never edits these files. A matching header does
not verify the full title image, plugin loading or gameplay.

For private replica tests, `-IndependentPeds` selects the plugin's per-peer
mode and disables the single NPC ghost. It requires an existing local
`shvi\remote_models.txt` allowlist. Use `-CheckOnly -IndependentPeds` to
validate the file without starting a session. This checks syntax only.
The plugin must still verify that the first model is available in the game.

### Private relay tests

The release build produces `g6mp-relay.exe`. Supply a disposable room code through
`G6MP_SECRET` in the process environment. Use `--bind 127.0.0.1:47860 --max 2`
for loopback tests. This prototype is for trusted networks. Keep it off the public
internet. The nine-participant limit comes from mailbox capacity.

Use the rebuilt client and relay together to test a quick restart. A new
admission gets a fresh tag even when the relay reuses the same player IDs.
After rejoining, both ends discard old movement and leave packets. The
client accepts one response per join request and retries that request
for up to six seconds. Older v1 peers can still connect with their original
packet format but lack this protection. A tagged client needs a fresh
connection to switch back to a legacy relay. Tags do not authenticate peers.

For seat arbitration tests use `--shared-car` on the rebuilt relay. On each
PC, work in a separate copy of the runtime. Use the build output's
`rust/release/victory.exe` as `target/release/victory.exe` in that copy,
put `shared-car.sha256` beside `Join.ps1`, and use the matching
`plugin/shvi/plugins/vicewire_remote.asi` in the isolated test installation.
Keep your original files. The checksums catch mixed builds.

Use `-SharedCar -Relay 127.0.0.1:47860 -CheckOnly` with the usual game
path for a local preflight. The check runs before any room code prompt.
For a private two-PC session use the host's private address. Omitting
`-CheckOnly` starts the game and enables `shared_car = on` in the temporary
configuration. The default launcher settings stay unchanged.

After the first assignment in
the client log, put `1 driver` or `1 passenger` in `g6mp-seat.txt` beside that
client's configuration. Use a higher number for each subsequent command, such as
`2 switch` or `3 exit`. Each client needs a separate directory. Commands left
from an earlier session are ignored. The relay assigns seats and shares a pose.
Ten seconds without a valid position update releases the affected seat even if
the connection is still alive. Sending a fresh stationary pose keeps the seat.
After a driver timeout the passenger can request a switch to take the wheel.
The relay keeps the last accepted car position across a handoff. A driver
update can move it at most four meters plus 100 meters per second of elapsed
time, capped at a quarter second. A rejected jump leaves the car in place
and does not extend the seat timeout. The plugin starts a new motion sample
when the seat assignment changes, even if the player keeps the same role.
Vehicle rendering, seat attachments and character animations still need in-game
verification.

The client waits up to 250 ms for a matching driver and passenger update
in the same seat assignment. It measures that time from the first packet
and keeps up to 32 revisions from each side. Late copies cannot renew a
seat confirmation. A newer assignment immediately retires the old one,
including when the partner's update is still in flight.

The Windows suite runs two additional native processes on loopback for a
loss and delay test. The relay fixture holds passenger packets for three
or four updates, drops selected packets on both sides, and delays and
duplicates the first switch request. Timed replays keep the original
arrival and observation times so the plugin sees the actual delay.

### Experimental front passenger

Use the current `Join.ps1` with the client, plugin and `shared-car.sha256`
from one verified build. Add `-IndependentPeds -SharedCar -RenderPassenger`
and the explicit private `-Relay` to the join command. Start with `-CheckOnly`.
The model allowlist is required. This mode skips the automatic meeting
teleport unless you set `-Meet` explicitly. It never starts a vehicle.

On the driver's PC, the local player must already be driving and the front
passenger seat must be free. The plugin checks a paired relay update before
it asks the game to seat its own replica. `front_passenger=1` in
`remote_status.txt` means the game interface returned that replica in the
seat. A handoff, lost authority or disconnect retires the replica. Remote
drivers are hidden in this mode. It does not move the local player into a
seat or create a vehicle for the other PC.

### Passenger-side driver test

Adding `-FollowDriver` to the front passenger options allows the plugin to
steer and move an existing car on the passenger's PC. Leave it off for
ordinary tests. It rejects an automatic meeting point. Run `-CheckOnly`
first on each isolated, authorized installation.

Use an empty, level test area. Place matching driveable two-seaters at rest
in the same position and direction on both PCs. Avoid mission vehicles.
One player takes the wheel, the other sits in the front passenger seat on
their own PC. Request the matching relay seats as described above. The
plugin never creates the car or moves a local player between seats. For a
handoff, stop first and coordinate both the relay switch and the physical
seat change.

Check `remote_status.txt` for `remote_driver=1` on the passenger's PC.
`follow_updates` counts control commands after the game interface confirms
the replica in the driver's seat. The controller only follows forward at up
to 6 m/s. It has no obstacle avoidance. A stalled driver clock, a long frame
or a rejected target stops control. The plugin only issues a stop while
the same replica and local passenger still occupy the same eligible vehicle.
If the car leaves the ground, it waits for wheel contact and rechecks both
seats before stopping.

Windows tests replay two native network clients through a mock game
interface. In-game placement, motion, seat changes and animation still
need verification.

### On-foot movement test

Run this separately from the vehicle tests. With the same matched build
and local model allowlist, use `-IndependentPeds -TestGaits` with an explicit
private `-Relay`. Start with `-CheckOnly`. Omit the seat options and `-Meet`.
The normal launcher modes leave this experiment off.

With a peer connected on an authorized installation, stand still, walk and
run steadily in turn. Avoid sprinting. Each PC learns three movement values
from its own character. It skips vehicles and ambiguous readings. Calibration
stays in memory and resets when the local character changes. If stable,
ordered values are unavailable, the plugin continues to place the replica
without requesting a movement blend.

Look for `gaits_ready=1` in `remote_status.txt`. Have the other player
alternate between walking, running and stopping. `gait_requests` counts
requests for plugin-owned replicas. `gait_matches` and `gait_mismatches`
count what the interface reports back. Three consecutive mismatches suspend
requests for that replica. Watch both characters to check whether the legs
actually move and stop in sync. A matching value alone cannot verify this.
