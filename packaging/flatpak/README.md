# Flatpak package

This directory contains a script that will build a Flatpak package for `SongRec`. The entry point is `build.sh`.

## Build instructions

Build dependencies:

```
sudo apt install flatpak-builder flatpak build-essential libasound2-dev \
    libpulse-dev qt6-base-dev libsoup-3.0-dev libdbus-1-dev \
    appstream git cargo
```

Then, run:

```
./build.sh
```
