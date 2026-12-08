# PCM5102A サイン波・音階出力の立ち上げ

## 1. 現在の実装範囲

現在のファームウェアは起動時には無音で、Expansion BaseのUSER button
（XIAO D1 / GPIO27）を
押している間だけ次の音声を連続出力する。

- 波形: 1周期1,024サンプルのsigned 12bitサイン波
- 音階: C4、D4、E4、F4、G4、A4、B4、C5
- 音程指定: MIDIノート0～127の位相増分テーブル
- 補間: 線形補間
- 出力: 32kHz、signed 16bit、ステレオI2S
- 定位: 中央（左右へ同じ値を出力）
- ミックス: 8ボイスを見込んだ固定ヘッドルーム
- 音量変化: ADSR（Attack 20ms、Decay 180ms、Sustain 70%、Release 300ms）
- バッファ: 64ステレオフレーム × 2面
- 転送: PIO + 2チャンネルDMA

USB CDCからMMLを1行受信すると、最大8トラックを8ボイスへ割り当てて演奏する。
パース成功時は`OK MML tracks=N`、失敗時は`ERR MML ...`を返す。
UART0 MIDI入力は未実装である。

### 1.1 テストトーンボタン

Expansion BaseのオンボードUSER buttonはD1 / GPIO27をGNDへ接続する。
ファームウェアでRP2040の内部プルアップを有効にし、約2ms間隔で読み取って
20msのソフトウェアデバウンスを行う。外付けボタンは不要である。

ボタンを押すたびに次の音へ進み、押している間だけその音を発音する。

```text
C4 -> D4 -> E4 -> F4 -> G4 -> A4 -> B4 -> C5 -> C4 ...
```

RP2040の内部プルアップも、外付け抵抗の未実装や断線に対する保険として有効にする。

## 2. 配線

| XIAO RP2040 | RP2040 GPIO | PCM5102Aモジュール | 信号 |
| --- | ---: | --- | --- |
| D8 | GPIO2 | BCK | I2Sビットクロック |
| D10 | GPIO3 | LCK / LRCK | 左右チャンネルクロック |
| D9 | GPIO4 | DIN | I2S音声データ |
| GND | - | GND | 共通GND |

テスト操作にはExpansion BaseのUSER button（D1 / GPIO27）を使用する。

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

デバッグ出力とMML入力にはUSB CDCを使用する。
UART0のD6 / GPIO0とD7 / GPIO1は、31,250bpsのMIDI用に予約する。
USB CDCがホストへ接続されていなくても、ファームウェアは接続待ちしない。

| XIAO RP2040 | 用途 |
| --- | --- |
| USB Type-C | デバッグ出力、MML入力 |
| D6 / GPIO0 | UART0 TX、将来のMIDI OUT用に予約 |
| D7 / GPIO1 | UART0 RX、将来のMIDI IN |

起動時には、おおむね次の内容を表示する。

```text
XIAO RP2040 wavetable synthesizer
sysclk: 125000000 Hz
test scale: C4 D4 E4 F4 G4 A4 B4 C5
initial note: C4 (MIDI 60)
I2S: 32000 Hz, 16-bit stereo, BCK=D8/GPIO2, LRCK=D10/GPIO3, DATA=D9/GPIO4
test scale button: D1/GPIO27, active low, 20 ms debounce
ADSR: A=20 ms D=180 ms S=22937/32767 R=300 ms
SD slot disabled: D2/GPIO28 CS=high; remove the microSD card
console: USB CDC; UART0 is reserved for MIDI
console input: send MML ["o4 C4"] followed by Enter
```

MMLコマンドを送ると、パース成功後に即座に演奏を開始する。
イベントの適用は初期版ではメインループから行うため、タイミング分解能は約2msである。
以後、1秒ごとに発音ボイス数、生成フレーム数、DMA割り込み回数、
アンダーラン回数、出力クリップ回数を表示する。

```text
audio: mml=off voices=0 gate=off note=60 env=idle level=0 frames=... dma_irq=... underrun=0 clipped=0 pio_clk=2048000 Hz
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

Expansion BaseのUSER button（D1 / GPIO27）を押している間、
左右両方から現在の音程のサイン波が聞こえる。
押下後20msで最大音量へ達し、180msで70%のサステインレベルへ減衰する。
ボタンを離すと、その時点の音量から300msかけて無音になる。
音量は最大出力より約6dB低く設定している。

| 音名 | MIDIノート | 基準周波数 |
| --- | ---: | ---: |
| C4 | 60 | 261.626Hz |
| D4 | 62 | 293.665Hz |
| E4 | 64 | 329.628Hz |
| F4 | 65 | 349.228Hz |
| G4 | 67 | 391.995Hz |
| A4 | 69 | 440.000Hz |
| B4 | 71 | 493.883Hz |
| C5 | 72 | 523.251Hz |

確認する項目:

1. 起動時およびボタンを離している間は無音になる。
2. ボタンを押すと左右両方から同じ音量で聞こえる。
3. 押すたびにC4からC5まで順番に進み、C4へ戻る。
4. 各音程が表の周波数付近で安定している。
5. 押下時にAttack、続いてDecay、押下中はSustainになる。
6. 解放時にReleaseとなり、約300ms後に無音になる。
7. Release中に再押下してもクリックせず、現在音量からAttackへ戻る。
8. USB CDCの`gate`、`note`、`env`、`level`がボタンとADSR状態に一致する。
9. USB CDCの`underrun`が増加しない。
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
10. D1 / GPIO27がボタン押下時にLow、解放時にHighになるか。
11. MicroSDカードが抜かれ、D2 / GPIO28がHighになっているか。

クロックが正常で無音の場合は、使用しているPCM5102Aモジュールの写真、
端子名、電源電圧、設定ジャンパーを記録して配線条件を再確認する。
