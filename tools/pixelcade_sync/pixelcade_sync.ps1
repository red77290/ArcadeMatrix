# pixelcade_sync.ps1 - one-shot PC-side tool (Windows) to pre-cache Pixelcade marquee artwork
# into a folder you then copy onto the ArcadeMatrix SD card, instead of the ESP32 fetching images
# live from GitHub on every game launch (it has no spare flash/RAM/CPU budget for that - see
# docs/DEVELOPER.md's "Pixelcade-style marquee/box-art integration" section).
#
# Usage:
#   .\pixelcade_sync.ps1                              # sync every system Pixelcade has art for
#   .\pixelcade_sync.ps1 -Systems mame,snes,nes       # only sync the systems you actually use
#   .\pixelcade_sync.ps1 -Dest D:\sdcard\pixelcade -Systems mame
#
# Then copy the resulting folder onto the root of your SD card, so you end up with paths like
# \pixelcade\mame\pacman.png on the card.
#
# Requires only what ships built-in with Windows 10/11: PowerShell 5+ and .NET ZipFile.
# No Python, no third-party installs needed.

param(
    [string]$Dest = ".\pixelcade",
    [string[]]$Systems = @(),
    [string]$ZipPath = ""
)

$ErrorActionPreference = "Stop"

$PixelcadeZipUrl = "https://github.com/red77290/pixelcade/archive/refs/heads/master.zip"
$DefaultRootPrefix = "pixelcade-master"
$SkipDirs = @(".git", ".github", "scripts", "docs", "_catalog")
$ValidExtensions = @(".png", ".gif", ".jpg", ".jpeg")

# --- Prerequisite check (explicit, so a non-technical user knows exactly what's needed) ---
$psVersion = $PSVersionTable.PSVersion.Major
if ($psVersion -lt 5) {
    Write-Host "ERROR: PowerShell 5.0 or newer is required (found $($PSVersionTable.PSVersion))." -ForegroundColor Red
    Write-Host "Update via Windows Update, or install PowerShell 7+ from https://aka.ms/powershell" -ForegroundColor Red
    exit 1
}

try {
    Add-Type -AssemblyName System.IO.Compression -ErrorAction Stop
    Add-Type -AssemblyName System.IO.Compression.FileSystem -ErrorAction Stop
} catch {
    Write-Host "ERROR: Required .NET System.IO.Compression assembly could not be loaded: $_" -ForegroundColor Red
    exit 1
}

