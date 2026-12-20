# sign-avobuck.ps1  —  self-sign avobuck.exe on Windows (PowerShell, no SDK needed)
# Run this ONCE on your signing machine, in the folder that contains avobuck.exe.
# The private key stays in your Windows cert store (it is never written to a file).

$ErrorActionPreference = 'Stop'
$exe = ".\avobuck.exe"
if (!(Test-Path $exe)) { throw "Run this from the folder containing avobuck.exe" }

# 1) Create a self-signed CODE-SIGNING certificate (valid 3 years), kept in CurrentUser\My.
#    Change the Subject to whatever publisher name you want shown in the file properties.
$cert = New-SelfSignedCertificate `
    -Type CodeSigningCert `
    -Subject "CN=avobuck, O=avobuck" `
    -KeyAlgorithm RSA -KeyLength 3072 -HashAlgorithm SHA256 `
    -CertStoreLocation Cert:\CurrentUser\My `
    -NotAfter (Get-Date).AddYears(3)

# 2) Sign the exe. The timestamp keeps the signature valid after the cert expires.
Set-AuthenticodeSignature -FilePath $exe -Certificate $cert `
    -HashAlgorithm SHA256 -TimestampServer "http://timestamp.digicert.com" | Out-Null

# 3) Export ONLY the public certificate (safe to share) for trusting on other machines.
Export-Certificate -Cert $cert -FilePath ".\avobuck-publisher.cer" | Out-Null

Write-Host "`nSigned. Verification:`n"
Get-AuthenticodeSignature $exe | Format-List Status, StatusMessage, SignerCertificate
Write-Host "Public cert written to avobuck-publisher.cer  (import it with trust-avobuck.ps1 on each PC)."
