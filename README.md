# avobuck

**Your Avocent, now worth a buck.**

A small, native KVM-over-IP client for legacy **Avocent DSR** KVM switches — no Java,
no DSView install, no browser plugin. It talks to the appliance directly, draws the remote
screen, and lets you drive keyboard and mouse. Runs on Linux (GTK4) and Windows (a single
static `.exe`).

These boxes are excellent hardware that gets thrown out because the original management
software is dead/abandoned. Avobuck brings them... back!🥑🪙

## Download

### ➡️ [Get the latest release](https://github.com/pcbjunkie/avobuck/releases/latest)

No install, no dependencies — just unzip and run.

| Platform | Download |
|----------|----------|
| **Windows** (7 – 11, x64) | [Avobuck-Windows-x64-0.2.0.zip](https://github.com/pcbjunkie/avobuck/releases/download/v0.2.0/Avobuck-Windows-x64-0.2.0.zip) |
| **Linux** (x64) | [Avobuck-Linux-x64-0.2.0.zip](https://github.com/pcbjunkie/avobuck/releases/download/v0.2.0/Avobuck-Linux-x64-0.2.0.zip) |

Unzip and launch `avobuck.exe` (Windows) or the `Avobuck` script (Linux). A `.sha256` for each
zip is attached to the release if you want to verify the download.

## Dell 2162DS (experimental)

The Windows build was tested with application firmware 2.4.0.25463. Detection,
interactive sign-in and the server list worked on the test unit. The GTK
frontend uses the same client code but has not been tested on this model.

1. Enter the switch address and select **Detect KVM**.
2. Compare the public key with a trusted reference before signing in.
3. Select **Servers** and refresh to see current interface types and states.
4. **Open console** is experimental. Only a unique idle target connected to
   a single direct port is eligible. The client checks the module against
   the current connection table. The console request includes the six
   octets of the matched EID. The test switch accepted this request and
   established both connections on TCP 2068. The client requests DVC15
   for this session only. Short 12-byte non-DVC notifications (0x85) are
   handled while waiting for a picture. Video and input remain unverified.
   Idle means the USB SIP has power and no active session. No Power refers
   to the SIP. Neither confirms the operating system or host power state.
   The Dell client allows up to 1.5 seconds after the APCP reply before
   starting TLS. This allowed the client to read the console public key
   on the test unit. Verify that key independently before accepting it.
   The console and web interface may use different keys.

The client keeps the web session in memory. Keep appliance security settings
unchanged. The DSR2161 enrollment instructions below do not apply to Dell RCS.
The prebuilt upstream v0.2.0 downloads do not include this branch.

### Offline checks

Use the normal development dependencies from the build section. Test data is synthetic.

```sh
c++ -std=c++17 test_title.cpp -o test_title && ./test_title
c++ -std=c++17 -pthread test_dell.cpp -o test_dell $(pkg-config --cflags --libs libcurl libxml-2.0 openssl) && ./test_dell
```

## Supported hardware

Avobuck is targeting the following devices. Development done on DSR2161 and DSR8030 but other units likely to work, though not tested.  

  Tier 1 — legacy native management using DSView with no web admin page
  - DSR2161 — 16 ports, 2 IP users.
  - DSR2010 / DSR4010 / DSR1010 — close siblings in the same legacy generation (16-port, 1/2/4 IP paths).

  Tier 2 — more users / legacy 
  - DSR4160 — 16 ports, 4 simultaneous IP users.
  - DSR4020 / DSR4030 — 4-user variants, sometimes with dual power supplies.
  - DSR1021 / DSR1024 / DSR2020 / DSR2030 — smaller/cheaper, 8–16 ports, 1–2 users. Fine budget units.

  Tier 3 — the web admin page models that require Java 7 for video
  - DSR8020 / DSR8030 / DSR8035 — newer generation multi user / APCP path. 

The client auto-detects which family a host is and uses the right path.

## Features

- Live remote **video** with **keyboard + mouse** control (F12 toggles input capture).
- **Target management**: list targets and attached IQ/SAM modules, rename targets,
  view appliance/firmware info. Only what each generation actually supports is shown.
- **Video enhancement** for the weak analog capture in these units: stack and/or sharpen
  frames live from a toolbar button (`Off → Stack → Stack+Sharp → Sharpen → Avg`), so faint
  console text becomes legible.
- **Virtual media** (DSR8030-class): share an ISO read-only.
- DPI-aware, crisp 1:1 display, frameless video window.

## Build

### Linux (GTK4)

Dependencies: `gtk4`, `libcurl`, `libxml2`, and an OpenSSL that still provides the
appliances' legacy ciphers (**RC4-MD5 / DES**) — OpenSSL **1.0.2**, or OpenSSL 3 with the
**legacy provider** enabled.

```sh
make                 # -> ./avobuck
```

### Windows (cross-compile)

Fully static `.exe` via MinGW-w64, using SChannel for `libcurl` (no OpenSSL runtime
dependency) and a static OpenSSL 1.0.2 for the legacy ciphers. See the variables at the top
of the `Makefile`, then:

```sh
make windows         # -> ./avobuck.exe
```

## Usage

1. Launch avobuck, enter the appliance address, and **Detect**.
2. Inspect and trust the appliance's key when prompted (verify it the first time).
3. Sign in. A factory-reset appliance typically uses user **`Admin`** with a blank password.
4. Pick a target and open it. Press **F12** to take keyboard/mouse control.

### Appliance setup — the one thing you must do (DSR2161-class)

There's no DSView anymore, so the appliance has to be willing to accept avobuck's own
identity instead of a DSView-issued one. That means the switch must be in **Trust All**
mode, not **Secure** mode. A factory / never-managed unit is usually already like this; if
yours was previously managed by DSView, reset it from the **serial console** (9600 8N1) —
**Main Menu → Security Configuration**:

1. **Reset Certificates → YES** (clears the old DSView enrollment)
2. **Secure Mode → Disabled**

In Secure mode the appliance only trusts certificates a real DSView server enrolled, so it
refuses avobuck (and everything else). Trust All makes it accept avobuck's self-generated
identity. This is a one-time setting on the appliance; avobuck needs no enrollment, no
DSView, and ships no keys. (8030-class web appliances don't need this step.)

### Identity — automatic

On first connection avobuck mints its own certificates — a `client` identity for video/KVM
and a `system` identity for management — into a `certs/` folder next to the binary (falling
back to your per-user config dir if that's read-only). Nothing to install, nothing secret,
and it never overwrites certs you placed there yourself. To supply your own instead, drop
`client.{crt,key}` / `system.{crt,key}` into `certs/` (a per-host subfolder wins over the
shared default) before you connect.

## Signing the Windows build (optional)

`scripts/sign-avobuck.ps1` self-signs `avobuck.exe` on Windows (PowerShell, no SDK), and
`scripts/trust-avobuck.ps1` trusts it on a target machine. Self-signing clears the
"unknown publisher" / SmartScreen prompts **on machines you control**; public distribution
to strangers needs a CA (EV) code-signing certificate. See the script comments.

## License

[MIT](LICENSE) — free for everyone. Save good gear from the landfill and enjoy it. 🌱

## Disclaimer

Not affiliated with, endorsed by, or supported by Avocent or Vertiv. "Avocent" and "DSR"
are trademarks of their respective owners. Use only with hardware you own or are authorized
to manage.
