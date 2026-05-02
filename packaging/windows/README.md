# Windows compilation

This files gives commands that seem to work in order to compile this application on Windows using MSYS/MINGW64.

The following references have been used:
* https://devinsights.iblogger.org/msys2-environment-differences/
* https://stackoverflow.com/questions/31492799/cross-compile-a-rust-application-from-linux-to-windows

In PowerShell, with MSYS2 already installed:

```
winget install --id Git.Git -e --source winget
# (restart PowerShell)
cd C:\msys64\home\*
git clone https://github.com/awsms/SongRec.git SongRec-main
```

In MSYS2 MINGW64:

```console-session
pacman -Sy mingw-w64-x86_64-rust mingw-w64-x86_64-upx mingw-w64-x86_64-7zip unzip mingw-w64-x86_64-gettext-runtime mingw-w64-x86_64-gcc mingw-w64-x86_64-qt6-base mingw-w64-x86_64-glib2 mingw-w64-x86_64-pkgconf mingw-w64-x86_64-dbus mingw-w64-x86_64-openssl mingw-w64-x86_64-libsoup3

cd /tmp
wget -nc http://www.angusj.com/resourcehacker/resource_hacker.zip
unzip -d /tmp/resource_hacker resource_hacker.zip

cd ~/SongRec-main/
export GETTEXT_SYSTEM=1
cargo build --release --no-default-features -F gui,ffmpeg

wget -nc https://www.gyan.dev/ffmpeg/builds/ffmpeg-release-full.7z -O /tmp/ffmpeg-release-full.7z
7z -y x /tmp/ffmpeg-release-full.7z -o.. -i'r!*ffmpeg.exe'

cd ~/SongRec-main/
QT_APP=/tmp/windows_release
MINGW_LIBRARY=/mingw64
mkdir -p $QT_APP
rm -rf $QT_APP/*
cp -r translations $QT_APP
cp target/release/songrec.exe $QT_APP
cd $QT_APP
cp $MINGW_LIBRARY/bin/*.dll .
mkdir -p share/glib-2.0/schemas
mkdir -p share/locale
mkdir -p share/icons
cp $MINGW_LIBRARY/share/glib-2.0/schemas/* share/glib-2.0/schemas
# cp -r $MINGW_LIBRARY/share/locale/* share/locale
glib-compile-schemas share/glib-2.0/schemas/
cp $MINGW_LIBRARY/bin/gdbus.exe $MINGW_LIBRARY/bin/gspawn*.exe .
mkdir lib libexec
cp ~/ffmpeg-*-full_build/bin/ffmpeg.exe .
upx --force ffmpeg.exe Qt6Core.dll Qt6Gui.dll Qt6Widgets.dll
cp -r $MINGW_LIBRARY/libexec/glib-* libexec
rm -f libLLVM* rustc_driver* std-*.dll
/tmp/resource_hacker/ResourceHacker.exe -open songrec.exe -save songrec.exe -action addoverwrite -res ~/SongRec-main/packaging/windows/songrec.ico -mask ICONGROUP,MAINICON,0 -log CONSOLE

cd $QT_APP
mkdir -p ~/windows_release/
cp -r * ~/windows_release/

# RUST_BACKTRACE=full songrec.exe

# Create a self-extracting and executing 7-Zip based
# archive (see https://stackoverflow.com/questions/27904532/how-do-i-make-a-self-extract-and-running-installer
# + https://github.com/phillipp/SevenZipSharp/blob/master/SevenZip/sfx/Configs.xml)

cd $QT_APP
rm -rf /tmp/songrec-files.7z
7z a -m0=Copy /tmp/songrec-files.7z * # -m0=Copy = Do not compress (for self-extraction performance)
# From http://www.angusj.com/resourcehacker/: use this to add a custom .ICO file to the 7-Zip stub
/tmp/resource_hacker/ResourceHacker.exe -open ~/SongRec-main/packaging/windows/7zxSD_LZMA2_x64.sfx -save /tmp/SongRec-standalone.exe -action delete -mask ,101, -log CONSOLE
/tmp/resource_hacker/ResourceHacker.exe -open /tmp/SongRec-standalone.exe -save /tmp/SongRec-standalone.exe -action addoverwrite -res ~/SongRec-main/packaging/windows/songrec.ico -mask ICONGROUP,MAINICON,0 -log CONSOLE
cd /tmp/
cat << EOF >> SongRec-standalone.exe
;!@Install@!UTF-8!
ExecuteFile="songrec.exe"
GUIMode="2"
;!@InstallEnd@!
EOF
cat /tmp/songrec-files.7z >> /tmp/SongRec-standalone.exe

/tmp/SongRec-standalone.exe

cp /tmp/songrec-files.7z /tmp/SongRec-standalone.exe ~/
```
