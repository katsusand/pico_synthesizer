# WAVの書き出し（render_wav）

シンセの出力をMacでWAVファイルに書き出すコマンドラインのツール。CYDゲームエンジンの
シミュレーターが`--export`で書く`sound.txt`（時刻つきのMIDI、またはパケットのDATA）を
読み、実機と同じシンセのコアで鳴らして録る。ゲーム用の全体の設計は
[game-sound.md](game-sound.md)にある。

## ビルド

```text
bash tools/render_wav/build.sh      # tools/render_wav/build/render_wav ができる
```

普通の`cc`だけを使う（Pico SDKも、そのほかのライブラリも要らない）。`src/synth/*.c`と、
`src/input/`の`midi_parser`、`midi_synth`、`cyd_packet`、`cyd_dispatch`をそのまま
コンパイルする。`build.sh`の引数は、そのままコンパイラーに渡る。

## 使い方

```text
render_wav [options] -o out.wav
```

| オプション | 内容 |
| --- | --- |
| `-o FILE` | 出力のWAV（32 kHz、16 bit、ステレオ）。`--hash`があれば省ける |
| `--sound FILE` | `sound.txt`を読む（次の節） |
| `--se-bank FILE` | 効果音の定義のバイナリ。48 byte × N（N は64以下）で、slot iは`i * 48`byte目から。時刻0より前に、`72`で送ったのと同じ扱いで読む。ファイルに無いslotは、起動時の定義（slot 0〜5はデモ）のまま |
| `--se SLOT[:VEL]` | 時刻0に、ch 16のNote Onで効果音を1つ鳴らす（VELの既定は127）。何回でも指定できる |
| `--se-note SLOT:NOTE` | 時刻0に、ch 15でProgram ChangeとNote Onを送る（NOTE 60で定義のまま）。何回でも指定できる |
| `--tail MS` | 最後のイベントのあとに足す時間（既定は1000）。ただし、最後のイベントのあとで、鳴っているものが何もなくなったら、そこで止める |
| `--length MS` | 全体の長さを固定する（自動の終わりより優先。それより後のイベントは捨てる） |
| `--yield CH...` | 旋律のチャンネル（1〜16）に、時刻0でCC 80 = 127を送る（効果音にボイスを譲る） |
| `--hash` | サンプルのバイト列のFNV-1a 64（16桁の16進）を標準出力に書く。テストが使う |
| `--stats` | ピークとRMS（dBFS）と、100 msの窓の最大のRMSを標準出力に書く（次の節） |

同じ時刻のイベントは、`--yield`、`sound.txt`、`--se`と`--se-note`の順に処理する。
不正な入力（行の形、時刻が戻る、未知のオプション、範囲外のslotなど）は、行番号つきの
メッセージを標準エラーに出して、0以外の終了コードで終わる。

終わりに、標準エラーへ1行の要約を書く。

```text
render_wav: 4.270 s (136640 frames), peak 28472, limited 0 blocks, clipped 0 frames, se_played 6, se_dropped 0, se_pcm_skipped 0, packet_errors 0
```

長さ、ピーク（絶対値、満杯は32768）、リミッターが働いたブロック数、安全クランプに掛かったフレーム数、効果音の数、捨てたパケットの数。
`72`のslotが範囲外などで捨てたパケットは、エラー終了にはせず、`packet_errors`に数える。

## 音量の測定（`--stats`）

```text
stats: peak 28472 (-1.2 dBFS), rms -18.2 dBFS, max 100 ms rms -13.3 dBFS
```

ピーク、全体のRMS、100 msの窓（10 msずつずらす）の最大のRMS。dBFSは満杯（32768）を0とし、
RMSは左右を合わせた値。音の大きさを比べるには、全体のRMSでなく窓の最大を使う（全体は無音を
含む）。100 msに満たない音は、足りない分を無音として数える。基準のレベルは
[game-sound.md](game-sound.md)の10章。

## sound.txtの形

cyd_game_engineの`docs/sound.md`の「Simulator」の形である。

```text
# comment
t 48: 90 3C 64
t 300: 80 3C 00 C1 05
t 300: 70 B0 07 70
t 0: 72 1E 00 01 05 FF 00
```

- 1行に1つのイベント。`t <ms>: <16進のバイト列>`で、バイトは1〜2桁の16進
- 空行と、`#`で始まる行は無視する
- 時刻は減らない（同じ時刻は続けてよい）。戻るとエラー（行番号を出す）
- 最初のバイトが`80`以上なら、生のMIDIで、1つのパケットの`70`の中身として扱う（31 byte以下）。
  ランニングステータスは、その行の中だけで有効（実機と同じ）
- 最初のバイトが`70`〜`72`なら、パケットのDATAそのもの（32 byte以下）。`70`はMIDI、`71`は
  初期化、`72`は`slot offset bytes...`。実機と同じ関数で処理する
- それ以外の最初のバイトはエラー

## 例

`tools/render_wav/examples/sound.txt`は、約4秒のBGM（ch 1 旋律、ch 2 ベース、ch 3 和音、
ch 10 ドラム。ch 3にCC 80）に、起動時の効果音のslot 0〜5を0.5秒おきに重ねたものである。

```text
bash tools/render_wav/build.sh
tools/render_wav/build/render_wav --sound tools/render_wav/examples/sound.txt -o /tmp/example.wav
tools/render_wav/build/render_wav --se 2 -o /tmp/explosion.wav     # 爆発だけ
tools/render_wav/build/render_wav --se-note 1:72 -o /tmp/coin_up.wav   # coinを1オクターブ上げる
```

## 実機との合わせ方と違い

- シンセのコア（`synth_engine`、`midi_synth`）と、パケットのDATAの処理
  （`cyd_dispatch_packet_data()`。実機の`midi_uart.c`も同じ関数を使う）は、実機と同じコード
- 64フレームずつレンダリングし、1ブロックごとに「レンダリング → `midi_synth_advance()`
  （レンダリングしたフレーム数）→ 次のブロックのイベント」の順に進める。実機のメインループの
  `midi_poll()`が、先に`advance`を呼んでから、届いたバイトを処理するのと同じ順番
- 時刻`t` msのイベントは、フレーム`t * 32`以降で最初のブロックの前に処理する。64フレーム
  （2 ms）の区切りに乗らない時刻は、最大63フレーム遅れる。実機も、届いたパケットを次の
  `midi_poll()`で処理するので、1ブロック以内で同じ
- 違い: 実機は、UARTの受信とDMAの補充が非同期で、ブロックの中のどこでパケットが届くかで
  数ブロックのずれが出る。ここでは決まった順番なので、同じ入力から毎回同じ出力になる
  （ハッシュで回帰を見られる）。UARTの転送の時間（115,200 baudで、約0.087 ms / byte）、
  SUMやエスケープ、アンダーランも再現しない（`sound.txt`はパケットの形になる前の中身）
- 出力はミキサーのリミッターの後の値のまま（実機のI2Sの出力と同じ）。リミッターが働いた
  ブロックは要約の`limited`、最後の安全クランプに掛かったフレームは`clipped`で分かる
