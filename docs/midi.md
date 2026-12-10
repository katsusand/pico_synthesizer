# MIDI入力

## 接続

| 信号 | XIAO RP2040 | 設定 |
| --- | --- | --- |
| MIDI IN | D7 / GPIO1 / UART0 RX | 31,250 baud、8N1（CYDパケットのときは115,200 baud）。内部プルアップ有効 |
| MIDI OUT予約 | D6 / GPIO0 / UART0 TX | 現在は送信しない |

標準MIDI DIN入力は31,250 baudの電流ループで、フォトカプラを含む入力回路が必要です。
MIDI DINの信号線をGPIOへ直接接続しないでください。UART0はUSB CDCのコンソールとは
分離されているため、USB未接続でも音声生成は停止しません。

UART0の受信は割り込みで256 byteのリングバッファへ移し、メインループで取り出す。
MMLの解析やUSB出力でメインループが止まっても、リングバッファがあふれるまでは
（115,200 baudで約22 ms）受信を落とさない。フレーミング、パリティ、ブレーク、
FIFOのオーバーランは`uart_err`、リングバッファのあふれは`rx_overflow`として数える。

## 入力プロトコル

CMakeのオプション`SYNTH_INPUT_CYD_PACKETS`で選ぶ。

| 値 | 受信 |
| --- | --- |
| `OFF`（既定） | 標準MIDI、31,250 baud |
| `ON` | CYDゲームエンジンの音のパケット、115,200 baud |

```sh
cmake -S . -B build/cyd -G Ninja -DPICO_BOARD=seeed_xiao_rp2040 -DSYNTH_INPUT_CYD_PACKETS=ON
```

CYDパケットはJVS風の形式で、シンセはアドレス0x10の受信専用ノードです（仕様は
cyd_game_engineの`docs/sound.md`と`docs/uart_pad.md`）。CYDのTXはパッドと共有する
ため、パッドあて（0x01）やブロードキャスト（0xFF）のパケットも流れてくるが、無視する。

```text
E0 | 10 | LEN | CMD | ... | SUM     (E0、D0はD0 DF、D0 CFにエスケープ)
```

| CMD | 内容 |
| --- | --- |
| `70 midi...` | MIDIのバイト列。ランニングステータスはパケットの中だけ有効 |
| `71` | 全ボイスを解放し、チャンネルの設定（ピッチベンド）を起動時に戻す |

SUMやLENが合わないパケットと未知のコマンドは捨て、`packet_err`として数える。
受け付けたパケットは`packets`として数える。

## 対応メッセージ

- Note On（`0x9n`）、ベロシティ0はNote Offとして扱う
- Note Off（`0x8n`）
- Program Change（`0xCn`）。そのチャンネルの次のノートから音色が変わる
- Pitch Bend（`0xEn`、14bit、中央8192）
- Channel Volume（CC 7）、Expression（CC 11）。発音中のボイスにもすぐ反映する
- All Sound Off / All Notes Off（CC 120 / 123）
- Reset All Controllers（CC 121、ピッチベンドを中央へ、Expressionを127へ戻す。Volumeは戻さない）
- ランニングステータス

Channel Volumeの初期値はGMの100ではなく127にしている（CC 7を送らない送り手で、
以前と同じ音量になるように）。音量はベロシティ×Volume×Expressionで決まる。

MIDIのNote Onは、同じ音のNote Offの直後でも必ずアタックし直す（Note Off + Note Onで
打ち直す送り手のため）。MMLの`Q8`のレガートはMMLだけの動きです。

## 音色（Program）

| Program | 波形 | エンベロープ |
| ---: | --- | --- |
| 0〜9 | 波形0〜9 | 既定のADSR（A 20 ms、D 180 ms、S 70%、R 300 ms） |
| 10〜19 | 波形0〜9 | 減衰音（A 2 ms、D 250 ms、S 0、R 80 ms）。効果音やはじく音向け |
| 20以降 | Program 0と同じ | |

波形の番号はMMLの`W`と同じ（0 サイン、1〜3 パルス、4 三角、5〜6 鋸、7 ホワイトノイズ、
8 PSG風ノイズ長周期、9 PSG風ノイズ短周期）。PSG風ノイズは15bitのLFSRを音程の16倍の
周波数で進めるので、ノート番号でノイズの細かさが変わる。表は`src/synth/synth_patches.c`にある。

## パーカッション

MIDIチャンネル10では、GM準拠の一部ノートをワンショットパーカッションへ割り当てる。
音源は16 kHz・4-bit IMA ADPCMで、最大200 msの内蔵サンプルを32 kHz I2Sへ展開する。

| MIDIノート | 音色 |
| ---: | --- |
| 36 | BASS_DRUM |
| 37 | RIMSHOT |
| 38 | SNARE |
| 42 | HIHAT_CLOSE |
| 45 | TOM_L |
| 46 | HIHAT_OPEN |
| 47 | TOM_M |
| 50 | TOM_H |

パーカッションはNote Onのベロシティで音量を決める。Note Offは無視され、同じ音を
重ねて発音できる。音源データと差し替え方法は[`docs/percussion.md`](percussion.md)
を参照する。

System Exclusive、MIDIクロックなどのSystemメッセージはパーサーで安全に消費しますが、
音源制御には使用しません。ボイス数は8で、空きボイスを優先し、全ボイスが押下中なら
最も古いボイスを再利用します。Note Off後は音源のADSR Releaseが適用されます。

ピッチベンド範囲は現在、全チャンネル共通で上下2半音です。音符の発音中に受信した
Pitch Bendはそのチャンネルの全ボイスへ反映されます。

## コンソール表示

USB CDCの1秒ごとのステータスに、受信バイト数、MIDIメッセージ数、Note On/Off数、
Pitch Bend数、押下中ノート数、受信エラー数（`uart_err`、`rx_overflow`）、
CYDパケット数（`packets`、`packet_err`）が表示されます。

MIDI入力とMML/テストトーンは同じ8ボイスを使用します。完全なMIDIメッセージ（または
CYDパケットの`71`）を受け取ったループで、MMLとテストトーンを停止します。MIDIクロック
などのリアルタイムバイトや、ほかのノードあてのCYDパケットでは停止しません。MMLコマンドを開始するときは、MIDIボイスを停止して
からMMLを開始します。
