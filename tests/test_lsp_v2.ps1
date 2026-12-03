param(
    [string]$EnlngExe = ""
)

$ErrorActionPreference = "Stop"

if (-not $EnlngExe) {
    if (Test-Path ".\enlng.exe") {
        $EnlngExe = (Resolve-Path ".\enlng.exe").Path
    } elseif (Test-Path ".\website\enlng.exe") {
        $EnlngExe = (Resolve-Path ".\website\enlng.exe").Path
    } elseif (Test-Path ".\enlng") {
        $EnlngExe = (Resolve-Path ".\enlng").Path
    } else {
        throw "Could not find enlng executable. Pass path as first argument."
    }
} else {
    $EnlngExe = (Resolve-Path $EnlngExe).Path
}

$utf8NoBom = New-Object System.Text.UTF8Encoding($false)

$psi = New-Object System.Diagnostics.ProcessStartInfo
$psi.FileName = $EnlngExe
$psi.Arguments = "lsp"
$psi.UseShellExecute = $false
$psi.RedirectStandardInput = $true
$psi.RedirectStandardOutput = $true
$psi.RedirectStandardError = $true
$psi.CreateNoWindow = $true

$proc = New-Object System.Diagnostics.Process
$proc.StartInfo = $psi
[void]$proc.Start()

$script:nextId = 1
$script:passed = 0
$script:failed = 0

function Assert-True {
    param([bool]$Cond, [string]$Name, [string]$Detail = "")
    if ($Cond) {
        $script:passed++
        Write-Host "ok    $Name"
    } else {
        $script:failed++
        Write-Host "FAIL  $Name  $Detail"
    }
}

function Send-LspMessage {
    param([hashtable]$Obj)
    $json = $Obj | ConvertTo-Json -Depth 12 -Compress
    $bodyBytes = $utf8NoBom.GetBytes($json)
    $headerBytes = [System.Text.Encoding]::ASCII.GetBytes("Content-Length: $($bodyBytes.Length)`r`n`r`n")
    $inStream = $proc.StandardInput.BaseStream
    $inStream.Write($headerBytes, 0, $headerBytes.Length)
    $inStream.Write($bodyBytes, 0, $bodyBytes.Length)
    $inStream.Flush()
}

function Read-LspLine {
    param([System.IO.Stream]$Stream)
    $bytes = New-Object System.Collections.Generic.List[byte]
    while ($true) {
        $b = $Stream.ReadByte()
        if ($b -lt 0) { return $null }
        if ($b -eq 10) { break }
        if ($b -ne 13) { [void]$bytes.Add([byte]$b) }
    }
    return [System.Text.Encoding]::ASCII.GetString($bytes.ToArray())
}

function Read-LspMessage {
    $outStream = $proc.StandardOutput.BaseStream
    $contentLength = -1
    while ($true) {
        $line = Read-LspLine -Stream $outStream
        if ($null -eq $line) { throw "LSP server closed stdout unexpectedly" }
        if ($line.Length -eq 0) { break }
        if ($line.ToLowerInvariant().StartsWith("content-length:")) {
            $contentLength = [int]($line.Substring(15).Trim())
        }
    }
    if ($contentLength -lt 0) { throw "Missing Content-Length header from LSP server" }
    $buf = New-Object byte[] $contentLength
    $read = 0
    while ($read -lt $contentLength) {
        $n = $outStream.Read($buf, $read, $contentLength - $read)
        if ($n -le 0) { throw "EOF while reading LSP message body" }
        $read += $n
    }
    $text = $utf8NoBom.GetString($buf)
    return ($text | ConvertFrom-Json)
}

function Invoke-LspRequest {
    param([string]$Method, [hashtable]$Params)
    $id = $script:nextId
    $script:nextId++
    Send-LspMessage @{ jsonrpc = "2.0"; id = $id; method = $Method; params = $Params }
    while ($true) {
        $msg = Read-LspMessage
        if ($null -ne $msg.id -and ([int]$msg.id -eq $id)) {
            return $msg
        }
    }
}

