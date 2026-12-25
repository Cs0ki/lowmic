class LowMicProcessor extends AudioWorkletProcessor {
  constructor(options) {
    super();
    this.targetFrames = (options.processorOptions && options.processorOptions.frameSamples) || 256;
    this.acc = new Int16Array(this.targetFrames);
    this.offset = 0;
    this.port.onmessage = (e) => {
      if (e.data && e.data.frameSamples) {
        this.targetFrames = e.data.frameSamples;
        this.acc = new Int16Array(this.targetFrames);
        this.offset = 0;
      }
    };
  }

  process(inputs) {
    const input = inputs[0];
    if (!input || !input[0] || input[0].length === 0) return true;
    const ch = input[0];
    let peak = 0;

    for (let i = 0; i < ch.length; i++) {
      let s = ch[i];
      if (s > 1) s = 1;
      else if (s < -1) s = -1;
      const a = s < 0 ? -s : s;
      if (a > peak) peak = a;
      this.acc[this.offset++] = s < 0 ? (s * 32768) | 0 : (s * 32767) | 0;

      if (this.offset >= this.targetFrames) {
        const out = this.acc;
        this.acc = new Int16Array(this.targetFrames);
        this.offset = 0;
        this.port.postMessage({ pcm: out.buffer, peak }, [out.buffer]);
        peak = 0;
      }
    }
    return true;
  }
}

registerProcessor('lowmic-processor', LowMicProcessor);
