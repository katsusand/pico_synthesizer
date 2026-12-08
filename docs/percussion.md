# パーカッション

パーカッションは、16 kHz・モノラル・4-bit IMA ADPCMのワンショット音源を、
現在の32 kHz I2Sレンダラー内で2倍に補間して再生する。

内蔵のリファレンス音源は最大200 msで、次の8種類を持つ。

| 音色 | MIDIノート | MIDIチャンネル |
| --- | ---: | ---: |
| BASS_DRUM | 36 | 10 |
| RIMSHOT | 37 | 10 |
| SNARE | 38 | 10 |
| HIHAT_CLOSE | 42 | 10 |
| TOM_L | 45 | 10 |
| HIHAT_OPEN | 46 | 10 |
| TOM_M | 47 | 10 |
| TOM_H | 50 | 10 |

MIDIチャンネル10はゼロベースの内部番号では9である。Note Onのベロシティが
0でないときにワンショットを開始し、Note Offは必要としない。同じ音を短時間に
再発音した場合は、最大8個のパーカッション再生スロットで重ね合わせる。

圧縮データは`src/synth/percussion_samples.c`に格納している。現在の音源は外部録音ではなく、
音の構造を確認するための決定的な合成リファレンス音源である。音源を差し替える
場合は、`tools/generate_percussion_samples.py`の生成処理を変更するか、同じ形式で
16 kHz PCMをIMA ADPCMへ変換し、各`ima_adpcm_clip_t`へ登録する。

```text
python3 tools/generate_percussion_samples.py > src/synth/percussion_samples.c
```

このコマンドは生成ファイルを直接更新するため、差し替え後は変更内容を確認して
からビルドすること。通常の音声出力は32 kHzのままで、I2SのピンやDMA構成は変更しない。
