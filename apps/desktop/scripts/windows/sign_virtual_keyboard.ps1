# Signs the Farlink Virtual Keyboard driver package in a directory: writes
# FarlinkKeyboard.cat over the INF and the driver, signs it, and leaves the
# public certificate beside it for the Farlink service to trust on install.
param([Parameter(Mandatory = $true)][string]$Package)

$ErrorActionPreference = 'Stop'
Import-Module Microsoft.PowerShell.Security -ErrorAction Stop
Import-Module PKI -ErrorAction Stop
$directory = (Resolve-Path -LiteralPath $Package).Path
$catalog = Join-Path $directory 'FarlinkKeyboard.cat'
$public = Join-Path $directory 'FarlinkKeyboard.cer'
foreach ($file in 'FarlinkKeyboard.inf', 'FarlinkKeyboard.dll') {
  if (-not (Test-Path -LiteralPath (Join-Path $directory $file))) { throw "Missing $file" }
}
Remove-Item -LiteralPath $catalog, $public -Force -ErrorAction SilentlyContinue

# Windows asks for a signed catalog even for a user-mode driver. The key signs
# this one package and is deleted before the script returns, so nothing else
# can ever carry a signature that Farlink's users trust.
$certificate = New-SelfSignedCertificate -Type CodeSigningCert `
  -Subject 'CN=Farlink Virtual Keyboard Driver' -KeyAlgorithm RSA -KeyLength 3072 `
  -HashAlgorithm SHA256 -KeyExportPolicy NonExportable -KeyUsage DigitalSignature `
  -NotAfter (Get-Date).AddYears(25) -CertStoreLocation 'Cert:\CurrentUser\My'
try {
  New-FileCatalog -Path $directory -CatalogFilePath $catalog -CatalogVersion 2.0 | Out-Null
  $signature = Set-AuthenticodeSignature -LiteralPath $catalog -Certificate $certificate `
    -HashAlgorithm SHA256
  if ($signature.SignerCertificate.Thumbprint -ne $certificate.Thumbprint) {
    throw "The catalog was not signed: $($signature.StatusMessage)"
  }
  Export-Certificate -Cert $certificate -FilePath $public -Type CERT | Out-Null
} finally {
  Remove-Item -LiteralPath "Cert:\CurrentUser\My\$($certificate.Thumbprint)" -DeleteKey -Force
}
Write-Host "Signed $catalog with $($certificate.Thumbprint)"
