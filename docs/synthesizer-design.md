# RP2040波形メモリー方式シンセサイザー設計

## 1. 目的

RP2040を使用した波形メモリー方式シンセサイザーの初期設計を定義する。
最初から機能を増やしすぎず、実機で測定・試聴した結果に応じて修正しやすい構造を優先する。

初期目標は、線形補間、ADSR、ステレオパンを備えた6音同時発音である。
内部には8ボイスを確保し、6音演奏中のリリース音と新規発音を扱う余裕を持たせる。

## 2. 初期仕様

| 項目 | 初期仕様 |
| --- | --- |
| MCUボード | Seeed Studio XIAO RP2040 + Expansion Base for XIAO |
| 出力サンプルレート | 32,000 Hz |
| 音声出力 | ステレオI2S |
| I2Sサンプル形式 | signed 16bit、左右各1チャンネル |
| I2Sフレーム長 | 32 BCK（左16bit + 右16bit） |
| 波形チャンネル | モノラル |
| 波形長 | 1,024サンプル |
| 波形値 | signed 12bit値を`int16_t`へ格納 |
| 波形値の範囲 | -2048～2047 |
| 補間 | 線形補間 |
| 保証同時発音数 | 6音 |
| 内部ボイス数 | 8ボイス |
| エンベロープ | ADSR |
| パン | 等電力パン、係数テーブルを使用 |
| ミキサー | 左右それぞれsigned 32bitで積算 |
| 音声転送 | PIO + DMAダブルバッファ |
| DMAハーフバッファ | 64ステレオフレーム（2ms） |
| DAC | PCM5102A |
| 演奏入力 | UART MIDI IN |
| テスト・制御入力 | USB CDCコンソールのMMLコマンド |
| テストトーンボタン | Expansion Base USER button、XIAO D1 / GPIO27、active low |

フィルター、モジュレーションエフェクト、ディレイ、リバーブは初期仕様に含めない。

## 3. 音声信号経路

各ボイスを次の順番で処理する。

```text
モノラル12bit波形
    -> 線形補間
    -> ADSR
    -> ベロシティとボイス音量
    -> 等電力パンで左右へ分配
    -> signed 32bitステレオミックス
    -> マスター音量と飽和処理
    -> signed 16bitステレオI2S
```

サンプル単位の音声処理には整数または固定小数点演算を使用する。
リアルタイムレンダリング中には浮動小数点演算、除算、動的メモリ確保を行わない。
固定小数点の増分などは、ボイスを発音させる前のイベント処理で計算する。

## 4. 波形と位相

初期波形は1周期分、1,024エントリー固定とする。
各値は`int16_t`へ格納するが、有効値はsigned 12bitの範囲に限定する。
12bitパック形式は使用せず、16bit境界で読み出せる単純さと速度を優先する。
初期版の波形番号は`W0`サイン波、`W1` 1/2、`W2` 1/4、`W3` 1/8デューティの
パルス波、`W4`三角波、`W5`上昇鋸波、`W6`下降鋸波、`W7`ホワイトノイズとする。
周期波形は位相から整数演算で生成し、サイン波と同じ線形補間経路を通す。
ホワイトノイズは各ボイスのXorshift32状態から毎サンプル生成し、補間しない。
パルス波のピークは1448とし、サイン波と実効音量を揃える。

各ボイスは32bit位相アキュムレータを持つ。

```text
bit 31..22: 波形インデックス（0～1023）
bit 21..0 : 線形補間の小数部
```

周波数`f`に対する位相増分は次式で求める。

```text
phase_increment = round(f * 2^32 / 32000)
```

初期実装ではMIDIノート0～127についてこの値を事前計算した`uint32_t`テーブルを使用する。
ノート69をA4=440Hzとし、発音時に浮動小数点演算やべき乗計算を行わない。
サンプルレートを変更する場合は位相増分テーブルも再生成する。

次の波形インデックスは`& 1023`で折り返す。
現在値と次の値を位相の小数部で線形補間し、中間演算には32bit以上を使用する。

初期実装では波形長を固定するが、将来の任意長波形、ループ開始・終了位置、
基準音程の追加を不必要に妨げないインターフェースにする。

