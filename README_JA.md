[English](README.md) | 日本語

# Sharp MZ-1500 (Muze1500)

作者: Knan

小型・組み込み機器向けにC99で書かれたSHARP MZ-1500エミュレータコアと、
libretroフロントエンドです。コアはOSに依存せず、全状態を単一の構造体に
保持し、整数演算のみで動作し、320x200のインデックスカラーで描画します。

2026-12-19時点で実機確認済み:

- ANBERNIC RG40XX H（標準ファームウェア、RetroArch、32ビットARMコア）
- PSP-1000（CFW、シングルコアRetroArchビルド。下記ライセンス参照）

## 特徴

- QuickDisk（QD）イメージ（`.qdf` / `.q20`）と `.mzt` / `.mzf` ファイル、
  `.m3u` プレイリストに対応。実行中のQD手動入れ替え（リセットなし）に
  より、2枚目のディスクを要求する二段ロードのタイトルが動作します。
- クリーンルーム互換モニタ、キャラクタフォント、1500 BASICを同梱
  （mzplayer由来、MIT）。純正SHARP ROMは含みません。利用者が用意した
  純正ROMがあればそちらを優先します。コンテンツなし起動で
  モニタメニューへ、またはコアオプションで同梱BASICへ。
- ハードウェアのF0優先順位ルールによるPCGグラフィックス、パレット、
  SN76489 PSG×2＋8253スピーカー、ステートセーブ。
- MZ-1R18 RAM FILEボード（64KB）をデフォルト接続
  （MZ-5Z001 BASICの `RAM:` デバイスが使えます。コアオプションで
  切断可能。変更後はリセットしてください）。
- MZ-1500に合わせたキーボード操作モデル: パッドレイアウト
  （初期値は `cursor`。ジョイスティック／AM7Jは明示的に選択したときのみ
  接続）、ゲームごとのキー割り当て、2ページ仮想キーボード。

## 同梱サンプル

- `samples/BASIC1500.MZT`: 互換パッチ適用済みの同梱BASIC単体
  （他のエミュレータや実機用。RG40XX H版・PSP版のRelease zipにも
  入っています）。D000h以上のパッチスタブが落ちる直接ロードではなく、
  QD経由で読んでください。再生成は `tools/make_basic1500_mzt.py`。
- `samples/MONITOR1500.ROM` / `samples/CGROM1500.ROM`:
  互換パッチ適用済みの同梱モニタROM（IPL＋拡張ROM、10,240バイト）と
  同梱キャラクターROM（4,096バイト）単体（他のエミュレータ用。
  Release zipにも入っています）。再生成は
  `tools/make_rom_images.c`。
- `samples/scroll_map.mzt`: 背景スクロールデモ（Release zipにも
  入っています。1/2/3キーでスクロール方式切替、SPACEで一時停止、
  Rで反転）。

## QDC変換ツール

QDCでキャプチャしたQuickDiskの `.raw` 磁束データを `.qdf` へ変換する
`tools/qdc_raw_to_qdf.py` と、逆変換の `tools/qdf_to_qdc_raw.py` を
同梱しています。標準のA5hブロック配置を前提とせず、MFM同期列と
CRC-16でブロックを復元するため、非標準のブロック配置のディスクでも
チャンクを落としません（このツールは、ロードランナーのQDを
変換するために作りました。QDC標準の変換では一部のチャンクが
欠落してしまうためです）。逆変換はブロックの相対間隔を保存したまま
MFM磁束ストリームとして出力します（QDCで実QDへ書き込む動作は
実機未確認です）。詳細は `QDC_CONVERSION_JA.md` を参照してください。

## インストールと使い方

Releaseから機種に合ったzipを入手してください。

- RG40XX H: `mz1500_rg40xx_install.zip`
- PSP（CFW必須）: `muze1500_psp.zip`

インストール手順と利用手順（コンテンツのロード、QD入れ替え、
キー割り当て、仮想キーボード等）は
[PROCEDURE_JA.md](PROCEDURE_JA.md) にあります。

## ビルド

コアライブラリ:

    make

libretroフロントエンド:

    make -C frontends/libretro

テスト一式はこのツリーには含まれません。`make test` はその旨を
表示するだけです。更新履歴は `CHANGELOG_JA.md`
（[English](CHANGELOG.md)）にあります。

コアオプション、操作、デバイスメモは `frontends/libretro/README.md`、
インストール・操作手順は [PROCEDURE_JA.md](PROCEDURE_JA.md)
を参照してください。

## 純正ROM（任意）

RetroArchのシステムディレクトリに置きます:

- `mz1500_ipl_ext.rom` — 純正IPL+EXT ROM、10240バイト
- `mz1500_font.rom` — 純正キャラクタROM、4096バイト

どちらも省略可能です。無い方は同梱の互換モニタ／フォントが使われます。

## 既知の制限

- QD書き込みのコンテンツファイルへの書き戻しは未実装
  （書き込みはコア内イメージへ。コアにはQDFエクスポートあり）。
- モニタ経由のテープロードは未実装（直接ロードのみ）。
- BASICの `MUSIC` 音は実機との照合が未検証。
- ステートセーブ形式は同一ビルドのみ（現在 `MZ15ST12`）。
  旧ステートは読み込めません。
- RG40XX H標準RetroArchの日本語OSDでは、RetroArch側のディスク
  メッセージの一部が豆腐（□）になることがあります。メッセージも
  フォントも標準RetroArch側のもので、コアの不具合ではありません
  （コアのOSDはASCIIのみ）。詳細は
  `PROCEDURE_JA.md` の「既知の問題」を参照。

## ライセンスと出所

本プロジェクトはMIT-cleanです。`LICENSE` はプロジェクト自体のコード
（Copyright (c) 2026 Knan）をカバーします。nezipop氏の
[MZ-2K Player](https://mz2k-player.nezipop.workers.dev/) から翻訳した部分と、
同梱のクリーンルームモニタ（MZP-1500）、キャラクタフォント
（MZFONT700）、1500 BASICはnezipop氏によるMITライセンスです。
`LICENSE.mzplayer` を参照してください。そのライセンスが除外する物
（`js/font16.js` の字形とデモゲーム）はこのツリーに含まれていません。
`frontends/libretro/libretro.h` は公式libretro APIヘッダです
（Copyright (C) 2010-2024 The RetroArch team。ライセンスはファイル内）。

ハードウェア仕様は参考資料と実機測定で照合しました。GPLライセンスの
エミュレータコードは含まれていません。

PSPビルドはこのコアをRetroArchに静的リンクします。コアはMITのまま
ですが、そのPSPビルドの配布にはRetroArch部分についてGPLv3の
ソース提供義務が伴います。

## サポートについて

本プロジェクトのサポートは行いません。質問・不具合報告は
受け付けていません（Issues／Discussionsは無効化しています）。
動作は上記の実機確認環境でのみ確認しており、他の機種・
ファームウェアでの動作は保証しません。自己責任でお使いください。
