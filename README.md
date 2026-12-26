![TI8XEMU · Z80 calculators on the TI-84 Plus CE](docs/media/header.svg)

Run a TI-82, TI-83 Plus or TI-84 Plus family ROM on a **TI-84 Plus CE**. Switch between six slots, graph in the guest OS and try USB transfers with a Silver Edition guest.

**[Download the starter kit](https://github.com/TimmyTurner51/TI8XEMU/releases/latest/download/TI8XEMU.zip)** · [Setup and compatibility](docs/guide.md) · [Help improve it](CONTRIBUTING.md)

<p align="center">
  <img src="docs/media/start.gif" width="32%" alt="Recording of the launcher booting CSE 4.2 in CEmu">
  <img src="docs/media/math.png" width="32%" alt="CSE math menu running inside TI8XEMU">
  <img src="docs/media/doors.png" width="32%" alt="Doors CSE desktop after reopening a saved guest archive in CEmu">
</p>

*Captured in CEmu. The Doors CSE desktop comes from a hardware test save. No firmware or third-party apps are included.*

## First boot

1. **Prepare the CE.** Back up your calculator. You'll need a working assembly launcher such as [Cesium](https://github.com/mateoconlechuga/cesium) and the [CE libraries](https://github.com/CE-Programming/libraries/releases).
2. **Pack your ROM.** Extract the starter kit and open `ROM-Studio.html` in your browser. Drop in your own raw dump, confirm the model and click **Download pack**. Everything runs offline.
3. **Send and start.** Extract the pack. Use TI Connect CE to send `TI8XEMU.8xp` and every exported `.8xv` to **Archive**. Unplug USB, launch TI8XEMU and select **ROM library** → **Start emulator**. Press **ALPHA + ON** to pause or exit.

## Six ROMs in 1.14 MiB

One test collection shrank from 9.63 MiB to 1.14 MiB of AppVar data. ROM Studio stores each distinct 16 KiB page once and verifies every reconstructed byte. The CE reads pages directly from archive. Savings depend on the dumps.

<details>
<summary>Preview ROM Studio</summary>

![ROM Studio showing six slots and estimated archive use with synthetic example data](docs/media/studio.png)

</details>

## Experimental release

All six models have booted in CEmu. **Expect slower graphing and LCD updates**, especially on the color model. An earlier build transferred Doors CSE through TI Connect CE on physical hardware and reopened it after restart. USB and flash support are still limited. [See the test results and limits](docs/guide.md#test-results).

We'd especially welcome help with Z80 translation, LCD timing and USB compatibility. [Report a reproducible issue](https://github.com/TimmyTurner51/TI8XEMU/issues/new) without attaching ROMs or saves.

Source-available under [PolyForm Noncommercial 1.0.0](LICENSE). Keep the [required credit](NOTICE) with redistributions. [Credits and libraries](docs/credits.md).