## 5. ボイス

ボイスは最低限、次の状態を持つ。

```c
typedef enum {
    ENV_IDLE,
    ENV_ATTACK,
    ENV_DECAY,
    ENV_SUSTAIN,
    ENV_RELEASE,
} envelope_stage_t;

typedef struct {
    const int16_t *wave;
    uint32_t phase;
    uint32_t phase_increment;

    int32_t envelope;       // Q1.15
    int32_t envelope_step;  // 1サンプルごとのQ1.15変化量
    int32_t sustain_level;  // Q1.15
    envelope_stage_t envelope_stage;

    int32_t velocity_gain;  // Q1.15
    int32_t gain_left;      // Q1.15
    int32_t gain_right;     // Q1.15

    uint32_t age;
    uint8_t note;
    uint8_t channel;
    bool active;
} synth_voice_t;
```

ADSRの設定値は時間単位で受け取り、初期化時にサンプルごとの固定小数点増分へ変換する。
外部へ渡すレベルとサステイン設定はQ1.15とする。
内部レベルにはさらに16bitの小数部を持たせ、長いDecayとReleaseでも時間の丸め誤差を抑える。

単音テストで使用する初期値は次のとおり。

| ステージ | 初期値 |
| --- | ---: |
| Attack | 20ms |
| Decay | 180ms |
| Sustain | 70%（Q1.15で22937） |
| Release | 300ms |

Attack、Decay、Releaseは出力サンプルごとに更新する。
Release開始時に現在レベルから300msで0になる増分を一度だけ計算するため、
AttackまたはDecay途中で解放してもRelease時間が一定になる。
Release途中の再発音は現在レベルからAttackへ移行し、不連続な音量変更を避ける。

MIDI、MML、直接テストコマンドは共通の発音APIを使用する。

```c
void synth_note_on(uint8_t channel, uint8_t note, uint8_t velocity);
void synth_note_off(uint8_t channel, uint8_t note);
```

パン、音色、ADSR有効/無効などのパラメーターはMIDIチャンネルまたはMMLトラック単位で保持し、
ボイス確保時に反映する。

### 5.1 ボイス確保とスティール

空きボイスを最優先する。8ボイスすべてが使用中の場合は次の順で再利用する。

1. `ENV_RELEASE`中で最も音量が小さいボイス
2. 最も古い発音中ボイス

初期実装ではスティールしたボイスを即時停止してよい。
実機でクリックが気になる場合は、短い強制リリースを追加する。

### 5.2 コード構成

合成とボイス確保はPico SDKへ依存しないC（ホスト単体テスト可能）に分け、
ハードウェアに触る層を薄くする。ソースは`src/`の下に役割ごとに置く。

| ディレクトリ | 内容 | Pico SDK |
| --- | --- | --- |
| `src/main.c` | 起動、USB CDCのコンソール（MML、コマンド）、テストトーンのボタン、状態表示 | 使う |
| `src/platform/` | `audio_i2s`（PIO I2S、DMAダブルバッファ、DMA割り込みからのレンダリング、割り込み禁止区間での`synth_engine`呼び出し、テストトーン）、`midi_uart`（UART受信の割り込みとリングバッファ、CYDパケットの受信、`midi_synth`の出力を`audio_i2s`へつなぐ）、`i2s_tx.pio`、`board_config.h`（ピン、UART、DMAバッファ） | 使う |
| `src/synth/` | `synth_engine`（ボイス、パーカッションボイス、ミキサー、レンダリング）、`synth_patches`（音色表）、`synth_adsr`、`synth_pitch`、`waveforms`、`percussion_samples`、`ima_adpcm`、`synth_config.h`（音の設定） | 使わない |
| `src/input/` | `midi_synth`（MIDIチャンネルメッセージの処理、ボイス確保とスティール、チャンネル別ピッチベンド、チャンネル10のドラム）、`midi_parser`、`mml_parser`、`cyd_packet` | 使わない |

`midi_synth`は発音を`midi_synth_output_t`（関数ポインター）経由で出すため、
実機では`audio_i2s`、テストでは記録用の関数へつなぐ。