function Send-LspNotification {
    param([string]$Method, [hashtable]$Params)
    Send-LspMessage @{ jsonrpc = "2.0"; method = $Method; params = $Params }
}

function Read-Diagnostics {
    while ($true) {
        $msg = Read-LspMessage
        if ($msg.method -eq "textDocument/publishDiagnostics") {
            return $msg.params.diagnostics
        }
    }
}

try {
    # 1. initialize & verify new v2 capabilities
    $init = Invoke-LspRequest -Method "initialize" -Params @{ capabilities = @{} }
    $caps = $init.result.capabilities
    Assert-True ($null -ne $caps.referencesProvider -and $caps.referencesProvider -ne $false) "initialize advertises referencesProvider" ($caps | ConvertTo-Json -Compress)
    Assert-True ($null -ne $caps.renameProvider -and $caps.renameProvider -ne $false) "initialize advertises renameProvider" ($caps | ConvertTo-Json -Compress)
    Assert-True ($null -ne $caps.signatureHelpProvider) "initialize advertises signatureHelpProvider" ($caps | ConvertTo-Json -Compress)

    Send-LspNotification -Method "initialized" -Params @{}

    # 2. didOpen clean sample file
    $uri = "file:///tmp/lsp_v2_demo.enlng"
    $srcLines = @(
        'type enlng',
        '',
        'function add with a, b:',
        '    # add two numbers; add is in a comment',
        '    remember sum_val as a plus b',
        '    give sum_val',
        '',
        'remember label as "add(1, 2) in string"',
        'remember r1 as add(1, 2)',
        'remember r2 as add(10, r1)',
        'remember h as hmac_sha256("k", "m")',
        'show r2'
    )
    $src = ($srcLines -join "`n") + "`n"
    Send-LspNotification -Method "textDocument/didOpen" -Params @{
        textDocument = @{ uri = $uri; languageId = "enlng"; version = 1; text = $src }
    }
    $diags = Read-Diagnostics
    Assert-True ($diags.Count -eq 0) "didOpen clean file has 0 diagnostics" ($diags | ConvertTo-Json -Compress)

    # 3. textDocument/references (includeDeclaration = true and false)
    $refsInc = Invoke-LspRequest -Method "textDocument/references" -Params @{
        textDocument = @{ uri = $uri }
        position = @{ line = 8; character = 16 }
        context = @{ includeDeclaration = $true }
    }
    $r1 = @($refsInc.result)
    $r1Lines = @($r1 | ForEach-Object { [int]$_.range.start.line } | Sort-Object)
    Assert-True ($r1.Count -eq 3 -and $r1Lines[0] -eq 2 -and $r1Lines[1] -eq 8 -and $r1Lines[2] -eq 9) `
        "references includeDeclaration=true returns decl + 2 calls, ignoring comments and strings" ($refsInc | ConvertTo-Json -Depth 6 -Compress)

    $refsExc = Invoke-LspRequest -Method "textDocument/references" -Params @{
        textDocument = @{ uri = $uri }
        position = @{ line = 2; character = 10 }
        context = @{ includeDeclaration = $false }
    }
    $r2 = @($refsExc.result)
    $r2Lines = @($r2 | ForEach-Object { [int]$_.range.start.line } | Sort-Object)
    Assert-True ($r2.Count -eq 2 -and $r2Lines[0] -eq 8 -and $r2Lines[1] -eq 9) `
        "references includeDeclaration=false excludes declaration" ($refsExc | ConvertTo-Json -Depth 6 -Compress)

    # 4. textDocument/rename valid + invalid rejection
    $renOk = Invoke-LspRequest -Method "textDocument/rename" -Params @{
        textDocument = @{ uri = $uri }
        position = @{ line = 8; character = 16 }
        newName = "sum_two"
    }
    $changesObj = $renOk.result.changes
    $uriProp = if ($changesObj) { $changesObj.PSObject.Properties[$uri] } else { $null }
    $edits = if ($uriProp) { @($uriProp.Value) } else { @() }
    $editLines = @($edits | ForEach-Object { [int]$_.range.start.line } | Sort-Object)
    $allSumTwo = ($edits | Where-Object { $_.newText -ne "sum_two" }).Count -eq 0
    Assert-True ($edits.Count -eq 3 -and $allSumTwo -and $editLines[0] -eq 2 -and $editLines[1] -eq 8 -and $editLines[2] -eq 9) `
        "rename returns WorkspaceEdit updating all 3 real references" ($renOk | ConvertTo-Json -Depth 8 -Compress)

    $renKw = Invoke-LspRequest -Method "textDocument/rename" -Params @{
        textDocument = @{ uri = $uri }
        position = @{ line = 8; character = 16 }
        newName = "when"
    }
    Assert-True ($null -ne $renKw.error) "rename rejects keyword newName='when'" ($renKw | ConvertTo-Json -Compress)

    $renBad = Invoke-LspRequest -Method "textDocument/rename" -Params @{
        textDocument = @{ uri = $uri }
        position = @{ line = 8; character = 16 }
        newName = "123bad"
    }
    Assert-True ($null -ne $renBad.error) "rename rejects invalid identifier newName='123bad'" ($renBad | ConvertTo-Json -Compress)

    # 5. textDocument/signatureHelp on user function and builtin
    $sigLines = $srcLines + @(
        'remember p as add(1, ',
        'remember q as hmac_sha256('
    )
    $sigSrc = ($sigLines -join "`n") + "`n"
    Send-LspNotification -Method "textDocument/didChange" -Params @{
        textDocument = @{ uri = $uri; version = 2 }
        contentChanges = @(@{ text = $sigSrc })
    }
    $null = Read-Diagnostics

    $sigUser = Invoke-LspRequest -Method "textDocument/signatureHelp" -Params @{
        textDocument = @{ uri = $uri }
        position = @{ line = 12; character = 21 }
    }
    $su = $sigUser.result
    $suLabel = if ($su -and $su.signatures.Count -gt 0) { [string]$su.signatures[0].label } else { "" }
    Assert-True ($null -ne $su -and $su.signatures.Count -ge 1 -and $suLabel.Contains("add") -and [int]$su.activeParameter -eq 1) `
        "signatureHelp user function add(1, has activeParameter==1" ($sigUser | ConvertTo-Json -Depth 6 -Compress)

    $sigBi = Invoke-LspRequest -Method "textDocument/signatureHelp" -Params @{
        textDocument = @{ uri = $uri }
        position = @{ line = 13; character = 26 }
    }
    $sb = $sigBi.result
    $sbLabel = if ($sb -and $sb.signatures.Count -gt 0) { [string]$sb.signatures[0].label } else { "" }
    Assert-True ($null -ne $sb -and $sb.signatures.Count -ge 1 -and $sbLabel.Contains("hmac_sha256") -and [int]$sb.activeParameter -eq 0) `
        "signatureHelp builtin hmac_sha256( returns valid SignatureHelp" ($sigBi | ConvertTo-Json -Depth 6 -Compress)

    # 6. shutdown + exit
    $shut = Invoke-LspRequest -Method "shutdown" -Params @{}
    Assert-True ($null -eq $shut.error) "shutdown succeeds" ($shut | ConvertTo-Json -Compress)
    Send-LspNotification -Method "exit" -Params @{}

    $exited = $proc.WaitForExit(5000)
    Assert-True ($exited -and $proc.ExitCode -eq 0) "exit terminates cleanly with code 0" "exited=$exited code=$($proc.ExitCode)"
}
finally {
    if (-not $proc.HasExited) {
        try { $proc.Kill() } catch {}
    }
}

Write-Host "LSP v2 summary: $($script:passed) passed, $($script:failed) failed"
if ($script:failed -gt 0) { exit 1 }
exit 0
