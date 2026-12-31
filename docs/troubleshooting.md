# Troubleshooting

What to do when Tokyo Bus Guide or Tokyo Bus Guide 2 doesn't start, build or play as it should. The words in quotes are the messages' own, in English; the launcher and the settings menu show them in your language.

**Where things are.** The settings (`tokyobus.ini`), the memory card and the game's log (`tokyobus.log`) are in the data folder. **Open the data folder** at the foot of the settings menu's Play page (F1 or Esc) opens it, and so does **Open the saves folder** in the launcher. The build's messages are in `build.log`, which **Show build.log** in the launcher opens. On Android, **Save troubleshooting log** in the app saves them all in one file.

## The disc isn't accepted

| What it says | What to do |
|---|---|
| It is another game, or another version | The [README](../README.md#your-disc) names the two discs this project is made for. |
| The copy is incomplete | Copy the disc again; an image shortened by another program is missing part of the game. |
| It refuses a `.zip` or `.7z` | Unpack it first. The launcher takes an `.iso`, a raw `.bin` with one track, or that `.bin`'s `.cue`; keep the last two in one folder. |

## The game doesn't build

| What it says | What to do |
|---|---|
| "Free some space" | Make room on the drive it names, then try again. What was compiled is kept. |
| It ran out of memory | Close other programs, then try again. |
| "This download is incomplete" | An antivirus program may have taken a file, or not all of it was unpacked. **Repair this download**, or unpack it again. |

If it fails again, **Build again from scratch** compiles everything anew.

## The game doesn't start

| What it says | What to do |
|---|---|
| "no Vulkan loader was found", "the Vulkan loader is older than 1.3", "no GPU here has what the renderer needs" | The game needs Vulkan 1.3. Install the newest driver for the graphics card from its maker (on Linux, Mesa's Vulkan drivers or NVIDIA's own). |
| "already running with this data folder" | The game is still open, or still saving. Close it, wait a few seconds and start it again. |
| Windows or macOS stops the program the first time | Windows: **More info**, then **Run anyway**. macOS: **System Settings**, **Privacy & Security**, **Open Anyway**. |

On Android, the game can be built before Vulkan 1.3 is there. On an Adreno device whose own driver is older, open **GPU driver** in the app and choose a Turnip ZIP for your device from a source you trust. If the driver check fails, **Save troubleshooting log** says why (its `turnip-probe.log` part). Name the exact device, the Android version and the Turnip version when you report it.

If a setting keeps the game from starting, close it and rename `tokyobus.ini` in the data folder: it starts with the default settings.

## Picture and speed

- **Slow or uneven:** press F3. If it says that the graphics card is at its limit, choose **Light** on the settings menu's Picture page, or a lower **Render resolution**. If it doesn't, a lower resolution won't help: close other programs.
- **"The graphics card's memory is full":** the picture is drawn at a lower resolution for now. Close other programs, or choose a lower **Render resolution**.
- **Presses show late:** **Least delay** on the Picture page turns vsync off. The picture may tear.
- **The picture is wrong:** tick **Original** on the Picture page. If the fault goes, one of the settings there causes it. With a texture pack, untick **Texture packs** too.
- **Too dark, too pale, or colours hard to tell apart:** **Colours** on the Picture page. **The game's own colours** puts them back.
- **The wrong graphics card draws** (a laptop with two): **Device** at the foot of the Picture page, from the next start.

## Sound

- **None at all:** see that **Mute** isn't ticked on the Play page and the volume isn't 0. If the sound goes to the wrong place, choose another **Sound device** there, from the next start.
- **Only on one side:** put **Balance** back to 0, or untick **Stereo**.
- **Too quiet beside loud moments:** **Night mode**.

## Controllers and wheels

- **A button does nothing, or the wrong thing:** **Test the controllers** on the Play page shows what the controller sends. If a button shows there, set it in the table below; **Back to the default controls** undoes all changes.
- **The bus steers by itself:** the stick drifts. The test shows it; raise **Stick dead zone** until it stands still.
- **"this account may not read it" (Linux):** install your distribution's `steam-devices` package, then connect the controller again.
- **A steering wheel:** the Wheel page finds its axes and shows them moving. `docs/wheels.md` has the details.

## Phones and tablets

- **No controls on the screen:** touch it once. They stay away while a controller is connected; **Show them** on the Play page can show them always.
- **They are in the way:** **Move them** on the Play page, then drag each to where you want it.
- **It gets hot:** tick **Ease off when the device is hot or saves its battery** on the Performance page, or choose **Light** on the Picture page.

## Saves

- **An earlier save back:** **Previous saves** on the Play page. The present memory card is kept as a copy first.
- **The game says that its save failed:** `tokyobus.log` names the file and the reason: a full drive, a folder that can't be written, or another program holding the file.

## Reporting a problem

Press F9 when it happens: the next pictures, the log and the settings go into one file in the data folder's `captures`. If the game stopped, **Save crash report** in the launcher packs its logs. Say where on the route it happened and whether it happens again there: [open an issue](https://github.com/Qilin1066/TokyoBusGuide--QilinRecomp/issues).
