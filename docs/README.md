# 仙劍一 地圖即時戰鬥版(pal-arpg)

把《仙劍奇俠傳》一代的回合制戰鬥,改成**直接在地圖上打**。改自 [SDLPAL](https://github.com/sdlpal/sdlpal)。

- **非官方**的玩家改版,跟大宇資訊、SDLPAL 開發團隊都沒有關係。
- **不含任何遊戲檔**。你要自己有正版,例如 [Steam 版](https://store.steampowered.com/app/1546570/)。
- 免費、開放原始碼,授權是 GPL-3。

> **In English:** An unofficial fork of SDLPAL that turns the turn-based fights of *The Legend of Sword and Fairy* (PAL, 1995) into real-time fights on the map, with smooth motion and optional real-time lights. No game data is included: you need your own copy, e.g. from [Steam](https://store.steampowered.com/app/1546570/). GPL-3. The original SDLPAL README follows below.

## 安裝(Windows)

1. 在 Steam 買《仙劍奇俠傳》並安裝。
2. 打開安裝資料夾:Steam **收藏庫** → 對遊戲按右鍵 → **管理** → **瀏覽本機檔案**。
3. 裡面有一個 `PAL_DOS` 資料夾。把它**整個複製**到別的地方,例如桌面。原本那份不要動。
4. 到 [Releases](../../releases) 下載 `pal-arpg-…-win32.zip`,解壓縮,把裡面的檔案全部放進你複製的那份 `PAL_DOS`。
5. 點兩下 `sdlpal-arpg.exe`,選「新的故事」。

- 執行檔沒有數位簽章,Windows 可能會跳出警告。不放心的話,可以照最下面的方法自己編譯。
- 存檔(`1.rpg`~`5.rpg`)和設定(`sdlpal.cfg`)都在你複製的那份資料夾裡。
- 不想玩了,把那份資料夾刪掉就好。

## 按鍵

| 按鍵 | 做什麼 |
|---|---|
| 方向鍵 | 走路 |
| 空白鍵 / Enter | 附近有敵人時揮劍;平常是對話、調查 |
| D | 戰鬥中換下一招 |
| F | 戰鬥中放招;平常是開法術選單 |
| L | 開關即時光影 |
| G | 自動過關:自己走、自己打、自己看對話。再按 G,或按任何一個操作鍵(方向鍵、空白鍵…),馬上換你接手 |
| E / W / S | 用道具 / 換裝備 / 看狀態 |
| Esc | 選單、存檔(頭目戰和劇情戰打到一半不能開) |
| Alt + Enter | 切換全螢幕 |
| P | 截圖 |

隊友會自己打。招式只有攻擊和補血兩類會出現在 D 的清單裡。

## 每個功能怎麼關

| 功能 | 預設 | 怎麼關 |
|---|---|---|
| 地圖即時戰鬥 | 開 | 環境變數 `PAL_ARPG=0`(全部關掉,變回原本的回合制) |
| 頭目戰、劇情戰也在地圖上打 | 開 | `PAL_ARPG_BOSS=0`(只有這些戰鬥回到原本的戰鬥畫面) |
| 補幀(走路、捲動比較順) | 開 | `PAL_ARPG_SMOOTH=0` |
| 即時光影 | 關 | 遊戲中按 L 切換,會記在 `sdlpal.cfg` 的 `ArpgLight` |
| 自動過關 | 關 | 遊戲中按 G 切換,每次開遊戲都從關開始 |

環境變數的用法:在遊戲資料夾的網址列輸入 `cmd` 按 Enter,再輸入:

```bat
set PAL_ARPG=0
sdlpal-arpg.exe
```

只對這次開的遊戲有效。

## 已知問題

- 林月如比武招親那場,台上會出現兩個林月如,還沒修。
- 難度還沒調過。
- 後面的關卡還沒有真人玩過,只有測試程式跑過。
- 敵人的中毒、定身這類法術,在地圖上會變成普通傷害或普通攻擊。
- 我方的召喚、變身和狀態法術,在地圖上不能用。
- 少數劇情戰還是用原本的戰鬥畫面。
- 自動過關會繞路、會卡住,不保證走得完。它不買賣、不存檔;劇情問「是 / 否」一律選是(住店會花錢);隊伍倒下就停。
- 存檔請多留幾份備份。

## 改了什麼(GPL-3 修改聲明)

這是修改過的版本,不是原本的 SDLPAL。以 SDLPAL 的 [`df63844`](https://github.com/sdlpal/sdlpal/commit/df638445cbc14112a72e9d85ccbc0e43617caf7e)(2026-12-10)為底,由 kirinchen 在 **2026-12-23 到 2026-12-28** 修改:

- 新增 `arpg.c`、`arpg.h`:地圖即時戰鬥、隊友、法術、頭目戰、補幀。
- 新增 `arpg_light.c`:即時光影。
- 新增 `arpg_bot.c`:自動過關(G 鍵),也是測試用的自動遊玩程式。
- 修改 `play.c`、`scene.c`、`script.c`、`fight.c`、`game.c`、`main.c`、`video.c`、`input.c`、`palcfg.c`、`uigame.c`、`text.c`、`global.c` 等檔案,把上面的功能接進去。
- 新增 `release-build/`:編譯 Windows 版的腳本和第三方授權。

每個 commit 都看得到完整差異。程式大部分由 AI(Claude)協助寫成。整份程式以 **GNU GPL 第 3 版**發佈,不提供任何擔保,見 [LICENSE](LICENSE)。《仙劍奇俠傳》的名稱、圖像、音樂與劇情版權屬於原權利人。

## 自己編譯 Windows 版

需要 Docker。用 git clone 下來的話,先抓兩個子模組(下載 `-src.tar.gz` 的不用,裡面已經有了):

```shell
git submodule update --init --depth 1 3rd/SDL 3rd/mingw-std-threads
```

然後在原始碼最上層執行:

```shell
docker build -t pal-arpg-build release-build
mkdir -p out
docker run --rm -u "$(id -u):$(id -g)" -e PAL_VERSION=test -v "$PWD:/src:ro" -v "$PWD/out:/out" pal-arpg-build sh /src/release-build/build.sh
```

做好的檔案是 `out/sdlpal-arpg.exe`。

---

以下是 SDLPAL 原本的 README。

# SDLPAL

[![GitHub CI](https://github.com/sdlpal/sdlpal/actions/workflows/linux.yml/badge.svg)](https://github.com/sdlpal/sdlpal/actions)
[![Download](https://api-prd.cloudsmith.io/badges/version/sdlpal/sdlpal/raw/MinGW32/latest/x/?render=true) ](https://cloudsmith.io/~sdlpal/repos/sdlpal/groups)

**SDLPAL** is an SDL-based cross-platform reimplementation of the classic Chinese RPG *Legend of Sword and Fairy* (also known as *PAL*).

[Try the online demo\!](https://sdlpal.github.io/demo/sdlpal.html)

Check the link above for a web-based demo of SDLPAL. It should work on most modern browsers (e.g., Google Chrome, Mozilla Firefox, Safari), though compatibility issues may exist on some platforms. To play, please prepare a ZIP file containing the original game resource data.

## Gitee Mirror (Gitee 镜像)

If you experience difficulties downloading code from GitHub in mainland China, please use our [Gitee mirror](https://gitee.com/sdlpal/sdlpal) (updated hourly).

-----

## License

SDLPAL was originally created by [Wei Mingzhi](https://github.com/weimzh/). It is now maintained by the SDLPAL development team. Please see [AUTHORS](AUTHORS.md) for the full list of contributors.

```text
Copyright (c) 2009-2011, Wei Mingzhi <whistler_wmz@users.sf.net>.
Copyright (c) 2011-2026, SDLPAL development team.
All rights reserved.
```

SDLPAL is distributed under the terms of the **GNU General Public License, version 3**, as published by the [Free Software Foundation](http://www.fsf.org/). See [LICENSE](LICENSE) for details.

Many concepts in this program are based on documents from the [PAL Research Project](https://github.com/palxex/palresearch), and portions of the code are based on work by Baldur and [louyihua](https://github.com/louyihua).

This program makes extensive use of the following libraries:

  * **SDL** / **SDL\_mixer**
  * **libmad**, **libogg** & **libvorbis**, **libopus** & **opusfile**
  * **FLTK**, **TinySoundFont**
  * OPL player from **Adplug**
  * OPL emulation cores from **DOSBOX**, **MAME**, and **Chocolate Doom** projects
  * Audio resampler from **foo\_input\_adplug**
  * AVI player from **FFmpeg**
  * Image decoder from **stb**

This program does **NOT** include any code or data files from the original game, which are proprietary and copyrighted by **SoftStar Inc.**

We recommend purchasing the original game from [Steam](https://store.steampowered.com/app/1546570/Sword_and_Fairy/) to obtain the required data files.

-----

## FAQ

Please refer to the [Wiki](https://github.com/sdlpal/sdlpal/wiki).

-----

## Building the Game

SDLPAL currently supports the following platforms:

  * **Desktop:** Windows (Desktop & UWP), GNU/Linux, and macOS.
  * **Mobile:** Android, iOS, and Windows Phone/Mobile.
  * **Consoles:** 3DS, Wii, PSP, and others (some may not be actively maintained).

For build environment inspiration, you can review our [CI scripts](https://www.google.com/search?q=.travis.yml).

### General Build Steps

1.  **Clone the repository:**
    ```shell
    $ git clone https://github.com/sdlpal/sdlpal.git
    $ cd sdlpal
    ```
2.  **Update submodules:**
    ```shell
    $ git submodule update --init --recursive
    ```
3.  **Follow platform-specific instructions:**

### Windows

  * **Visual Studio:** - For **Desktop**, open `win32/sdlpal.sln` in Visual Studio 2017 or later.
      - For **UWP**, open `winrt/SDLPal.UWP.sln`.
  * **MinGW:**
      - **Windows CMD:** `cd win32 && make -f Makefile.mingw`
      - **MSYS:** `cd win32 && make`
      - **Linux Cross-compile:** `cd win32 && make HOST=i686-w64-mingw32-` (or `x86_64` for 64-bit).

### GNU/Linux or Unix

Run `cd unix && make`. Ensure SDL 2.0 development files are installed. The executable `sdlpal` will be generated in the current directory. By default, it uses FLTK for the launch GUI; to disable this, define `PAL_NO_LAUNCH_UI` in the `Makefile`.

### macOS

Open `Pal.xcodeproj` with Xcode and build. Ensure the SDL framework is installed in `/Library/Frameworks`.

### iOS

Install dependencies via CocoaPods, then open `ios/SDLPal/SDLPal.xcworkspace` in Xcode.

```shell
$ cd iOS/SDLPAL
$ pod install
```

### Android

Open the `android` directory in **Android Studio** and select `Make Project`.

  * **Note:** `android/app/src/main/java/org/libsdl/app` is a symlink. Ensure your Git client handles symbolic links correctly.
  * **Tip:** On Windows, keep the repository path short (e.g., at the drive root) to avoid path length issues.

-----

## Running the Game

Resource files are not included. You must copy the original game data files into a directory, place the built SDLPAL executable in that same directory, and then run it.

**Important:** On case-sensitive filesystems (like Linux/macOS), ensure all game data filenames are in **lower-case**.

### MIDI Support

MIDI support varies by platform. It is officially supported on **Windows, Android, iOS, and macOS**. GNU/Linux support is preliminary and requires the `timidity` package. Other platforms do not currently support MIDI.

-----

## Configuration

SDLPAL supports various versions of the original game through configuration.

1.  **GUI:** On the first launch, a configuration window will appear. You can access it later via the in-game menu or after a crash. (Currently unavailable on macOS).
2.  **Manual:** Create a `sdlpal.cfg` file in the game directory. Refer to [sdlpal.cfg.example](sdlpal.cfg.example) for the format.

-----

## Contributing & Issues

  * **Issues:** Report bugs via GitHub Issues in English or Chinese.
  * **Contributions:** PRs are welcome\! Code must be licensed under the GPL. To maintain code quality, please include **unit tests** for new features. See the [testing guide](https://github.com/sdlpal/sdlpal/tree/master/tests) for details.
