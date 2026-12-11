# CYDパケットとMIDIの受信

シンセはCYDゲームエンジンの音のパケットだけを受ける。標準のMIDI DIN入力（31,250 baud）は
持たない。ゲーム用の全体の設計は[game-sound.md](game-sound.md)にある。

## 接続

| 信号 | XIAO RP2040 | 設定 |
| --- | --- | --- |
| CYDのTX | D7 / GPIO1 / UART0 RX | 115,200 baud、8N1。内部プルアップ有効 |
| 予約 | D6 / GPIO0 / UART0 TX | 使わない（シンセは送らない） |

CYDのTX（GPIO27）はUARTパッドと共有する。シンセのRXは、パッドのRXと同じ線に
分けてつなぐ。GNDはCYDと共通にし、電源は自前にする。RXの内部プルアップは、
CYDの電源が切れたときやケーブルを抜いたときに、線が浮いてノイズを受けないための
ものである。UART0はUSB CDCのコンソールとは分離されているため、USB未接続でも
音声生成は停止しない。

UART0の受信は割り込みで256 byteのリングバッファへ移し、メインループで取り出す。
メインループがUSB出力などで止まっても、リングバッファがあふれるまでは
（115,200 baudで約22 ms）受信を落とさない。フレーミング、パリティ、ブレーク、
FIFOのオーバーランは`uart_err`、リングバッファのあふれは`rx_overflow`として数える。

## パケット

JVS風の形式で、シンセはアドレス0x10の受信専用ノードである（仕様はcyd_game_engineの
`docs/sound.md`と`docs/uart_pad.md`）。CYDのTXはパッドと共有するため、パッドあて（0x01）や
ブロードキャスト（0xFF）のパケットも流れてくるが、無視する。

```text
E0 | 10 | LEN | CMD | ... | SUM     (E0、D0はD0 DF、D0 CFにエスケープ)
```

| CMD | 内容 |
| --- | --- |
| `70 midi...` | MIDIのバイト列（1〜31 byte）。ランニングステータスはパケットの中だけ有効 |
| `71` | 全ボイスを解放し、チャンネルの設定（音色、音量、ピッチベンド）を起動時に戻す。鳴っている効果音も止める（効果音の定義は消さない） |
| `72 slot offset bytes...` | 効果音の定義の書き込み（[game-sound.md](game-sound.md)）。slotが63を超える、または`offset + bytes`が48を超えるパケットは捨てる |

SUMやLENが合わないパケットと未知のコマンドは捨て、`packet_err`として数える。
受け付けたパケットは`packets`として数える。

例: ch 1でC4をベロシティ100で鳴らす（`90 3C 64`）。

```text
E0 10 05 70 90 3C 64 B5
```

パケットを作らずに試すときは、USB CDCのコンソールから`PKT 70 90 3C 64`を送る
（[game-sound.md](game-sound.md)の「コンソール」）。

## 対応メッセージ

- Note On（`0x9n`）、ベロシティ0はNote Offとして扱う
- Note Off（`0x8n`）
- Program Change（`0xCn`）。そのチャンネルの次のノートから音色が変わる
- Pitch Bend（`0xEn`、14bit、中央8192）
- Channel Volume（CC 7）、Expression（CC 11）。発音中のボイスにもすぐ反映する
- All Sound Off / All Notes Off（CC 120 / 123）
- Reset All Controllers（CC 121、ピッチベンドを中央へ、Expressionを127へ戻す。Volumeは戻さない）
- 譲ってよいチャンネル（CC 80）。値が64以上なら、そのチャンネルの音は効果音にボイスを
  奪われてよい。63以下は譲らない。既定は譲らない。CC 121では戻さず、コマンド`71`で戻す
  （[game-sound.md](game-sound.md)の「ボイスの割り当て」）
- ランニングステータス（1つのパケットの中だけ）

Channel Volumeの初期値はGMの100ではなく127にしている（CC 7を送らない送り手で、
音量が変わらないように）。音量はベロシティ×Volume×Expressionで決まる。

MIDIのNote Onは、同じ音のNote Offの直後でも必ずアタックし直す（Note Off + Note Onで
打ち直す送り手のため）。

ch 15とch 16は効果音のチャンネルで、旋律の音としては鳴らさない。ch 16のNote Onはノート番号
がslot、ベロシティが音量。ch 15はProgram Changeでslotを選び、Note Onのノート番号と60の差
（半音）だけ音程をずらす。Note Offは無視する。CC 7、11は効果音の音量に掛かる
（[game-sound.md](game-sound.md)の「チャンネル」と「効果音の定義」）。

System Exclusive、MIDIクロックなどのSystemメッセージはパーサーで安全に消費するが、
音源制御には使わない（CYDも送らない）。ボイス数は8で、その上に論理的な音を24個まで
持つ。Note Onは空きボイスを優先し、なければ優先度（押下中が上、同じなら新しい方が上）の
最も低い音のボイスを取る。取られた音は消さずに鳴らさず進め、ボイスが空いたら
その時点のエンベロープの位置から戻す（[game-sound.md](game-sound.md)）。
Note Off後は音源のADSR Releaseが適用される。

ピッチベンド範囲は現在、全チャンネル共通で上下2半音である。音符の発音中に受信した
Pitch Bendはそのチャンネルの全ボイスへ反映される。

## 音色（Program）

| Program | 波形 | エンベロープ |
| ---: | --- | --- |
| 0〜9 | 波形0〜9 | 既定のADSR（A 20 ms、D 180 ms、S 70%、R 300 ms） |
| 10〜19 | 波形0〜9 | 減衰音（A 2 ms、D 250 ms、S 0、R 80 ms）。はじく音向け |
| 20 | 波形10 | 既定のADSR（0〜9と同じ） |
| 21 | 波形10 | 減衰音（10〜19と同じ） |
| 22以上 | Program 0と同じ | |

Programの番号は曲のデータが使うので、動かさない。0〜19は変えず、新しい波形10は末尾の
20と21に足した。BGMで波形10を鳴らすときのデューティ比は50%で固定（1/2パルスと同じ音）。
デューティ比を動かせるのは効果音の層だけ。

波形の番号は0 サイン、1〜3 パルス（1/2、1/4、1/8）、4 三角、5〜6 鋸、7 ホワイトノイズ、
8 PSG風ノイズ長周期、9 PSG風ノイズ短周期、10 可変デューティのパルス。PSG風ノイズは15bitのLFSRを音程の16倍の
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
重ねて発音できる。音源データと差し替え方法は[percussion.md](percussion.md)を参照する。

## コンソール表示

USB CDCの1秒ごとのステータスに、CYDパケット数（`packets`、`packet_err`）、受信エラー数
（`uart_err`、`rx_overflow`）、発音数、アンダーラン数、クリップ数、レンダリング時間が
表示される（[game-sound.md](game-sound.md)）。
