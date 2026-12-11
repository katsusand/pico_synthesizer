# PCM5102A 音出しの立ち上げ

## 1. 現在の実装範囲

現在のファームウェアは起動時には無音で、CYDのパケット（UART0）か、USB CDCコンソールの
`PKT`コマンドで受けたMIDIで音を出す。

- 波形: 1周期1,024サンプルのsigned 12bit波形（サイン、パルス、三角、鋸、ノイズ）
- 音程指定: MIDIノート0～127の位相増分テーブル
- 補間: 線形補間
- 出力: 32kHz、signed 16bit、ステレオI2S
- ミックス: 8ボイスを見込んだ固定ヘッドルーム
- 音量変化: ADSR（既定はAttack 20ms、Decay 180ms、Sustain 70%、Release 300ms）
- バッファ: 64ステレオフレーム × 2面
- 転送: PIO + 2チャンネルDMA

立ち上げのときは、USER button（テストトーン）の代わりに、コンソールから
`PKT 70 90 3C 64`（ch 1でC4のNote On）と`PKT 70 80 3C 00`（Note Off）を送って確かめる。

## 2. 配線

| XIAO RP2040 | RP2040 GPIO | PCM5102Aモジュール | 信号 |
| --- | ---: | --- | --- |
| D8 | GPIO2 | BCK | I2Sビットクロック |
| D10 | GPIO3 | LCK / LRCK | 左右チャンネルクロック |
| D9 | GPIO4 | DIN | I2S音声データ |
| GND | - | GND | 共通GND |

I2SはExpansion BaseのMicroSD信号を転用する。MicroSDカードは挿入せず、
D2 / GPIO28のSD CSをファームウェア起動直後からHighへ固定する。

PCM5102Aモジュールの電源は、そのモジュールの回路・仕様に従って接続する。
`VIN`表記でレギュレーターを搭載するモジュールと、3.3Vを直接要求する基板を同一に扱わない。

設定ピンが露出し、モジュール基板上で固定されていない場合の初期設定は次のとおり。

| PCM5102A信号 | 設定 |
| --- | --- |
| SCK | GND |
| FMT | Low / GND |
| DMP / DEMP | Low / GND |
| FLT | Low / GND |
| XSMT | High |

DAC出力はラインレベルとして扱う。裸のスピーカーを直接接続せず、
アンプのライン入力または入力条件の合うアクティブスピーカーへ接続する。

## 3. ビルドと書き込み

Pico SDK 2.3.0を設定した環境でビルドする。

通常のReleaseビルド:

```sh
cmake --preset xiao-release
cmake --build --preset xiao-release
```

生成される書き込み用ファイル:

```text
build/release/pico_synthesizer.uf2
```

BOOTボタンを押しながらXIAO RP2040をUSB接続し、UF2ファイルを書き込む。

### 3.1 DebugビルドとSWD

Debugビルドは`-Og`、デバッグシンボルあり、`assert`有効で生成する。
Releaseと生成物が混ざらないよう`build/debug`を使用する。

```sh
cmake --preset xiao-debug
cmake --build --preset xiao-debug
```

生成物:

```text
build/debug/pico_synthesizer.elf
build/debug/pico_synthesizer.uf2
```

VS Codeでは`XIAO RP2040 Debug (Expansion Base)`を選択すると、Debugビルド後に
CMSIS-DAP対応デバッグプローブとOpenOCDを使ってSWDデバッグを開始する。
Expansion BaseのSWD端子へSWDIO、SWCLK、GNDを接続する。

ブレークポイントでCPUを停止するとPIOへのDMA供給も止まり、再開後に音声の途切れや
アンダーランが発生し得る。連続音声の性能確認にはReleaseビルドを使用する。

## 4. USB CDCコンソール

デバッグ出力とコンソールにはUSB CDCを使用する。
UART0のD7 / GPIO1は、CYDのパケットの受信（115,200bps）に使う。
USB CDCがホストへ接続されていなくても、ファームウェアは接続待ちしない。