ホスト単体テストは`bash tests/run.sh`で実行する（ASan/UBSan付き）。
`tests/test_synth_engine.c`のレンダリング結果のハッシュは、意図しない音の変化を検出する。
音を意図して変えたときは、期待値を更新してコミットメッセージにその旨を書く。

## 6. ミキサーと出力レベル

左右を別々の`int32_t`へ積算し、最終変換ではオーバーフロー時にラップさせず飽和させる。
初期値は8音すべてが公称最大値になってもクリップしない固定ヘッドルームを確保する。
現行実装では各ボイスのミックスゲインをQ1.15の`8192`（0.25）とし、
8ボイス分を固定で見込む。`clipped`カウンタは最終安全クランプが動作した
フレームを診断するために残す。

この方法では単音時の出力が最終製品の目標より小さくなる可能性がある。
発音数連動の自動ゲインは演奏中に音量が変動するため採用しない。
マスターゲイン、ソフトリミッター、ボイスの正規化は実機試聴後に調整する。

## 7. I2SとPCM5102A

RP2040をI2Sクロックマスターとする。
PIOステートマシンで標準I2SのDATA、BCK、LRCKを生成し、
DMAでパック済みステレオフレームをPIO TX FIFOへ連続転送する。

初期GPIO割り当ては次のとおり。

```c
#define I2S_BCK_PIN   2  // XIAO D8 / SD SCK
#define I2S_LRCK_PIN  3  // XIAO D10 / SD MOSI
#define I2S_DATA_PIN  4  // XIAO D9 / SD MISO
```

Expansion Base上のOLEDとRTCが使用するD4/D5はI2C専用として残す。
I2Sは使用しないMicroSDスロットのSPI信号へ割り当て、D2 / SD CSをHighに固定する。
MicroSDカードはスロットへ挿入しない。

32kHz、左右16bitスロットの場合のクロックは次のとおり。

```text
LRCK = 32,000 Hz
BCK  = 32,000 * 2 * 16 = 1,024,000 Hz
```

PCM5102Aは16bit I2Sを受信でき、BCKから内部システムクロックを生成できる。
初期接続はBCK、LRCK、DINの3線とし、MCLK/SCKは生成しない。

使用するモジュールに設定ピンが露出し、基板上で固定されていない場合の初期設定は次とする。

| PCM5102A信号 | 初期設定 |
| --- | --- |
| SCK | Low/GND、BCK基準PLLを使用 |
| FMT | Low、I2S形式 |
| DEMP/DMP | Low、デエンファシス無効 |
| FLT | Low、通常フィルター |
| XSMT | High、出力有効 |

電源電圧と設定ピンは、実際に使用するPCM5102Aモジュールの回路を確認して確定する。
裸のPCM5102Aと、レギュレーターや設定抵抗を搭載したモジュールは同じ配線条件とは限らない。

