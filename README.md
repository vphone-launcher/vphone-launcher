<h1 align="center"><img src="app/vphone.svg" width="72" alt="" valign="middle">&nbsp; vPhone Launcher</h1>

<p align="center"><picture>
  <source srcset="docs/images/banner-dark.png" media="(prefers-color-scheme: dark)">
  <img src="docs/images/banner-light.png" width="100%" alt="Build iPhone apps on the PC you have, on Linux or Windows. No Mac, no virtual machine. A pelican carries an iPad, an iPhone and an unfolded iPhone Duo in its bill, all running the same app.">
</picture></p>

<p align="center">Run iPhones, the folding iPhone Duo and iPads on Linux and Windows, and develop apps on them.</p>

<p align="center"><picture>
  <source srcset="docs/images/window-dark.webp" media="(prefers-color-scheme: dark)">
  <img src="docs/images/window-light.webp" width="820" alt="The app's window: devices on the left, the chosen one in the middle with a button to turn it on, and its details on the right.">
</picture></p>

It runs Apple's own iOS, from Apple's own download: the home screen, Settings, Safari and the frameworks. Only Apple's kernel is not there. Your computer answers in its place, through this program, so
nothing has to boot in a virtual machine. Graphics go to your graphics card through Vulkan.

- **Run** an Xcode project, a Swift package, an `.app` or an `.ipa`: drop it on the window, or `ios run`.
- **Debug** with Apple's `lldb`: breakpoints, stepping, variables, and crashes with functions and source lines.
- **See** what the app prints, in the window or in your terminal.
- **Try** dark mode, text sizes, accessibility settings, rotation and folding with a switch each.
- **Script** it all: taps, pictures of the screen and settings are commands.

> **State:** young, a beta. It was tried on one PC, see [What was tried](#what-was-tried).

## Install

[View all releases](../../releases)

| Platform | Download | Run |
|----------|----------|-----|
| **Windows x64** | [vPhone-Launcher-x64.7z](../../releases) | Run installer → launch vPhone Launcher |
| **Linux x64** | [vPhone-Launcher-Linux-x64.run](../../releases) | `chmod +x` → run installer |

The Windows installer is not signed yet, so Windows may warn about it.

## Your first device

The window does the rest: it downloads iOS from Apple (11 GB) or takes an `.ipsw` you have, gets it ready, and makes a device. In a terminal:

```sh
ios setup "iPhone 16"          # once for each model and iOS version
ios create "My phone"
ios -d my-phone start
ios run examples/Hello         # builds, installs, opens, and shows what it prints
```

Xcode and Swift projects also need the Swift tools. Ready `.app` and `.ipa` files don't.

## What you need

| | Linux | Windows |
|---|---|---|
| System | Ubuntu 24.04, Debian 13, Fedora 40, or newer | Windows 11 |
| Processor | 64-bit Intel or AMD with AVX2 | the same |
| Graphics | a Vulkan driver | the same |
| Memory | 16 GB should do for one device | 32 GB; 16 GB should do for a slim device |
| Free disk space | 37 GB to set up, 24 GB of it stays in use | 45 GB to set up, 23 GB of it stays in use |

A running device takes 5 to 6 GB of memory on Linux and 8 to 9 GB on Windows. A slim device needs about 40 % less.

## What does not work

It does not replace a real iPhone: try your app on one before you publish it.

- **App Store apps.** They are encrypted for one device. Your own builds run.
- **The sandbox** is not enforced: an app can do here what a real iPhone would refuse. Test permissions on a real one.
- **Some sound.** Videos in Safari, YouTube and an app's own sound are heard, on Windows with a short gap now and then. iOS's short system sounds are not, and there is no microphone.
- **Apple's security chip and DRM**, and what needs them, such as the Weather widget's data or signing in to the App Store.
- **Bluetooth, cellular, and IPv6 inside a device.** On Windows its connections still go over IPv6 where a site has it. The camera and the sensors are stand-ins.
- Some background services of iOS still stop now and then.

Apps by others, as `.ipa` files, that were tried on Windows: VLC (plays videos, with OpenGL), Saber (Flutter) and osu! (.NET, with the Realm database).

## What was tried

<p align="center"><img src="docs/images/devices.png" width="820" alt="An iPad, an iPhone 16 and an unfolded iPhone Duo, side by side."></p>

| Device | System | Linux | Windows |
|---|---|---|---|
| iPhone 16 | iOS 26.6.2 | yes | yes |
| iPhone Duo | iOS 27.1 | yes | yes |
| iPad (A16) | iPadOS 26.6.2 | yes | yes, briefly |

The app offers 63 iPhones and iPads, from the iPhone 11 on, with iOS and iPadOS 26.0 to 27.3. The others are marked "Untested" and may not start.

All of it on one PC: Intel i7-14700K, 64 GB, NVIDIA RTX 4080 SUPER, with Omarchy (Arch) and Windows 11. AMD and Intel graphics and smaller PCs were not tried. On Ubuntu 24.04, Debian 13 and Fedora 40 the
package was installed and the app opened, in containers, without starting a device. On Omarchy the installed package also made a device and ran apps on it. Tell us how it goes on yours.

## vPhone Launcher or vphone-linux?

To write and try apps, use **vPhone Launcher**. To study the iOS kernel, the boot chain, the sandbox or a jailbreak, use vphone-linux: the complete system, with Apple's kernel, in a virtual machine.

## License

MIT; the projects it uses have their own licenses. This program is not made or supported by Apple, and no file of Apple's comes with it: `ios setup` gets them from Apple, for you.
iPhone, iPad, iOS and iPadOS are trademarks of Apple's.
