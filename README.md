# STINGCHARGER

Sting Charger is a 10-channel battery charger and monitor board for a sheet of ten
tags, built around a WCH CH32X035 MCU. A CH446Q crosspoint switch muxes the ten
battery channels to one ADC input, so each cell can be measured, charged and
enabled on its own. RGB LEDs show each channel's state. A USB-C port powers the
board, flashes it and exposes a serial port for host control.

## Repository

| Path | Contents |
|---|---|
| [Hardware/STINGCHARGER_00/](Hardware/STINGCHARGER_00/) | Altium design files, schematic PDF, Gerbers and BOM for revision 00 |
| [firmware/](firmware/) | PlatformIO firmware for the CH32X035: build, flashing and behaviour |
| [firmware/PROTOCOL.md](firmware/PROTOCOL.md) | The line-based host command protocol over USB |
| [firmware/webapp/](firmware/webapp/) | A browser control panel (Web Serial) that also flashes firmware |
| [Datasheets/](Datasheets/) | Datasheets for the cells and the radio chip on the tags |

Firmware releases are built by the GitHub workflow in `.github/workflows/` when a
version tag is pushed.

## License

[MIT](LICENSE)
