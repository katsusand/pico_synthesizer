# MIDI入力

## 接続

| 信号 | XIAO RP2040 | 設定 |
| --- | --- | --- |
| MIDI IN | D7 / GPIO1 / UART0 RX | 31,250 baud、8N1 |
| MIDI OUT予約 | D6 / GPIO0 / UART0 TX | 現在は送信しない |

標準MIDI DIN入力は31,250 baudの電流ループで、フォトカプラを含む入力回路が必要です。
MIDI DINの信号線をGPIOへ直接接続しないでください。UART0はUSB CDCのコンソールとは
分離されているため、USB未接続でも音声生成は停止しません。

## 対応メッセージ

- Note On（`0x9n`）、ベロシティ0はNote Offとして扱う
- Note Off（`0x8n`）
- Pitch Bend（`0xEn`、14bit、中央8192）
- All Sound Off / All Notes Off（CC 120 / 123）
- Reset All Controllers（CC 121、ピッチベンドを中央へ戻す）
- ランニングステータス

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
Pitch Bend数、押下中ノート数が表示されます。

MIDI入力とMML/テストトーンは同じ8ボイスを使用します。MIDIバイトが到着したループで
MMLとテストトーンを停止します。MMLコマンドを開始するときは、MIDIボイスを停止して
からMMLを開始します。
