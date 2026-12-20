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
    # Validate inputs and required files without changing settings or starting anything.
    [switch]$CheckOnly,
    # Use one plugin-owned replica per peer. Requires a local model allowlist.
    [switch]$IndependentPeds,
    # Opt-in on-foot animation test with the matching local three-file build.
    [switch]$TestGaits,
    # Test seat commands with a rebuilt client, matching plugin and dedicated relay.
    [switch]$SharedCar,
    # Experimental driver view. Only the plugin's own passenger can board.
    [switch]$RenderPassenger,
    # Opt into low-speed control of a two-seater while riding as passenger.
    [switch]$FollowDriver,
    # Extra layer switches, for example @{ VICTORY_TEXTURE_ROOM_PERCENT = '60' }.
    [hashtable]$More = @{}
)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$Game = (Resolve-Path -LiteralPath $Game -ErrorAction Stop).ProviderPath
# The client trims values and treats # as a comment. Reject values it would
# reinterpret, and keep names within the protocol's 32 UTF-8 bytes.
function Assert-ConfigValue([string]$Value, [string]$Label) {
    if ([string]::IsNullOrWhiteSpace($Value) -or $Value -ne $Value.Trim() -or $Value -match '[\p{Cc}\p{Cf}#]') {
        throw "Invalid $Label. Use a nonempty single line without control characters or comments."
    }
}
Assert-ConfigValue $Name 'player name'
if ($TestGaits -and (-not $IndependentPeds -or -not $PSBoundParameters.ContainsKey('Relay') -or
    $SharedCar -or $PrepareOnly -or $RenderPassenger -or $FollowDriver -or
    ($PSBoundParameters.ContainsKey('Meet') -and $Meet))) {
    throw 'TestGaits requires -IndependentPeds and an explicit -Relay. It cannot use SharedCar, PrepareOnly, RenderPassenger, FollowDriver or a nonempty -Meet.'
}
if ($TestGaits -and -not $PSBoundParameters.ContainsKey('Meet')) { $Meet = '' }
if ($FollowDriver -and (-not $RenderPassenger -or ($PSBoundParameters.ContainsKey('Meet') -and $Meet))) {
    throw 'FollowDriver requires -RenderPassenger and cannot use an automatic meeting point.'
}
if ($RenderPassenger -and (-not $SharedCar -or -not $IndependentPeds)) {
    throw 'RenderPassenger requires both -SharedCar and -IndependentPeds.'
}
# A default rendezvous teleport would remove the driver from their vehicle.
if ($RenderPassenger -and -not $PSBoundParameters.ContainsKey('Meet')) { $Meet = '' }
if ($SharedCar -and ($PrepareOnly -or -not $PSBoundParameters.ContainsKey('Relay'))) {
    throw 'SharedCar requires an explicit -Relay for a private room and cannot be used with -PrepareOnly.'
}
if ([Text.Encoding]::UTF8.GetByteCount($Name) -gt 32) { throw 'Player name exceeds 32 UTF-8 bytes.' }
Assert-ConfigValue $Relay 'relay'
if ($Relay -notmatch '^(?<host>\[[0-9A-Fa-f:%.]+\]|[A-Za-z0-9.-]+):(?<port>[0-9]{1,5})$') { throw 'Invalid relay host:port.' }
$relayHost = $Matches.host
$relayPort = [int]$Matches.port
if ($relayPort -lt 1 -or $relayPort -gt 65535) { throw 'Invalid relay port.' }
if ($relayHost.StartsWith('[')) {
    $ip = $null
    if (-not [Net.IPAddress]::TryParse($relayHost.Trim('[', ']'), [ref]$ip) -or $ip.AddressFamily -ne 'InterNetworkV6') {
        throw 'Invalid relay IPv6 address.'
    }
} elseif (@($relayHost.TrimEnd('.').Split('.') | Where-Object { $_ -notmatch '^[A-Za-z0-9](?:[A-Za-z0-9-]{0,61}[A-Za-z0-9])?$' }).Count -or $relayHost.Length -gt 253) {
    throw 'Invalid relay hostname.'
}
if ($Meet) {
    if ($Meet -match '[^0-9eE.,+\- \t]') { throw 'Invalid meeting point.' }
    $parts = $Meet.Trim() -split '[ \t]*,[ \t]*|[ \t]+'
    if ($parts.Count -ne 3) { throw 'Invalid meeting point: expected three coordinates.' }
    $point = @()
    foreach ($part in $parts) {
        [single]$number = 0
        if ($part -notmatch '^-?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?$' -or
            -not [single]::TryParse($part, [Globalization.NumberStyles]::Float, [Globalization.CultureInfo]::InvariantCulture, [ref]$number) -or
            -not [single]::IsFinite($number)) { throw 'Invalid meeting point coordinate.' }
        $point += $number
    }
    if ([Math]::Abs($point[0]) -ge 20000 -or [Math]::Abs($point[1]) -ge 20000 -or
        [Math]::Abs($point[2]) -ge 3000 -or [Math]::Abs($point[0]) + [Math]::Abs($point[1]) -le 1) { throw 'Meeting point is outside supported world coordinates.' }
}
$launcher = Join-Path $root 'scripts\play-foxhound.ps1'
$victory = Join-Path $root 'target\release\victory.exe'
$exe = Join-Path $Game 'game_scarlett_master.exe'
$hook = Join-Path $Game 'shvi\shvi_core.dll'
$plugin = Join-Path $Game 'shvi\plugins\vicewire_remote.asi'
$natives = Join-Path $Game 'shvi\natives\1794606036.json'
$switch = Join-Path $Game 'shvi\remote.txt'
foreach ($needed in $launcher, $victory, $exe, $hook, $plugin, $natives) {
    if (-not (Test-Path -LiteralPath $needed -PathType Leaf)) { throw "Missing: $needed" }
}
$want = '4cf36d398780c4bc669eb61cebbcdf2d92eb7c75423119fa1d4561264198f4f7'
if ((Get-FileHash -LiteralPath $natives -Algorithm SHA256).Hash -ne $want) {
    throw "The native table $natives is not the kit's. Back it up and copy the kit's shvi\natives\1794606036.json over it."
}
if (Get-Process victory -ErrorAction SilentlyContinue) { throw 'A game is already running. Close it first.' }
if ($SharedCar -or $TestGaits) {
    # The older bundled client rejects the shared_car option. Match both
    # fixed paths to the same local test build before prompting for a code.
    $pair = Join-Path $root 'shared-car.sha256'
    $stamp = Get-Item -LiteralPath $pair -Force -ErrorAction SilentlyContinue
    if (-not $stamp -or $stamp.PSIsContainer -or $stamp.LinkType -or $stamp.Length -gt 256) {
        if ($TestGaits) { throw 'TestGaits needs shared-car.sha256 from a successful kit build beside Join.ps1.' }
        throw 'SharedCar needs shared-car.sha256 from a successful kit build beside Join.ps1.'
    }
    $lines = [IO.File]::ReadAllLines($pair)
    # Older seat-only builds have two lines. Passenger placement and motion
    # tests also need the launcher from a build that passed the native replays.
    if ($lines.Count -notin 2, 3 -or
        (($RenderPassenger -or $TestGaits) -and ($lines.Count -ne 3 -or
            $lines[2] -ne "$((Get-FileHash -LiteralPath $PSCommandPath -Algorithm SHA256).Hash) *Join.ps1")) -or
        $lines[0] -ne "$((Get-FileHash -LiteralPath $victory -Algorithm SHA256).Hash) *victory.exe" -or
        $lines[1] -ne "$((Get-FileHash -LiteralPath $plugin -Algorithm SHA256).Hash) *vicewire_remote.asi") {
        throw 'Client, plugin and selected launcher mode must match shared-car.sha256 from the same kit build.'
    }
}
$meetFile = Join-Path $Game 'shvi\remote_meet.txt'
$pluginMode = 'on ghost'
$ghost = 'ghost = on'
if ($IndependentPeds -and -not $PrepareOnly) {
    $models = Join-Path $Game 'shvi\remote_models.txt'
    $item = Get-Item -LiteralPath $models -Force -ErrorAction SilentlyContinue
    if (-not $item -or $item.PSIsContainer -or $item.LinkType -or $item.Length -gt 4096) {
        throw 'Independent players require a local shvi\remote_models.txt file of at most 4096 bytes.'
    }
    # Match the plugin's byte-oriented parser, including the case-sensitive prefix.
    $keys = [Collections.Generic.HashSet[uint64]]::new()
    $raw = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($models))
    foreach ($row in $raw.Split("`n")) {
        $entry = $row.Split('#')[0].Trim([char[]]" `t`r")
        if (-not $entry) { continue }
        if ($entry -cnotmatch '^0x[0-9a-fA-F]{16}$') { throw 'Invalid entry in remote_models.txt.' }
        $key = [Convert]::ToUInt64($entry.Substring(2), 16)
        if ($key -le [uint32]::MaxValue -or -not $keys.Add($key) -or $keys.Count -gt 8) {
            throw 'Expected up to eight distinct full model keys in remote_models.txt.'
        }
    }
    if (-not $keys.Count) { throw 'The remote_models.txt allowlist is empty.' }
    $pluginMode = if ($TestGaits) { 'on gaits' } elseif ($FollowDriver) { 'on follow' } elseif ($RenderPassenger) { 'on ride' } else { 'on' }
    $ghost = 'ghost = off'
}

