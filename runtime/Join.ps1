# Start the game on the Foxhound layer with the second player on.
#   pwsh -File Join.ps1 -Game 'D:\path\to\game folder'            asks for the room code (hidden), then starts
#   pwsh -File Join.ps1 -Game ... -Name josh -FrameGen -Dlss balanced
# The window that opens is the game: closing it ends the game. The first start after a new victory.exe translates
# shaders and compiles pipelines before the window opens (several minutes, up to about 15).
# Do NOT start the game through Foxhound.exe for multiplayer: it removes the switches this script sets.
param(
    [Parameter(Mandatory)][string]$Game,
    [string]$Name = 'second-player',
    [string]$Relay = '5.78.206.33:47860',
    # A file holding only the room code, for an unattended start. Without it the code is asked for, hidden.
    [string]$CodeFile = '',
    # Where the plugin puts you once the world is up: 'x y z' in world metres, by the game's own teleport. The
    # host stands 2.5 m beside this point. '' leaves you where the save loads.
    [string]$Meet = '1611.0 594.9 3.5',
    [ValidateSet('off', 'dlaa', 'quality', 'balanced', 'performance')][string]$Dlss = 'off',
    [switch]$FrameGen,
    [switch]$SeriesX,
    [switch]$PrepareOnly,
    # Extra layer switches, for example @{ VICTORY_TEXTURE_ROOM_PERCENT = '60' }.
    [hashtable]$More = @{}
)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$launcher = Join-Path $root 'scripts\play-foxhound.ps1'
$victory = Join-Path $root 'target\release\victory.exe'
$exe = Join-Path $Game 'game_scarlett_master.exe'
$hook = Join-Path $Game 'shvi\shvi_core.dll'
$plugin = Join-Path $Game 'shvi\plugins\vicewire_remote.asi'
$natives = Join-Path $Game 'shvi\natives\1794606036.json'
$switch = Join-Path $Game 'shvi\remote.txt'
foreach ($needed in $launcher, $victory, $exe, $hook, $plugin, $natives) {
    if (-not (Test-Path -LiteralPath $needed)) { throw "Missing: $needed" }
}
$want = '4cf36d398780c4bc669eb61cebbcdf2d92eb7c75423119fa1d4561264198f4f7'
if ((Get-FileHash -LiteralPath $natives -Algorithm SHA256).Hash -ne $want) {
    throw "The native table $natives is not the kit's. Back it up and copy the kit's shvi\natives\1794606036.json over it."
}
if (Get-Process victory -ErrorAction SilentlyContinue) { throw 'A game is already running. Close it first.' }
Set-Content -LiteralPath $switch -Value 'on ghost' -Encoding ascii
$meetFile = Join-Path $Game 'shvi\remote_meet.txt'
if ($Meet) { Set-Content -LiteralPath $meetFile -Value $Meet -Encoding ascii }
else { Remove-Item -LiteralPath $meetFile -Force -ErrorAction SilentlyContinue }

# The config holds the room code: it is written beside this script and removed when the game ends.
$config = Join-Path $root 'friend.cfg'
if ($CodeFile) { $code = (Get-Content -LiteralPath $CodeFile -Raw).Trim() }
else { $code = [Net.NetworkCredential]::new('', (Read-Host 'Room code' -AsSecureString)).Password.Trim() }
if (-not $code) { throw 'No room code given.' }
$lines = "relay = $Relay", "secret = $code", "name = $Name", 'mode = game', 'hz = 20', 'ghost = on', 'remote_peds = on'
[IO.File]::WriteAllLines($config, $lines, [Text.UTF8Encoding]::new($false))
$code = $null

# The layer reads its switches from the environment. VICTORY_MP is relative to this folder, where the layer runs.
$switches = @{ VICTORY_NO_WATCHDOG = '1'; VICTORY_LOG = 'info' }
foreach ($k in $More.Keys) { $switches[$k] = $More[$k] }
$switches.VICTORY_MP = 'friend.cfg'; $switches.VICTORY_LOAD_DLLS = $hook
$launch = @{ Exe = $exe; Dlss = $Dlss; More = $switches }
if (-not $SeriesX) { $launch.SeriesS = $true }
if ($FrameGen) { $launch.FrameGen = $true }
if ($PrepareOnly) { $launch.PrepareOnly = $true }
try {
    "Client log: $(Join-Path $root 'g6mp-client.log')   Status: $(Join-Path $Game 'shvi\remote_status.txt')"
    & $launcher @launch
} finally {
    Remove-Item -LiteralPath $config -Force -ErrorAction SilentlyContinue
}
