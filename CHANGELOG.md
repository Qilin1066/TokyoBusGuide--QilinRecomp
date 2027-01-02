# Changelog

All notable changes to this project are recorded here. The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and the project uses [Semantic Versioning](https://semver.org/). While the recompiler is being built, a minor bump (0.**x**) marks a milestone and a patch bump (0.x.**y**) a fix. 1.0.0 will be the first build that plays a game. Past entries are never rewritten.

## [Unreleased]

- This update builds the whole game once more, as at the first start; your saves and settings stay as they are.

### Added

- A mute switch in the settings menu, and a key or button of your choice for it. The volume stays as it was.
- Sound: a left and right balance, and a night mode that raises quiet sounds and holds loud ones down.
- Sound: when the system changes to another playback device (a Bluetooth headset connecting), the game no longer stands still until that one is open.
- Steam Deck: in game mode the full screen box in the menu shows and keeps your setting for the desktop, which game mode no longer overwrites, F11 leaves the game over the whole screen, and the screen's refresh rate is left to game mode.
- Picture: brightness, contrast, gamma and saturation, and an aid for eyes that see red, green or blue weakly. Until you change them the picture is as it was.
- "Light", "Balanced" and "Best" set the picture's quality in one press, and "Least delay" the shortest way from a press to the screen.
- "Test the controllers" on the Play page shows what each controller sends, and its battery. Every button can be tried: the controllers leave the menu alone meanwhile, and B held for a second ends the test.
- The controls on the screen can be moved to where your thumbs want them. On Android "Feel each press" gives a short tick on a phone with a motor, and the phone can play the rumble while no controller is connected.
- Phones and tablets: with "Ease off" on the Performance page (off until you turn it on), the game keeps the console's own pace and leaves out anti-aliasing and upscaling while the device is hot or saves its battery.
- The frame times (F3) say when the graphics card or the processor holds the picture back.
- A guide to common problems and what to do about them: docs/troubleshooting.md.
- Android: "GPU driver" in the app takes a Turnip driver of your choice, for Adreno devices whose own driver is older than Vulkan 1.3. It is checked before it is used, and a driver that doesn't get the game to its first picture is set aside.
- Linux and Steam Deck: the downloads read Nintendo's Switch 2 controllers by USB cable (they need the system's libusb, and leave to open the controller, which the `steam-devices` rules give).
- Steering wheels: in Tokyo Bus Guide 1's second and third controller layouts the pedals now drive the bus. They did what R2 and L2 do there: opened the doors.
- "Steering and pedals" on the Play page: how far the stick goes to full lock, how gentle it is near the middle, and for keys how long the wheel takes to turn over and a foot to press a pedal down, so that a stop with the keyboard can be a gentle one.
- Gentler pedals: a light touch of a wheel's pedal or of a trigger can count for less, each by itself, and a key needn't press a pedal to the floor (the games' passengers mind).
- Steering by tilting a controller with motion sensors, or the phone or tablet itself.
- A dead zone for the triggers, for one that is worn and never rests quite at zero.
- The right stick's four ways can be given to any control: both pedals on the right stick, for example.
- The list of controls says what each one does in the bus and in the menus. In Tokyo Bus Guide 2 it follows the key configuration chosen in the game. On a phone's screen the buttons of Tokyo Bus Guide 1's indicators are named, and Tokyo Bus Guide 2's follow your key configuration.
- A key or button of your choice for a screenshot.
- "Default" beside a control you changed puts that one back.
- A notice when a controller's battery, or the computer's, is nearly empty.
- Previous saves: beside the last five, the last one of each of the past seven days is kept.

### Changed

- The settings menu is drawn only a few times a second while nothing in it changes.
- Compiled shaders are written to the disk while the menu is open or as the game ends, no longer in the middle of play; those of anti-aliasing, upscaling and the menu are kept too.
- The window closes at once when you quit; what is left to save is written behind it.
- Android: "Save troubleshooting log" puts every log into one file: both games' with their settings, the driver check's and the build's. It saved only the newest.
- Android: the game can be built before a Vulkan 1.3 driver is there.
- PNG textures load faster, and the pictures of a problem report are made without stopping the game.
- The launcher says where the compiled files go as you choose your disc, and lets you pick another folder there.
- 21:9 is exactly 21:9. It was 64:27, a little wider, which left a thin strip on some screens.
- Another sound device chosen in the menu is used at once, without a new start.
- The log of the run before is kept as `tokyobus.old.log` and goes into a problem report (F9) too. After a crash, the next start wrote over what it had said. On Linux and macOS the next start also says that the last one ended with an error.

### Fixed

- A disc image that can't be read for a moment (a USB or network drive asleep, unplugged or out of reach) no longer ends the game: it is read again, and if that doesn't help the game pauses and asks you to connect the drive, with "Try again" and "Quit". Music and voices stop with the game from the first moment and go on in step with it. A network drive that doesn't answer no longer freezes the window, and the game can be closed meanwhile.
- Android: a touch on the game takes it out of its pause while another window keeps the focus (a handheld's floating panel, a chat bubble, a split screen).
- Android: the system's bars no longer lie over the game.
- Android: back from another app the window's surface is made anew, where some makers' drivers refused the old one until the game ended.
- A disc image that can't be read as the game starts is tried again for two seconds, and the message says what to do.
- The pause for another window says why it is there, and no longer begins before the first picture. It stands beside other messages (a capture that couldn't be written) and no longer takes their place.
- Phones and tablets: textures no longer in use are given back as the app leaves the front, or when the system is short of memory.
- Graphics commands the console ignores no longer end the game.
- When the graphics driver stops, the log holds the driver's own reason, where it gives one.
- Windows: the game can save in a data folder with a very long path (some 175 characters and more). Every change to the memory card was refused there.
- A settings file cut short by a power cut is replaced by the last good one.
- Android: uninstalling the app offers to keep its data, the saves among it.
- Android: turning the phone's bold text on or off while the game is in the background no longer ends the game.
- A steering wheel with a pedal that never rests quite at zero, or a button that sticks, works again after the settings menu closes.
- Short knocks of the rumble are felt.
- A screenshot the graphics card has no memory for is left out; it ended the game.
- The list of previous saves no longer holds up the menu on a slow drive.
- Windows: PNG textures and captures work in folders with very long paths.
- Setting the game up with `--setup` says at once that Vulkan 1.3 or room on the drive is missing. It built the game all the same. A folder with too long a path is named as the reason when a build fails.
- Linux: started by a program that is an AppImage, the launcher no longer takes that program's libraries for a missing graphics driver.
- Reports leave out your account name in Windows' short form (`ALICES~1`), where the home folder is reached by a link, and where the name has accents, too.
- When the game froze and Windows closed it, the launcher says so.
- "This download is incomplete" is said only when a file is gone. A file that an antivirus holds for a moment is waited for.
- The launcher starts faster from FAT and exFAT drives (many USB sticks and cards): the game's files are no longer read whole each time.
- A disc's `.cue` on a USB drive that got another letter, or on a card that is found in another place, no longer has the game built again.
- Files that Finder or Explorer leave in the download's folder no longer have the game built again.
- Linux: the game is compiled for one C library version (2.35) instead of your system's own. It keeps starting after Bazzite, Silverblue or SteamOS go back to an earlier image, and inside a Flatpak's or Steam's container.
- The first press of Enter, or of a controller's A, does what the menu's highlighted button says, in its questions too, and a key held since the game answers nothing. It did nothing where a mouse or the program itself had opened the question. The same goes for the launcher. A controller's B now answers "Quit?" and "Sure?" with no, as Esc does.
- Launcher 48: moving the files folder, or unpacked discs, to another place no longer loses the rest of a file the drive couldn't read to its end. Such a file stays where it is, and the launcher names it.
- No click where the sound runs out for a moment and comes back, as the volume moves, or as the sound is muted.
- Steering wheels whose base reports its pedals late: a pedal nobody had touched counted as half pressed, or as floored.
- Tokyo Bus Guide 1: no more thin black and blue lines over the title and the menus.
- The brake and the accelerator begin at a light touch of the trigger or pedal. They jumped from nothing to a sixteenth of the way, and the pedals on a phone's screen to a quarter.
- The screen changing its mode just as the game starts (full screen, a monitor waking up) no longer ends the start with an error about the graphics card.

## [0.4.0] - 2026-12-27

### Added

- The settings menu and the hint at the start call a controller's buttons by the names on your controller: View and Menu, Create and Options, Cross or Circle, instead of an Xbox 360 controller's.
- Android: the app speaks German, French, Spanish and Italian as well as English: your phone's language, or the one chosen for the app in Android's settings.
- Phones and tablets: play without a controller. Touch the screen and the bus's controls are drawn on it: accelerator and brake, held as far as you like, the steering under the other thumb, and the pad's buttons. Their size, how solid they are, a left-handed layout and turning them off are in the settings menu, which a finger now scrolls and presses.
- The settings menu, its notices and its questions speak German, French, Spanish and Italian as well as English: your system's language, or the one you choose under "The menu's language" on the Play page. If a wording reads wrong in your language, tell us and it is corrected.
- RecompLauncher shows a disc image of either game that matches Redump's record as verified, and knows both games' saves.

### Changed

- Linux, Steam Deck, Mac and Android: on a device busy with other programs the game's work goes first, as it already did on Windows. On Android the system is also told how much time the game's pictures need, so that it gives them fast enough processor cores.
- Long texts and buttons in the settings menu stay inside the window, on small screens too.
- Phones and tablets: the settings menu leaves out what only a computer has (full screen, the choice of display, refresh rates of monitors, other windows).
- Both games use far less of the processor: about a quarter of one core at Tokyo Bus Guide's title and a sixth at Tokyo Bus Guide 2's, where a whole one was kept busy. Laptops and phones stay cooler and their batteries last longer; the games run and look as before.

### Fixed

- When the graphics driver stops or restarts while you play (a driver update, an overheating graphics card, the PC woken from sleep), the game pauses, starts drawing again on the restarted driver and goes on where it was. A title or loading screen comes back too, and each controller keeps its player. While no graphics card is there, the window waits for one and can be closed. The game ended there, and what wasn't saved was lost.
- On a computer kept busy by other programs, both games keep the pace of their pictures better.
- Mac: closing the game's window ends it properly. Each time it ended as a crash, before the wait for the last saves and settings to be written.
- Sound: on a Bluetooth headset whose microphone is in use, and other devices of a low sample rate, music and voices no longer have a harsh hiss or ringing over them. Every other device sounds exactly as before.
- "Previous saves": after your computer's clock was set back, a new copy of the memory card is the first in the list. It was listed as an older one, and was the first to be removed.
- A `.cue` sheet saved in Windows' Notepad as "Unicode" is read. It was refused.
- A disc image that can't be opened (another program holds it, or you may not read it) is named as that, with what to do. It was called "not a PlayStation 2 disc image".
- After later updates the game is built again only when its code has changed. This update builds it once more.
- The screen may turn off, as in other programs, once the game has been paused and untouched for a minute: its menu is open or it waits behind another window. The game kept it lit, on a phone until the battery was empty. The game and its sound wait where they were.
- The launcher's download line and building time are wholly in German, French, Spanish and Italian. The time left was in English.
- The launcher calls a disc image damaged only when it is. A full drive or a folder that can't be written to is named for what it is.
- Windows: a download or update in the launcher that breaks off goes on where it stopped. It began again from the start.
- The launcher finishes an update that was cut off (a power cut, say) the next time you start it, and its leftover folder of over 1 GB is removed. A "Play ..." file to start is always there.
- The launcher waits longer for an antivirus that is still reading the game it has just built, and tries once more when one is in the way, where the build used to fail.
- The launcher says so when its folder is on a drive that was taken out during a build, or when the drive with the temporary files is the full one.
- Building leaves less on the disk: the recompiled code goes once the game is built (not on a Mac), and on Linux no second copy of it stays in your home folder.
- "Room on the disk" in the launcher also shows the download itself and what updates that didn't finish left beside it, which can be removed there.
- The launcher's line on which file to choose is in German, French, Spanish and Italian too.
- Android: a new installation pauses the game while another app is in front: in split screen, under the notifications, on a call's screen. It goes on when you are back. "Pause when another app is in front" in the menu turns this on or off.
- Phones and tablets: the hint at the start and the list of keys name what a phone has (Back, a controller's Back + Start) instead of F1 and F11.
- Steam Deck: in game mode the game starts full screen. Its small window was enlarged and blurred.
- Android: another game's disc image is refused after its first two megabytes, with the number on its disc. It was copied whole first.
- Windows: the launcher finds a disc's files in a very deep folder, on a network drive too.
- Windows: the game starts a little sooner.
- Windows: a file with half a character in its name (rare) no longer ends the program when it lies in a folder the game reads (its data folder, texture packs).
- Windows: a `.cue` whose track files are in a folder beside it is read from a very deep folder too (paths of more than 260 characters).
- Windows: a saved copy of the memory card can be restored when the data folder is very deep in others (paths of more than 260 characters).
- Linux: building the game takes less time and much less room.
- Android: a saves file that was cut off while it was copied is always refused, and your saves stay as they are. One cut exactly between two files was taken for whole, and the saves after the cut were gone from the game.
- Android: a phone that goes off or restarts just after the game was built or copied no longer leaves half a game that counts as ready. The app sees that it isn't whole and offers to build it.
- Android: when memory is short and Android ends a part of the build, that part is started again, up to twice, instead of the whole build stopping. After that the app says that memory ran out.
- Android: a copy or a build that was cut off is told of when you next open the app, with what to do.
- Android: a notification says when a build or a copy has ended while you are in another app, or why it failed.
- Android: a second tap on Play while the game opens no longer closes it.
- Android: the screen is asked for the rate of the game's pictures. A 90 Hz screen can then show each for the same time.
- Leftover files of up to 100 MB in the data folder, from a game that ended while it saved its compiled shaders, are removed.
- A `gamecontrollerdb.txt` saved in Windows' Notepad is read in full. One saved as "Unicode" gave no layouts, one saved as "UTF-8 with BOM" lost its first.
- The download has the full licence texts of the Vulkan headers.
- The launcher's Update button finishes (launcher 43): the new version was put in place, but the launcher then stayed at "Unpacking and installing..." for good. 0.3.0 still does that when it updates to this version: end it (on Windows with Task Manager; restarting the computer does it too), then start the launcher again, and the new version is there.
- Windows: a save that a virus scanner or a cloud folder is using at that moment is waited for, two seconds at most,
  where the game was told at once that it can't be read. If it is still in use then, the picture says so, and nothing is
  saved over it until the game has read it. The picture also says when a save couldn't be written.
- iPad: the picture no longer stands still for the rest of the run once you have left the app, or opened Control Centre
  or taken a call over it, and come back.
- iPad and Android: out of the app the game waits, its sound too, and goes on where it was when you come back. The
  settings changed in an open menu and a save being written are finished as you leave, in case the system ends the app
  meanwhile.
- Android: the game stays sideways when the phone is held upright, where it became a strip across the middle.
- Android: closing the app while a save is being written gives it up to five seconds to finish.
- Another version's disc is called an experimental build in every message, and so are the memory card saves and the
  steering wheels in the downloads' README.
- Linux: started from a launcher that is an AppImage (Quiver's Linux download), the build and the game no longer get
  that launcher's own programs and libraries, and an update uses the system's curl and tar, not ones packed in the
  AppImage.
- Linux: the bundled compiler ignores a developer's include and library settings (CPATH, LIBRARY_PATH, Nix's,
  ZIG_LIB_DIR), which could make it build the game against the wrong headers; build.log says when it left one out.
- Linux: when the system's security rules (SELinux, AppArmor) refuse to start the bundled compiler from where the
  download was unpacked, the message says so, instead of saying the file isn't marked as a program.
- Bazzite and Fedora Atomic: without Vulkan, the launcher suggests rpm-ostree, as dnf can't install there; and a disc
  kept in the download folder is still found after the folder is moved, though /home is a link there.

## [0.3.0] - 2026-12-25

### Added

- Settings menu: "Menu size" (60 to 200%) makes the menu's text larger or smaller, "Picture settings back to the
  defaults" undoes the Picture page alone, and "Try it" beside the rumble's strength shakes the controller. Going back
  to the default controls now asks first, as one click threw away every key and button you had set.
- Android: a build goes on from where it was after a stop, a full phone or an app update, compiling only what is missing
  or changed; the app has its icon; and when the game has stopped by itself, the app says why and what to send.
- The downloads' README says what to do about Windows 11's Smart App Control, drives formatted as FAT, a controller Linux
  doesn't find, and how to set the game up on a Steam Deck.
- Settings menu: "Quit the game" asks first; "Copy details for a report", "Save a screenshot" and "Open the data folder"
  beside "About"; on Android the phone's Back button opens and closes the menu instead of leaving the game.
- F12 saves the picture as a PNG in `screenshots/` in the data folder, unless F12 is one of your controls.
- The window opens where and as large as you left it (maximized too), always within the screen.
- After the computer has slept the game waits, its settings open (a new setting, on). Off unless you tick them: pause when
  another window has the focus, and when a playing controller is disconnected.
- Controllers: the Share button, back paddles and touch pad can be bound; a `gamecontrollerdb.txt` in the data folder is
  read; on Linux a controller your account may not read is named, with what to install.
- Android: "Back up saves" writes both games' memory cards to a zip file, "Restore saves" puts one back.
- The log names the computer, the graphics driver, overlays and the settings you changed, and says when the game has
  drawn nothing new for fifteen seconds, with what its threads are doing.
- The mouse cursor hides after three seconds without the mouse over the game's window, and comes back when it moves, clicks
  or scrolls, or leaves the window (shared from Toy Commander).
- Development: each timer's end-of-run line is followed by its lateness in two parts, the clock thread's look (due to
  raised) and the wait for a delivery point (raised to taken). `qilin lift` says how many loops' back-edges check for
  interrupts and how many short counted loops go without (docs/ee-lift.md).
- Development: every run ends with where the running thread took its interrupts without a kernel call (the loops with
  the most, by address, and those lent by the clock thread) and the process's CPU time over the run.
  `TOKYOBUS_LOOP_CHECKS=0` takes interrupts as before (docs/machine.md).
- Development: every run ends with a line for each timer that interrupted (its mode, compare value and rate; the
  passes, those latched, owed and merged; how late they were taken). `TOKYOBUS_TIMER_OWED=0` merges late passes as
  before (docs/machine.md).
- Development: every run ends with its interrupts by cause (raised, merged, delivered and handler calls for each INTC
  cause and DMA channel) and the GS interrupt by source (docs/machine.md).
- Development: every run ends with a line on the sound's deadlines (the card running short, the mixer waking late), as
  it does for the frames; with `TOKYOBUS_IOP_TIMES=1` each late wake or gap is logged when it happens.

- Development: `TOKYOBUS_IOP_TIMES=1` logs how long the IOP's work holds the game and when a vertical blank comes a
  frame late; `TOKYOBUS_IOP_HOST_THREAD=0` and `TOKYOBUS_IOP_HOST_WAIT=1` put the disc and card work back inside the
  calls, or keep each answer at its own time, for comparisons and deterministic runs.
- Texture packs work: with "Save the textures drawn" on, textures are saved to `textures/dump`; PNGs of the same name
  in `textures/load` replace them, with mipmaps. Both ticks apply at once from the Picture page, and Reload reads
  `textures/load` again.
- Android: Stop ends a disc copy or build under way and removes what it made so far; "Remove a game from this device"
  frees a game's disc copy and build and keeps its saves. The game builds several times faster, compiling as many files
  at once as the device's cores and free memory allow; the device stays awake for a build with the screen off, and the
  app asks to show its progress notification.
- Tokyo Bus Guide 2 in widescreen: the streets seen wider, the HUD and menus kept in shape, and the mirror and the
  boarding view's three panels in their frames with the 4:3 pictures in them. Its aspect ratio is in the settings
  menu and RecompLauncher, as the first game's.
- RecompLauncher: render resolution for both games, and aspect ratio for both games, can be set from the frontend.
- Development: `TOKYOBUS_HEADLESS=gpu` (and `run_smoke.ps1 -Headless -Gpu`) runs a game on the GPU renderer with no
  window, its pictures read back for the shots, at about the window's speed.
- Development: `TOKYOBUS_SOUND_MUTE=music,se,stream` silences those parts of Tokyo Bus Guide 2's sound, to measure the
  rest alone; the sound trace also logs the voices in use, voice steals and dropped notes.
- Development: `TOKYOBUS_SOUND_TRACE=<file>` writes the sound chip's key ons and offs, cuts and the sound modules'
  commands, each with its frame in `TOKYOBUS_WAV`'s file.
- Development: `TOKYOBUS_SHOT_RAM=1` also saves the console's memory at each `TOKYOBUS_SHOT_AT` picture, beside its shot.
- Development: `TOKYOBUS_SPEED=<n>` runs a headless game's clock n times as fast as the host's, and
  `TOKYOBUS_CLOCK=chains` times a script by Tokyo Bus Guide 2's own frames, so scripted runs are shorter and land on
  the same screens however fast the host is. `run_smoke.ps1 -Mode Tbg2Card` saves from Tokyo Bus Guide 2's Options
  and checks the card holds it.
- Development: `TOKYOBUS_POKE=<address>=<byte>@<picture>` writes a byte into the console's memory at a picture of a
  scripted run, to reach screens for test shots.
- `qilin vu` reports, for each program, what is still in flight across its block boundaries and stops on a read that
  the translation would answer with a newer value than the console (neither game has one).
- Development: `TOKYOBUS_WAV` (and `run_smoke.ps1 -CaptureAudio`) records the game's sound in headless runs too, so
  a sound check needs no window. `run_smoke.ps1 -Mode Tbg2Drive` is timed by Tokyo Bus Guide 2's own frames, about a
  minute at `TOKYOBUS_SPEED=2`.

### Changed

- Short counted loops (a copy of a few words, a fixed count of slots cleared) no longer check for pending interrupts
  at each iteration: they end by themselves within a few thousand instructions, and the check made the tightest of
  them 10-15% slower (57 such loops in Tokyo Bus Guide, 70 in Tokyo Bus Guide 2).

### Fixed

- Android and iPad: the settings no longer open by themselves after the screen was off; the game goes on where it was.
- Windows: signing out, restarting or shutting down with the game open ends it properly, the save and the settings
  written first; a sign-out you cancel leaves the game running.
- A crash waits, two seconds at most, for a memory card save or the settings being written at that moment, which were lost
  with it.
- A window whose picture is refused for a moment (the screen changing mode, the graphics driver restarting, another
  program in full screen) no longer ends the game: it is asked for again; and the log says when no picture has reached the
  window for three seconds.
- Two graphics cards of the same name can be told apart in the menu, and each card keeps its own file of compiled shaders,
  so changing between two no longer brings the first start's stutter back.
- Without a graphics driver the menu and the log say plainly that the picture is drawn by the processor, and slow isn't
  taken for hung; the menu says when the graphics device you chose isn't there.
- At exactly the window's size the picture is no longer softened in places; on a phone held sideways it can't come out
  squeezed; on a Mac, full screen with vsync never takes a mode with a quarter of the desktop's sharpness.
- Windows: a save, memory card or settings file copied with a read-only mark is written all the same; every save to it
  failed.
- A graphics card with little memory free no longer ends the game. It lets go of pictures it can load again, leaves out
  the largest sizes of a texture pack's pictures, and at last draws at a lower render resolution, and says so.
- Settings lost to a power cut come back: a `tokyobus.ini` left empty or filled with zeros is replaced by the one of the
  last good start (the damaged file is kept beside it as `tokyobus.ini.damaged`).
- F9 (a capture for a problem report) could lock the game up if the render resolution changed at the same moment.
- Turning vsync on in full screen takes effect at once on a display set to another rate, without leaving full screen.
- Android: a compiler the phone ended for want of memory is run again on its own instead of failing the build; a phone
  with room by its own count is no longer refused; the app's screen keeps clear of Android 15's status and navigation
  bars; and the app may use a controller's rumble.
- The Mac app says at once that it needs macOS 14.5, instead of failing later, when it compiles the game.
- Windows: the game opens its files in folders with very long paths, where Windows allows them.
- After the computer has slept the game goes on where it was; its clock used to jump ahead by the whole time.
- Crash reports also cover a library's own stop (an abort), say what the system calls the fault and where it was, and are
  no longer mixed up when two threads fail at once; on Windows a box gives the reason when the game was started without
  the launcher.
- Short of memory, the game waits a moment for it instead of ending at once.
- Ctrl+C, closing the console window, or signing out ends the game properly, with the save being written finished.
- "Restore and restart" on Android opens the game again; where a restart is refused, the menu says so and the game goes on.
- Quitting while the game is paused can't hang any more.
- Sound: when it keeps running dry a little more is held ready until it is calm again.
- The picture goes on while the window is moved or resized (Windows).
- After a start that never showed a picture, the next one leaves other programs' Vulkan overlays out.
- The settings file isn't written when nothing changed; an edit you make while the game runs is kept as `.edited`; a
  settings file that is a link stays one. The "F1 or Esc: settings" hint shows at the first start only.
- Building it yourself: a source archive whose download is refused is tried again three times before the build stops.
- LICENSE and README say plainly that the work may be used only with the owner's written permission.
- Tokyo Bus Guide 2: its timer 2 (overflow and compare at 0, the same tick) interrupted twice a wrap since the late
  timer passes were owed, so its handler ran twice as often as on the console; one interrupt a wrap again.
- Interrupts reach a game that is waiting in a loop much sooner: Tokyo Bus Guide's 1 kHz timer ticks were taken
  0.82 ms late on average, a third of them a millisecond or more, while the game spun in a delay loop with no kernel
  call; they are now taken in the loop itself, 0.32 ms late on average and 0.5% of them a millisecond or more, and the
  ticks that had to be made up later fell from 15% to 0.4%.
- Timer interrupts the host delivered late are no longer lost: Tokyo Bus Guide's 1 kHz timer handler missed 15% of
  its ticks at normal speed (about 44% at double speed) because a tick that came while the one before was still waiting merged
  into it. Each such tick is now delivered, as the console's handler would have taken it; ticks the game itself holds
  off (interrupts disabled or masked) still merge, as on the console.
- A memory card call whose work fails on the host (out of memory) now answers the game with an I/O error instead of a
  0 the game took for success, and the IOP's host thread goes on serving calls instead of the program ending.
- A system that briefly refuses a thread no longer ends the program from inside: the sound mixer's start is tried again
  (and still refused, the run stops saying why, its saves waited for), a shot is written on the thread that took it,
  and the trace is written at the run's end.
- Quitting just after a save no longer loses it: the end (and a fatal stop) waits for the memory card's write to finish
  (up to 10 s, 2 s on a fatal stop) instead of cutting it off, which left the card with the save before it.
- The GS raises its interrupt when the game unmasks a flag that is already set (IMR), as the console does; it was lost.
- Opening a sound stream or file no longer waits for another stream's whole disc read (up to 0.6 s on a cold disc)
  while holding the sound lock, and the IOP's file lookups wait at most 128 KiB of another read.
- If the system refuses the IOP's host thread, disc reads and saves are done inside the calls instead of the program
  ending.

- Settings and captures: the settings saved by F3 and by closing the menu, and F9's capture for a report, are written
  on a thread of their own. They were written, with a sync to the disk, on the thread that presents the picture, which
  stopped while the disk worked. The newest settings are the ones written; a failure is still said in the menu and the
  log; quitting, a restart for a restore and a fatal stop wait for what is being written.

- The vertical blanks keep time while the picture is drawn: the clock that raises them no longer composes or presents
  the picture, or waits for the GS, at each blank (Tokyo Bus Guide's first second had blanks 18 to 164 ms late), and
  on Windows its waits end on a fine timer, not up to 2 ms late.
- Development: headless runs' silent sound card sleeps precisely and at the window's sound priority, so its late
  wakes and gaps measure the game, not the machine's load.
- Tokyo Bus Guide no longer stops for its sound bank at the title (41 ms on a disc image read for the first time, four
  frames late): the bank is read beside the game, as its other disc reads now are.
- On Windows the game's clock keeps time from the start: until something else happened to change the system's timer,
  every wait woke up to 16 ms late, so the first frames came 17 to 31 ms late and the sound could run short.
- Both games no longer stall while the disc or the memory card is slow (a disc image read for the first time, a save
  on a busy drive): Tokyo Bus Guide 2's streamed reads held the whole game up to a quarter of a second at a time, and
  its memory card checks and saves up to a tenth. The disc and the card are now read and written beside the game, and
  the game gets each answer when it is ready, as the console's IOP gives it.
- The graphics device is made with shaderDemoteToHelperInvocation on where the GPU reports it. The picture's shaders build `discard` as a demote, and without the feature their modules broke the Vulkan rules (VUID-VkShaderModuleCreateInfo-pCode-08740, ten times in gs_vk_test under the validation layer, now none).
- With a render scale above 1, the image a texture upload is widened through was made without a usage its view needs, which the Vulkan rules forbid (the validation layers stopped on it); it is made valid.
- Sound: Tokyo Bus Guide 2's music keeps the volume the game gives it. The game turns its music down under the
  driving sounds, and that setting was lost as soon as a song set its own channel volumes, which nearly all do, so the
  music played about 10 dB too loud and clipped. The game's music volume now scales the songs' own volumes, as the
  console's MIDI module does (frames at the limit in the same drive: 959 before, 27 now).
- Sound: Tokyo Bus Guide 2's sequenced music plays. It was silent from the first version, because its sound entries'
  effect-velocity byte was taken as a volume for music too. The music's volume now sets the channels' volumes, as the
  console's sound modules do. The sound effects follow the fader the game assigns them, not their port's, so the
  game's turn-down of the effects is applied. A fade-out now ends its sound even when a volume command follows it.
- Sound: Tokyo Bus Guide 2's sound effects turned down by the game (the bus's engine and running sounds) follow the
  synthesizer's velocity curve before its level limit, as on the console, so loud passages clip far less (frames at
  the limit in the same drive: 1311 before, 333 now). Its streamed voices and announcements follow LIBPCM's own
  volume law (a fade or a lowered volume is steeper; a negative pan inverts the phase), and its mono/stereo switch is
  no longer the wrong way round.
- Sound: the SPU2 mixes as the hardware does: each core's voice sum is held to 16 bits before the other inputs are
  added, the mixer register's bits route voices, streamed input and the other core's output as they should (they
  were swapped), and core 0's output no longer goes through core 1's reverb a second time.
- Sound: Tokyo Bus Guide 2's music and sound effects play at the level the game sets for its synthesizer (1.28 times
  what they had), a music note no longer takes the voice of a sound effect still playing, and the sound effects keep
  to their share of the voices (36), leaving the music at least eight.
- Widescreen with the HUD at the edges: Tokyo Bus Guide 2's distance to the next stop was torn in two (the last digit
  and "m" left by the speedometer); a line of text moves as one piece.
- Development: `TOKYOBUS_SHOT_RAM` runs could stop with "requested pictures were not captured": the pictures are
  written off the renderer's thread, as the memory dumps are.
- Sound: Tokyo Bus Guide 2's music follows its sound driver's own note law: soft notes of most instruments were too
  quiet (velocity was squared for every instrument, where most take it as it is), channels the music never sets
  played at 100 of 127 instead of full, a pan change moved only the notes after it, bends went two semitones each way
  whatever the instrument's range, fine tunings were read as cents, and the instruments that cut their own earlier
  note (a group) let it ring on. When every voice is busy a released note is taken before a held one, and the new note
  waits for the taken voice to fall quiet instead of starting over it.
- Sound: Tokyo Bus Guide 2's music and sound effects had only four of the sound chip's voices between them, so notes
  cut each other off mid-sound (the menu music stopping dead when a sound played, a sound stopped by the music's next
  chord) and the music took the voices of the spoken streams; they have the voices the game gives them now.
- Sound: Tokyo Bus Guide 2 sent every note to the reverb; each note now has the dry and reverb sends (and the sound
  chip's half) its instrument asks for, so the instruments made dry are dry again. The game's reverb is the hall it
  asks for (it played as another room), at the game's very low depth, and changes as the console fades it.
- A crash message could be written twice when two threads stopped at the same moment.
- Sound: Tokyo Bus Guide's guide voices and jingles ended with a short click (a 0.6 ms pulse before a load).
- Widescreen: Tokyo Bus Guide's pause dimmed only part of a wide picture (the middle 4:3 with the HUD in the middle;
  a wedge over the upper left and a band in the middle with it at the edges), leaving the rest of the street bright;
  it dims the whole picture now, as at 4:3. Strips and fans of 2D are
  placed as a whole, not by their first triangle.
- Widescreen with the HUD at the edges: Tokyo Bus Guide 2's bus select put its mascots, the bus icon, the start sign
  and the ends of the name label at the sides of the picture, away from the menu; they stay with it in the middle.
- Widescreen with the HUD at the edges: only the driving HUD moves to the sides now. The title screens, menus, course
  card, passengers' talk and the pause menu were torn into strips with black between them (at 21:9, Tokyo Bus Guide
  2's pause menu showed its labels cut in two); they stay whole in the middle, and the custom HUD placement's insets
  no longer move them either.
- Development: `TOKYOBUS_SHOT_RAM` no longer holds the renderer while it writes each 32 MiB dump, which made the game
  drop frames and a scripted run reach other screens than without it.
- Tokyo Bus Guide in widescreen: the boarding view's panels stay in their frames. The left panel had a black strip
  and the inside view spilled past its frame; each panel's view is now drawn as at 4:3 and placed with its frame.
- Widescreen: 2D the games slide in from beyond the screen's edge no longer shows in the side bars.
- VU translation: an `fsset` while an FMAC op's flags are still on their way no longer loses that op's sticky bits;
  a status or clip read after an `fsset`/`fcset` sees it even with an older flag write still on its way; and a
  status read sees the divider's I/D bits as soon as Q lands. Neither game's programs change.
- Tokyo Bus Guide: polygons crossing the screen's edges and the near plane are clipped again. VU1's clipper reads each
  new corner's clip code back with `fcset 0; fcget` three cycles after the clip test, so the test's result lands after
  the clear; the translation applied the clear last and read 0, and nothing was ever clipped. The street, the bus stop
  and the cab drew as streaked slabs across the screen (the "camera looking up" at a dark canopy), the boarding view
  had a band across it, and the menus left lines and polygons in the widescreen side bars.
- Widescreen (Tokyo Bus Guide): the frame's first sprite (the backdrop and the depth clear), whose right edge the game
  gives as 639, was narrowed to the middle like the HUD, so the street drew only there and the sides kept an earlier
  picture (the cab's doors beside the bus stop).
- Wheel (Tokyo Bus Guide 2, as its Driving Force): the steering and pedals did nothing until the game's own options
  were switched to "GT Force", as its default "Analog" controls read only the DualShock. They now reach the DualShock
  too, and the wheel's two extra buttons (the paddles) shift to forward and reverse gear whichever controls are chosen.
- Controls (Tokyo Bus Guide 2): the accelerator and brake are the triggers (R1 and L1 to the game, its "Analog" key
  configuration's pedals) by default, with their pull, so the bus can move off gently; the bumpers give R2 and L2.
- Wheel as a DualShock 2: the pedals press R2 and L2 (tbg1's accelerator and brake) or, for tbg2, R1 and L1, instead
  of Circle and Cross, which neither game reads as pedals (the bus never moved). A settings file still holding the old
  Circle and Cross default moves to the game's pedals.
- Widescreen (Tokyo Bus Guide): the HUD and menus drawn through VU1 are placed as 2D by what the game drew them with,
  not by whatever VU1 had moved on to when the GS got to them (HUD pieces could be widened, or the street narrowed).
- Tokyo Bus Guide 2: a sound stream played again after it ended plays from its start (it was silent); a voice given a
  new volume fade drops its old one (both moved the volume by turns); a note sounds only the sample sets whose velocity
  range covers it.
- EE: memory reached through the uncached accelerated mirror (0x30000000) is RDRAM, for the game and for the IOP's
  transfers (it went to the hardware registers or was refused). Macro-mode VU madd/msub set the underflow flag as
  micro mode does.
- The screen goes black when the game switches its display off (loading screens) instead of keeping the last picture.
- GPU renderer: glow and light effects drawn from textures are full brightness (they were half as bright); lines are
  drawn pixel-exact and keep their thickness at 2x-4x; overlapping alpha-tested sprites draw in the right order.
- The "Graphics device" choice (`[display] gpu`) is used; the game always took the best device.
- Ticking Original on the Picture page also draws as far as the console did; unticking it brings your draw distance
  back.
- Steering wheels: a steering range larger than the wheel's rotation (a 270-degree wheel left at 540) reaches the bus's
  full lock at the wheel's stops; it reached half. Lowering the rotation on the Wheel page lowers the range with it.
- Wheel page: bindings name their device after a restart (or say it isn't connected); combined pedals show the brake
  side's dead zones; the pedal dead-zone sliders stop at 45%, the most that is applied; Tokyo Bus Guide 2's paddle
  buttons are hidden when the wheel plays as the controller. Closing the menu while the page waited for "Find it" or
  "Bind" no longer takes what you turn or press while driving as the binding.
- Byte and halfword writes to the interrupt, DMA-status, timer-mode and GS CSR registers no longer clear or toggle the
  register's other flags; a thread woken by an interrupt while another thread spins runs at once, as on the console.
- A crash on the VIF1 or GS thread, or in a small function on Windows, is reported with the game's call chain instead
  of ending silently or naming one frame.
- Memory card saves survive a power cut right after saving (macOS too, where the drive's cache held them back), and the
  saves' history copies are flushed as well. A save folder opened in Finder or Explorer no longer shows the game their
  extra files (`.DS_Store`, `Thumbs.db`, ...), and the game can delete that save again. A format cut short by closing
  the game is undone at the next start instead of leaving the card looking empty.
- Disc images whose files have no ";1" version open. `.cue` sheets whose lines end in a lone carriage return, or that
  use `PREGAP`, `POSTGAP`, `SONGWRITER` or `CDTEXTFILE`, are read instead of refused; a sheet whose `.bin` is missing
  says so, instead of saying the file isn't a PlayStation 2 disc image. `qilin extract` from a `.cue` no longer empties
  the disc image when `--out` names the sheet's track file.
- Reverb sounds cleaner: it is resampled through a 39-tap low-pass filter instead of averaging samples. The highest
  voice pitches are exact (the step's top is 0x4000).
- Tokyo Bus Guide 2: sounds and streamed music played on a sound port follow that port's own volume fades; a sound bank
  that can't be read from the disc is reported to the game instead of stopping the program.
- Android: a saved troubleshooting log no longer ends with part of an older log it replaced; a device without a file
  picker says so instead of closing the app; changing the language or font size no longer restarts a game being played;
  copy progress shows how much of the whole is done.
- Windows: `Play Tokyo Bus Guide.bat` and `Update Tokyo Bus Guide.bat` no longer stop at every start when a
  remembered-disc file was left empty; they ask for the disc again.
- Release notes list every download whichever workflow makes the release, and no longer say `.bin`/`.cue` images can't
  be used. Only `v<number>` tags start release builds.
- Development: `TOKYOBUS_TRACE=<first>-<last>` writes `trace.bin`; it did nothing before.

## [0.2.4] - 2026-12-22

- Expand PS2 disc compatibility and graphics settings.
- Verify raw disc and IOP fixtures with Windows builds.
- Redact local profile paths in crash reports and GPU captures.

## [0.2.3] - 2026-12-18

### Changed

- Android: the app checks there is room before copying a disc, says when a copy stopped early or the device's storage
  is full (never an empty message), keeps the screen on while it copies or builds, and after adding a disc says which
  game it is.

- Re-running `qilin lift` or `qilin vu` leaves unchanged files alone, so the game's rebuild after an update compiles
  only what changed. Opening Tokyo Bus Guide's disc (3,736 files) takes 2-3 ms instead of 24-96 ms (each `qilin` command
  and the disc check opens it).
- Clearer `qilin` messages: a file too small to be a disc image says so; a number option that isn't a number
  (`--per-file abc`, `--per-file -1`) is a usage error naming the option; an output file that can't be written gives the
  reason; `qilin --help` prints the help.

- `tokyobus.ini` refuses `rumble`, `rumble_strength` or `stick_deadzone` set twice, naming the line, as it does every
  other setting. Pressing F1, F3, F9 or F11 while binding a control says the key is kept for the program.

### Fixed

- Controllers: Back+Start, the settings menu's shortcut, no longer reaches the game: the first of the two is held back for 150 ms (a lone press reaches the game that much later, a quick tap is still delivered), and once the menu opens neither is seen by the game until let go, so closing the menu with Start doesn't press Start in the game.
- Android: leaving the app while a game was copying or building, then having it fail, no longer crashes the app;
  opening the app again shows the work still running instead of offering to start it twice, and a game start that
  finishes after you left no longer opens the game.
- Android: "Save troubleshooting log" saves the game's own log (`tokyobus.log`) when it is newer than the build log; it
  looked for a file the game never writes, so it only ever saved the build log.
- Android: a game reopened from Recents after an update or a disc change asks for a new build instead of starting an
  outdated one (or failing with a library loader's message).
- Android: a game whose saved disc selection was damaged can take a new disc again.
- Windows: a disc that isn't the right version shows the build script's explanation and the `-Unchecked` hint, instead
  of stopping on a developer message from `qilin identify` (Windows PowerShell 5.1 stopped at any line on standard
  error); `-Unchecked` works on other versions again.
- Windows: `Update Tokyo Bus Guide.bat` finds Git where Git for Windows or Visual Studio put it, and says what to do in a
  project folder downloaded as a ZIP, instead of "'git' is not recognized" or "not a git repository".
- Windows: a game that stops with an error after `Play Tokyo Bus Guide.bat` or `Update Tokyo Bus Guide.bat` built it is
  reported as the game's error, no longer as "The build stopped".
- Tokyo Bus Guide 2: a possible crash when the game started its sound drivers while sound was already playing (their
  timers were added to the mixer's list without its lock).
- Tokyo Bus Guide 2: streamed music could start with a short silence when the disc was slow, a paused stream could
  click and hold a constant tone, and a stereo stream could drift a block out of sync between left and right after
  the disc fell behind.
- A possible crash when quitting while sound was still being read from the disc (the reading thread now finishes
  before the sound drivers go).
- Reverb tails are cleaner: the reverb's in-between samples averaged in the last in-between sample instead of the
  last two computed ones.
- Tokyo Bus Guide: a voice clip with no sound data reports an error to the game instead of leaving it waiting for
  ever; very high sample rates no longer wrap to a slow pitch.
- Headless runs (the scripted checks) no longer stall their sound after about four days.
- `qilin extract` no longer empties the disc image when `--out` names the image itself.
- Re-running `qilin lift` into a folder that held an earlier lift (another `--per-file`, or the other game) no longer
  leaves old `ee_NNN.cpp` files behind, which broke the game's link with functions defined twice.
- A disk that fills up while `qilin lift` or `qilin vu` writes no longer leaves a cut-short source file and reports
  success: each file is written whole or not at all, and the error says why.
- The disc check's JSON answer stays valid when a disc's file names aren't UTF-8 (the launcher could not read it).
- A damaged ELF whose section-name table is an empty section no longer crashes `qilin`, and a segment ending at 4 GiB
  is refused instead of being skipped silently. Interleaved or nameless ISO 9660 records, and a folder holding two
  files whose names differ only in case, are refused with a message instead of giving wrong bytes.
- Keys whose names are a comma or `#` (the comma key, the `#` key on UK keyboards, the keypad's comma and `#`) bound in
  the settings menu stay bound at the next start, instead of the controls going back to their defaults (`tokyobus.ini`
  now spells them `key:Comma`, `key:Hash`, `key:Keypad Comma`, `key:Keypad Hash`).
- The "frame rate: the display's" setting works: on a display at 60 Hz, or a multiple such as 120 Hz, the game is paced
  by the display; on any other display it keeps the console's 59.94 frames a second, and the menu says so. It did
  nothing before.
- Ticking or unticking "Original" on the Picture page also switches Tokyo Bus Guide 2's frame rate, as it shows; while
  Original is ticked the frame-rate choices are shown but can't be changed (a change there was lost).
- Full screen switched with F11 or Alt+Enter is kept for the next start even if the settings menu wasn't opened.
- The wheel's `moza_sdk` path in `tokyobus.ini` keeps its upper and lower case (Linux and macOS paths), and a path with
  a `#` in it reads back.
- Linux and macOS: a crash from the game's code nesting too deeply is reported in the log instead of the game
  vanishing, and a fault during the fault report (or two at once) no longer starts a second report over the first.
- Kernel calls: ReferSemaStatus with no status block no longer writes over guest address 0; CancelWakeupThread on a
  deleted thread returns an error; SetupThread's argument count counts only the arguments that fit, and a stack outside
  memory stops with a message; a polled timer's flags are current when read.
- A save interrupted by a crash, a full disk or closing the window no longer leaves a broken or emptied save: the
  memory card keeps the previous save until the game finishes writing the new one (a pending copy replaces the file
  whole at the game's close or flush; one left by a killed run is dropped at the next start). Opening an existing save
  to rewrite it no longer empties it at once, and sceMcFlush saves the writes so far.
- Saving to a memory card file name the computer can't store (not UTF-8, or a character Windows refuses) no longer
  closes the program: the game is told the file isn't there.
- Steering wheels with the axis inverted (`steering_invert`), or with `force_invert` on wheels whose driver only has a
  constant force: the centring spring no longer pushes the wheel to full lock, and the game's forces go the right way.
- A steering wheel still steers when the computer's force feedback support can't start.
- A damaged RPC request asking for a huge answer stops with a message instead of a failed allocation.
- Glows and other additive effects drawn with a vertex alpha above 0x80 are as bright as on the console in the Vulkan
  renderer; they were capped (dual-source blending clamps its factor to 1).
- Textures set to filter "linear, nearest mipmap" are drawn smoothed, and "nearest, linear mipmap" ones sharp, as the GS
  draws them; they were the wrong way round (both renderers).
- Copies within the GS's memory that go bottom to top or right to left no longer smear where the source and
  destination overlap (TRXPOS's direction bits were swapped).
- Texture packs: a dump folder that can't be created, or a load folder that can't be read, is said once in the log
  instead of each texture failing silently. `TOKYOBUS_VU_RECORD` with a count of 0 is refused (it recorded until the
  disk was full), a failed recording write is reported, and a damaged recording can't ask for billions of entries.
- "Cancel queued restore" on the Play page cancels everything pending: with one restore being applied and another
  queued, it removed only the first, the menu said none was left, and the other still replaced the memory card at the
  next start.
- The wheel's settings page offers the same ranges as `tokyobus.ini` (rotation 90-3600 degrees, steering range from
  30, centre dead zone up to 45): a value from the file outside the old sliders was cut down as soon as they were
  touched.
- The shader build shows glslangValidator's errors when a shader doesn't compile (they were thrown away), and the
  packaging scripts print their usage when arguments are missing.
- The Android APK's build accepts a version part with a leading zero (`0.2.08` was read as octal and failed) and
  refuses a version that isn't MAJOR.MINOR[.PATCH] instead of building with a wrong version code.
- README: the `-ChooseDisc` and `-Unchecked` instructions run `Play Tokyo Bus Guide.bat` (running the script directly
  fails where script running is disabled, Windows' default); the Android steps say to keep the app open while it copies
  or builds and that the copy needs the `.iso`'s size free.
- Sound: a fade (SSD's volume ramp) starts from the voice's current level; it read the level register's raw bits, so
  a voice at half volume fell silent before fading. A key-off and a key-on of the same voice in one sample now
  end with the voice playing (the later key-on cancels the earlier key-off) instead of silenced.
- Sound: a background tune that played to its end without looping plays again when the game asks for it again (it
  stayed silent until a different tune was started).
- Sound: a reverb work area set with its start past its end no longer reads and writes the whole of sound memory; the
  reverb is silent until the game sets a proper area.
- Sound: a voice number of 24-31 in a libsd id (a core has 24 voices) stops the game saying so, instead of changing
  another voice's registers. A VAC bank over 4 MiB stops the game naming the file; a VAG stream over 32 MiB is refused
  with a log line instead of being read whole into memory. An HD bank's table entry pointing past the end of the file
  is caught even when the offset wraps 32 bits.
- Sound: waiting for the sound modules' work while the sound thread is stopping no longer hangs or waits ten seconds
  (the refused request was counted as pending); LIBSND2's load wait no longer gives up after ten seconds on a slow disc.
- Sound: LIBSTM's streams read the disc with the sound lock free, so a slow disc read no longer stalls the mixer
  (crackles and gaps on a spinning drive or a network folder).
- VU1: a GS packet kicked near the end of VU1's memory that wraps to its start is sent whole (its end was lost), and an
  XGKICK copies only the packet (to its end-of-packet tag) instead of all of VU1's memory after it.
- GS: image data sent past the end of a host-to-GS transfer is ignored with one log line, as the GS ignores it,
  instead of stopping the game; a transfer that was never started is still an error.
- Memory card: a file being written shows its new size in the directory listing and the card's free space counts the
  copy being written, so a save no longer reads back the old size or finds more room than there is. Renaming a file to
  the same name in other letter case works (it failed as "file exists" on Windows and macOS).
- Kernel: a thread created with a priority outside 0-127 is refused as the PS2's kernel refuses it, and a thread whose
  stack is too small or outside memory stops the game saying so. The RAM dump at exit (`TOKYOBUS_RAM_AT_EXIT`) is
  written once instead of twice.
- `TOKYOBUS_PROFILE`, `TOKYOBUS_SHOT_EVERY` and `TOKYOBUS_CLOCK` with a value they don't take stop the run naming it,
  instead of running with no profile, shots every 0th picture or the host's clock.
- The wheel page's accelerator and brake lists offer all sixteen pad buttons; with the D-pad or Start chosen in
  `tokyobus.ini` the list showed R2.
- A game asking the pad for its actuator alignment with too short a buffer stops saying so, instead of reading past
  it.
- `qilin vu` removes translations left from an earlier run that the disc no longer has (they were compiled into the
  game for nothing), and `qilin vu --unchecked` reports the error when the disc can't be
  opened instead of carrying on.
- `Play Tokyo Bus Guide.bat` finds an existing build in a folder whose path has `[` or `]` in it (it was read as a
  wildcard and the build was configured again from scratch).
- Android: copying a disc and building a game go on with the app in the background (a notification shows the
  progress), instead of Android being free to end them once you leave the app. README "Android" says so.
- README: the hotkeys (F3, F9 and where its captures go, F11, Alt+Enter) and the wheel's settings page are listed.

## [0.2.2] - 2026-12-18

### Changed

- Android: one APK for both games, `TokyoBusGuide--QilinRecomp-X.Y.Z-android.apk`, instead of one per game, as the
  desktop download is (one build per release instead of two). Choose an `.iso` and the app tells which game it is
  (`qilin identify`, each game's build in turn, as the desktop launcher does, its message shown for any other disc);
  with both discs it holds both games, each with its own build, game key (`tbg1`, `tbg2`) and saves
  (`files/qilin/tokyobus1`, `files/qilin/tokyobus2`). It keeps the Tokyo Bus Guide app's id
  (`io.github.qilin1066.tokyobus1.device`), so it installs over that app and keeps its saves and its disc. The earlier
  Tokyo Bus Guide 2 app (`io.github.qilin1066.tokyobus2.device`) is a separate app and is not replaced: Android keeps
  its saves private to it, so keep it installed for as long as you want them (uninstalling it deletes them); Tokyo Bus
  Guide 2 in the new app starts fresh. README "Android" says so.
- Android: starting a game first ends the last game's process if it is still closing (the game runs in a process of
  its own), so a game's library is never loaded beside the other game's.

## [0.2.1] - 2026-12-17

### Fixed

- The Android APK: its self-test linked the kit's link check without the game key a build writes (kTokyobusGameKey),
  so v0.2.0's APK was never attached. The phone's own build of the game was not affected.

## [0.2.0] - 2026-12-17

### Added

- Another version of either disc can be built unchecked, as Ridge Racer 7 takes other releases:
  `build-tokyobus.ps1 -Unchecked` (or `qilin lift ... --unchecked` and `qilin vu ... --unchecked`). The recompiler
  then uses only what it finds by itself (its control flow, and tbg2's two frame-rate functions found by their shape)
  and stops at the first thing it can't handle with a message naming the disc, its version and its hashes, to report.
  The supported discs are lifted exactly as before (byte-identical output); for them the shape search is checked
  against the known addresses.
- Another version of either disc is told plainly that the game can't play it yet: `qilin identify` (and so the
  launcher) says so with the program's SHA-256 and the project's issues page to report it at (SYSTEM.CNF's and the
  program's SHA-256 also on standard error), where it said only "not the version this port supports". An incomplete
  copy of another version is reported as incomplete first (it was called another version). README "Your disc" has an
  "Other versions" paragraph; the Android app's text no longer asks for a "European CHD" (it is a Japanese .iso).

### Performance

- The first build compiles more files at once on a computer with little memory free: what one compile needs was
  measured on these games' largest lifted files (Clang about 0.3 GB; Visual Studio up to 1.8 GB), and the download
  now counts 600 MB a compile (1200 before) and `Play Tokyo Bus Guide.bat` 1 GB for Clang and 3 GB for Visual Studio
  (3 and 8 before, the PS3 sister project's numbers).

### Fixed

- Tokyo Bus Guide 2's attract demo shows its caption (the title's "press the Start button") instead of a strip of noise, and its
  full-screen fades instead of flat colours: a PACKED ST's Q now becomes the vertex's Q at once, as the game's
  RGBA-then-ST sprites need, instead of only at the next RGBA (they took the last 3D model's Q and sampled their
  texture hundreds of texels apart). Both renderers; `gs_draw_test` draws the caption's packet and checks each pixel.
- Tokyo Bus Guide 2 runs headless (`TOKYOBUS_HEADLESS=1`, the scripted checks' mode): its sound modules' timers run
  in the mixer, which only the window started, so it waited for its sound driver for good before its first picture.
  Headless runs now drive the mixer into a silent 48 kHz device.
- Tests no longer fail only because other builds are loading the computer: tokyobus_sound_test bounds the mixer's blocks by the time that really passed (100 to 275 a second) instead of 40 to 110 in a 400 ms sleep that can last far longer; the sound output test waits for SDL's dummy device to ask for samples (up to 30 s after the old minimum) instead of judging after a fixed 300 ms or 0.3-0.6 s of puts; tokyobus_arm64_upgrade_test's limit is 600 s, as 18 Wheeler's (80 s measured under load).
- The player kit's launcher can link the game: `qilin lift` now writes `game_key.cpp` (which game the translation is
  of) beside the lifted code. Without it the kit's link stopped with an undefined `kTokyobusGameKey`.
- The download checks catch that again: their stand-in for the lifted code no longer defines `kTokyobusGameKey` itself
  (which is why every check passed while v0.1.7 couldn't link on players' computers). Each check (the Windows, Linux,
  macOS and iPad kits, CMake's `tokyobus_kit_link_check`) links the `game_key.cpp` `qilin lift` writes, made from the
  one template `qilin lift` and the CMake build also use (`recomp/src/game_key.cpp.in`), so a kit that can't link
  without it fails its check.
- `Play Tokyo Bus Guide.bat` and `Analyse game.bat` find a disc image or project folder whose name has `[ ]` in it
  (such as `Tokyo Bus Guide [SLPM-65032].iso`): it was taken for a wildcard, so the disc was forgotten and the game
  rebuilt or the disc asked for again on every start.
- Closing the window while the settings menu is open keeps the changes made in it (they were lost unless the menu was
  closed first).
- RecompLauncher: a player with only one of the two discs can build and play it. The launcher refused to start when
  the other game's disc was left unset.
- Binding a control in the settings menu while the left stick is pushed binds the button pressed, not a D-pad
  direction.
- The launcher's crash reports include the newest F9 capture (the game's captures were never picked up, their names
  carrying more after the time).
- The launcher no longer loses a step's result when a build it queued fails at once (its notice, such as "Looking for
  discs...", stayed on screen).
- Linux and macOS launcher: a dropped download is no longer reported as GitHub limiting requests because "403" or
  "429" appeared somewhere in the error text.
- macOS launcher: the Xcode, App Store and help buttons no longer leave a stopped process behind for each click.
- RecompLauncher: a .cue sheet naming its tracks in a text that isn't UTF-8 (saved by an older tool in the system's
  code page) is refused with a message saying to save it as UTF-8; the launcher used to close without a word.
- The launcher: a build that fails because the drive filled up says so, naming the drive and its free space (it said only "failed (exit code 1)", with "No space left on device" in build.log), and its text wraps only between words (a file type such as `.wbfs` was split as "(." and "wbfs").
- Windows: the data folder's `.lock` file is no longer left behind after the game closes. It is deleted when it is let go, by the game or by Windows however the game ends, as in Billy Hatcher; a player took the one left there for a sign the game hadn't closed properly.

### Changed

- Tokyo Bus Guide 2's settings menu shows the aspect ratio and HUD placement greyed out, saying the game stays 4:3:
  widescreen isn't supported for it yet, and choosing a wider shape did nothing.
- The settings menu's texture packs are shown greyed out, saying they aren't available yet: the GS renderer doesn't
  use them, so turning them on, Reload and "Save the textures drawn" did nothing.
- The READMEs no longer say Tokyo Bus Guide 2 runs slowly (it drives its courses at its own 30 frames a second), or
  that another version of a disc is taken unchecked (it is refused).

- README: a "Your disc" section says which releases work (Tokyo Bus Guide `SLPM-65032` 1.04 and Tokyo Bus Guide 2
  `SLPM-65982` 1.02, Japan), which files the download reads (an `.iso`, nothing else needed), how to make one from
  your own disc and how to check it (the program's SHA-256 and `qilin identify`'s answer); it replaces "What you
  need".
- `qilin identify` on another PlayStation 2 game, or another version of either disc, now names the disc's video mode
  (NTSC or PAL) and the kind of file chosen (".iso image" or a folder) beside its disc number and version.
- The Windows download's README gives each game's settings folder whole on one line (`%LOCALAPPDATA%\qilin\tokyobus1`
  or `tokyobus2`), instead of a path broken across two.
- Android: every release now has two APKs, `-tokyobus1-android.apk` and `-tokyobus2-android.apk`, each building its
  game on the phone or tablet from your own disc's `.iso`, with no PC needed. They're signed with the same key every
  release, so updates install over them; an earlier preview APK must be uninstalled first. CI builds the APKs and runs
  the on-device toolchain in an Android emulator before each release.

### Fixed

- Android: the game is linked without OpenGL ES (it draws with Vulkan), which the phone's build was missing, and the
  picture is no longer shown sideways and stretched in landscape (Android's compositor now turns it). The app's
  instructions ask for the Japanese disc's `.iso`, not a European CHD, and a garbled character in its status text is
  fixed.
- Android: the on-device build now also translates the VU microprograms (`qilin vu`, as the desktop launcher does) and
  says which game the translation is of, both of which the phone's link of the game lacked.

## [0.1.7] - 2026-12-16

### Fixed

- The settings menu now takes controller and keyboard input every time it is opened, not only the first time.
- The game's clock follows the console's time zone setting, and memory card saves are dated by the console's clock,
  where both used the computer's local time.
- The `lgdev` device's messages no longer read and write past the game's buffers.
- On Windows, a user folder or disc path with characters outside the system code page no longer crashes the start-up
  log or turns a disc or sound error message into a crash.
- The players' download READMEs and `Play Tokyo Bus Guide.bat` no longer say the games don't run, and a garbled
  character in the README is fixed.

### Changed

- The build's version and platform are now the first line of every log and crash report.
- Sound: the SPU2's noise has one generator per core, stepped by that core's own noise clock, and SQ tempo changes read
  their three bytes in order.
- Files on the disc are found about 4 times faster.
- A wrong disc or wrong version names the game, its version and which program to run.
- Problems are reported instead of passing silently: unknown keys in `tokyobus.ini` are shown on screen, memory card
  failures are logged with the file and the reason, and a `tokyobus.log` that can't be written is reported.

## [0.1.6] - 2026-12-15

- Include the runtime and player-kit fixes integrated on main since the last release candidate.

### Fixed

- tbg2 (1.02, on a complete disc): its sound formats read from the disc's 33 banks and its modules. The HD Head chunk's fields were 4 bytes off (the boot stopped at "HD bank: no Smpl chunk at 0x50"); SQ sequences follow MODMIDI (one-byte note-offs, no delta after a data byte with bit 7 set, the Midi chunk's offset, the NRPN loops); LIBSTM's per-stream status records, read answers and scatter reads follow the module (the game spun waiting for its reads). A bank whose HD and BD sizes disagree stops the game.
- The GS takes A+D writes of zero to 0x0F and 0x7F (the SDK's NOP padding) instead of stopping.
- `qilin`'s options are checked (as the Dreamcast ports' tools check theirs): an unknown option, one given twice, a
  missing value, a value given to a flag or a word too many stops with the command's usage and exit code 2, instead of
  being dropped without a word. A flag never takes the next word: `qilin info --any <disc>` read the disc as `--any`'s
  value.
- The picture shown again under the F1 menu keeps its SMAA and FSR 1 results instead of computing them again at every
  refresh (`present_image` is given the picture's number, as the Dreamcast ports give theirs).

### Changed

- **Steadier under a busy computer**: on Windows the game runs at above-normal priority (`QILIN_PRIORITY=normal` keeps
  it normal), as the Dreamcast ports do, so other programs keeping every core busy (a build, say) no longer take the
  processor from the game's threads; the texture packs' reader goes to the lowest level within it, which is other
  programs' normal. tbg2's Tbg2Drive run in the window beside 16 busy processes (on 16 hardware threads): 1% low
  24.6 to 30.9 fps presented, the worst frame 59.5 to 51.4 ms (means over 20 s windows), the run 111.4 to 106.5 s.
- **The window shows a new picture as soon as the GS's thread composes it**, woken by it, instead of finding it after
  a 1 ms sleep (often 2 on Windows). Tbg2Drive in the window, two runs each: 1% low 36.7-38.7 to 41.1-42.6 fps
  presented (the lowest 20 s window 25.1-33.1 to 35.7-37.2), 59.83 to 59.90 fps.
- **Smoother edges at a higher render resolution** (shared `host/shaders/plain.frag`, from Toy Commander): where the picture is drawn larger than the window shows it (`render_resolution` above the window's), each window pixel is now the average of the frame's pixels under it, in linear light, instead of one bilinear tap that skipped most of them. `qilin_vktest` checks a 4x picture of one-pixel stripes comes out as their average.
- SMAA runs at its ULTRA preset (was HIGH): fainter edges found, and long and diagonal edges followed further.
- tbg2 runs its street view at 24-26 game frames a second instead of 7.3 (the boarding view 21-23 instead of 8.3,
  the menus 53-58 instead of 28-57; docs/machine.md):
  - `qilin vu` computes the MAC and status flags only where a flag instruction (or the program's end, if any program
    reads them) can see them (tbg2: nowhere; tbg1: three FMAND).
  - The VU ops add, sub, mul, madd and msub take a 4-wide path (SSE2; portable C++ elsewhere) bit-identical to the
    exact float model, falling back to it outside its domain (`vu_fast.hpp`); madd keeps its product in a register;
    `put`/`bc`/`splat` move whole registers.
  - VIF1 chains run on their own thread alongside the EE, which waits only when it touches what the chain does
    (`TOKYOBUS_VIF1_SYNC=1`: as before); the GS takes the GIF's packets on its own thread, in order
    (`TOKYOBUS_GS_SYNC=1`: as before).
  - T8/T4 texture uploads covering whole rows of blocks write each memory word once.
  - The generated VU programs are compiled without stack-protector checks.
- tbg2's street and boarding views run at the game's own 30 frames a second (from 24-26 and 21-23; docs/machine.md):
  the translated VU programs keep their registers (VF, VI, ACC, Q, P, I, R, the flags, the cycle count) in locals of
  the program's function, loaded at its start and written back at its end, at XGKICK, at a patched branch's look-up
  and at a stop, so the compiler keeps them in host registers; the VU ops take and return registers by value, ftoi,
  itof, clip, max/mini and the flags are done on whole SSE2 registers, and the exact float model is out of line. The
  VIF's UNPACK copies vectors straight to data memory when no mask or row mode applies. Bit-identical: the difftest,
  and replays of recorded tbg1/tbg2 VU1 runs.
- `tools/check/run_smoke.ps1 -Environment 'NAME=value;...'`: development switches (TOKYOBUS_FPS, TOKYOBUS_PROFILE,
  TOKYOBUS_VU_RECORD) passed to the game.
- The VU float core's add, sub, mul and pack (`vu_float.hpp`) are forced inline in the translated VU programs (not in the lifted EE code: MSVC failed on the EE tests' program with that), and the VU's upper ops compute only the components their mask writes: tbg2's street view 13% faster (still about 7 game frames a second; docs/machine.md).
- `TOKYOBUS_FPS` also logs the VIF1 chains started (tbg2's frames: it never changes DISPFB).
- `tools/check/run_smoke.ps1`: modes `Tbg2Title` and `Tbg2Drive`.
- `host/` is now one copy shared with the Dreamcast ports (Toy Commander, 18 Wheeler, Metropolis Street Racer), merged
  with theirs: Toy Commander's checkout is its master and `tools/shared/sync.py` copies it here (`docs/shared-code.md`;
  the test `shared_files_check` fails on a copy changed here). It is built by `host/host.cmake`
  (`qilin_host_library(tokyobus "Tokyo Bus Guide")`: the library is `qilin_host_tokyobus`, its host tests come from
  there too). SMAA's and FSR 1's files are fetched into the build's `third_party/` instead of `_deps/qilin_post`
  (`host/shaders/post/third_party.txt` and `host/src/post_shaders.inc` are gone: the passes' SPIR-V is
  `host/src/smaa/smaa_spirv.inc` and `host/src/fsr/fsr_spirv.inc`, from `tools/smaa_spirv.sh` and `tools/fsr_spirv.sh`);
  the player kit takes their licences from there. From the merge: with vsync and low latency the swapchain keeps the
  fewest images, waits for a picture are bounded by the refresh's budget and a dropped picture is reported; a pad's
  rumble is held 300 ms at a time; the sound output says when its device isn't there or its stream failed, and tries
  again every second; the data folder is `TOKYOBUS_SAVE_DIR`, then `QILIN_SAVE_DIR`, then on Windows a kit's
  `data_folder`, then `qilin/tokyobus1` or `qilin/tokyobus2` as before. The input log's switch is `QILIN_INPUT_LOG`
  (was `TOKYOBUS_INPUT_LOG`). Steering wheels are left to the game's own wheel code, not opened as pads; the F1 menu
  over a paused game shows the game's last picture again (it would have been black).

### Added

- `[performance] game_frame_rate = original | 60` (the Performance page's "Game's frame rate"): Tokyo Bus Guide 2
  drives at 60 too, by its own frame-rate setting (`SetFrameRate` 0x194fe0 and the float its timing multiplies by,
  0x1eaab8): the port gives the game one vertical blank a picture where it asks for two, and each frame the blanks the
  last one took, so a PC that can't keep 60 still runs the game at its own speed (on the street, VU1-bound here:
  30-31 game frames a second with the in-game clock on time; `original` made 23-30 in different runs, and at 23 its
  clock ran 26% slow). Applies at once. Tokyo Bus Guide keeps its own rate: it steps everything a fixed amount a picture (docs/machine.md, "Frame
  rate").
- Functions the port runs in place of the game's: `GameInfo::port_entries` per build, lifted with the patched entries'
  redirect check (`kEePortEntries` in `ee_functions.cpp`), `Machine::replace` and `Machine::call_game`. The games
  must be lifted again with this `qilin`.
- `qilin_vu_fast_test`: the VU fast path against the exact model over edge values and millions of random pairs.
  `qilin_vu_difftest` also runs programs whose flags are dead at the end. `gs_draw_test` covers block-aligned uploads.
- `TOKYOBUS_VU_RECORD` / `TOKYOBUS_VU_REPLAY` (development aids): record VU1 runs from a game session, replay them with
  another build's translations and compare bit for bit.

## [0.1.2] - 2026-12-14

- Fix Windows launchers reporting a complete player kit as incomplete
- Fix a compiler error in the desktop launcher build
- Handle long Windows launcher input and tool paths
- Fix Windows launcher reopening player kit files
- Publish display state only after a successful present
- Recover playback across audio device and queue changes
- Journal Tokyo Bus Guide memory card folder swaps
- Protect Tokyo Bus Guide memory cards during snapshot and restore staging
- Keep the active Android game intact until its replacement is ready
- Recover Android on-device builds and serialize game imports
- Complete requested captures and report missing output at shutdown
- Report accepted window presents in playback diagnostics
- Preserve pending F9 reports on exit and track accepted presents
- Finish F9 reports with the readable frames collected
- Keep settings navigation in focus and consume picture preview presses
- Route Escape to active settings widgets and reset menu state between visits
- Track settings shortcuts in event order and honor binding deadlines
- Keep settings menus usable after resizing, reopening and controller changes
- Fix Vulkan settings menu initialization and format recovery
- Select a compute-capable Vulkan queue from complete device lists
- Fix swapchain capture policy and reject oversized headless resizes
- Honor screenshot cancellation and complete requests on window close
- Use FSR only for supported viewport upscaling
- Synchronize frame readback and skip targets without rendered pixels
- Match texture packs by dimensions and hash

## [0.1.1] - 2026-12-14

### Fixed

- Fixed Windows launchers reporting a complete player kit as incomplete when opening the icon object or another file with an extended-length path.

## [0.1.0] - unreleased

The project's start: a static recompilation of Tokyo Bus Guide (SLPM-65032) and Tokyo Bus Guide 2 (SLPM-65982), Japanese PlayStation 2 discs, seeded from RidgeRacer7--QilinRecomp (PS3). Neither game runs yet.

### Added

- The scaffold: CMake fragments per part (`cmake/parts/`), C++23, warnings as errors (`QILIN_WERROR`) on MSVC 2022, GCC 14 and Clang 19; SDL3, the Vulkan headers, volk, Dear ImGui and FreeType fetched and pinned.
- The host layer (`host/`, the sister projects' with this project's names): window, Vulkan 1.3 presentation, post-processing (SMAA, FSR 1), audio output, controllers, per-user folder `qilin/<game>` (`TOKYOBUS_SAVE_DIR`, or the launcher's `QILIN_SAVE_DIR`), the single-instance lock. `Display::rumble(low, high)` for the DualShock 2's two motors.
- Settings (`tokyobus.ini`): the picture (render resolution 1x to 4x, aspect ratio 4:3 to 32:9 and Auto, the HUD on a wider picture, anisotropy, texture packs, SMAA, FSR), frame rate and presentation, controls (the DualShock 2's sixteen buttons, two sticks and twelve pressure-sensitive buttons; bindings, rumble and its strength, stick dead zone), sound and the console's time zone. `RenderSettings`, the renderer's view of them.
- The F1 settings menu (Dear ImGui), independent of the renderer (`Menu::Hooks`), with its pause (the vertical blank and the sound held).
- Texture packs keyed by the GS texture's contents, format and palette; the fault reporter and crash dumps; the call trace (`TOKYOBUS_TRACE`) and host profiler (`TOKYOBUS_PROFILE`).
- `Play Tokyo Bus Guide.bat`, `Update Tokyo Bus Guide.bat` and `Analyse game.bat` (`tools/build-tokyobus.ps1`, `tools/analyse-game.ps1`): build from the player's `.iso`, either game, with `qilin lift` and `qilin vu`.
- The players' downloads (Windows, Linux x86-64 and ARM64, macOS with the iPad kit): one download for both games, the launcher (Toy Commander's, launcher 18) choosing the game from the disc's `SYSTEM.CNF` and checking the boot ELF's SHA-256.
- CI: MSVC, GCC 14 on x86-64 and ARM64, Clang 19 with AddressSanitizer and UndefinedBehaviorSanitizer, macOS on Apple silicon and Intel, and the EE decoder checked against GNU objdump for MIPS.