| XIAO RP2040 | 用途 |
| --- | --- |
| USB Type-C | デバッグ出力、コンソール |
| D6 / GPIO0 | UART0 TX（使わない） |
| D7 / GPIO1 | UART0 RX、CYDのパケット |

起動時には、おおむね次の内容を表示する。

```text
XIAO RP2040 wavetable synthesizer
sysclk: 125000000 Hz
I2S: 32000 Hz, 16-bit stereo, BCK=D8/GPIO2, LRCK=D10/GPIO3, DATA=D9/GPIO4
SD slot disabled: D2/GPIO28 CS=high; remove the microSD card
CYD packets: UART0 RX=D7/GPIO1, 115200 baud, DST 0x10, pitch bend +/- 2 semitones
drums: MIDI channel 10; notes 36,37,38,42,45,46,47,50
console: PKT <hex bytes...> | SE <slot> [velocity] | RESET
console response: OK or ERR <reason>
```

以後、1秒ごとに状態を1行表示する（項目は[game-sound.md](game-sound.md)の「コンソール」）。

```text
status: packets=0 packet_err=0 uart_err=0 rx_overflow=0 voices=0 percussion=0 underrun=0 limited=0 clipped=0 render_us max=0 avg=0 budget=2000
```

正常時は`underrun=0`を維持する。

## 5. ロジックアナライザーでの確認

音声を接続する前に、可能ならD8 / GPIO2、D10 / GPIO3、D9 / GPIO4を測定する。

| 信号 | 期待値 |
| --- | --- |
| LRCK | 32.000kHz |
| BCK | 1.024MHz |
| BCK / LRCK | 32 |
| DATA | 16bit左 + 16bit右、MSB first |

標準I2S形式なので、LRCKは次チャンネルのMSBより1 BCK早く変化する。
左チャンネルと右チャンネルのデータは同一である。

## 6. 音声確認

コンソールから`PKT 70 90 45 64`（ch 1でA4のNote On）を送ると、左右両方から
サイン波のA4（440Hz）が聞こえる。`PKT 70 80 45 00`で解放する。
押下後20msで最大音量へ達し、180msで70%のサステインレベルへ減衰する。
解放すると、その時点の音量から300msかけて無音になる。

確認する項目:

1. 起動時およびNote Offの後は無音になる。
2. Note Onで左右両方から同じ音量で聞こえる。
3. 各音程が基準周波数付近で安定している（ノート60が261.626Hz、69が440.000Hz）。
4. Note OnでAttack、続いてDecay、押下中はSustainになる。
5. Note OffでReleaseとなり、約300ms後に無音になる。
6. Release中に再度Note Onしてもクリックせず、現在音量からAttackへ戻る。
7. `status`の`voices`がNote On/Offに一致する。
8. `status`の`underrun`が増加しない。
9. `render_us`の`max`が`budget`（2000）より十分に小さい。
10. DACやRP2040が異常発熱しない。

## 7. 音が出ない場合

次の順で確認する。

1. XIAO RP2040とPCM5102AのGNDが共通か。
2. モジュールへ仕様どおりの電源が供給されているか。
3. `XSMT`がHighで、ミュート状態になっていないか。
4. `FMT`が標準I2S設定か。
5. MCLKを使用しない場合に`SCK`がLowか。
6. D10 / GPIO3で32kHz、D8 / GPIO2で1.024MHzを観測できるか。
7. D9 / GPIO4に変化するデータがあるか。
8. 出力先がライン入力を受けられるか。
9. USB CDCの`underrun`が増えていないか。
10. MicroSDカードが抜かれ、D2 / GPIO28がHighになっているか。

クロックが正常で無音の場合は、使用しているPCM5102Aモジュールの写真、
端子名、電源電圧、設定ジャンパーを記録して配線条件を再確認する。
