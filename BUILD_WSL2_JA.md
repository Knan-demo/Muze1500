# Muze1500 ビルド手順（Windows 11 + WSL2 Ubuntu）

RG40XX H版（armhf libretroコア）とPSP版（RetroArch静的リンクEBOOT）を、
手元のWindows 11上のWSL2 Ubuntuでビルドする手順です。
作者がLinux環境で使っている方法と同一です。

所要時間の目安: 初回はWSL2導入＋ツールチェーン取得で1〜2時間程度
（ダウンロード速度次第）。2回目以降はRG40XX版が数秒、PSP版が数分です。
ディスク容量: 合計で約2GB（下記内訳）。

## 0. 前提

- Windows 11、仮想化支援（VT-x/AMD-V）が有効であること
- ソース一式 `mz1500_emu/` を入手していること（GitHubから clone したものでも可）
- 作業はWSL2のLinux側ホーム（`~/`）で行うこと。
  `/mnt/c/...` 上ではファイルI/Oが遅く、改行コードや実行権限の
  トラブルも起きやすいため避けてください。

## 1. WSL2 + Ubuntu の導入

PowerShellを管理者として開いて:

```powershell
wsl --install -d Ubuntu
```

再起動後、Ubuntuが起動しユーザー名／パスワードを設定します。
既にWSL2がある場合は `wsl --list --verbose` でVERSIONが2であることを
確認してください（1の場合は `wsl --set-version Ubuntu 2`）。

## 2. 共通パッケージ

Ubuntu側で:

```bash
sudo apt update
sudo apt install -y build-essential git wget xz-utils zip file
```

ホスト版コアのビルドはこれだけでできます:

```bash
cd ~/mz1500_emu
make                      # コアライブラリ libmz1500.a
cd frontends/libretro
make                      # mz1500_libretro.so（x86_64、PC用）
```
テスト一式は公開ツリーには含まれません。公開ツリーで
`make test`（ルート／`frontends/libretro` とも）を実行すると、
テストが含まれていない旨を表示するだけです。ALL PASS の確認は
テスト一式を含む内部ツリーでのみ行えます。

## 3. RG40XX H版（armhf）

RG40XX H標準RetroArchは32ビットARM（armhf）です。aarch64版は
読み込めないので注意してください。

### 3.1 Arm GNU Toolchain の取得

Arm公式の `arm-none-linux-gnueabihf` 13.3.rel1（x86_64ホスト用）を
使います（展開後 約566MB）。

```bash
cd ~
wget https://developer.arm.com/-/media/Files/downloads/gnu/13.3.rel1/binrel/arm-gnu-toolchain-13.3.rel1-x86_64-arm-none-linux-gnueabihf.tar.xz
mkdir -p ~/armtc
tar -xJf arm-gnu-toolchain-13.3.rel1-x86_64-arm-none-linux-gnueabihf.tar.xz -C ~/armtc --strip-components=1
export PATH=$HOME/armtc/bin:$PATH
arm-none-linux-gnueabihf-gcc --version
```

`export PATH=...` は `~/.bashrc` に書いておくと毎回不要になります。

代替としてUbuntuの `gcc-arm-linux-gnueabihf` パッケージでも
ビルドできますが、glibcの要求バージョンが上がる場合があります。
作者が確認済みの成果物は上記Arm公式ツールチェーン製で、
最大GLIBC_2.4要求です。

### 3.2 ビルドとパッケージング（mz1500_rg40xx_install.zip）

スクリプト1本でビルドからzip化まで行います。

```bash
export PATH=$HOME/armtc/bin:$PATH
sh ~/mz1500_emu/tools/build_rg40xx.sh
# => ~/mz1500_rg40xx_install.zip
```

中身は次の構成です。`samples/BASIC1500.MZT`（互換パッチ適用済み
同梱BASIC単体）は常に入ります。`samples/scroll_map.mzt` は
ある場合だけ `Roms/MZ1500/` に入ります。
インストーラ `MZ1500_install.sh` の原本は
`packaging/rg40xx/` にあります。

```
Roms/APPS/MZ1500_install.sh
Roms/APPS/mz1500/mz1500_libretro.so      <- armhf版をこの名前で
Roms/APPS/mz1500/mz1500_libretro.info
Roms/APPS/mz1500/LICENSE
Roms/APPS/mz1500/LICENSE.mzplayer
Roms/MZ1500/BASIC1500.MZT                 <- 同梱BASIC単体（QD経由で読む）
Roms/MZ1500/                              <- テスト用コンテンツ置き場
```

スクリプトはELF 32-bit ARMでない成果物をパッケージング前に
弾きます。zip内のファイル名はASCIIのみです（日本語名は
Windowsでの展開時に文字化けします）。

## 4. PSP版（EBOOT.PBP）

PSP版はRetroArch本体にコアを静的リンクした単一EBOOTです。
RetroArch公式ソース＋Muze1500用パッチ＋pspdevツールチェーンで
ビルドします。容量はpspdev 約457MB、RetroArchソース 約440MBです。

### 4.1 pspdev（PSP用ツールチェーン）

pspdevのプリビルド（作者の確認環境では v20261203、psp-gcc 15.2.0）を
取得して展開します。入手先はpspdev公式のGitHub Releasesです。

