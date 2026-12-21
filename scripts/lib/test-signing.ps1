# Local test builds only. No key exports or trust-store changes.
function Get-EdgeTestSigner {
  $now = Get-Date
  $certs = @(Get-ChildItem -Path Cert:\CurrentUser\My -CodeSigningCert | Where-Object {
    $_.Subject -eq 'CN=CoreVideo Pro Dev' -and $_.Issuer -eq $_.Subject -and
      $_.HasPrivateKey -and $_.NotBefore -le $now -and $_.NotAfter -gt $now
  })
  if ($certs.Count -ne 1) { throw 'Exactly one current CoreVideo test code-signing certificate is required.' }
  return $certs[0]
}

function Get-EdgeSignTool {
  $kits = Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10\bin'
  $tool = Get-ChildItem -LiteralPath $kits -Directory |
    Where-Object { $_.Name -match '^10\.0\.\d+\.0$' } |
    Sort-Object { [version]$_.Name } -Descending |
    ForEach-Object { Join-Path $_.FullName 'x64\signtool.exe' } |
    Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
  if (!$tool -or (Get-AuthenticodeSignature -LiteralPath $tool).Status -ne 'Valid') {
    throw 'A verified Windows SDK x64 SignTool is required.'
  }
  return $tool
}

function Assert-EdgeTestSignature([string]$Path, [string]$Thumbprint) {
  $auth = Get-AuthenticodeSignature -LiteralPath $Path
  if (!$Thumbprint -or !$auth.SignerCertificate -or $auth.SignerCertificate.Thumbprint -ne $Thumbprint -or
      $auth.SignatureType -ne 'Authenticode') { throw "Unexpected Authenticode signer on $Path" }
  if ($auth.Status -eq 'Valid') { return }
  # Only the explicitly labeled self-signed beta can accept CERT_E_UNTRUSTEDROOT.
  if (-not ('EdgeTestTrust' -as [type])) { Add-Type -Path (Join-Path $PSScriptRoot 'EdgeTestTrust.cs') }
  if ($auth.Status -ne 'UnknownError' -or [EdgeTestTrust]::Verify((Get-Item -LiteralPath $Path).FullName) -ne -2146762487) {
    throw "Signature integrity or trust check failed on $Path."
  }
}

function Set-EdgeTestSignature([string]$Path, [string]$Tool, [string]$Thumbprint) {
  & $Tool sign /q /sha1 $Thumbprint /fd SHA256 /d 'CoreVideo Edge self-signed test beta' $Path
  if ($LASTEXITCODE -ne 0) { throw "Test signing failed on $Path" }
  Assert-EdgeTestSignature $Path $Thumbprint
}
