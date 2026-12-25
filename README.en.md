# PS3 Connect

[Български](README.md) | **English**

A Windows 10/11 (64-bit) program that pairs a PlayStation 3 controller
(DualShock 3 / SIXAXIS) over a USB cable and then lets you use it wirelessly over Bluetooth.

The interface is in Bulgarian and English. The program follows the Windows language;
switch with the button in the bottom right corner.

**[⬇ Download PS3Connect.exe](https://github.com/MurshiIsSniching/ps3-connect/raw/main/PS3Connect.exe)**

## How to use

1. Turn on Bluetooth and run `PS3Connect.exe`.
2. Press **Install**. The program downloads the official installers for
   [BthPS3](https://github.com/nefarius/BthPS3) and [DsHidMini](https://github.com/nefarius/DsHidMini) from GitHub,
   checks their digital signatures and runs them. Restart the computer afterwards. You only do this once.
3. Connect the controller with a USB cable. It usually pairs by itself; if not, press **Pair**.
4. Unplug the cable and press the **PS** button.

Do not add the controller from the Windows Bluetooth menu; pairing does not work there.

The **X** button hides the program as an icon next to the clock. Click the icon to open it;
right-click to disconnect the controller or exit.

## Troubleshooting

- **Not detected by cable:** try another cable; many only charge.
- **Does not connect wirelessly:** restart, pair again by cable and retry. Bluetooth 2.0+EDR or newer is required.
- **DualShock 3 clones:** some cannot be paired with a computer.
- **The game does not see the controller:** choose the Xbox/XInput mode in DsHidMini ControlApp.
- **Back to the PS3:** connect the controller to the console by cable and press PS.

## Building

Run `./build.sh` on Linux or WSL (package `g++-mingw-w64-x86-64`). `test/test.cpp` checks the driver
communication against a mock. The drivers are separate projects by Nefarius and are not included here.