```bash
mkdir -p ~/psp_spike && cd ~/psp_spike
# pspdev.tar.gz を取得して:
tar -xzf pspdev.tar.gz          # ~/psp_spike/pspdev/ ができる
export PSPDEV=$HOME/psp_spike/pspdev
export PATH=$PSPDEV/bin:$PATH
psp-gcc --version
```

### 4.2 ビルドとパッケージング（muze1500_psp.zip）

スクリプト1本で、コアの静的ライブラリ化、RetroArch取得と
パッチ適用、EBOOTリンク、zip化まで行います。

```bash
export PSPDEV=$HOME/psp_spike/pspdev
export PATH=$PSPDEV/bin:$PATH
sh ~/mz1500_emu/tools/build_psp.sh
# => ~/muze1500_psp.zip
```

- RetroArchはコミット `e6120b7ad4` に固定します（短縮形
  `e6120b7` は現行RetroArchでは曖昧でエラーになります）。
  `~/psp_spike/ra` が無ければcloneとcheckoutも行い、既に
  あればコミット確認とパッチ適用状態の確認だけをします。
- パッチ原本は `packaging/psp/retroarch_psp_single_core.patch`
  です（単一コア化、Load Core封印、○×日本語固定、専用フォルダ
  `PSP/GAME/Muze1500/RETROARCH/`、表示初期値など7ファイル分）。
  GPLv3の対応ソース提示もこのパッチ＋コミット指定で行います。
- `PSP_LARGE_MEMORY=0`（PSP-1000 32MB向け）と
  `HAVE_KERNEL_PRX=0` はスクリプト内で指定します。
- 診断用PERFLOGなしの素のビルドです（公開版の形）。
- Makefile.psp1は外部静的ライブラリの更新を追跡しないため、
  スクリプトはリンク前にelfとEBOOT.PBPを消して再リンクを
  強制します（2回目以降に古いEBOOTがzip化される事故防止）。

zipの構成は次の通りです。`samples/BASIC1500.MZT`（互換パッチ
適用済み同梱BASIC単体）は常に入ります。
`samples/scroll_map.mzt` はある場合だけ `content/` に入ります。

```
PSP/GAME/Muze1500/EBOOT.PBP
PSP/GAME/Muze1500/CORES/mz1500_libretro.pbp   <- EBOOT.PBPのコピー
PSP/GAME/Muze1500/INFO/mz1500_libretro.info
PSP/GAME/Muze1500/INFO/core_info.refresh
PSP/GAME/Muze1500/LICENSE
PSP/GAME/Muze1500/LICENSE.mzplayer
PSP/GAME/Muze1500/RETROARCH/CONFIG/Sharp MZ-1500 (Muze1500)/Sharp MZ-1500 (Muze1500).cfg
PSP/GAME/Muze1500/content/BASIC.mzt           <- 内蔵BASIC起動用ダミー
PSP/GAME/Muze1500/content/BASIC1500.MZT       <- 同梱BASIC単体（QD経由で読む）
```

- `CORES/*.pbp` は実行されません。コンテンツブラウザの拡張子
  フィルタ登録用です（中身はEBOOT.PBPと同一でよい）。
- override cfgに `video_smooth` 行を入れないでください
  （初期値のみで、以後は利用者の保存設定を優先する方針のため。
  スクリプトも混入を検出したら止まります）。
- ユーザーデータは `PSP/GAME/Muze1500/RETROARCH/` 配下に集約され、
  他のRetroArchインストールには触れません。

## 5. 検証

- コア: `make` が成功すること。テスト一式を含む内部ツリーでは
  `make test` がALL PASSであること（公開ツリーにはテストが
  含まれず、`make test` はその旨の表示のみ）。
- RG40XX版: `file` でELF 32-bit ARM EABI5であること。
  実機ではzipをTF1に展開し `MZ1500_install.sh` 実行後、
  RG40XX Hを再起動してコア名表示を確認します。
- PSP版: EBOOT.PBPが約6.4MBであること。RetroArch側オブジェクトに
  ビルド日付（__DATE__）が埋まるため、別日にビルドしたEBOOTとは
  日付文字列の数バイトだけ差が出ます（2026-12-23実測: 同サイズで
  3バイト差のみ）。バイナリ一致を確認する場合は同じ日に、
  できればRetroArchをクリーンな状態からビルドしてください。
  zip自体のハッシュは格納時刻で変わるので、一致確認はzip内
  ファイル単位のハッシュで行います。実機ではzipの `PSP`
  フォルダを上書きコピーし、Load Contentから起動確認します。
  Load Coreは封印されているので使いません。
- セーブステート形式が変わった場合は、旧ステートが読めなくなる旨を
  リリースノートに明記してください。

## 6. トラブルシューティング

- `arm-none-linux-gnueabihf-gcc: command not found`:
  PATH未設定。`~/.bashrc` のexportを確認。
- RG40XX Hでコアが一覧に出るのに起動しない:
  aarch64版を入れている可能性。armhf版か確認。
- PSPでコンテンツブラウザが空:
  `CORES/` と `INFO/` の登録ファイル不足。
- PSPでLoad Core／コンテンツ選択後にXMBへ戻る:
  単一コア化パッチ未適用、または `HAVE_KERNEL_PRX` 設定違い。
- ビルドが極端に遅い: 作業場所が `/mnt/c/` になっている。
  `~/` 配下へ移す。
