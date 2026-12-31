[English](CHANGELOG.md) | 日本語

# 更新履歴

## 0.1.0

初回公開版。

- 小型・組み込み機器向けにC99で書かれたSHARP MZ-1500
  エミュレータコアと、libretroフロントエンドです。
- QuickDisk（QD）イメージ、`.mzt` / `.mzf` ファイル、
  `.m3u` プレイリストに対応。実行中のQD手動入れ替えにより、
  二段ロードのタイトルが動作します。
- クリーンルーム互換モニタ、キャラクタフォント、1500 BASICを
  同梱（mzplayer由来、MIT）。純正ROMを用意すればそちらを
  優先します。
- PCGグラフィックス、パレット、SN76489 PSG×2＋8253
  スピーカー、ステートセーブ、MZ-1R18 RAM FILEボード、
  ゲームごとのキー割り当て、仮想キーボードを実装しています。
- 同梱サンプル: 互換パッチ適用済みBASIC単体
  `samples/BASIC1500.MZT` と、背景スクロールデモ
  `samples/scroll_map.mzt`。
- QDC変換ツール `tools/qdc_raw_to_qdf.py` /
  `tools/qdf_to_qdc_raw.py` を同梱しています。QDCの
  `.raw` 磁束キャプチャと `.qdf` の相互変換で、非標準の
  ブロック配置のディスクでもチャンクを落としません
  （ロードランナーのQD変換のために作りました）。
  詳細は `QDC_CONVERSION_JA.md` を参照してください。
- 実機確認済み: ANBERNIC RG40XX H（標準ファームウェア、
  RetroArch）、PSP-1000（CFW、シングルコアRetroArch
  ビルド。XMBタイトル／アイコン付き）。

既知の制限は `README_JA.md` にあります。