# The config holds the room code: it is written beside this script and removed when the game ends.
$config = Join-Path $root 'friend.cfg'
if (-not $PrepareOnly) {
    # Match the plugin's game_build() check without loading the title or
    # invoking the launcher. The native client still verifies the full image.
    $imageStream = $null
    $reader = $null
    try {
        $imageStream = [IO.File]::OpenRead($exe)
        $reader = [Reflection.PortableExecutable.PEReader]::new($imageStream)
        $headers = $reader.PEHeaders
        $supported = $headers.IsExe -and -not $headers.IsDll -and
            $headers.CoffHeader.Machine -eq [Reflection.PortableExecutable.Machine]::Amd64 -and
            $headers.PEHeader.Magic -eq [Reflection.PortableExecutable.PEMagic]::PE32Plus -and
            $headers.CoffHeader.TimeDateStamp -eq 1794606036
    } catch {
        throw 'Cannot read the title build. Check the title executable and its permissions.'
    } finally {
        if ($reader) { $reader.Dispose() }
        if ($imageStream) { $imageStream.Dispose() }
    }
    if (-not $supported) {
        throw 'Unsupported title build. The multiplayer plugin requires the matching x64 title and native table.'
    }

    # The plugin samples this override once at startup. Missing or zero
    # bytes use the default. Whitespace-only files are invalid overrides.
    $heapPath = Join-Path $Game 'shvi\script_heap.txt'
    $heapStream = $null
    $heapReader = $null
    try {
        $heapStream = [IO.File]::OpenRead($heapPath)
        $heapReader = [IO.BinaryReader]::new($heapStream)
        $heapBytes = $heapReader.ReadBytes(257)
        $heapValue = [Text.Encoding]::ASCII.GetString($heapBytes).Trim([char[]]" `t`r`n")
        if ($heapBytes.Length -gt 256 -or ($heapBytes.Length -and
            -not [string]::Equals($heapValue, '2', [StringComparison]::Ordinal))) {
            throw 'Invalid script_heap.txt. The plugin accepts an empty file or the value 2 within 256 bytes.'
        }
    } catch [IO.FileNotFoundException] {
        # No override is the normal configuration.
    } finally {
        if ($heapReader) { $heapReader.Dispose() }
        if ($heapStream) { $heapStream.Dispose() }
    }
    if (Test-Path -LiteralPath $config) { throw 'friend.cfg already exists. Move it aside before joining.' }
    foreach ($path in $switch, $meetFile) {
        $item = Get-Item -LiteralPath $path -Force -ErrorAction SilentlyContinue
        if ($item -and ($item.PSIsContainer -or $item.LinkType -or $item.IsReadOnly)) {
            throw 'The plugin settings must be writable, regular files.'
        }
    }
    if ($CodeFile) { $code = ([string](Get-Content -LiteralPath $CodeFile -Raw)).Trim() }
    elseif ($CheckOnly) { 'Local files checked. Room code skipped. No changes made.'; return }
    else { $code = [Net.NetworkCredential]::new('', (Read-Host 'Room code' -AsSecureString)).Password.Trim() }
    Assert-ConfigValue $code 'room code'
}
if ($CheckOnly) { $code = $null; 'Checks passed. No files changed or processes started.'; return }

