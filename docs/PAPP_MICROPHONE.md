# PAPP microphone capture

PAPP2 apps can capture mono signed 16-bit PCM through the optional `MICR` ABI
interface. Capture is exclusive and starts only when an app calls
`papp_mic_open()`. The active capture backend and its temporary buffers are
released by `papp_mic_close()` and also stopped automatically when the app exits.

`papp_mic_available()` reports whether the board has a microphone input path
or USB host support; it does not enumerate USB devices. Opening performs the
USB Audio Class 1 probe and can fail when no compatible USB microphone is
connected. `papp_mic_sample_rate()` is a cheap onboard/default rate hint. The
rate written by a successful `papp_mic_open()` is authoritative, since USB
capture can fail and fall back to the onboard microphone.

```c
if (papp_mic_available()) {
    uint32_t rate = 0;
    papp_mic_stream_t *mic = papp_mic_open(24, &rate);  /* gain: 0..42 dB */
    if (mic) {
        int16_t samples[256];
        size_t frames = papp_mic_read(mic, samples, 256, 50);
        /* Process `frames` mono samples at `rate`. */
        papp_mic_close(mic);
    }
}
```

`papp_mic_read()` returns a frame count and may return fewer than requested on
timeout or app shutdown. Its wait is capped at 50 ms so HOME remains responsive.
Apps should use the reported rate rather than assuming a fixed rate.

A USB microphone records continuously from open to close: the launcher keeps
three isochronous transfers queued and puts each packet into a 16384-sample
ring as it arrives, so the app's read timing does not cause gaps. An app that
reads too slowly loses the oldest samples (the count is logged at close).

## Board input paths

- **Elecrow ESP32-P4 AIO:** onboard LMD4737T261 PDM microphone, GPIO3 clock and
  GPIO4 data, captured at 16 kHz from the right PDM slot on I2S0. Speaker
  playback uses I2S1 so capture can run while audio is playing. Digital gain
  is applied to PCM samples.
- **Guition JC1060 P4:** ES8311 ADC microphone on the board-specific I2S DIN
  pin, captured on the existing full-duplex audio clocks. The rate is reported
  by that board's audio driver.
- Boards without a microphone report unavailable and return a zero sample rate.

The Elecrow pins and sample rate match the ESPHome examples in
`esphome-devices` `example-026.yaml` and
`p4-panel-workspace/configs/esp32-p4-elecrow.yaml`. `example-026.yaml` leaves
the channel unset (ESPHome defaults to right); the workspace profile explicitly
selects left. The Elecrow V1 schematic straps the microphone's L/R select high
through R133 (0 Ω) and leaves its ground strap R134 unpopulated. ESP-IDF maps a
pulled-up PDM microphone to the right slot, so the board driver follows the
schematic and the default in `example-026.yaml`. Verify this on target hardware
if the board revision or resistor population differs.

```yaml
i2s_audio:
  - id: i2s_input
    i2s_lrclk_pin: GPIO3
microphone:
  - platform: i2s_audio
    i2s_audio_id: i2s_input
    i2s_din_pin: GPIO4
    adc_type: external
    pdm: true
    channel: right  # follows the Elecrow V1 L/R pull-up strap
    sample_rate: 16000
    bits_per_sample: 16bit
```

The P4 board support configures these values directly in the BSP, matching
`esp32-p4-elecrow-aio-store.yaml`, so apps do not need board-specific pin code
or a separate YAML setting.

Direct PAPP microphone capture and camera recording with audio share one
hardware input channel. Only one can own capture at a time; a second request
fails cleanly, and app teardown stops capture and releases its DMA resources.

The P4-panel-workspace ESPHome profile uses an I2S microphone on GPIO48 with
shared I2S clocks. The PAPP interface follows the same on-demand capture model;
the AIO uses its own PDM microphone wiring instead of the codec wiring from that
profile.
