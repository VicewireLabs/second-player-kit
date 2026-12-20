# Private ReVIved-MP garage test

This folder is an independent local host example for the
[0.1.173 Windows release](https://github.com/ReVIvedMP/ReVIved-MP/releases/tag/v0.1.173-l4.1.22).
It contains a two-player configuration and a chat-based cooperative job.
It uses the server's Lua callbacks. There are no game files, wallet calls,
payments, public listings or client modifications here.

## Test on one PC

Use Python 3.11 or later and the pinned Windows release. From this folder,
pass the absolute path of its server executable and a new local directory
to the setup command. Both parent directories must already exist.

```powershell
python -B prepare_host.py "C:\Games\ReVIved\server\revived-server.exe" "C:\Games\VicewireHost"
```

Setup verifies all three file hashes before creating the directory. It copies
only the server, config and garage plugin. It refuses an existing directory
and starts no processes. The pinned Windows server has this SHA-256 digest.

```text
377db925a8dc58eb219ab0917aa1af947d1fe92d39630624612f3d097151be22
```

Check that UDP 7777 is free and the shell has no `REVIVED_LIST_KEY` or
other hosting overrides. In the new directory use
`.\revived-server.exe --config revived-server.toml`.
The [server configuration](https://docs.revive.mp/server/configuration/)
binds the test to 127.0.0.1. Other PCs cannot join that address. Leave the
Foxhound relay, Join.ps1 and its plugins out of this directory.

With the server running, open a second PowerShell window and run
`& "$env:VICEWIRE_BUILD_DIR\vicewire-host-check.exe"` after the kit build.
It sends one [status request](https://docs.revive.mp/integrations/server-discovery/)
to `127.0.0.1:7777` and checks the server name, version and local configuration.
An empty room should report `0/2 connected`. This checks the host only.
It does not join the game, list player names or test public connectivity.
Use the server's `quit` command to end an interactive test.

## Two-player job

1. The mechanic stands at a garage and types `/garage open`. The server
   records the location and assigns a shift number. Use `/garage status`
   to see the current job.
2. A teammate within five metres enters `/garage claim 1`, replacing 1
   with the shift number. The first valid claim wins.
3. Travel at least 30 metres from the start and enter `/garage collect 1`.
   Return within five metres and enter `/garage return 1`.
4. A shift closes after delivery, five minutes, a participant leaving or
   the mechanic entering `/garage close 1`. Jobs exist only in memory.
   A reconnect requires a fresh shift.

Only chat messages and the server's position samples are involved.
The script does not create vehicles, repair damage or award inventory.

## Verification limits

`tests/garage.lua` is a same-chunk test fixture. Append it to a temporary
copy of the plugin only for a disposable test. It runs 23 assertions using
synthetic players, positions and time. The regular server needs only the
production script. The packaged server loaded the script and ran these checks
in an isolated Windows test. No real game client joined.

The [source commit](https://github.com/ReVIvedMP/ReVIved-MP/tree/60ea182faa435df8e221008595c40b3746dcb779)
behind the release tag declares version 0.0.91. Its two bots exchanged
movement with the matching source-built server. The 0.1.173 server rejected
both bots with `WrongVersion`. Use matching 0.1.x clients for a live test.
Recorded positions were replayed separately as inputs to the job logic.