# The layer reads its switches from the environment. VICTORY_MP is relative to this folder, where the layer runs.
$switches = @{ VICTORY_NO_WATCHDOG = '1'; VICTORY_LOG = 'info' }
foreach ($k in $More.Keys) { $switches[$k] = $More[$k] }
if (-not $PrepareOnly) {
    $switches.VICTORY_MP = 'friend.cfg'
    $switches.VICTORY_LOAD_DLLS = $hook
}
$launch = @{ Exe = $exe; Dlss = $Dlss; More = $switches }
if (-not $SeriesX) { $launch.SeriesS = $true }
if ($FrameGen) { $launch.FrameGen = $true }
if ($PrepareOnly) { $launch.PrepareOnly = $true }
$previous = @{}
$changed = @()
$configCreated = $false
try {
    if (-not $PrepareOnly) {
        foreach ($path in $switch, $meetFile) {
            if (Test-Path -LiteralPath $path) { $previous[$path] = [IO.File]::ReadAllBytes($path) }
            else { $previous[$path] = $null }
        }
        # CreateNew refuses to overwrite a config created after the preflight.
        $stream = [IO.File]::Open($config, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::None)
        $configCreated = $true
        try {
            $lines = "relay = $Relay", "secret = $code", "name = $Name", 'mode = game', 'hz = 20', $ghost, 'remote_peds = on'
            if ($SharedCar) { $lines += 'shared_car = on' }
            $data = [Text.UTF8Encoding]::new($false).GetBytes(($lines -join "`n") + "`n")
            $stream.Write($data, 0, $data.Length)
        } finally { $stream.Dispose(); $code = $null; $lines = $null; $data = $null }
        $changed += $switch
        Set-Content -LiteralPath $switch -Value $pluginMode -Encoding ascii
        $changed += $meetFile
        if ($Meet) { Set-Content -LiteralPath $meetFile -Value $Meet -Encoding ascii }
        elseif ($null -ne $previous[$meetFile]) { Remove-Item -LiteralPath $meetFile -Force }
    }
    "Client log: $(Join-Path $root 'g6mp-client.log')   Status: $(Join-Path $Game 'shvi\remote_status.txt')"
    & $launcher @launch
} finally {
    try {
        if ($configCreated) { Remove-Item -LiteralPath $config -Force }
    } finally {
        $failed = @()
        foreach ($path in $changed) {
            try {
                $item = Get-Item -LiteralPath $path -Force -ErrorAction SilentlyContinue
                if ($item -and ($item.PSIsContainer -or $item.LinkType)) { throw 'Setting replaced.' }
                if ($null -ne $previous[$path]) { [IO.File]::WriteAllBytes($path, $previous[$path]) }
                elseif ($item) { Remove-Item -LiteralPath $path -Force }
            } catch {
                $failed += [IO.Path]::GetFileName($path)
            }
        }
        if ($failed.Count) { throw "Could not restore plugin settings ($($failed -join ', '))." }
    }
}
