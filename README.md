# simple-audio-router2BlackHole

macOS専用のCoreAudio CLIツールです。指定した入力オーディオデバイスの1チャンネルだけを読み取り、指定した出力オーディオデバイスのch1/ch2へリアルタイムに流します。

想定例:

- RME Fireface UCX IIの入力ch Nだけを読む
- BlackHole 2chへL/R同一信号として出す
- Chrome側ではBlackHole 2chをマイクとして選ぶ

## Build

```sh
make
```

## デバイス一覧

```sh
./simple-audio-router2BlackHole --list-devices
```

出力例:

```text
BlackHole 2ch [id 123] input=2ch output=2ch
Fireface UCX II [id 456] input=20ch output=20ch
```

## 実行例

Fireface UCX IIの入力ch 5をBlackHole 2chへ流す例です。

```sh
./simple-audio-router2BlackHole \
  --input-device "Fireface" \
  --input-channel 5 \
  --output-device "BlackHole 2ch" \
  --sample-rate 48000 \
  --buffer-size 256 \
  --gain 1.0
```

`--input-device` と `--output-device` は、名前の一部だけでなく `--list-devices` に表示される `id` でも指定できます。

```sh
./simple-audio-router2BlackHole \
  --input-device 116 \
  --input-channel 18 \
  --output-device 60
```

停止は `Ctrl-C` です。実行中は1秒ごとに簡易ピークメーター、underrun、overrunを表示します。

## CLI引数

- `--list-devices`: CoreAudioデバイス一覧と入力/出力チャンネル数を表示
- `--input-device <name substring|id>`: 入力デバイス名の一部、または `--list-devices` のid
- `--input-channel <1-based index>`: 読み取る入力チャンネル番号
- `--output-device <name substring|id>`: 出力デバイス名の一部、または `--list-devices` のid
- `--sample-rate 48000`: サンプルレート。初期版は48kHz想定
- `--buffer-size 256`: CoreAudioバッファサイズ
- `--gain 1.0`: 入力信号に掛けるゲイン
- `--mono-to-stereo true|false`: ch1/ch2へ同一信号を出す。デフォルトはtrue

入力デバイスと出力デバイスの公称サンプルレートが指定値と異なる場合は終了します。リサンプルは初期版では行いません。

## BlackHole 2chをChromeのマイクとして使う

1. BlackHole 2chをインストールします。
   - Homebrewを使う場合: `brew install blackhole-2ch`
2. macOSの「Audio MIDI設定」を開きます。
3. 入力デバイスとBlackHole 2chのフォーマットを `48000.0 Hz` に揃えます。
4. このツールを起動し、入力デバイスの目的のチャンネルをBlackHole 2chへ流します。
5. Chromeで対象ページを開き、マイク選択から `BlackHole 2ch` を選びます。
6. Chromeにマイク権限を求められた場合は許可します。

必要なら、macOSの「システム設定」→「プライバシーとセキュリティ」→「マイク」でChromeのマイク権限も確認してください。

## 制限

- macOS専用です。
- CoreAudioのFloat32入出力を前提にしています。
- リサンプルはしません。
- 複数入力のミックス、エフェクト、GUI、仮想オーディオドライバ作成は対象外です。