# Ensure TLS 1.2 is enabled on Windows 10 PowerShell 5.1 (.NET Framework 4.x)
try {
    [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
} catch {
    # Ignore if platform manages TLS versions automatically (.NET Core / PS 7+)
}

# Resolve destination literally via .NET so paths containing '[' or ']' never trigger PowerShell wildcard errors
if ([string]::IsNullOrWhiteSpace($Dest)) {
    $Dest = ".\pixelcade"
}
$DestClean = $Dest.Trim().Trim('"').Trim("'")
if ([System.IO.Path]::IsPathRooted($DestClean)) {
    $DestFullPath = [System.IO.Path]::GetFullPath($DestClean)
} else {
    $DestFullPath = [System.IO.Path]::GetFullPath((Join-Path $PWD.ProviderPath $DestClean))
}
[void][System.IO.Directory]::CreateDirectory($DestFullPath)

$WorkDir = $null
$ZipFile = $null
$zipArchive = $null

try {
    if (-not [string]::IsNullOrWhiteSpace($ZipPath)) {
        $ZipClean = $ZipPath.Trim().Trim('"').Trim("'")
        $ZipFile = if ([System.IO.Path]::IsPathRooted($ZipClean)) {
            [System.IO.Path]::GetFullPath($ZipClean)
        } else {
            [System.IO.Path]::GetFullPath((Join-Path $PWD.ProviderPath $ZipClean))
        }
        if (-not [System.IO.File]::Exists($ZipFile)) {
            Write-Host "ERROR: Specified ZipPath does not exist: $ZipFile" -ForegroundColor Red
            exit 1
        }
        Write-Host "Using local Pixelcade archive: $ZipFile"
    } else {
        $WorkDir = Join-Path ([System.IO.Path]::GetTempPath()) "am_px_$([guid]::NewGuid().ToString('N').Substring(0, 8))"
        [void][System.IO.Directory]::CreateDirectory($WorkDir)
        $ZipFile = Join-Path $WorkDir "pixelcade.zip"

        Write-Host "Downloading Pixelcade repository snapshot from $PixelcadeZipUrl ..."
        $prevProgress = $ProgressPreference
        try {
            # Suppress PowerShell 5.1 per-chunk progress rendering (speeds up multi-hundred-MB downloads 20x+)
            # and pass -UseBasicParsing so clean Windows installs without legacy IE DOM never fail.
            $ProgressPreference = "SilentlyContinue"
            Invoke-WebRequest -Uri $PixelcadeZipUrl -OutFile $ZipFile -UserAgent "ArcadeMatrix-pixelcade-sync" -UseBasicParsing
        } catch {
            Write-Host "ERROR: failed to download Pixelcade repository: $_" -ForegroundColor Red
            Write-Host "Check your internet connection and that github.com is reachable (proxy/firewall?)." -ForegroundColor Red
            exit 1
        } finally {
            $ProgressPreference = $prevProgress
        }

        $sizeMb = [math]::Round(([System.IO.FileInfo]::new($ZipFile)).Length / 1MB, 1)
        Write-Host "Downloaded $sizeMb MB."
    }

    Write-Host "Indexing archive entries ..."
    $zipArchive = [System.IO.Compression.ZipFile]::OpenRead($ZipFile)

    # Detect archive top-level folder prefix (e.g. "pixelcade-master/")
    $rootPrefix = $null
    foreach ($entry in $zipArchive.Entries) {
        $norm = $entry.FullName.Replace('\', '/')
        $slash = $norm.IndexOf('/')
        if ($slash -gt 0) {
            $candidate = $norm.Substring(0, $slash)
            if ($candidate -eq $DefaultRootPrefix) {
                $rootPrefix = $candidate
                break
            }
            if ($null -eq $rootPrefix) {
                $rootPrefix = $candidate
            }
        }
    }

    if ([string]::IsNullOrWhiteSpace($rootPrefix)) {
        Write-Host "ERROR: unexpected archive layout, '$DefaultRootPrefix' folder not found in archive." -ForegroundColor Red
        exit 1
    }

    $skipSet = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)
    foreach ($s in $SkipDirs) { [void]$skipSet.Add($s) }

    $extSet = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)
    foreach ($e in $ValidExtensions) { [void]$extSet.Add($e) }

    # Case-insensitive lookup: lowerSystemName -> canonical folder name in archive
    $availableSystems = New-Object 'System.Collections.Generic.Dictionary[string,string]' ([System.StringComparer]::OrdinalIgnoreCase)
    # canonicalSystemName -> List[ZipArchiveEntry] of direct child artwork files
    $artworkBySystem = New-Object 'System.Collections.Generic.Dictionary[string,System.Collections.Generic.List[System.IO.Compression.ZipArchiveEntry]]' ([System.StringComparer]::OrdinalIgnoreCase)
    # fileName -> ZipArchiveEntry inside _catalog/
    $catalogEntries = New-Object 'System.Collections.Generic.Dictionary[string,System.IO.Compression.ZipArchiveEntry]' ([System.StringComparer]::OrdinalIgnoreCase)
    $consoleCsvEntry = $null

    $prefixWithSlash = "$rootPrefix/"
    foreach ($entry in $zipArchive.Entries) {
        $norm = $entry.FullName.Replace('\', '/')
        if (-not $norm.StartsWith($prefixWithSlash, [System.StringComparison]::OrdinalIgnoreCase)) {
            continue
        }
        $rel = $norm.Substring($prefixWithSlash.Length)
        if ([string]::IsNullOrEmpty($rel)) { continue }

        $parts = $rel.Split('/')
        $topDir = $parts[0]
        if ([string]::IsNullOrEmpty($topDir)) { continue }
        if (($topDir -eq ".") -or ($topDir -eq "..") -or $topDir.Contains("..") -or ($topDir.IndexOfAny([System.IO.Path]::GetInvalidFileNameChars()) -ge 0)) {
            continue
        }

        if ($parts.Length -eq 1 -and $topDir.Equals("console.csv", [System.StringComparison]::OrdinalIgnoreCase)) {
            $consoleCsvEntry = $entry
            continue
        }

        if ($topDir.Equals("_catalog", [System.StringComparison]::OrdinalIgnoreCase)) {
            if ($parts.Length -eq 2 -and (-not [string]::IsNullOrEmpty($parts[1]))) {
                $catLeaf = $parts[1]
                if (($catLeaf -ne ".") -and ($catLeaf -ne "..") -and (-not $catLeaf.Contains("..")) -and ($catLeaf.IndexOfAny([System.IO.Path]::GetInvalidFileNameChars()) -lt 0)) {
                    $catalogEntries[$catLeaf] = $entry
                }
            }
            continue
        }

        if ($skipSet.Contains($topDir)) {
            continue
        }

        # Register directory if it appears either as an explicit folder entry ("snes/") or has files under it ("snes/foo.png")
        if ($parts.Length -ge 2) {
            if (-not $availableSystems.ContainsKey($topDir)) {
                $availableSystems[$topDir] = $topDir
                $artworkBySystem[$topDir] = New-Object 'System.Collections.Generic.List[System.IO.Compression.ZipArchiveEntry]'
            }
        }

        # Match maxdepth 1 artwork files directly under <system>/<file> (same as pixelcade_sync.sh)
        if ($parts.Length -eq 2 -and (-not [string]::IsNullOrEmpty($parts[1]))) {
            $fileName = $parts[1]
            if (($fileName -eq ".") -or ($fileName -eq "..") -or $fileName.Contains("..") -or ($fileName.IndexOfAny([System.IO.Path]::GetInvalidFileNameChars()) -ge 0)) {
                continue
            }
            $ext = [System.IO.Path]::GetExtension($fileName)
            if (-not [string]::IsNullOrEmpty($ext) -and $extSet.Contains($ext)) {
                $canonical = $availableSystems[$topDir]
                $artworkBySystem[$canonical].Add($entry)
            }
        }
    }

    if ($availableSystems.Count -eq 0) {
        Write-Host "ERROR: no artwork system folders found under '$rootPrefix/' in archive." -ForegroundColor Red
        exit 1
    }

    # Mirrors `PixelcadeArtResolver::mapSystemToPixelcadeFolder()` + regional companion folders
    # so Recalbox/Batocera/RetroPie system IDs (e.g. `megadrive`, `fbneo`, `ps1`, `saturn`, `nds`)
    # always extract the exact Pixelcade folders & `_catalog/*.txt` manifests expected by the ESP32!
    $systemAliasMap = @{
        "mame" = @("mame"); "mame2003" = @("mame"); "mame2003plus" = @("mame"); "mame2010" = @("mame")
        "fbneo" = @("mame"); "fba" = @("mame"); "fbalibretro" = @("mame"); "arcade" = @("mame"); "hbmame" = @("mame")
        "cps" = @("mame"); "cps1" = @("mame", "capcom_play_system"); "cps2" = @("mame", "capcom_play_system_ii"); "cps3" = @("mame", "capcom_play_system_iii")
        "capcom" = @("mame"); "konami" = @("mame"); "konamigx" = @("mame"); "taito" = @("mame"); "taitognet" = @("mame")
        "dataeast" = @("mame"); "deco" = @("mame"); "midway" = @("mame"); "irem" = @("mame"); "iremm72" = @("mame"); "iremm92" = @("mame")
        "namco" = @("mame"); "namcosystem10" = @("mame"); "namcosystem11" = @("mame"); "namcosystem12" = @("mame")
        "namcosystem21" = @("mame"); "namcosystem22" = @("mame"); "namcosystem246" = @("mame"); "namcosystem256" = @("mame")
        "toaplan" = @("mame"); "technos" = @("mame"); "tecmo" = @("mame"); "koeitecmo" = @("mame")
        "psikyo" = @("mame"); "kaneko" = @("mame"); "atlus" = @("mame"); "seta" = @("mame"); "sunsoft" = @("mame")
        "videosystem" = @("mame"); "nmk" = @("mame"); "visco" = @("mame"); "raizing" = @("mame"); "eighting" = @("mame")
        "banpresto" = @("mame"); "jaleco" = @("mame"); "nichibutsu" = @("mame"); "seibu" = @("mame"); "snk" = @("mame")
        "sammy" = @("mame"); "gaelco" = @("mame"); "igs" = @("mame"); "pgm" = @("mame"); "williams" = @("mame")
        "bally" = @("mame"); "gottlieb" = @("mame"); "stern" = @("mame"); "universal" = @("mame"); "exidy" = @("mame")
        "cinematronics" = @("mame"); "atari" = @("mame"); "sega" = @("mame")
        "segasystem1" = @("mame"); "segasystem2" = @("mame"); "segasystem16" = @("mame"); "segasystem18" = @("mame")
        "segasystem24" = @("mame"); "segasystem32" = @("mame"); "segachihiro" = @("mame"); "segahikaru" = @("mame")
        "hikaru" = @("mame"); "chihiro" = @("mame"); "model3" = @("mame"); "segamodel3" = @("mame")
        "gw" = @("mame"); "gameandwatch" = @("mame")
        "nintendoarcade" = @("nintendo_arcade_systems")
        "cave" = @("cave"); "cave3rd" = @("cave")
        "neogeo" = @("neogeo"); "neogeomvs" = @("snk_neo_geo_mvs"); "neogeoaes" = @("snk_neo_geo_aes")
        "neogeocd" = @("snk_neo_geo_cd", "neogeo"); "neocdz" = @("snk_neo_geo_cd", "neogeo")
        "naomi" = @("sega_naomi"); "naomi2" = @("sega_naomi"); "naomigd" = @("sega_naomi"); "seganaomi" = @("sega_naomi")
        "atomiswave" = @("sammy_atomiswave"); "sammyatomiswave" = @("sammy_atomiswave")
        "model2" = @("sega_model_2"); "segamodel2" = @("sega_model_2")
        "stv" = @("sega_st-v"); "segastv" = @("sega_st-v")
        "triforce" = @("sega_triforce", "triforce"); "segatriforce" = @("sega_triforce", "triforce")
        "lindbergh" = @("teknoparrot"); "segalindbergh" = @("teknoparrot"); "teknoparrot" = @("teknoparrot")
        "ringedge" = @("sega_ring"); "ringwide" = @("sega_ring"); "segaringedge" = @("sega_ring"); "segaringwide" = @("sega_ring")
        "taitotypex" = @("taito_type_x"); "typex" = @("taito_type_x")
        "daphne" = @("daphne"); "hypseus" = @("daphne")
        "singe" = @("daphne_singe", "daphne"); "daphnesinge" = @("daphne_singe", "daphne")
        "actionmax" = @("wow_action_max"); "americanlasergames" = @("american_laser_games"); "alg" = @("american_laser_games")
        "lightgun" = @("gun_games"); "gungames" = @("gun_games")
        "nes" = @("nes", "nintendo_famicom"); "nintendoentertainmentsystem" = @("nes", "nintendo_famicom")
        "famicom" = @("nintendo_famicom", "nes"); "fc" = @("nintendo_famicom", "nes"); "nintendofamicom" = @("nintendo_famicom", "nes")
        "fds" = @("nintendo_famicom_disk_system", "nes"); "famicomdisksystem" = @("nintendo_famicom_disk_system", "nes")
        "snes" = @("snes", "nintendo_super_famicom"); "supernintendo" = @("snes", "nintendo_super_famicom")
        "snesmsu1" = @("snes", "nintendo_super_famicom"); "snesturbo" = @("snes", "nintendo_super_famicom")
        "sfc" = @("nintendo_super_famicom", "snes"); "superfamicom" = @("nintendo_super_famicom", "snes")
        "satellaview" = @("nintendo_satellaview"); "bsx" = @("nintendo_satellaview")
        "sufami" = @("nintendo_sufami_turbo"); "sufamiturbo" = @("nintendo_sufami_turbo")
        "n64" = @("n64"); "nintendo64" = @("n64"); "n64dd" = @("n64")
        "gc" = @("nintendo_gamecube"); "gamecube" = @("nintendo_gamecube"); "ngc" = @("nintendo_gamecube"); "nintendogamecube" = @("nintendo_gamecube")
        "wii" = @("nintendo_wii"); "nintendowii" = @("nintendo_wii"); "wiiware" = @("nintendo_wii")
        "wiiu" = @("nintendo_wii_u"); "nintendowiiu" = @("nintendo_wii_u")
        "switch" = @("nintendo_switch"); "nintendoswitch" = @("nintendo_switch")
        "gb" = @("gb"); "gameboy" = @("gb"); "sgb" = @("gb"); "supergameboy" = @("gb")
        "gbc" = @("gbc"); "gameboycolor" = @("gbc")
        "gba" = @("gba"); "gameboyadvance" = @("gba")
        "nds" = @("nintendo_ds"); "ds" = @("nintendo_ds"); "nintendods" = @("nintendo_ds")
        "3ds" = @("nintendo_3ds"); "n3ds" = @("nintendo_3ds"); "nintendo3ds" = @("nintendo_3ds")
        "virtualboy" = @("virtualboy"); "vb" = @("virtualboy")
        "sg1000" = @("sega_sg-1000"); "segasg1000" = @("sega_sg-1000")
        "mastersystem" = @("mastersystem"); "sms" = @("mastersystem"); "segamastersystem" = @("mastersystem")
        "megadrive" = @("genesis", "megadrive"); "genesis" = @("genesis", "megadrive")
        "segamegadrive" = @("genesis", "megadrive"); "segagenesis" = @("genesis", "megadrive")
        "megadrivejp" = @("megadrive", "genesis")
        "segacd" = @("segacd"); "megacd" = @("segacd"); "mcd" = @("segacd")
        "sega32x" = @("sega32x"); "32x" = @("sega32x"); "mega32x" = @("sega32x")
        "saturn" = @("sega_saturn"); "segasaturn" = @("sega_saturn")
        "dreamcast" = @("dreamcast"); "dc" = @("dreamcast"); "segadreamcast" = @("dreamcast")
        "gamegear" = @("gamegear"); "gg" = @("gamegear"); "segagamegear" = @("gamegear")
        "psx" = @("psx"); "ps1" = @("psx"); "playstation" = @("psx"); "sonyplaystation" = @("psx")
        "ps2" = @("ps2"); "playstation2" = @("ps2"); "sonyplaystation2" = @("ps2")
        "ps3" = @("sony_playstation_3"); "playstation3" = @("sony_playstation_3"); "sonyplaystation3" = @("sony_playstation_3")
        "psp" = @("psp"); "playstationportable" = @("psp")
        "pspminis" = @("sony_playstation_minis"); "psminis" = @("sony_playstation_minis")
        "xbox" = @("microsoft_xbox"); "microsoftxbox" = @("microsoft_xbox")
        "pcengine" = @("pcengine", "nec_turbografx-16"); "pce" = @("pcengine", "nec_turbografx-16")
        "tg16" = @("nec_turbografx-16", "pcengine"); "turbografx16" = @("nec_turbografx-16", "pcengine"); "turbografx" = @("nec_turbografx-16", "pcengine")
        "pcenginecd" = @("nec_pc_engine-cd", "nec_turbografx_cd"); "pcecd" = @("nec_pc_engine-cd", "nec_turbografx_cd")
        "tg16cd" = @("nec_turbografx_cd", "nec_pc_engine-cd"); "turbografxcd" = @("nec_turbografx_cd", "nec_pc_engine-cd"); "cdrom2" = @("nec_turbografx_cd", "nec_pc_engine-cd")
        "supergrafx" = @("supergrafx", "nec_supergrafx"); "sgx" = @("supergrafx", "nec_supergrafx")
        "necsupergrafx" = @("nec_supergrafx", "supergrafx")
        "pcfx" = @("nec_pc_fx"); "necpcfx" = @("nec_pc_fx")
        "ngp" = @("ngpc"); "ngpc" = @("ngpc"); "neogeopocket" = @("ngpc"); "neogeopocketcolor" = @("ngpc")
        "wswan" = @("wonderswan"); "wonderswan" = @("wonderswan"); "ws" = @("wonderswan")
        "wswanc" = @("wonderswancolor"); "wonderswancolor" = @("wonderswancolor"); "wsc" = @("wonderswancolor")
        "supervision" = @("watara_supervision"); "watarasupervision" = @("watara_supervision")
        "casio" = @("casio_pv-1000"); "pv1000" = @("casio_pv-1000"); "casiopv1000" = @("casio_pv-1000")
        "adventurevision" = @("entex_adventure_vision"); "advision" = @("entex_adventure_vision")
        "atari2600" = @("atari2600"); "a2600" = @("atari2600")
        "atari5200" = @("atari5200"); "a5200" = @("atari5200")
        "atari7800" = @("atari7800"); "a7800" = @("atari7800")
        "atari800" = @("atari800"); "atarixe" = @("atari800"); "xegs" = @("atari800")
        "atarist" = @("atari_st"); "atariste" = @("atari_st")
        "atarilynx" = @("atarilynx"); "lynx" = @("atarilynx")
        "atarijaguar" = @("atarijaguar"); "jaguar" = @("atarijaguar"); "atarijaguarcd" = @("atarijaguar")
        "colecovision" = @("coleco"); "coleco" = @("coleco")
        "intellivision" = @("intellivision"); "intv" = @("intellivision")
        "odyssey2" = @("odyssey"); "videopac" = @("odyssey"); "o2em" = @("odyssey"); "odyssey" = @("odyssey")
        "astrocade" = @("bally_astrocade"); "ballyastrocade" = @("bally_astrocade")
        "arcadia" = @("emerson_arcadia_2001"); "arcadia2001" = @("emerson_arcadia_2001")
        "3do" = @("3do"); "panasonic3do" = @("3do")
        "amiga" = @("amiga"); "amiga500" = @("amiga"); "amiga600" = @("amiga"); "amiga1200" = @("amiga"); "amigacd32" = @("amiga"); "cd32" = @("amiga")
        "c64" = @("c64"); "commodore64" = @("c64")
        "amstradcpc" = @("amstradcpc"); "cpc" = @("amstradcpc")
        "gx4000" = @("amstrad_gx4000", "amstradcpc"); "amstradgx4000" = @("amstrad_gx4000", "amstradcpc")
        "dos" = @("dos", "pc"); "msdos" = @("dos", "pc"); "pc" = @("pc", "dos")
        "mugen" = @("mugen"); "ikemen" = @("mugen")
        "vpinball" = @("visualpinball"); "visualpinball" = @("visualpinball")
        "fpinball" = @("futurepinball"); "futurepinball" = @("futurepinball")
        "pinballfx" = @("pinball_fx"); "pinballfx2" = @("pinball_fx2"); "pinballfx3" = @("pinball_fx3")
    }

    $selectedSystems = New-Object 'System.Collections.Generic.List[string]'
    $seenRaw = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)
    $seenFinalSystems = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)

    if ($Systems.Count -gt 0) {
        $requestedRaw = New-Object 'System.Collections.Generic.List[string]'
        foreach ($item in $Systems) {
            if ($null -eq $item) { continue }
            foreach ($part in ($item -split ',')) {
                $trimmed = $part.Trim()
                if ($trimmed.Length -gt 0 -and $seenRaw.Add($trimmed)) {
                    $requestedRaw.Add($trimmed)
                }
            }
        }
        Write-Host "Filtering to systems: $($requestedRaw -join ', ') (plus console logos)"
        foreach ($req in $requestedRaw) {
            $normKey = ($req.ToLowerInvariant() -replace '[\s_\-\.]', '')
            $matchedAny = $false
            $resolvedNames = New-Object 'System.Collections.Generic.List[string]'

            if ($systemAliasMap.ContainsKey($normKey)) {
                foreach ($targetFolder in $systemAliasMap[$normKey]) {
                    if ($availableSystems.ContainsKey($targetFolder)) {
                        $canon = $availableSystems[$targetFolder]
                        $matchedAny = $true
                        $resolvedNames.Add($canon)
                        if ($seenFinalSystems.Add($canon)) {
                            $selectedSystems.Add($canon)
                        }
                    }
                }
                if ($matchedAny) {
                    $joinedResolved = ($resolvedNames -join ', ')
                    if (-not $joinedResolved.Equals($req, [System.StringComparison]::OrdinalIgnoreCase)) {
                        Write-Host "  -> Mapped '$req' to Pixelcade folder(s): $joinedResolved" -ForegroundColor Cyan
                    }
                }
            }

            if (-not $matchedAny) {
                if ($availableSystems.ContainsKey($req)) {
                    $canon = $availableSystems[$req]
                    if ($seenFinalSystems.Add($canon)) {
                        $selectedSystems.Add($canon)
                    }
                } else {
                    Write-Host "WARNING: no such system folder in Pixelcade repo: $req (skipped)" -ForegroundColor Yellow
                }
            }
        }
        if ($availableSystems.ContainsKey("console")) {
            $canonConsole = $availableSystems["console"]
            if ($seenFinalSystems.Add($canonConsole)) {
                $selectedSystems.Add($canonConsole)
            }
        }
    } else {
        $allNames = @($availableSystems.Values) | Sort-Object
        foreach ($sysName in $allNames) {
            if ($seenFinalSystems.Add($sysName)) {
                $selectedSystems.Add($sysName)
            }
        }
    }

    function ConvertTo-LongSafePath([string]$FullPath) {
        if (([System.IO.Path]::DirectorySeparatorChar -eq '\') -and ($FullPath.Length -ge 240) -and (-not $FullPath.StartsWith('\\?\'))) {
            if ($FullPath.StartsWith('\\')) {
                return ('\\?\UNC\' + $FullPath.Substring(2))
            }
            return ('\\?\' + $FullPath)
        }
        return $FullPath
    }

    function Extract-EntrySafely($ZipEntry, [string]$TargetPath) {
        $ioPath = ConvertTo-LongSafePath $TargetPath
        [System.IO.Compression.ZipFileExtensions]::ExtractToFile($ZipEntry, $ioPath, $true)
    }

    Write-Host "Extracting artwork directly to $DestFullPath ..."
    $destRootPrefix = $DestFullPath.TrimEnd('\', '/') + [System.IO.Path]::DirectorySeparatorChar

    # 1. Extract console.csv and _catalog/* FIRST so offline ESP32 catalog resolution is always
    #    present even if an individual artwork file later hits a filesystem/MAX_PATH constraint.
    if ($null -ne $consoleCsvEntry) {
        $csvTarget = [System.IO.Path]::GetFullPath((Join-Path $DestFullPath "console.csv"))
        if ($csvTarget.StartsWith($destRootPrefix, [System.StringComparison]::OrdinalIgnoreCase)) {
            Extract-EntrySafely $consoleCsvEntry $csvTarget
        }
    }

    $catalogCopied = 0
    if ($catalogEntries.Count -gt 0) {
        $destCatalog = [System.IO.Path]::GetFullPath((Join-Path $DestFullPath "_catalog"))
        if (-not $destCatalog.StartsWith($destRootPrefix, [System.StringComparison]::OrdinalIgnoreCase)) {
            Write-Host "ERROR: refusing unsafe catalog path outside destination: $destCatalog" -ForegroundColor Red
            exit 1
        }
        [void][System.IO.Directory]::CreateDirectory((ConvertTo-LongSafePath $destCatalog))

        if ($catalogEntries.ContainsKey("_folders.txt")) {
            $foldersTarget = [System.IO.Path]::GetFullPath((Join-Path $destCatalog "_folders.txt"))
            if ($foldersTarget.StartsWith($destRootPrefix, [System.StringComparison]::OrdinalIgnoreCase)) {
                Extract-EntrySafely $catalogEntries["_folders.txt"] $foldersTarget
            }
        }
        foreach ($system in $selectedSystems) {
            $catName = "$system.txt"
            if ($catalogEntries.ContainsKey($catName)) {
                $catEntry = $catalogEntries[$catName]
                $normCat = $catEntry.FullName.Replace('\', '/')
                $actualCatLeaf = $normCat.Substring($normCat.LastIndexOf('/') + 1)
                $catTarget = [System.IO.Path]::GetFullPath((Join-Path $destCatalog $actualCatLeaf))
                if (-not $catTarget.StartsWith($destRootPrefix, [System.StringComparison]::OrdinalIgnoreCase)) {
                    Write-Host "ERROR: refusing unsafe catalog entry outside destination: $catTarget" -ForegroundColor Red
                    exit 1
                }
                Extract-EntrySafely $catEntry $catTarget
                $catalogCopied++
            }
        }
    }

    # 2. Extract system artwork folders (with Windows \\?\ long-path support & per-file fault isolation)
    $copied = 0
    $skippedFiles = 0
    foreach ($system in $selectedSystems) {
        $destSysDir = [System.IO.Path]::GetFullPath((Join-Path $DestFullPath $system))
        if (-not $destSysDir.StartsWith($destRootPrefix, [System.StringComparison]::OrdinalIgnoreCase)) {
            Write-Host "ERROR: refusing unsafe archive path outside destination: $destSysDir" -ForegroundColor Red
            exit 1
        }
        [void][System.IO.Directory]::CreateDirectory((ConvertTo-LongSafePath $destSysDir))

        $entries = $artworkBySystem[$system]
        foreach ($entry in $entries) {
            $norm = $entry.FullName.Replace('\', '/')
            $leafName = $norm.Substring($norm.LastIndexOf('/') + 1)
            $targetFile = [System.IO.Path]::GetFullPath((Join-Path $destSysDir $leafName))
            if (-not $targetFile.StartsWith($destRootPrefix, [System.StringComparison]::OrdinalIgnoreCase)) {
                Write-Host "ERROR: refusing unsafe archive entry outside destination: $targetFile" -ForegroundColor Red
                exit 1
            }
            try {
                Extract-EntrySafely $entry $targetFile
                $copied++
            } catch {
                $skippedFiles++
                Write-Host "WARNING: skipped '$system/$leafName' ($($_.Exception.Message))" -ForegroundColor Yellow
            }
        }
    }

    Write-Host ""
    if ($skippedFiles -gt 0) {
        Write-Host "Done. Copied $copied artwork files (+ $catalogCopied catalog manifests, $skippedFiles skipped) into $DestFullPath" -ForegroundColor Green
    } else {
        Write-Host "Done. Copied $copied artwork files (+ $catalogCopied catalog manifests) into $DestFullPath" -ForegroundColor Green
    }
    Write-Host "Next step: copy the '$DestFullPath' folder directly to the root of your SD card,"
    Write-Host "so paths look like \pixelcade\mame\pacman.png on the card."
} finally {
    if ($null -ne $zipArchive) {
        $zipArchive.Dispose()
    }
    if (($null -ne $WorkDir) -and [System.IO.Directory]::Exists($WorkDir)) {
        try {
            [System.IO.Directory]::Delete($WorkDir, $true)
        } catch {
            Remove-Item -LiteralPath $WorkDir -Recurse -Force -ErrorAction SilentlyContinue
        }
    }
}
