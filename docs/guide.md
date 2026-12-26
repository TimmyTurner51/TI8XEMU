# Using TI8XEMU

## Before you transfer

Back up the CE, including archived programs and AppVars. Use a CE that can already launch assembly programs. Our hardware setup used Cesium and OS 5.8.1. The tested build uses the [CEdev 14.2 toolchain](https://github.com/CE-Programming/toolchain/releases/tag/v14.2). Install compatible [CE libraries](https://github.com/CE-Programming/libraries/releases) including LibLoad, FILEIOC, GRAPHX, KEYPADC and USBDRVCE. Leave most of the CE's user RAM free for launch.

Use raw dumps from calculators you own. OS upgrade files, app installers, CEmu snapshots and CE host ROMs cannot serve as guest dumps. A file's size is only a hint. Confirm the model before export.

| Guest | Raw size | Default slot | CLI model |
|---|---:|:---:|---|
| TI-82 | 128 KiB | C | `82` |
| TI-83 Plus | 512 KiB | D | `83p` |
| TI-83 Plus Silver Edition | 2 MiB | E | `83se` |
| TI-84 Plus | 1 MiB | F | `84p` |
| TI-84 Plus Silver Edition | 2 MiB | A | `84se` |
| TI-84 Plus C Silver Edition | 4 MiB | B | `cse` |

The original TI-83 is unsupported. Two Silver Editions have the same dump size. ROM Studio checks the OS stamp and asks you to choose when it cannot distinguish them.

## ROM Studio

Open the extracted `ROM-Studio.html` in a current desktop browser with JavaScript enabled. Drag dumps onto **Add ROMs**. Each model gets its preferred slot if free. Check the slot letters, especially when replacing an old pack. **Download pack** reconstructs the data before creating a ZIP. Keep `manifest.json` on your computer. It lists checksums and sizes. Keep the entire export private because the AppVars contain your ROM data.

- **Share identical pages** saves space across models. Replace all parts of a shared library together, including the slot headers and `T8D` parts. The shared pool holds up to 128 unique pages. If you need more, try fewer ROMs.
- Turn sharing off for independent slots. Each slot can then have up to 128 distinct pages. A single ROM always uses this format.
- The estimate excludes CE filesystem overhead, libraries, launcher and saves. A mostly full dump may exceed the page limit even if the calculator shows enough free archive.

Transfer the extracted `.8xv` files and `TI8XEMU.8xp` with the **native CE** at its home screen. Select **Archive**. Check before overwriting existing names. The six slot prefixes are `T4P`, `T4Q`, `T4S`, `T4T`, `T4U` and `T4V`. Keep backups of `T8F` save variables before changing slots or ROMs.

## In the launcher

Choose **ROM library**, select a slot, then **Start emulator**. Start with **eZ80 fixed**. The JIT is experimental. If the TI-82 screen stays blank after boot, press **ON**. Press **ALPHA + ON** for the emulator menu. Select **Exit to TI-OS** and wait for saving to finish.

If no ROM appears, check that the full matching pack is archived. For a memory error before the menu, check free RAM and installed libraries. Archive other programs after backing them up. A RAM reset is unnecessary.

## Guest USB and saving

Guest USB is available on the TI-84 Plus SE and CSE. Start unplugged, choose **USB / Link → Auto**, then connect once the guest cursor is visible. Check the guest model in Calculator Explorer before sending anything. Use only files intended for that model. Doors CSE uses `DoorsCSE.8ck`. The monochrome Doors CS installer is a different file.

Transfers can take several minutes. Let the guest finish receiving and writing. Close the link software, unplug and exit normally. The CSE archive uses a limited journal with two writable 16 KiB pages for app data. Treat this as experimental storage. Avoid relying on guest RAM or assuming arbitrary archive contents will persist. Keep original files on your computer. If saving fails, preserve the current pack and check free CE archive space.

## Test results

The release checks use [CEmu](https://github.com/CE-Programming/CEmu) with private images. They exercise boot, keypad input, MATH, MODE, Y= and graphing in both fixed and JIT modes. Screen changes are smoke tests. They cannot prove that every calculation or pixel is correct.

Fixed-core timings from a single run are in emulated CE seconds. The harness samples the screen every 100 ms and estimates the first frame matching a settled state. Treat these as approximate regression baselines.

| Guest | Boot | MATH | Y= editor | Graph Y=X |
|---|---:|---:|---:|---:|
| TI-82 | 4.2 | 0.6 | 0.6 | 3.6 |
| TI-83 Plus | 3.9 | 0.6 | 0.6 | 3.6 |
| TI-83 Plus SE | 4.2 | 0.6 | 0.6 | 3.6 |
| TI-84 Plus | 4.4 | 0.6 | 0.5 | 2.4 |
| TI-84 Plus SE | 4.5 | 0.6 | 0.5 | 2.3 |
| TI-84 Plus C SE | 5.8 | 2.5 | 3.0 | 11.8 |

A CSE USB replay in CEmu started with an interrupted transfer. The guest accepted a retry, listed Doors CSE and answered the memory query. All 32,768 app bytes matched. The slowest packet acknowledgment took 1,747 ms against a 2,021 ms deadline. Other responses, including extended waits requested by the guest, can take longer.

An earlier development build received Doors CSE through stock TI Connect CE on a physical CE. All 32,768 saved app bytes matched the input, and the desktop opened after restarting. The release build has separate CEmu coverage. USB timing on other computers may differ.

## Python alternative

With Python 3.10 or newer, run `python -m tools.romstudio` from the source tree for the Tk interface. For a scriptable export, use a new output folder.

```sh
python tools/romkit.py -r A:84se:se.rom -r B:cse:color.rom -o my-pack
python tools/romkit.py --verify my-pack
```

Omit `-o` for a size estimate. Add `--standalone` for independent slots or `--backup` for an additional desktop-only XZ archive. Generated AppVars retain the same direct-read format.