参考資料: [Texas Instruments PCM5102Aデータシート](https://www.ti.com/lit/ds/symlink/pcm5102a.pdf)

## 8. DMAバッファとリアルタイム処理

出力バッファは64ステレオフレームの領域を2面持つ。
32kHzでは1面が2msに相当し、DMAが一方を送信中にレンダラーがもう一方を生成する。

レンダラー内ではUART待機、文字列解析、デバッグ出力、動的メモリ確保を行わない。
バッファアンダーランをカウントしてコンソールから確認できるようにする。
デバッグ出力は音声処理を妨げない頻度に制限する。

初期実装は1コアでレンダリングと制御を動作させてよい。
ただし音声レンダラーとイベントキューを独立させ、負荷測定後に必要なら
レンダリングを第2コアへ移せる構造にする。

## 9. UART・USB割り当て

XIAO RP2040では、USB CDCをデバッグ・MMLコンソールに使用し、
ハードウェアUART0を31,250bpsのMIDI専用にする。
これにより、XIAOの外部ピンに出ていないUART1 RXのGPIO5を必要としない。

| インターフェース | XIAOピン | RP2040 GPIO | ボーレート | 用途 |
| --- | --- | ---: | ---: | --- |
| UART0 TX | D6 / TX | GPIO0 | 31250 | 将来のMIDI OUT用に予約 |
| UART0 RX | D7 / RX | GPIO1 | 31250 | MIDI IN |
| USB CDC | USB Type-C | GPIO不使用 | - | デバッグ出力・MML入力 |

UART0にはデバッグ文字列を出力しない。USB CDCがホストへ接続されていなくても、
音声生成を停止したり接続待ちしたりしない構成とする。

### 9.1 XIAO RP2040ピン一覧

| XIAOピン | RP2040 GPIO | 割り当て |
| --- | ---: | --- |
| D0 / A0 | GPIO26 | Groveアナログ・デジタル拡張用 |
| D1 / A1 | GPIO27 | Expansion Base USER button |
| D2 / A2 | GPIO28 | SD CS、出力High固定 |
| D3 / A3 | GPIO29 | Expansion Baseブザー用に予約 |
| D4 / SDA | GPIO6 | OLED・RTC・Grove I2C SDA |
| D5 / SCL | GPIO7 | OLED・RTC・Grove I2C SCL |
| D6 / TX | GPIO0 | UART0 TX、将来のMIDI OUT用に予約 |
| D7 / RX | GPIO1 | UART0 RX、MIDI IN |
| D8 / SCK | GPIO2 | I2S BCK、SD SCKと共用 |
| D9 / MISO | GPIO4 | I2S DATA、SD MISOと共用 |
| D10 / MOSI | GPIO3 | I2S LRCK、SD MOSIと共用 |

I2SのBCKとLRCKには、PIOのside-set要件に合わせて連続するGPIO2とGPIO3を使用する。
D8とD10はXIAOのシルク上では離れているが、RP2040 GPIOとしては連続している。
SD CSにはExpansion Base上の4.7kOhmプルアップがあるが、ファームウェアでも
PIO I2S開始前にD2を出力Highへ設定する。SDとI2Sは同時使用しない。

Expansion Baseの接続根拠:

- [Seeed Studio Expansion Base for XIAO Wiki](https://wiki.seeedstudio.com/ja/Seeeduino-XIAO-Expansion-Board/)
- [Expansion Base v1.0回路図](https://files.seeedstudio.com/wiki/Seeeduino-XIAO-Expansion-Board/document/Seeeduino%20XIAO%20Expansion%20board_v1.0_SCH_200824.pdf)

標準MIDI DIN入力は電流ループ方式であり、通常はフォトカプラを含む規格に沿った入力回路が必要である。
MIDI DIN端子をRP2040のGPIOへ直接接続しない。

### 9.2 テストトーンボタン

Expansion BaseのUSER buttonはXIAO D1（GPIO27）とGNDの間に接続されている。
RP2040の内部プルアップを有効にし、20msのソフトウェアデバウンスを行う。

初期テストコードでは、ボタンを押すたびに
`C4 D4 E4 F4 G4 A4 B4 C5`の順で音を進め、押している間だけ発音する。
GPIO27の安定したLowへの変化を押下エッジとして扱い、C5の次はC4へ戻る。
ボタン押下でADSRをAttackへ、解放でReleaseへ移行する。
将来はボタン押下を`note_on(A4)`、解放を`note_off(A4)`へ置き換える。

## 10. MIDI

初期MIDI実装は次に対応する。

- Note Onとベロシティ
- Note Off
- ベロシティ0のNote OnをNote Offとして処理
- ランニングステータス
- チャンネル別Pitch Bend
- Control Change 120/123によるチャンネル停止
- Control Change 121によるピッチベンド初期化

UART受信バイトは音声レンダラー外でデコードする。System ExclusiveとMIDIクロックは
音源を変更せずに無視する。ピッチベンド幅は初期値を上下2半音とし、チャンネルごとの
ベンド値を現在発音中のボイスへ即時反映する。

MIDIとMML/テストトーンは8ボイスを共有するため、MIDI入力を受信したループでMMLと
テストトーンを停止し、MIDI側がボイスを占有する。USB CDCからMMLを開始するときは
MIDIボイスを停止してからMMLを開始する。

## 11. MMLシーケンサー

MMLはテスト・デモ演奏用の入力とし、音声割り込み内では解析しない。
コンソールで`MML ["track 1", "track 2", ...]`を1行受信し、
最大8個のモノフォニックトラックを同じサンプル時刻から開始する。
配列全体をドライラン検証し、1トラックでもエラーがあれば演奏を開始しない。

イベント時刻はマイクロ秒ではなく、出力済みサンプルフレーム数で表す。

```c
typedef struct {
    uint64_t sample_time;
    uint8_t type;
    uint8_t channel;
    uint8_t note;
    uint8_t velocity;
} sequencer_event_t;
```

音声サンプルカウンターを基準にすることで、MMLテンポをDACのクロックへ同期させる。
初期実装ではメインループが音声サンプルカウンターを監視し、バッファ境界相当の
約2ms分解能でイベントを適用する。将来、必要になれば音声バッファ内のフレーム位置
まで適用する。

例:

```text
MML ["o4 C1", "o4 E1", "o4 G1", "o5 C1", "o2 C1"]
```

各トラックは`T O L V P Q W ADSR`、音符、休符、付点、タイ、半音変化、
オクターブ移動を扱う。詳細な構文、範囲、エラー仕様は
[MMLコマンド・パーサー仕様](mml.md)に定義する。

初期コンソールコマンド計画は次のとおり。

```text
MML [<トラック文字列>, ...]
STOP
STATUS
NOTEON <ノート番号> <ベロシティ>
NOTEOFF <ノート番号>
```

パーサーはPico SDKへ依存せず、ホスト単体テストを可能にする。
検証後はトラックごとにイベントを逐次生成し、巨大なイベント配列や動的メモリを使用しない。

MMLの解析とスケジューリング負荷は十分に小さい。
テンポ120では四分音符が16,000サンプル継続する一方、
音源は毎サンプル最大8ボイスを計算する。

## 12. 実装順序

1. 自動生成されたblink/DMAサンプルをプロジェクト用モジュールと設定へ置き換える。
2. テストトーンを使い、PCM5102AへPIO I2S出力する。
3. DMAダブルバッファとアンダーラン診断を追加する。
4. 1,024サンプル、32bit位相の1ボイスを実装する。
5. 線形補間を追加し、音程と波形の連続性を確認する。
6. 単音ADSRを追加する。
7. 初期MMLパーサーを追加する。 (完了)
8. 8ボイスのアロケーターとステレオミキサーを追加する。 (初期版完了)
9. ベロシティ、等電力パン、ボイススティールを追加する。 (ベロシティ・パン完了)
10. UART0 MIDI INと共通発音APIを追加する。
11. USB CDCコンソール、MMLスケジューラー、直接発音コマンドを追加する。 (MML完了)
12. 8音同時発音時のレンダリング時間とバッファ余裕を測定する。

## 13. 初期版の完了条件

- PCM5102Aから安定したステレオ音声が出力され、LRCKを32kHzと実測できる。
- BCKが1.024MHzで、I2Sのチャンネルとデータ位置が正しい。
- 6音を持続しながら別ボイスをリリースさせてもアンダーランしない。
- 8音同時発音をDMA枯渇なしで継続できる。
- 32bit位相増分による音程が時間経過に対して安定している。
- ADSRとパンの変更で積算値のラップやステレオ破損が起きない。
- MIDI入力回路を通したNote On/Offが動作する。
- コンソールから送ったMMLが音声サンプルカウンター基準のテンポで演奏される。
- USB CDC状態表示で発音数、アンダーラン回数、出力クリップ回数を確認できる。

## 14. 実機確認後に決める項目

- 高音域の折り返しノイズを抑える帯域別ウェーブテーブル
- 任意長PCM波形、ループ位置、基準音程
- ボイスごとのフィルターとモジュレーション
- エフェクトとソフトリミッター
- USB MIDI
- 複数MMLトラックとMML構文の拡張
- 音声レンダリングの第2コアへの移動
- 最終的な音量正規化と聴感上のレベル調整
