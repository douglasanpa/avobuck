# trust-avobuck.ps1  —  make a self-signed avobuck.exe trusted on THIS machine.
# Run as Administrator, in the folder containing avobuck-publisher.cer (exported by sign-avobuck.ps1).
# After this, the signature shows as trusted ("Relay DSR KVM") with no "Unknown publisher".

$ErrorActionPreference = 'Stop'
$cer = ".\avobuck-publisher.cer"
if (!(Test-Path $cer)) { throw "avobuck-publisher.cer not found (copy it here first)" }

# Trust the issuer (so the chain validates) and the publisher (so it's an allowed signer).
Import-Certificate -FilePath $cer -CertStoreLocation Cert:\LocalMachine\Root            | Out-Null
Import-Certificate -FilePath $cer -CertStoreLocation Cert:\LocalMachine\TrustedPublisher | Out-Null

# Optional: clear the "downloaded from the internet" mark that triggers SmartScreen locally.
if (Test-Path ".\avobuck.exe") { Unblock-File ".\avobuck.exe" }

Write-Host "Done. avobuck.exe is now a trusted publisher on this machine."
