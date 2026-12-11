<#
.SYNOPSIS
Builds the release files of BlueCaster for one architecture: the installer
(Inno Setup, installer/BlueCaster.iss), the portable zip and the updater
manifest.

.DESCRIPTION
Run on the release machine from any folder (PowerShell 7):

    pwsh installer/build-release.ps1 -Arch x64
    pwsh installer/build-release.ps1 -Arch arm64   # adds to latest.json

Writes to target/dist (or -OutDir):

    BlueCaster-<version>-win64-setup.exe        (arm64: -arm64-setup.exe)
    BlueCaster-<version>-win64-setup.exe.sig    updater signature
    BlueCaster-<version>-win64-portable.zip
    BlueCaster-<version>-win64-symbols.zip      .pdb files, to read crash dumps
    latest.json                             updater manifest of this release

Updater signing (see installer/README.md): TAURI_SIGNING_PRIVATE_KEY (the
private key file's path or content; or TAURI_SIGNING_PRIVATE_KEY_PATH) and
TAURI_SIGNING_PRIVATE_KEY_PASSWORD sign the installer with tools/sign-update
(the Tauri CLI's format, so keys made by `tauri signer generate` keep
working); BLUECASTER_UPDATER_PUBKEY (the .pub file's path or content) is built
into bluecaster.exe so that it accepts only updates signed with that key.
Without them the build still works, but its in-app update stays off (the
update check only shows the release page, as the portable version). Neither
key is part of the repository.

Code signing (Authenticode, see installer/README.md):
BLUECASTER_SIGN_THUMBPRINT (the SHA-1 thumbprint of a code signing
certificate in the current user's certificate store) and
BLUECASTER_SIGN_TIMESTAMP_URL (an RFC 3161 time-stamp server) sign every
program in the package with that one certificate. The script then checks
each signature. A signed set-up tool of the service add-on copies only files
signed with the tool's own certificate; an unsigned build skips that check.
signtool.exe comes from the Windows SDK (or $env:SIGNTOOL).

Steps (-Step, default All): the release workflow on GitHub Actions
(.github/workflows/release.yml) runs them apart, so that a signing service
can sign the programs between the build and the installer, and the updater's
private key never leaves the release machine:

    Programs   build the programs and lay out the package folder (stage-<arch>
               under -OutDir), the licence documents and the symbols zip
    Package    sign the programs (BLUECASTER_SIGN_THUMBPRINT) or check the
               signatures they already carry, then the portable zip and the
               installer, from the package folder of the Programs step
    Updater    the updater signature (.sig) of the installer in -OutDir and
               latest.json, on the release machine
    All        the three in turn

A Programs step on its own builds BLUECASTER_UPDATER_PUBKEY into the window
without the private key: the Updater step then signs the installer and checks
the signature with the same public key.

Needs: Rust (with the target), the submodules under extern/, cargo-about
(cargo install cargo-about), and Inno Setup 7.1.0 (winget install
JRSoftware.InnoSetup.7 --version 7.1.0; ISCC.exe is found in its default
folders, on PATH or in $env:ISCC). No Node.js, pnpm or WebView2: the window
(bluecaster.exe, package bluecaster-ui) is a Rust program like the others.
#>
[CmdletBinding()]
param(
    [ValidateSet('x64', 'arm64')]
    [string]$Arch = 'x64',
    [string]$OutDir,
    # Release notes for latest.json (shown nowhere yet; kept for the record)
    [string]$NotesFile,
    [ValidateSet('All', 'Programs', 'Package', 'Updater')]
    [string]$Step = 'All'
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$repo = Split-Path $PSScriptRoot -Parent
# The licence texts of what the window embeds besides Rust crates (the Fluent
# UI System Icons)
$uiLicenses = Join-Path $repo 'app/src/ui/LICENSES'
if (-not $OutDir) { $OutDir = Join-Path $repo 'target/dist' }
$OutDir = [IO.Path]::GetFullPath($OutDir)

$triple = @{ x64 = 'x86_64-pc-windows-msvc'; arm64 = 'aarch64-pc-windows-msvc' }[$Arch]
$platform = @{ x64 = 'windows-x86_64'; arm64 = 'windows-aarch64' }[$Arch]
$archName = @{ x64 = 'win64'; arm64 = 'arm64' }[$Arch]
$releaseUrl = 'https://github.com/SeiyaFunaokaJP/BlueCaster/releases/download'

function Invoke-Checked([string]$what, [scriptblock]$cmd) {
    & $cmd
    if ($LASTEXITCODE -ne 0) { throw "$what failed (exit code $LASTEXITCODE)" }
}

# --- Version: the workspace's (every program takes version.workspace) ---
$cargoToml = Get-Content -Raw (Join-Path $repo 'Cargo.toml')
if ($cargoToml -notmatch '(?ms)^\[workspace\.package\].*?^version\s*=\s*"([^"]+)"') {
    throw 'no [workspace.package] version in Cargo.toml'
}
$version = $Matches[1]
Write-Host "BlueCaster $version for $Arch ($triple), step $Step"

$doPrograms = $Step -in 'All', 'Programs'
$doPackage = $Step -in 'All', 'Package'
$doUpdater = $Step -in 'All', 'Updater'

# --- Updater keys (from the environment, never from the repository) ---
$signing = [bool]($env:TAURI_SIGNING_PRIVATE_KEY -or $env:TAURI_SIGNING_PRIVATE_KEY_PATH)
$pubkey = $env:BLUECASTER_UPDATER_PUBKEY
if ($pubkey -and (Test-Path -LiteralPath $pubkey -PathType Leaf)) {
    $pubkey = (Get-Content -Raw -LiteralPath $pubkey).Trim()
}
if ($Step -eq 'Programs') {
    # The private key signs later, in the Updater step on the release machine
    $signing = $false
    if (-not $pubkey) {
        Write-Warning 'BLUECASTER_UPDATER_PUBKEY is not set: the in-app update of this build stays off'
    }
} elseif ($Step -eq 'Package') {
    $signing = $false
} else {
    if ($signing -and -not $pubkey) {
        throw 'TAURI_SIGNING_PRIVATE_KEY is set but BLUECASTER_UPDATER_PUBKEY is not: the app could not check what it installs'
    }
    if (-not $signing) {
        if ($Step -eq 'Updater') {
            throw 'the Updater step needs TAURI_SIGNING_PRIVATE_KEY and BLUECASTER_UPDATER_PUBKEY'
        }
        Write-Warning 'TAURI_SIGNING_PRIVATE_KEY is not set: no updater signature, and the in-app update of this build stays off'
        # Only this variable: the build below also removes it from the
        # environment (ui-host's build.rs reads it from there)
        $pubkey = ''
    }
}

# --- Code signing (Authenticode): one certificate for every program ---
$codeSignThumb = ($env:BLUECASTER_SIGN_THUMBPRINT ?? '') -replace '\s', ''
$timestampUrl = $env:BLUECASTER_SIGN_TIMESTAMP_URL
$signtool = $null
if (-not $doPackage) {
    $codeSignThumb = ''
} elseif ($codeSignThumb) {
    # Without a time stamp the signatures stop being valid when the
    # certificate expires, and the set-up tool then refuses the files
    if (-not $timestampUrl) {
        throw 'BLUECASTER_SIGN_THUMBPRINT is set but BLUECASTER_SIGN_TIMESTAMP_URL is not: the signatures need a time stamp'
    }
    $cert = Get-ChildItem Cert:\CurrentUser\My | Where-Object { $_.Thumbprint -eq $codeSignThumb } | Select-Object -First 1
    if (-not $cert -or -not $cert.HasPrivateKey) {
        throw "no certificate with a private key and thumbprint $codeSignThumb in Cert:\CurrentUser\My"
    }
    $signtool = @(
        $env:SIGNTOOL
        (Get-Command signtool.exe -ErrorAction SilentlyContinue)?.Source
        Get-ChildItem (Join-Path ${env:ProgramFiles(x86)} 'Windows Kits/10/bin/*/x64/signtool.exe') -ErrorAction SilentlyContinue |
            Sort-Object { $v = $null; if ([version]::TryParse($_.Directory.Parent.Name, [ref]$v)) { $v } else { [version]'0.0' } } -Descending |
            ForEach-Object FullName
    ) | Where-Object { $_ -and (Test-Path -LiteralPath $_ -PathType Leaf) } | Select-Object -First 1
    if (-not $signtool) {
        throw 'signtool.exe not found: install the Windows SDK''s signing tools (or set $env:SIGNTOOL)'
    }
}

if ($doPrograms) {
    # --- ARM64 on an x64 machine: ring (rustls) builds its assembly with clang ---
    if ($Arch -eq 'arm64' -and -not (Get-Command clang -ErrorAction SilentlyContinue)) {
        $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
        $clang = if (Test-Path -LiteralPath $vswhere) {
            & $vswhere -latest -prerelease -products * -find 'VC\Tools\Llvm\x64\bin\clang.exe' | Select-Object -First 1
        }
        if (-not $clang) {
            throw 'ARM64 needs clang: add the Visual Studio component "C++ Clang Compiler for Windows" (or put LLVM on PATH)'
        }
        $env:PATH = "$(Split-Path $clang -Parent);$env:PATH"
    }
}

# --- Folders ---
$setupName = "BlueCaster-$version-$archName-setup.exe"
$setup = Join-Path $OutDir $setupName
# stage-<arch>: the Programs step's output, which the Package step picks up
$stage = Join-Path $OutDir "stage-$Arch"
$docDir = Join-Path $stage 'doc'
# The package's licenses\ folder (the About page opens it): README.txt,
# bluecaster\ (BlueCaster's own licence) and third-party\ (everything else)
$licDir = Join-Path $docDir 'licenses'
$pkgName = "BlueCaster-$version"
$pkgDir = Join-Path $stage $pkgName
$release = Join-Path $repo "target/$triple/release"
if ($doPrograms) {
    if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
    foreach ($sub in 'bluecaster', 'third-party') {
        New-Item -ItemType Directory -Force (Join-Path $licDir $sub) | Out-Null
    }
} elseif ($doPackage -and -not (Test-Path -LiteralPath $pkgDir -PathType Container)) {
    throw "no $pkgDir`: run -Step Programs first (with the same -Arch and -OutDir)"
}
New-Item -ItemType Directory -Force $OutDir | Out-Null

if ($doPackage) {
    # --- Inno Setup's compiler ---
    $iscc = @(
        $env:ISCC
        (Get-Command ISCC.exe -ErrorAction SilentlyContinue)?.Source
        foreach ($base in $env:LOCALAPPDATA, ${env:ProgramFiles(x86)}, $env:ProgramFiles) {
            if ($base) { Join-Path $base 'Programs/Inno Setup 7/ISCC.exe'; Join-Path $base 'Inno Setup 7/ISCC.exe' }
        }
    ) | Where-Object { $_ -and (Test-Path -LiteralPath $_ -PathType Leaf) } | Select-Object -First 1
    if (-not $iscc) {
        throw 'Inno Setup''s ISCC.exe not found: winget install JRSoftware.InnoSetup.7 --version 7.1.0 (or set $env:ISCC)'
    }
}

if ($doPrograms) {
    # --- The programs: the core, the driver helper and the window ---
    # The window takes the updater's public key from BLUECASTER_UPDATER_PUBKEY at
    # build time (app/src/crates/ui-host/build.rs), and any key there turns its
    # in-app update on. So the variable is set only for a signed build. An
    # unsigned build removes it from the environment: a key left over in the
    # shell would otherwise make an unsigned build install updates. Both cases
    # rebuild the window when the key changes (build.rs: rerun-if-env-changed).
    $savedPubkey = $env:BLUECASTER_UPDATER_PUBKEY
    $env:BLUECASTER_UPDATER_PUBKEY = if ($pubkey) { $pubkey } else { $null }
    try {
        Invoke-Checked 'cargo build' {
            cargo build --release --locked --manifest-path (Join-Path $repo 'Cargo.toml') --target $triple `
                -p bluecaster-core-exe -p bluecaster-driver -p bluecaster-ui
        }
    } finally {
        $env:BLUECASTER_UPDATER_PUBKEY = $savedPubkey
    }

    # --- Licence documents (licenses\ next to the programs, also in the zip) ---
    $ext = Join-Path $repo 'extern'
    $aptxLicense = Get-Content -Raw (Join-Path $ext 'libopenaptx/COPYING')
    if ($aptxLicense -notmatch 'GNU LESSER GENERAL PUBLIC LICENSE\s+Version 2\.1') {
        throw 'extern/libopenaptx/COPYING is not LGPL-2.1: libopenaptx must be pinned to 0.2.0 (THIRD_PARTY_LICENSES.md)'
    }
    # Paths in licenses\
    $docs = [ordered]@{
        'bluecaster/LICENSE'                      = Join-Path $repo 'LICENSE'
        'bluecaster/LICENSE-APACHE'               = Join-Path $repo 'LICENSE-APACHE'
        'bluecaster/LICENSE-MIT'                  = Join-Path $repo 'LICENSE-MIT'
        'third-party/THIRD_PARTY_LICENSES.md'     = Join-Path $repo 'THIRD_PARTY_LICENSES.md'
        'third-party/BTstack-LICENSE.txt'         = Join-Path $ext 'btstack/LICENSE'
        'third-party/libldac-LICENSE.txt'         = Join-Path $ext 'libldac/LICENSE'
        'third-party/libldac-NOTICE.txt'          = Join-Path $ext 'libldac/NOTICE'
        # The Bluedroid SBC encoder in BTstack (ported to Rust) is Apache-2.0
        # without a licence file of its own; libldac's LICENSE is the full text
        'third-party/Apache-2.0.txt'              = Join-Path $ext 'libldac/LICENSE'
        'third-party/fdk-aac-NOTICE.txt'          = Join-Path $ext 'fdk-aac/NOTICE'
        'third-party/libopenaptx-LGPL-2.1.txt'    = Join-Path $ext 'libopenaptx/COPYING'
        'third-party/lhdcv5-enc-LICENSE.txt'      = Join-Path $ext 'lhdcv5-enc/LICENSE'
        'third-party/opus-COPYING.txt'            = Join-Path $ext 'opus/COPYING'
        'third-party/L2HC-native-linux-LICENSE.txt' = Join-Path $repo 'app/src/crates/l2hc-sys/LICENSE.upstream'
        'third-party/ssc-enc-LICENSE.txt'         = Join-Path $ext 'ssc-enc/LICENSE'
        'third-party/aptx-adaptive-LICENSE.txt'   = Join-Path $repo 'app/src/crates/aptx-adaptive/LICENSE'
        # LE Audio (experimental): LC3 encoder and LE Secure Connections' P-256
        'third-party/liblc3-LICENSE.txt'          = Join-Path $ext 'btstack/3rd-party/lc3-google/LICENSE'
        'third-party/micro-ecc-LICENSE.txt'       = Join-Path $ext 'btstack/3rd-party/micro-ecc/LICENSE.txt'
        # The window's icons: Fluent UI System Icons (MIT, app/src/ui/src/ui/icons.rs)
        'third-party/fluentui-system-icons.txt'   = Join-Path $uiLicenses 'fluentui-system-icons.txt'
    }
    # The GPUI component library embeds Lucide icons (ISC). Its crate is
    # Apache-2.0, so rust-crates.txt does not carry the icons' licence: it comes
    # from the crate's own LICENSE-LUCIDE, in the version Cargo.lock pins.
    $metadata = cargo metadata --format-version 1 --locked --manifest-path (Join-Path $repo 'Cargo.toml') --filter-platform $triple |
        ConvertFrom-Json
    if ($LASTEXITCODE -ne 0) { throw "cargo metadata failed (exit code $LASTEXITCODE)" }
    $iconCrates = @($metadata.packages | Where-Object name -eq 'gpui-kit-assets')
    if ($iconCrates.Count -ne 1) {
        throw "expected one gpui-kit-assets in Cargo.lock, found $($iconCrates.Count): check the icons' licence by hand"
    }
    $docs['third-party/lucide-LICENSE.txt'] = Join-Path (Split-Path $iconCrates[0].manifest_path -Parent) 'LICENSE-LUCIDE'
    foreach ($entry in $docs.GetEnumerator()) {
        if (-not (Test-Path -LiteralPath $entry.Value -PathType Leaf)) {
            throw "required file not found: $($entry.Value) (git submodule update --init --recursive)"
        }
        Copy-Item -LiteralPath $entry.Value (Join-Path $licDir $entry.Key)
    }
    Invoke-Checked 'cargo about' {
        cargo about generate --workspace --locked --fail --manifest-path (Join-Path $repo 'Cargo.toml') `
            -c (Join-Path $repo 'about.toml') --target $triple `
            -o (Join-Path $licDir 'third-party/rust-crates.txt') (Join-Path $PSScriptRoot 'about.hbs')
    }

    # licenses\README.txt: what is where, and where the corresponding source is
    # (LGPL-2.1 libopenaptx)
    $commit = (git -C $repo rev-parse HEAD).Trim()
    $dirty = git -C $repo status --porcelain --untracked-files=no -- app Cargo.toml Cargo.lock extern THIRD_PARTY_LICENSES.md
    $submodules = (git -C $repo submodule status) -join "`n"
    $dirtyNote = if ($dirty) {
        "`nNOTE: this package was built from a working tree with uncommitted`nlocal modifications on top of the commit above.`n"
    } else { '' }
@"
BlueCaster $version ($Arch)

Licences
--------
BlueCaster is licensed under the Apache License 2.0 or the MIT License, at
your option. This folder holds:

    bluecaster\     BlueCaster's own licence: LICENSE, LICENSE-APACHE,
                    LICENSE-MIT
    third-party\    the components BlueCaster contains: their overview,
                    THIRD_PARTY_LICENSES.md, the licence text of each one,
                    and rust-crates.txt, the licences of the Rust crates

Source code
-----------
Repository: https://github.com/SeiyaFunaokaJP/BlueCaster
Commit:     $commit
$dirtyNote
Pinned submodules (git submodule status: commit, path, description):
$submodules

The complete corresponding source code of these programs and of every
library statically linked into them - including the LGPL-2.1-or-later
libopenaptx and the Fraunhofer FDK AAC codec - is available free of charge
at the repository URL and commit above.
It contains everything needed to rebuild and relink the programs (e.g. with
a modified version of libopenaptx):

    git clone --recursive https://github.com/SeiyaFunaokaJP/BlueCaster.git
    git checkout $commit
    git submodule update --init --recursive
    pwsh installer/build-release.ps1

See bluecaster\LICENSE and third-party\THIRD_PARTY_LICENSES.md for the
terms of each component; third-party\rust-crates.txt lists the Rust crates.
"@ | Set-Content -Encoding utf8NoBOM (Join-Path $licDir 'README.txt')

    # --- The package: the portable zip's folder, which the installer installs ---
    New-Item -ItemType Directory -Force $pkgDir | Out-Null
    foreach ($name in 'bluecaster', 'bluecaster-core', 'bluecaster-driver') {
        Copy-Item (Join-Path $release "$name.exe") $pkgDir
    }
    Copy-Item -Recurse (Join-Path $docDir '*') $pkgDir

    # --- Symbols: the crash reports' minidumps (logs\crash) open with them ---
    $pdbs = 'bluecaster', 'bluecaster_core', 'bluecaster_driver' | ForEach-Object { Join-Path $release "$_.pdb" } |
        Where-Object { Test-Path $_ }
    $symbols = Join-Path $OutDir "$pkgName-$archName-symbols.zip"
    if (Test-Path $symbols) { Remove-Item -Force $symbols }
    if ($pdbs) { Compress-Archive -Path $pdbs -DestinationPath $symbols }
}

if ($doPackage) {
    # Sign the programs before the zip and the installer pick them up. The
    # service add-on's set-up tool (bluecaster-core.exe --service-setup) copies
    # only files signed with the tool's own certificate, and the agent checks
    # the window it starts the same way. All three programs therefore need the
    # same certificate, or the add-on refuses the release.
    $programs = Get-ChildItem -LiteralPath $pkgDir -Filter '*.exe' | ForEach-Object FullName
    if ($signtool) {
        Invoke-Checked 'signtool sign' {
            & $signtool sign /sha1 $codeSignThumb /fd SHA256 /tr $timestampUrl /td SHA256 /q @programs
        }
    }
    # Signed here or before this step (a signing service between the Programs
    # and the Package steps): every program, one certificate, a time stamp
    $sigs = $programs | ForEach-Object { Get-AuthenticodeSignature -LiteralPath $_ }
    $signed = @($sigs | Where-Object { $_.Status -ne 'NotSigned' })
    if ($signed.Count -eq 0) {
        Write-Warning 'the programs are unsigned: the service add-on''s set-up tool cannot check the files it copies'
    } else {
        $thumb = if ($codeSignThumb) { $codeSignThumb } else { $signed[0].SignerCertificate.Thumbprint }
        foreach ($sig in $sigs) {
            if ($sig.Status -ne 'Valid' -or $sig.SignerCertificate.Thumbprint -ne $thumb -or -not $sig.TimeStamperCertificate) {
                throw "$($sig.Path) is not signed by $thumb with a time stamp ($($sig.Status)): every program needs the same certificate"
            }
        }
        Write-Host "Signed by ${thumb}: $(($programs | ForEach-Object { Split-Path $_ -Leaf }) -join ', ')"
    }
    $zip = Join-Path $OutDir "$pkgName-$archName-portable.zip"
    if (Test-Path $zip) { Remove-Item -Force $zip }
    Compress-Archive -Path $pkgDir -DestinationPath $zip

    # --- The installer ---
    # VERSIONINFO takes numbers only: 2.0.2-beta.5 -> 2.0.2
    $versionNumeric = $version -replace '[-+].*$', ''
    Invoke-Checked 'ISCC' {
        & $iscc /Q "/DAppVersion=$version" "/DAppVersionNumeric=$versionNumeric" "/DArch=$Arch" `
            "/DPkgDir=$pkgDir" "/DOutputDir=$OutDir" `
            "/DOutputBaseFilename=$([IO.Path]::GetFileNameWithoutExtension($setupName))" `
            (Join-Path $PSScriptRoot 'BlueCaster.iss')
    }
}

# --- Updater signature of the installer (tools/sign-update, the Tauri CLI's
# format). The version is part of what is signed: the app requires it
# (ui-host update.rs), and so did the Tauri window (requireSignedVersion).
# The tool reads the key and its password from the TAURI_SIGNING_*
# variables itself. It is built for this machine, not for $triple. A signing
# service signs the installer before this step: the updater signature covers
# the signed file. ---
if ($doUpdater -and $signing) {
    if (-not (Test-Path -LiteralPath $setup -PathType Leaf)) { throw "no $setup" }
    # The window of a build made elsewhere (the release workflow) must carry
    # this public key, or the installed copies reject every later update.
    # The portable zip holds the same bluecaster.exe as the installer.
    $zip = Join-Path $OutDir "$pkgName-$archName-portable.zip"
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $archive = [IO.Compression.ZipFile]::OpenRead($zip)
    try {
        $entry = $archive.Entries | Where-Object { ($_.FullName -replace '\\', '/') -eq "$pkgName/bluecaster.exe" } | Select-Object -First 1
        if (-not $entry) { throw "no $pkgName/bluecaster.exe in $zip" }
        $buffer = [IO.MemoryStream]::new()
        $stream = $entry.Open()
        try { $stream.CopyTo($buffer) } finally { $stream.Dispose() }
        $exeText = [Text.Encoding]::Latin1.GetString($buffer.ToArray())
    } finally {
        $archive.Dispose()
    }
    if (-not $exeText.Contains($pubkey)) {
        throw "bluecaster.exe in $zip does not carry BLUECASTER_UPDATER_PUBKEY: it was built with another key or none"
    }
    $signTool = @('run', '--quiet', '--locked', '--manifest-path', (Join-Path $repo 'Cargo.toml'), '-p', 'sign-update', '--')
    Remove-Item -LiteralPath "$setup.sig" -ErrorAction SilentlyContinue
    Invoke-Checked 'sign-update sign' { cargo @signTool sign --app-version $version $setup }
    if (-not (Test-Path -LiteralPath "$setup.sig")) { throw "no $setup.sig" }
    # The check the app runs before it installs an update, with the key built
    # into this bluecaster.exe: a private key that does not match it would
    # otherwise only show when the update fails on users' PCs
    Invoke-Checked 'sign-update verify' { cargo @signTool verify --app-version $version --pubkey $pubkey $setup }
}

# --- Updater manifest (one per release; arm64 is added to x64's) ---
if ($doUpdater -and $signing) {
    $manifestPath = Join-Path $OutDir 'latest.json'
    $manifest = $null
    if (Test-Path $manifestPath) {
        $manifest = Get-Content -Raw $manifestPath | ConvertFrom-Json -AsHashtable
        if ($manifest.version -ne $version) { $manifest = $null }
    }
    if (-not $manifest) {
        $notes = if ($NotesFile) { Get-Content -Raw $NotesFile } else { '' }
        $manifest = [ordered]@{
            version   = $version
            notes     = $notes
            pub_date  = (Get-Date).ToUniversalTime().ToString("yyyy-MM-dd'T'HH:mm:ss'Z'")
            platforms = [ordered]@{}
        }
    }
    $manifest.platforms[$platform] = [ordered]@{
        signature = (Get-Content -Raw "$setup.sig").Trim()
        url       = "$releaseUrl/v$version/$setupName"
    }
    $manifest | ConvertTo-Json -Depth 5 | Set-Content -Encoding utf8NoBOM $manifestPath
}

Write-Host ''
Write-Host 'Release files:'
Get-ChildItem $OutDir -File | Where-Object { $_.Name -like "BlueCaster-$version-*" -or $_.Name -eq 'latest.json' } |
    ForEach-Object { Write-Host ("  {0}  ({1:N1} MB)" -f $_.Name, ($_.Length / 1MB)) }
